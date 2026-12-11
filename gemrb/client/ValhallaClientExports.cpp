// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// client.wasm (fork/CLIENT.md §2, M5): the Valhalla client module around ValhallaClient.
// valhalla_init starts the engine from the ROM's files (client/gemrb.cfg as the server reads
// server/gemrb.cfg); valhalla_update reads a new view and the events of the tick and sends
// the GUI's commands; valhalla_render interpolates and draws.
//
// Interim: the engine draws through NullVideo, so no frame is presented yet (a framebuffer
// video driver over fb_present, the per-frame Interface loop and the GUI scripts are the
// remaining steps, fork/CLIENT.md "Status").

#include "Interface.h"
#include "InterfaceConfig.h"
#include "ValhallaClient.h"
#include "ValhallaExports.h" // the import declarations, VALHALLA_IMPORT/EXPORT

#include "Logging/Logging.h"

#include <string>
#include <vector>

using namespace GemRB;

extern "C"
{
	VALHALLA_IMPORT(session_player)
	int32_t vh_session_player(void);
	VALHALLA_IMPORT(command_send)
	void vh_command_send(const void* data, size_t length);
	VALHALLA_IMPORT(view_read)
	int32_t vh_view_read(void* dst, size_t cap);
	VALHALLA_IMPORT(view_tick)
	int64_t vh_view_tick(void);
	VALHALLA_IMPORT(event_recv)
	int32_t vh_event_recv(void* dst, size_t cap);
}

namespace {

ValhallaClient& TheClient()
{
	static ValhallaClient client;
	return client;
}

class HostLogWriter : public Logger::LogWriter {
public:
	using LogWriter::LogWriter;
	void WriteLogMessage(const Logger::LogMessage& msg) override
	{
		if (msg.level > level) return;
		const std::string line = fmt::format("[{}] {}", msg.owner, msg.message);
		vh_log(line.data(), line.size());
	}
};

void HostLog(const std::string& line)
{
	vh_log(line.data(), line.size());
}

std::vector<uint8_t> viewBuffer(Valhalla::MaxViewSize);
std::vector<uint8_t> eventBuffer(Valhalla::MaxEventSize);
int64_t lastViewTick = -1;
uint64_t hostTicks = 0;
// Valhalla's command_max default; the manifest may raise it to 1024
constexpr size_t CommandMax = 1024;
// host ticks (60 Hz) per simulation tick (15 Hz)
constexpr unsigned int HostTicksPerView = 4;

}

extern "C"
{
	VALHALLA_EXPORT(valhalla_init)
	void valhalla_init(void)
	{
		ToggleLogging(true, false, true);
		SetMainLogLevel(FATAL);
		AddLogWriter(std::make_shared<HostLogWriter>(ERROR));

		// the server's file layout (fork/VALHALLA.md, "Game files")
		InterfaceConfig settings;
		settings.Set("GameType", "demo");
		settings.Set("GamePath", "/rom/game");
		settings.Set("GemRBPath", "/rom/gemrb");
		settings.Set("CachePath", "/cache");
		settings.Set("SavePath", "/cache");
		static const char cfgPath[] = "client/gemrb.cfg";
		const int32_t size = vh_asset_size(cfgPath, sizeof(cfgPath) - 1);
		if (size > ValhallaMaxConfigSize) {
			HostLog("client/gemrb.cfg is too large");
			return;
		}
		if (size > 0) {
			std::string text(size_t(size), '\0');
			if (vh_asset_read(cfgPath, sizeof(cfgPath) - 1, &text[0], text.size()) != size) {
				HostLog("client/gemrb.cfg could not be read");
				return;
			}
			// KEY = VALUE lines, # comments (as gemrb.cfg)
			size_t at = 0;
			while (at < text.size()) {
				size_t end = text.find('\n', at);
				if (end == std::string::npos) end = text.size();
				std::string line = text.substr(at, end - at);
				at = end + 1;
				const size_t hash = line.find('#');
				if (hash != std::string::npos) line.resize(hash);
				const size_t eq = line.find('=');
				if (eq == std::string::npos) continue;
				const auto trim = [](std::string v) {
					const size_t a = v.find_first_not_of(" \t\r");
					const size_t b = v.find_last_not_of(" \t\r");
					return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
				};
				const std::string key = trim(line.substr(0, eq));
				if (!key.empty()) settings.Set(key, trim(line.substr(eq + 1)));
			}
		}
		std::string error;
		if (!TheClient().Start(std::move(settings), &error)) HostLog(error);
		(void) vh_session_player(); // this seat: the views are already this seat's
	}

	VALHALLA_EXPORT(valhalla_update)
	void valhalla_update(void)
	{
		ValhallaClient& client = TheClient();
		if (!client.Started()) return;
		++hostTicks;
		const uint64_t nowMs = hostTicks * 1000 / (15 * HostTicksPerView);
		// events first: details complete before the view that needs them is applied
		for (int i = 0; i < 1024; ++i) {
			const int32_t n = vh_event_recv(eventBuffer.data(), eventBuffer.size());
			if (n <= 0) break;
			if (size_t(n) <= eventBuffer.size()) client.ApplyEvent(eventBuffer.data(), size_t(n));
		}
		const int64_t tick = vh_view_tick();
		if (tick != lastViewTick) {
			const int32_t n = vh_view_read(viewBuffer.data(), viewBuffer.size());
			// a view longer than the buffer was cut: never applied
			if (n > 0 && size_t(n) <= viewBuffer.size()) {
				lastViewTick = tick;
				client.ApplyView(viewBuffer.data(), size_t(n), nowMs);
			}
		}
		const std::vector<uint8_t> list = client.TakeCommands(CommandMax);
		if (!list.empty()) vh_command_send(list.data(), list.size());
	}

	VALHALLA_EXPORT(valhalla_render)
	void valhalla_render(void)
	{
		TheClient().Render(hostTicks * 1000 / (15 * HostTicksPerView));
	}
}
