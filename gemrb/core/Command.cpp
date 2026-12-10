// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Command.h"

#include "Determinism.h"

#include "Logging/Logging.h"

#include <algorithm>
#include <limits>

namespace GemRB {

Command Command::Action(ieDword actor, std::string action, uint32_t flags, ieDword target)
{
	Command cmd(CommandVerb::Action);
	cmd.actors.push_back(actor);
	cmd.text = std::move(action);
	cmd.flags = flags;
	cmd.target = target;
	if (target) cmd.flags |= CommandFlag::Direct;
	return cmd;
}

bool Command::operator==(const Command& other) const noexcept
{
	return tick == other.tick && seat == other.seat && sequence == other.sequence && verb == other.verb &&
		actors == other.actors && target == other.target && text == other.text && point == other.point &&
		ints == other.ints && resref == other.resref && flags == other.flags;
}

bool Command::AppliesBefore(const Command& other) const noexcept
{
	if (tick != other.tick) return tick < other.tick;
	if (seat != other.seat) return seat < other.seat;
	return sequence < other.sequence;
}

std::string Command::dump() const
{
	std::string actorList;
	for (ieDword id : actors) {
		if (!actorList.empty()) actorList += ',';
		actorList += fmt::format("{}", id);
	}
	return fmt::format("Command(tick {}, seat {}, #{}, verb {}, actors [{}], target {}, \"{}\", {}, ints {} {} {} {}, \"{}\", flags {:#x})",
			   tick, seat, sequence, int(verb), actorList, target, text, point, ints[0], ints[1], ints[2], ints[3], resref, flags);
}

// --- serialisation -------------------------------------------------------------------------

namespace {

	// presence mask of the optional fields
	enum : uint32_t {
		HasActors = 1u << 0,
		HasTarget = 1u << 1,
		HasText = 1u << 2,
		HasPoint = 1u << 3,
		HasInt0 = 1u << 4, // .. HasInt0 << 3
		HasResRef = 1u << 8,
		HasFlags = 1u << 9,
		KnownMask = (1u << 10) - 1
	};

	// bounds for untrusted input
	constexpr size_t MaxActors = 256;
	constexpr size_t MaxText = 4096;
	constexpr size_t MaxCommands = 1u << 20;

	void PutVarint(std::vector<uint8_t>& out, uint64_t value)
	{
		while (value >= 0x80) {
			out.push_back(uint8_t(value) | 0x80);
			value >>= 7;
		}
		out.push_back(uint8_t(value));
	}

	void PutSigned(std::vector<uint8_t>& out, int64_t value)
	{
		// zigzag: small magnitudes of either sign stay short
		PutVarint(out, (uint64_t(value) << 1) ^ uint64_t(value >> 63));
	}

	void PutBytes(std::vector<uint8_t>& out, const char* data, size_t length)
	{
		PutVarint(out, length);
		out.insert(out.end(), data, data + length);
	}

	class Reader {
	public:
		Reader(const std::vector<uint8_t>& in, size_t offset)
			: in(in), pos(offset) {}

		bool Byte(uint8_t& value)
		{
			if (pos >= in.size()) return false;
			value = in[pos++];
			return true;
		}

		bool Varint(uint64_t& value)
		{
			value = 0;
			for (unsigned int shift = 0; shift < 64; shift += 7) {
				uint8_t byte;
				if (!Byte(byte)) return false;
				value |= uint64_t(byte & 0x7F) << shift;
				if (!(byte & 0x80)) return true;
			}
			return false; // too long
		}

		template<typename T>
		bool Unsigned(T& value)
		{
			uint64_t raw;
			if (!Varint(raw) || raw > uint64_t(std::numeric_limits<T>::max())) return false;
			value = T(raw);
			return true;
		}

		bool Signed32(int32_t& value)
		{
			uint64_t raw;
			if (!Varint(raw)) return false;
			int64_t decoded = int64_t(raw >> 1) ^ -int64_t(raw & 1);
			if (decoded < std::numeric_limits<int32_t>::min() || decoded > std::numeric_limits<int32_t>::max()) return false;
			value = int32_t(decoded);
			return true;
		}

		bool Bytes(std::string& value, size_t maxLength)
		{
			uint64_t length;
			if (!Varint(length) || length > maxLength || length > in.size() - pos) return false;
			value.assign(reinterpret_cast<const char*>(in.data() + pos), size_t(length));
			pos += size_t(length);
			return true;
		}

		size_t Position() const noexcept { return pos; }

	private:
		const std::vector<uint8_t>& in;
		size_t pos;
	};

}

void SerializeCommand(const Command& cmd, std::vector<uint8_t>& out)
{
	uint32_t mask = 0;
	if (!cmd.actors.empty()) mask |= HasActors;
	if (cmd.target) mask |= HasTarget;
	if (!cmd.text.empty()) mask |= HasText;
	if (!cmd.point.IsZero()) mask |= HasPoint;
	for (size_t i = 0; i < cmd.ints.size(); ++i) {
		if (cmd.ints[i]) mask |= HasInt0 << i;
	}
	if (!cmd.resref.IsEmpty()) mask |= HasResRef;
	if (cmd.flags) mask |= HasFlags;

	out.push_back(uint8_t(cmd.verb));
	out.push_back(cmd.seat);
	PutVarint(out, cmd.tick);
	PutVarint(out, cmd.sequence);
	PutVarint(out, mask);
	if (mask & HasActors) {
		PutVarint(out, cmd.actors.size());
		for (ieDword id : cmd.actors) {
			PutVarint(out, id);
		}
	}
	if (mask & HasTarget) PutVarint(out, cmd.target);
	if (mask & HasText) PutBytes(out, cmd.text.data(), cmd.text.size());
	if (mask & HasPoint) {
		PutSigned(out, cmd.point.x);
		PutSigned(out, cmd.point.y);
	}
	for (size_t i = 0; i < cmd.ints.size(); ++i) {
		if (mask & (HasInt0 << i)) PutSigned(out, cmd.ints[i]);
	}
	if (mask & HasResRef) PutBytes(out, cmd.resref.c_str(), cmd.resref.length());
	if (mask & HasFlags) PutVarint(out, cmd.flags);
}

bool DeserializeCommand(const std::vector<uint8_t>& in, size_t& offset, Command& cmd)
{
	Reader r(in, offset);
	Command c;
	uint8_t verb;
	uint32_t mask;
	if (!r.Byte(verb) || verb == 0 || verb >= uint8_t(CommandVerb::Count)) return false;
	c.verb = CommandVerb(verb);
	if (!r.Byte(c.seat) || !r.Unsigned(c.tick) || !r.Unsigned(c.sequence) || !r.Unsigned(mask)) return false;
	if (mask & ~uint32_t(KnownMask)) return false;

	if (mask & HasActors) {
		size_t count;
		if (!r.Unsigned(count) || count == 0 || count > MaxActors) return false;
		c.actors.resize(count);
		for (ieDword& id : c.actors) {
			if (!r.Unsigned(id)) return false;
		}
	}
	if ((mask & HasTarget) && !r.Unsigned(c.target)) return false;
	if ((mask & HasText) && !r.Bytes(c.text, MaxText)) return false;
	if (mask & HasPoint) {
		int32_t x;
		int32_t y;
		if (!r.Signed32(x) || !r.Signed32(y)) return false;
		c.point = Point(x, y);
	}
	for (size_t i = 0; i < c.ints.size(); ++i) {
		if ((mask & (HasInt0 << i)) && !r.Signed32(c.ints[i])) return false;
	}
	if (mask & HasResRef) {
		std::string ref;
		if (!r.Bytes(ref, 8)) return false;
		c.resref = ResRef(ref.c_str(), ref.size());
	}
	if ((mask & HasFlags) && !r.Unsigned(c.flags)) return false;

	offset = r.Position();
	cmd = std::move(c);
	return true;
}

std::vector<uint8_t> SerializeCommands(const std::vector<Command>& cmds)
{
	std::vector<uint8_t> out;
	PutVarint(out, cmds.size());
	for (const Command& cmd : cmds) {
		SerializeCommand(cmd, out);
	}
	return out;
}

bool DeserializeCommands(const std::vector<uint8_t>& in, std::vector<Command>& cmds)
{
	Reader r(in, 0);
	size_t count;
	if (!r.Unsigned(count) || count > MaxCommands) return false;
	size_t offset = r.Position();
	std::vector<Command> result;
	result.reserve(std::min<size_t>(count, in.size()));
	for (size_t i = 0; i < count; ++i) {
		Command cmd;
		if (!DeserializeCommand(in, offset, cmd)) return false;
		result.push_back(std::move(cmd));
	}
	if (offset != in.size()) return false;
	cmds = std::move(result);
	return true;
}

// --- queue ---------------------------------------------------------------------------------

const Command& CommandQueue::Submit(Command cmd, uint32_t currentTick)
{
	cmd.tick = currentTick + inputDelay;
	cmd.seat = localSeat;
	cmd.sequence = nextSequence[localSeat]++;
	auto it = std::upper_bound(pending.begin(), pending.end(), cmd, [](const Command& a, const Command& b) {
		return a.AppliesBefore(b);
	});
	return *pending.insert(it, std::move(cmd));
}

bool CommandQueue::Insert(Command cmd)
{
	if (appliedAny && cmd.tick < appliedUpTo) {
		Log(WARNING, "Command", "Dropping a command for the past tick {} (now {}): {}", cmd.tick, appliedUpTo, cmd.dump());
		return false;
	}
	uint32_t& next = nextSequence[cmd.seat];
	next = std::max(next, cmd.sequence + 1);
	auto it = std::upper_bound(pending.begin(), pending.end(), cmd, [](const Command& a, const Command& b) {
		return a.AppliesBefore(b);
	});
	pending.insert(it, std::move(cmd));
	return true;
}

size_t CommandQueue::ApplyDue(Game& game, uint32_t tick)
{
	appliedUpTo = tick + 1;
	appliedAny = true;
	size_t applied = 0;
	// applying can submit more commands (e.g. a dialogue choice opening another), which then
	// wait for their own tick: take the due ones out first
	auto end = std::find_if(pending.begin(), pending.end(), [tick](const Command& cmd) {
		return cmd.tick > tick;
	});
	std::vector<Command> due(std::make_move_iterator(pending.begin()), std::make_move_iterator(end));
	pending.erase(pending.begin(), end);
	for (const Command& cmd : due) {
		if (recorder) recorder(cmd);
		ApplyCommand(game, cmd);
		++applied;
	}
	return applied;
}

namespace {
	void InsertSorted(std::vector<Command>& pending, Command cmd)
	{
		auto it = std::upper_bound(pending.begin(), pending.end(), cmd, [](const Command& a, const Command& b) {
			return a.AppliesBefore(b);
		});
		pending.insert(it, std::move(cmd));
	}
}

size_t CommandQueue::FlushDue(Game& game, uint32_t currentTick)
{
	auto end = std::find_if(pending.begin(), pending.end(), [currentTick](const Command& cmd) {
		return cmd.tick > currentTick;
	});
	std::vector<Command> due(std::make_move_iterator(pending.begin()), std::make_move_iterator(end));
	pending.erase(pending.begin(), end);
	for (const Command& cmd : due) {
		if (recorder) recorder(cmd);
		ApplyCommand(game, cmd);
	}
	return due.size();
}

bool CommandQueue::ApplyNow(Game& game, Command cmd, uint32_t currentTick, int* value)
{
	FlushDue(game, currentTick);
	cmd.tick = currentTick;
	cmd.seat = localSeat;
	cmd.sequence = nextSequence[localSeat]++;
	if (recorder) recorder(cmd);
	return ApplyCommand(game, cmd, value);
}

Command CommandQueue::StampApplied(Command cmd, uint32_t currentTick)
{
	cmd.tick = currentTick;
	cmd.seat = localSeat;
	cmd.sequence = nextSequence[localSeat]++;
	if (recorder) recorder(cmd);
	return cmd;
}

uint32_t CommandQueue::NextSequence(uint8_t seat) const
{
	auto it = nextSequence.find(seat);
	return it == nextSequence.end() ? 0 : it->second;
}

void CommandQueue::Restore(std::vector<Command> cmds, const std::map<uint8_t, uint32_t>& sequences, uint32_t currentTick)
{
	pending.clear();
	nextSequence = sequences;
	for (Command& cmd : cmds) {
		if (cmd.tick < currentTick) {
			Log(WARNING, "Command", "Dropping a saved command for the past tick {}: {}", currentTick, cmd.dump());
			continue;
		}
		uint32_t& next = nextSequence[cmd.seat];
		next = std::max(next, cmd.sequence + 1);
		InsertSorted(pending, std::move(cmd));
	}
}

// --- write guard ---------------------------------------------------------------------------

namespace {
	bool inWindow = false;
	bool guardArmed = false;
	unsigned int violations = 0;
}

SimulationWriteGuard::Scope::Scope() noexcept
	: previous(inWindow)
{
	inWindow = true;
}

SimulationWriteGuard::Scope::~Scope() noexcept
{
	inWindow = previous;
}

bool SimulationWriteGuard::InWindow() noexcept
{
	return inWindow;
}

void SimulationWriteGuard::Arm(bool armed) noexcept
{
	guardArmed = armed;
}

bool SimulationWriteGuard::IsArmed() noexcept
{
	return guardArmed;
}

void SimulationWriteGuard::Note(const char* what) noexcept
{
	if (!guardArmed || inWindow || !Determinism::IsEnabled()) return;
	++violations;
	Log(ERROR, "Command", "Game state written outside a simulation tick: {}", what);
}

unsigned int SimulationWriteGuard::Violations() noexcept
{
	return violations;
}

void SimulationWriteGuard::ResetViolations() noexcept
{
	violations = 0;
}

}
