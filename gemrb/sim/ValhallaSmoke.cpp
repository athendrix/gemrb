// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-valhalla-smoke: drives the session server through its Valhalla exports
// (valhalla_server_init / valhalla_server_tick) with a fake host linked into the same module:
// the vh_* "imports" are defined here, so natively and under wasmtime the exports run exactly
// as Valhalla would call them. It plays a golden scenario as seat commands, four host ticks per
// simulation tick, mixes in garbage input that must be rejected, checks the views and events
// against Valhalla's limits and the state hashes against the golden table, and prints a digest
// of everything the server published (equal digests: identical views and events).

#include "Combat5e.h"
#include "Determinism.h"
#include "Game.h"
#include "GoldenScenarios.h"
#include "Interface.h"
#include "Map.h"
#include "StateHash.h"
#include "ValhallaExports.h"

#include <algorithm>
#include <array>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#if !defined(__wasm__) && !defined(_WIN32)
	#define SMOKE_LIVE 1
	#include <cerrno>
	#include <csignal>
	#include <poll.h>
	#include <sys/socket.h>
	#include <sys/un.h>
	#include <unistd.h>
#endif

using namespace GemRB;

namespace {

struct FakeHost {
	int32_t seats = 2;
	uint32_t active = ~0u; // player_active, per seat (--join, --leave)
	std::array<int32_t, 32> generation = []() {
		std::array<int32_t, 32> joins {};
		joins.fill(1); // every seat joined once at the start
		return joins;
	}(); // player_generation: joins per seat
	size_t viewMax = 65536;
	std::string config; // server/gemrb.cfg
	std::vector<std::vector<uint8_t>> input; // per seat, this host tick
	std::vector<std::vector<uint8_t>> views; // per seat, latest
	std::vector<uint64_t> viewTicks; // host tick of the latest view
	std::vector<std::pair<int32_t, std::vector<uint8_t>>> events; // this host tick's
	size_t eventCalls = 0;
	uint64_t hostTick = 0;
	uint64_t digest = StateHasher::OffsetBasis;
	std::vector<std::string> traps; // what Valhalla would have trapped on
	// the inbox of players' files and large messages (SPEC §20.11a): --live clients' uploads,
	// offered at the start of the host tick after they arrive; ids never reused
	struct Offered {
		uint32_t id = 0;
		uint32_t seat = 0;
		std::vector<uint8_t> bytes;
	};
	std::vector<Offered> inbox;
	uint32_t nextOffered = 1;
	bool trace = false; // print every view and event digest

	void Digest(int32_t player, const void* data, size_t length)
	{
		StateHasher h;
		h.Add64(digest);
		h.Add64(hostTick);
		h.AddSigned(player);
		h.Add64(length);
		h.AddBytes(data, length);
		digest = h.Value();
		if (trace) {
			StateHasher item;
			item.AddBytes(data, length);
			Valhalla::EventData event;
			std::string what;
			if (player != -1 || length < Valhalla::ViewHeaderSize) {
				if (Valhalla::DecodeEvent(static_cast<const uint8_t*>(data), length, event)) {
					what = fmt::format(" event {} {}{}", int(event.type), event.resource, event.text);
				}
			}
			fmt::print("trace host tick {} player {} bytes {} hash 0x{:016X}{}\n", hostTick, player, length, item.Value(), what);
		}
	}
};

FakeHost host;

}

// the host side of Valhalla's server ABI (SPEC §20.1), with its checks
extern "C"
{
	void vh_log(const char* text, size_t length)
	{
		fmt::print(stderr, "[valhalla] {}\n", std::string(text, length));
	}

	int64_t vh_seed(void)
	{
		return int64_t(Determinism::DefaultSeed);
	}

	int32_t vh_player_count(void)
	{
		return host.seats;
	}

	int32_t vh_player_active(int32_t player)
	{
		return player >= 0 && player < host.seats && player < 32 && ((host.active >> player) & 1);
	}

	int32_t vh_player_generation(int32_t player)
	{
		return player >= 0 && player < host.seats && player < 32 ? host.generation[size_t(player)] : 0;
	}

	int32_t vh_tick_hz(void)
	{
		return 60; // the scenarios set ValhallaTicksPerSimTick themselves
	}

	int32_t vh_command(int32_t player, void* dst, size_t cap)
	{
		if (player < 0 || player >= host.seats) return -1;
		const std::vector<uint8_t>& cmd = host.input[size_t(player)];
		const size_t n = std::min(cmd.size(), cap);
		if (n) std::memcpy(dst, cmd.data(), n);
		return int32_t(cmd.size());
	}

	void vh_view_publish(int32_t player, const void* data, size_t length)
	{
		if (length > host.viewMax) host.traps.push_back(fmt::format("view of {} bytes > view_max", length));
		if (player < 0 || player >= host.seats) {
			host.traps.push_back("view_publish: player out of range");
			return;
		}
		const auto* bytes = static_cast<const uint8_t*>(data);
		host.views[size_t(player)].assign(bytes, bytes + length);
		host.viewTicks[size_t(player)] = host.hostTick;
		host.Digest(player, data, length);
	}

	int32_t vh_event_send(int32_t player, const void* data, size_t length)
	{
		if (length > 1024) host.traps.push_back("event_send: events are at most 1024 bytes");
		if (player < -1 || player >= host.seats) host.traps.push_back("event_send: player out of range");
		if (++host.eventCalls > 1024) host.traps.push_back("event_send: too many events in one tick");
		const auto* bytes = static_cast<const uint8_t*>(data);
		host.events.emplace_back(player, std::vector<uint8_t>(bytes, bytes + length));
		host.Digest(player, data, length);
		return 0;
	}

	// the inbox: only the manifest's message kind "upload" (index 3, after character, portrait, voice)
	int32_t vh_offered_file_count(void)
	{
		return int32_t(host.inbox.size());
	}

	int32_t vh_offered_file_info(int32_t index, void* dst, size_t cap)
	{
		if (index < 0 || size_t(index) >= host.inbox.size()) return -1;
		if (cap < 56) return -2;
		const FakeHost::Offered& file = host.inbox[size_t(index)];
		uint8_t* out = static_cast<uint8_t*>(dst);
		std::memset(out, 0, 56);
		const uint32_t fields[4] = { file.id, file.seat, 3, uint32_t(file.bytes.size()) };
		for (size_t f = 0; f < 4; ++f) {
			for (size_t b = 0; b < 4; ++b) {
				out[f * 4 + b] = uint8_t(fields[f] >> (8 * b));
			}
		}
		for (size_t b = 0; b < 8; ++b) {
			out[16 + b] = uint8_t(host.hostTick >> (8 * b));
		}
		return 56;
	}

	int32_t vh_offered_file_read(int32_t id, int64_t offset, void* dst, size_t cap)
	{
		for (const FakeHost::Offered& file : host.inbox) {
			if (int32_t(file.id) != id) continue;
			if (offset < 0) return -1;
			const size_t at = std::min(size_t(offset), file.bytes.size());
			const size_t n = std::min(cap, file.bytes.size() - at);
			if (n) std::memcpy(dst, file.bytes.data() + at, n);
			return int32_t(n);
		}
		return -1;
	}

	int32_t vh_offered_file_drop(int32_t id)
	{
		for (auto it = host.inbox.begin(); it != host.inbox.end(); ++it) {
			if (int32_t(it->id) != id) continue;
			host.inbox.erase(it);
			return 0;
		}
		return -1;
	}

	int32_t vh_offered_file_kind_n(const char* kind, size_t length)
	{
		return std::string(kind, length) == "upload" ? 3 : -1;
	}

	int64_t vh_asset_size64(const char* path, size_t length)
	{
		if (std::string(path, length) != "server/gemrb.cfg") return -1;
		return int64_t(host.config.size());
	}

	int64_t vh_asset_read_at(const char* path, size_t length, int64_t offset, void* dst, size_t cap)
	{
		if (std::string(path, length) != "server/gemrb.cfg") return -1;
		const size_t at = std::min(host.config.size(), size_t(offset));
		const size_t n = std::min(host.config.size() - at, cap);
		std::memcpy(dst, host.config.data() + at, n);
		return int64_t(n);
	}
}

namespace {

void Usage()
{
	fmt::print(stderr,
		   "usage: gemrb-valhalla-smoke [-s KEY=VALUE]... [--scenario party|combat] [--quiet] [--trace]\n"
		   "  -s, --set KEY=VALUE  a line of the server's server/gemrb.cfg (GamePath, GemRBPath, CachePath...)\n"
		   "  --scenario NAME      the golden scenario to play through the exports (default: combat)\n"
		   "  --trace              print a hash of every view and event published\n"
		   "  --play N             instead: the game the config names (ValhallaLoadSave, else the demo)\n"
		   "                       for N simulation ticks without commands, checking every view and event\n"
		   "  --seats N            player seats for --play (default 2)\n"
		   "  --dump-views FILE    with --play: write seat 0's view and events after every tick\n"
		   "  --dump-seat N        with --dump-views: seat N's instead\n"
		   "  --exec T:SLOT:ACTION with --play: seat 0 sends the script action for party slot SLOT at\n"
		   "                       tick T (a trusted seat 0, ValhallaHostSeat=0, may send any action)\n"
		   "  --assign T:SLOT:SEAT with --play: the host gives party slot SLOT to SEAT at tick T\n"
		   "  --ask-reaction T:SLOT:SOURCE  with --play (a test hook outside the commands): at tick T party\n"
		   "                       slot SLOT is asked whether to take an opportunity attack on slot SOURCE\n"
		   "                       (5e reactions set to Ask, fork/5e/README.md): the game pauses for the answer\n"
		   "  --join T:SEAT, --leave T:SEAT  with --play: player_active(SEAT) from tick T (all join at 0)\n"
		   "  --session T:SEAT:VERB[:ARG]  with --play: SEAT sends a session command at tick T (fork/VALHALLA.md,\n"
		   "                       \"A new game\"): newgame:0|1, start, load:FOLDER, roll:RACE,CLASS[,KIT], create:DESCRIPTION\n"
		   "  --live SOCKET        with --play: live clients (gemrb-valhalla-client-host --live SOCKET --seat N)\n"
		   "                       connect to this Unix socket; a seat is active while its client is connected,\n"
		   "                       and every host tick waits for each client's command (lockstep). The run waits\n"
		   "                       for seat 0's client and ends when it leaves (or after N ticks)\n"
		   "Exit status 0: every checkpoint matches the golden hashes and the views and events are valid.\n");
}

std::vector<uint8_t> Serialize(const std::vector<Command>& cmds)
{
	return SerializeCommands(cmds);
}

// garbage a client might send: none of it may reach the simulation
std::vector<uint8_t> Garbage(unsigned int kind, Game* game, uint8_t seat, bool trusted)
{
	switch (kind % 4) {
		case 0:
			{
				// a valid command list cut short
				std::vector<uint8_t> bytes = Serialize({ Command::Action(game->GetPC(0, false)->GetGlobalID(), "MoveToPoint([100.100])") });
				bytes.pop_back();
				return bytes;
			}
		case 1:
			// longer than command_max: the host copies only a part
			return std::vector<uint8_t>(2000, 0x41);
		case 2:
			{
				// a party member of another seat (only with more than one seat)
				if (host.seats < 2) return { 0x00 }; // an empty list: nothing
				const Actor* other = game->GetPC(seat == 0 ? 1 : 0, false);
				return Serialize({ Command::Action(other->GetGlobalID(), "MoveToPoint([100.100])") });
			}
		default:
			{
				// a script action no client may send (the trusted host seat may, so not then)
				if (trusted) return { 0x00 };
				return Serialize({ Command::Action(game->GetPC(seat, false)->GetGlobalID(), "DestroySelf()") });
			}
	}
}

bool CheckOutputs(Game* game, size_t& rejections, bool lobby = false)
{
	bool ok = true;
	const uint16_t activeSeats = uint16_t(host.active & ((1u << std::min(host.seats, 16)) - 1));
	for (int32_t p = 0; p < host.seats; ++p) {
		if (!vh_player_active(p)) continue; // nobody there: no view
		Valhalla::ViewData view;
		const std::vector<uint8_t>& bytes = host.views[size_t(p)];
		if (host.viewTicks[size_t(p)] != host.hostTick || !Valhalla::DecodeView(bytes.data(), bytes.size(), view)) {
			fmt::print(stderr, "host tick {}: no valid view for seat {}\n", host.hostTick, p);
			return false;
		}
		if (lobby) {
			// the lobby and character creation: a header (fork/VALHALLA.md, "A new game")
			if (view.seat != p || !view.areas.empty() || !view.party.empty() || view.activeSeats != activeSeats) {
				fmt::print(stderr, "host tick {}: seat {}'s lobby view is wrong\n", host.hostTick, p);
				ok = false;
			}
			continue;
		}
		if (view.tick != game->RealTime || view.seat != p || view.areas.empty() || view.party.empty()) {
			fmt::print(stderr, "host tick {}: seat {}'s view is wrong (tick {}, {} areas)\n", host.hostTick, p, view.tick, view.areas.size());
			ok = false;
		}
		if (view.activeSeats != activeSeats) {
			fmt::print(stderr, "host tick {}: seat {}'s view has the seats {:#x} in the session, not {:#x}\n", host.hostTick, p, view.activeSeats, activeSeats);
			ok = false;
		}
		// who commands whom: the game's assignment (the host's unless handed to a seat)
		for (const auto& pc : view.party) {
			if (pc.owner != 0 && !vh_player_active(pc.owner)) {
				fmt::print(stderr, "host tick {}: party member {} is seat {}'s, which left\n", host.hostTick, pc.id, pc.owner);
				ok = false;
			}
			const uint8_t seat = game->SeatOf(game->GetActorByGlobalID(pc.id));
			const bool owned = (pc.flags & uint8_t(Valhalla::ActorFlag::Owned)) != 0;
			if (pc.owner != seat || owned != (seat == p)) {
				fmt::print(stderr, "host tick {}: seat {}'s view has party member {} as seat {}'s, the game seat {}'s\n", host.hostTick, p, pc.id, pc.owner, seat);
				ok = false;
			}
		}
	}
	for (const auto& event : host.events) {
		Valhalla::EventData decoded;
		if (!Valhalla::DecodeEvent(event.second.data(), event.second.size(), decoded)) {
			fmt::print(stderr, "host tick {}: malformed event\n", host.hostTick);
			ok = false;
			continue;
		}
		if (decoded.type == Valhalla::EventType::CommandRejected) ++rejections;
	}
	return ok;
}

}

#ifdef SMOKE_LIVE
namespace {

// --live: clients of the session over a Unix socket, in lockstep with the host ticks. A client
// sends its seat (u32), then for every record it gets (gemrb-server's GVD1 record: tick, view,
// that seat's events) exactly one command frame (u32 length, the bytes; empty: nothing). Before
// it may come a large message (Valhalla's message_send, SPEC §20.11a: an upload): u32 length with
// bit 31 set, the bytes; it is put in the server's inbox for this host tick.
struct LivePeer {
	int fd = -1;
	bool primed = false; // got a record, so a command is due
};

bool LiveRead(int fd, void* dst, size_t n)
{
	uint8_t* at = static_cast<uint8_t*>(dst);
	while (n) {
		const ssize_t got = read(fd, at, n);
		if (got < 0 && errno == EINTR) continue;
		if (got <= 0) return false;
		at += got;
		n -= size_t(got);
	}
	return true;
}

bool LiveWrite(int fd, const void* src, size_t n)
{
	const uint8_t* at = static_cast<const uint8_t*>(src);
	while (n) {
		const ssize_t put = write(fd, at, n);
		if (put < 0 && errno == EINTR) continue;
		if (put <= 0) return false;
		at += put;
		n -= size_t(put);
	}
	return true;
}

uint32_t LE32(const uint8_t* b)
{
	return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}

void Put32(std::vector<uint8_t>& out, uint32_t v)
{
	for (int i = 0; i < 4; ++i) {
		out.push_back(uint8_t(v >> (8 * i)));
	}
}

struct Live {
	int listener = -1;
	std::vector<LivePeer> peers;
	bool hadHost = false;

	bool Open(const std::string& path, int seats)
	{
		signal(SIGPIPE, SIG_IGN);
		sockaddr_un addr {};
		if (path.size() >= sizeof(addr.sun_path)) return false;
		addr.sun_family = AF_UNIX;
		std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
		unlink(path.c_str());
		listener = socket(AF_UNIX, SOCK_STREAM, 0);
		if (listener < 0 || bind(listener, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 || listen(listener, 8) != 0) return false;
		peers.assign(size_t(seats), {});
		host.active = 0;
		return true;
	}

	void Drop(int seat)
	{
		LivePeer& peer = peers[size_t(seat)];
		if (peer.fd < 0) return;
		close(peer.fd);
		peer = {};
		host.active &= ~(1u << seat);
		fmt::print("live: seat {} left at host tick {}\n", seat, host.hostTick);
	}

	// new clients: at once if any, waiting when nobody is connected
	void Accept()
	{
		for (;;) {
			bool anyone = false;
			for (const LivePeer& peer : peers) {
				anyone = anyone || peer.fd >= 0;
			}
			pollfd p { listener, POLLIN, 0 };
			if (poll(&p, 1, anyone || hadHost ? 0 : -1) <= 0 || !(p.revents & POLLIN)) return;
			const int fd = accept(listener, nullptr, nullptr);
			if (fd < 0) continue;
			uint8_t b[4];
			const uint32_t seat = LiveRead(fd, b, 4) ? LE32(b) : ~0u;
			if (seat >= peers.size() || peers[seat].fd >= 0) {
				fmt::print(stderr, "live: refused a client for seat {}\n", int32_t(seat));
				close(fd);
				continue;
			}
			peers[seat].fd = fd;
			peers[seat].primed = false;
			host.active |= 1u << seat;
			++host.generation[seat];
			hadHost = hadHost || seat == 0;
			fmt::print("live: seat {} joined at host tick {}\n", seat, host.hostTick);
		}
	}

	// every primed client's command for this host tick
	void Commands()
	{
		for (size_t seat = 0; seat < peers.size(); ++seat) {
			LivePeer& peer = peers[seat];
			if (peer.fd < 0 || !peer.primed) continue;
			uint8_t b[4];
			if (!LiveRead(peer.fd, b, 4)) {
				Drop(int(seat));
				continue;
			}
			uint32_t n = LE32(b);
			if (n & 0x80000000u) { // a large message first (at most Valhalla's 4 MiB)
				const uint32_t size = n & 0x7FFFFFFFu;
				std::vector<uint8_t> message(std::min<uint32_t>(size, 4u << 20));
				if (size == 0 || size > (4u << 20) || !LiveRead(peer.fd, message.data(), message.size()) || !LiveRead(peer.fd, b, 4)) {
					Drop(int(seat));
					continue;
				}
				fmt::print("live: seat {} sent a message of {} bytes at host tick {}\n", seat, size, host.hostTick);
				host.inbox.push_back({ host.nextOffered++, uint32_t(seat), std::move(message) });
				n = LE32(b);
			}
			std::vector<uint8_t> cmd(std::min<uint32_t>(n, 1u << 16));
			if (n > (1u << 16) || !LiveRead(peer.fd, cmd.data(), cmd.size())) {
				Drop(int(seat));
				continue;
			}
			if (!cmd.empty()) host.input[seat] = std::move(cmd);
		}
	}

	void Publish(uint32_t tick)
	{
		for (size_t seat = 0; seat < peers.size(); ++seat) {
			LivePeer& peer = peers[seat];
			if (peer.fd < 0) continue;
			std::vector<uint8_t> record;
			Put32(record, tick);
			const std::vector<uint8_t>& view = host.viewTicks[seat] == host.hostTick ? host.views[seat] : std::vector<uint8_t>();
			Put32(record, uint32_t(view.size()));
			record.insert(record.end(), view.begin(), view.end());
			uint32_t mine = 0;
			for (const auto& event : host.events) {
				if (event.first < 0 || event.first == int32_t(seat)) ++mine;
			}
			Put32(record, mine);
			for (const auto& event : host.events) {
				if (event.first >= 0 && event.first != int32_t(seat)) continue;
				Put32(record, uint32_t(event.second.size()));
				record.insert(record.end(), event.second.begin(), event.second.end());
			}
			if (!LiveWrite(peer.fd, record.data(), record.size())) {
				Drop(int(seat));
				continue;
			}
			peer.primed = true;
		}
	}

	bool HostLeft() const
	{
		return hadHost && peers[0].fd < 0;
	}
};

}
#endif

// --play: the configured game, left to run; what a session's first minutes do without players
struct PlayCommand {
	unsigned int tick = 0;
	unsigned int slot = 0;
	std::string action;
	int seat = -1; // --assign: the host gives party slot `slot` to this seat
	int askSource = -1; // --ask-reaction: party slot `slot` is asked about an opportunity attack on this slot
};

struct PlaySession {
	unsigned int tick = 0;
	int seat = 0;
	Command cmd;
};

struct PlaySeat {
	unsigned int tick = 0;
	int seat = 0;
	bool active = true; // --join, else --leave
};

static int Play(unsigned int ticks, int seats, const std::string& dumpFile, int dumpSeat, const std::vector<PlayCommand>& execs,
		const std::vector<PlaySeat>& changes, const std::vector<PlaySession>& sessions, const std::string& liveSocket)
{
	// --dump-views: seat 0's view and events after every tick, gemrb-server's format (GVD1), for
	// the client's own drivers (gemrb-valhalla-client-host, gemrb-valhalla-client-smoke)
	std::ofstream dump;
	if (!dumpFile.empty()) {
		dump.open(dumpFile, std::ios::binary);
		dump.write("GVD1", 4);
	}
	const auto put32 = [&dump](uint32_t v) {
		const char b[4] = { char(v), char(v >> 8), char(v >> 16), char(v >> 24) };
		dump.write(b, 4);
	};
	host.seats = seats;
	host.config += fmt::format("ValhallaTicksPerSimTick=1\n");
#ifdef SMOKE_LIVE
	Live live;
	if (!liveSocket.empty() && !live.Open(liveSocket, seats)) {
		fmt::print(stderr, "live: cannot listen on {}\n", liveSocket);
		return 1;
	}
#else
	if (!liveSocket.empty()) {
		fmt::print(stderr, "live: not in this build\n");
		return 1;
	}
#endif
	host.input.assign(size_t(host.seats), {});
	host.views.assign(size_t(host.seats), {});
	host.viewTicks.assign(size_t(host.seats), ~0ULL);

	valhalla_server_init();
	Valhalla::Server* server = Valhalla::ExportedServer();
	if (!server) {
		fmt::print(stderr, "valhalla_server_init failed\n");
		return 1;
	}
	Game* game = server->GetGame();
	const Map* area = game ? game->GetCurrentArea() : nullptr;
	if (game) {
		fmt::print("play: {} with {} party members, {} seats\n", area ? area->GetScriptRef().c_str() : "-", game->GetPartySize(false), seats);
	} else {
		fmt::print("play: the session's lobby, {} seats\n", seats);
	}
	bool ok = true;
	size_t rejections = 0;
	for (unsigned int tick = 1; tick <= ticks && ok; ++tick) {
		for (auto& in : host.input) {
			in.clear();
		}
		host.events.clear();
		host.eventCalls = 0;
#ifdef SMOKE_LIVE
		if (live.listener >= 0) {
			live.Accept();
			if (live.HostLeft()) break;
			live.Commands();
		}
#endif
		game = server->GetGame();
		std::vector<Command> cmds;
		for (const PlayCommand& exec : execs) {
			const Actor* pc = exec.tick == tick && game ? game->GetPC(exec.slot, false) : nullptr;
			if (!pc) continue;
			if (exec.askSource >= 0) {
				Actor* source = game->GetPC(size_t(exec.askSource), false);
				if (source) {
					Combat5e::Ask(*game, *game->GetPC(exec.slot, false), Combat5e::OpportunityAttack, *source);
					fmt::print("ask: party slot {} about slot {}, {} prompt(s) open\n", exec.slot, exec.askSource, game->reactionPrompts5e.size());
				}
			} else if (exec.seat < 0) {
				cmds.push_back(Command::Action(pc->GetGlobalID(), exec.action));
			} else {
				Command assign(CommandVerb::AssignSeat);
				assign.actors.push_back(pc->GetGlobalID());
				assign.ints[0] = exec.seat;
				cmds.push_back(assign);
			}
		}
		std::map<int, std::vector<Command>> perSeat;
		if (!cmds.empty()) perSeat[0] = cmds;
		for (const PlaySession& session : sessions) {
			if (session.tick == tick && session.seat < host.seats) perSeat[session.seat].push_back(session.cmd);
		}
		for (const auto& entry : perSeat) {
			if (host.input[size_t(entry.first)].empty()) host.input[size_t(entry.first)] = Serialize(entry.second);
		}
		for (const PlaySeat& change : changes) {
			if (change.tick != tick || change.seat < 0 || change.seat >= 32) continue;
			if (change.active && !((host.active >> change.seat) & 1)) ++host.generation[change.seat];
			host.active = change.active ? host.active | (1u << change.seat) : host.active & ~(1u << change.seat);
		}
		valhalla_server_tick();
		game = server->GetGame();
		if (!CheckOutputs(game, rejections, server->Phase() != Valhalla::SessionPhase::Playing || !game)) ok = false;
		if (dump.is_open()) {
			put32(uint32_t(server->SimTicks()));
			put32(uint32_t(host.views[size_t(dumpSeat)].size()));
			dump.write(reinterpret_cast<const char*>(host.views[size_t(dumpSeat)].data()), std::streamsize(host.views[size_t(dumpSeat)].size()));
			uint32_t mine = 0;
			for (const auto& event : host.events) {
				if (event.first < 0 || event.first == dumpSeat) ++mine;
			}
			put32(mine);
			for (const auto& event : host.events) {
				if (event.first >= 0 && event.first != dumpSeat) continue;
				put32(uint32_t(event.second.size()));
				dump.write(reinterpret_cast<const char*>(event.second.data()), std::streamsize(event.second.size()));
			}
		}
#ifdef SMOKE_LIVE
		if (live.listener >= 0) live.Publish(uint32_t(server->SimTicks()));
#endif
		++host.hostTick;
		if (tick % 25 == 0 || tick == ticks) fmt::print("play tick {:5} 0x{:016X}\n", tick, server->StateHash());
	}
	for (const std::string& trap : host.traps) {
		fmt::print(stderr, "Valhalla would trap: {}\n", trap);
	}
	if (game && std::any_of(execs.begin(), execs.end(), [](const PlayCommand& e) { return e.askSource >= 0; })) {
		fmt::print("ask: {} prompt(s) still open at the end, next prompt id {}\n", game->reactionPrompts5e.size(), game->nextReactionPrompt5e);
	}
	// live clients' commands may be refused (a player's click the rules don't allow): reported, not a failure
	if (!liveSocket.empty()) fmt::print("live: {} commands refused\n", rejections);
	ok = ok && host.traps.empty() && (rejections == 0 || !liveSocket.empty());
	fmt::print("play: {} host ticks; last view {} bytes; output digest 0x{:016X}\n", host.hostTick, host.views[0].size(), host.digest);
#ifdef __wasm__
	fmt::print("wasm linear memory: {:.1f} MiB\n", double(__builtin_wasm_memory_size(0)) * 65536 / (1024 * 1024));
#endif
	Valhalla::Server::StopEngine();
	fmt::print("{}\n", ok ? "ok" : "FAILED");
	return ok ? 0 : 1;
}

int main(int argc, char* argv[])
{
	setlocale(LC_ALL, "C");
	std::string scenario = "combat";
	bool quiet = false;
	long play = -1;
	long seats = 2;
	std::string dumpFile;
	std::vector<PlayCommand> execs;
	std::vector<PlaySession> sessions;
	std::vector<PlaySeat> changes;
	long dumpSeat = 0;
	std::string liveSocket;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if ((arg == "-s" || arg == "--set") && i + 1 < argc) {
			host.config += std::string(argv[++i]) + "\n";
		} else if (arg == "--scenario" && i + 1 < argc) {
			scenario = argv[++i];
		} else if (arg == "--quiet") {
			quiet = true;
		} else if (arg == "--trace") {
			host.trace = true;
		} else if (arg == "--play" && i + 1 < argc) {
			play = std::strtol(argv[++i], nullptr, 10);
		} else if (arg == "--seats" && i + 1 < argc) {
			seats = std::strtol(argv[++i], nullptr, 10);
		} else if (arg == "--dump-views" && i + 1 < argc) {
			dumpFile = argv[++i];
		} else if (arg == "--live" && i + 1 < argc) {
			liveSocket = argv[++i];
		} else if (arg == "--dump-seat" && i + 1 < argc) {
			dumpSeat = std::strtol(argv[++i], nullptr, 10);
		} else if ((arg == "--join" || arg == "--leave") && i + 1 < argc) {
			PlaySeat change;
			const std::string v = argv[++i];
			const size_t a = v.find(':');
			if (a == std::string::npos) {
				Usage();
				return 2;
			}
			change.tick = unsigned(std::strtoul(v.c_str(), nullptr, 10));
			change.seat = int(std::strtol(v.c_str() + a + 1, nullptr, 10));
			change.active = arg == "--join";
			changes.push_back(change);
		} else if (arg == "--assign" && i + 1 < argc) {
			PlayCommand exec;
			const std::string v = argv[++i];
			const size_t a = v.find(':');
			const size_t b = a == std::string::npos ? a : v.find(':', a + 1);
			if (b == std::string::npos) {
				Usage();
				return 2;
			}
			exec.tick = unsigned(std::strtoul(v.c_str(), nullptr, 10));
			exec.slot = unsigned(std::strtoul(v.c_str() + a + 1, nullptr, 10));
			exec.seat = int(std::strtol(v.c_str() + b + 1, nullptr, 10));
			execs.push_back(exec);
		} else if (arg == "--ask-reaction" && i + 1 < argc) {
			PlayCommand exec;
			const std::string v = argv[++i];
			const size_t a = v.find(':');
			const size_t b = a == std::string::npos ? a : v.find(':', a + 1);
			if (b == std::string::npos) {
				Usage();
				return 2;
			}
			exec.tick = unsigned(std::strtoul(v.c_str(), nullptr, 10));
			exec.slot = unsigned(std::strtoul(v.c_str() + a + 1, nullptr, 10));
			exec.askSource = int(std::strtol(v.c_str() + b + 1, nullptr, 10));
			execs.push_back(exec);
		} else if (arg == "--session" && i + 1 < argc) {
			PlaySession session;
			const std::string v = argv[++i];
			const size_t a = v.find(':');
			const size_t b = a == std::string::npos ? a : v.find(':', a + 1);
			if (b == std::string::npos) {
				Usage();
				return 2;
			}
			session.tick = unsigned(std::strtoul(v.c_str(), nullptr, 10));
			session.seat = int(std::strtol(v.c_str() + a + 1, nullptr, 10));
			const size_t c = v.find(':', b + 1);
			const std::string verb = v.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
			const std::string value = c == std::string::npos ? std::string() : v.substr(c + 1);
			if (verb == "newgame") {
				session.cmd = Command(CommandVerb::NewGame);
				session.cmd.ints[0] = value == "1" ? 1 : 0;
			} else if (verb == "start") {
				session.cmd = Command(CommandVerb::StartGame);
			} else if (verb == "load") {
				session.cmd = Command(CommandVerb::LoadGame);
				session.cmd.text = value;
			} else if (verb == "roll") {
				session.cmd = Command(CommandVerb::RollAbilities);
				const size_t kit = value.find(',', value.find(',') + 1);
				session.cmd.text = value.substr(0, kit);
				session.cmd.ints[0] = kit == std::string::npos ? 0 : int(std::strtol(value.c_str() + kit + 1, nullptr, 10));
			} else if (verb == "create") {
				session.cmd = Command(CommandVerb::CreateCharacter);
				session.cmd.text = value;
			} else {
				Usage();
				return 2;
			}
			if (session.seat < 0 || session.seat >= 32) {
				Usage();
				return 2;
			}
			sessions.push_back(std::move(session));
		} else if (arg == "--exec" && i + 1 < argc) {
			PlayCommand exec;
			const std::string v = argv[++i];
			const size_t a = v.find(':');
			const size_t b = a == std::string::npos ? a : v.find(':', a + 1);
			if (b == std::string::npos) {
				Usage();
				return 2;
			}
			exec.tick = unsigned(std::strtoul(v.c_str(), nullptr, 10));
			exec.slot = unsigned(std::strtoul(v.c_str() + a + 1, nullptr, 10));
			exec.action = v.substr(b + 1);
			execs.push_back(exec);
		} else {
			Usage();
			return 2;
		}
	}
	if (play >= 0) {
		if (play > 1000000 || seats < 1 || seats > 6) {
			Usage();
			return 2;
		}
		if (dumpSeat < 0 || dumpSeat >= seats) {
			Usage();
			return 2;
		}
		return Play(unsigned(play), int(seats), dumpFile, int(dumpSeat), execs, changes, sessions, liveSocket);
	}
	if (scenario != "party" && scenario != "combat") {
		Usage();
		return 2;
	}
	const bool party = scenario == "party";
	// party: one seat commanding both protagonists, trusted (the scenario's RandomWalk() and
	// Attack("rabbit1") are no client actions); combat: two untrusted seats, one protagonist each
	host.seats = party ? 1 : 2;
	host.config += "ValhallaDemoParty=1\nValhallaAutoUnpause=1\nValhallaTicksPerSimTick=4\n";
	if (party) host.config += "ValhallaHostSeat=0\n";
	host.input.assign(size_t(host.seats), {});
	host.views.assign(size_t(host.seats), {});
	host.viewTicks.assign(size_t(host.seats), ~0ULL);

	valhalla_server_init();
	Valhalla::Server* server = Valhalla::ExportedServer();
	if (!server) {
		fmt::print(stderr, "valhalla_server_init failed\n");
		return 1;
	}
	Game* game = server->GetGame();
	if (!party) GoldenScenarios::CombatSetup(game);

	const std::vector<SimHarness::Command> script = party ? GoldenScenarios::PartyCommands() : GoldenScenarios::CombatCommands();
	const std::vector<uint64_t>& golden = party ? GoldenScenarios::PartyGolden() : GoldenScenarios::CombatSeatsGolden();
	const unsigned int perTick = server->Config().hostTicksPerSimTick;

	std::vector<uint64_t> hashes { ComputeStateHash(*game) };
	bool ok = true;
	size_t rejections = 0;
	size_t garbageSent = 0;
	unsigned int garbageKind = 0;
	for (unsigned int tick = 1; tick <= GoldenScenarios::Ticks && ok; ++tick) {
		for (unsigned int h = 0; h < perTick; ++h) {
			for (auto& in : host.input) {
				in.clear();
			}
			host.events.clear();
			host.eventCalls = 0;
			if (h == 0) {
				// the scripted commands, as the seats' clients would send them
				std::map<uint8_t, std::vector<Command>> perSeat;
				for (const SimHarness::Command& cmd : script) {
					if (cmd.tick != tick) continue;
					const Actor* pc = game->GetPC(cmd.pc, false);
					const Actor* target = cmd.target.empty() ? nullptr : pc->GetCurrentArea()->GetActor(ieVariable(cmd.target), 0);
					const uint8_t seat = party ? 0 : uint8_t(cmd.pc);
					perSeat[seat].push_back(Command::Action(pc->GetGlobalID(), cmd.action, 0, target ? target->GetGlobalID() : 0));
				}
				// the host (seat 0) owns the party; it hands protagonist 2 to seat 1 first
				if (!party && tick == 1) perSeat[0].push_back(GoldenScenarios::HandOverSecond(game));
				for (const auto& entry : perSeat) {
					host.input[entry.first] = Serialize(entry.second);
				}
			} else if (tick % 5 == 0 && tick < GoldenScenarios::Ticks) {
				// between simulation ticks, now and then: garbage from every seat (not after the
				// last tick: its rejections are reported with the next one)
				for (int32_t p = 0; p < host.seats; ++p) {
					host.input[size_t(p)] = Garbage(garbageKind++, game, uint8_t(p), party);
					garbageSent += host.input[size_t(p)].size() > 1;
				}
			}
			valhalla_server_tick();
			if (h == 0 && !CheckOutputs(game, rejections)) ok = false;
			++host.hostTick;
		}
		if (tick % GoldenScenarios::CheckpointEvery == 0 || tick == GoldenScenarios::Ticks) {
			hashes.push_back(server->StateHash());
		}
	}

	size_t matching = 0;
	for (size_t i = 0; i < hashes.size(); ++i) {
		const bool same = i < golden.size() && hashes[i] == golden[i];
		matching += same;
		if (!quiet || !same) {
			const unsigned int tick = std::min<unsigned int>(unsigned(i) * GoldenScenarios::CheckpointEvery, GoldenScenarios::Ticks);
			fmt::print("{} tick {:3} 0x{:016X}{}\n", scenario, tick, hashes[i], same ? "" : "  MISMATCH");
		}
	}
	for (const std::string& trap : host.traps) {
		fmt::print(stderr, "Valhalla would trap: {}\n", trap);
	}
	ok = ok && host.traps.empty() && matching == golden.size() && hashes.size() == golden.size();
	if (rejections != garbageSent) {
		fmt::print(stderr, "{} garbage inputs sent, {} rejections reported\n", garbageSent, rejections);
		ok = false;
	}
	fmt::print("{}: {}/{} checkpoints match the golden hashes through the Valhalla exports; {} host ticks, "
		   "{} garbage inputs rejected; last view {} bytes; output digest 0x{:016X}\n",
		   scenario, matching, golden.size(), host.hostTick, rejections, host.views[0].size(), host.digest);
#ifdef __wasm__
	fmt::print("wasm linear memory: {:.1f} MiB\n", double(__builtin_wasm_memory_size(0)) * 65536 / (1024 * 1024));
#endif
	Valhalla::Server::StopEngine();
	fmt::print("{}\n", ok ? "ok" : "FAILED");
	return ok ? 0 : 1;
}
