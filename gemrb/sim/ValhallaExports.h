// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server ABI (Valhalla docs/SPEC.md §20.1; fork/VALHALLA.md): the imports
// the server module uses and the exports it defines. The signatures are Valhalla's
// (guest/sdk-c/valhalla.h); pointers and sizes are i32 in wasm32.

#ifndef SIM_VALHALLAEXPORTS_H
#define SIM_VALHALLAEXPORTS_H

#include "ValhallaServer.h"

#include <cstddef>
#include <cstdint>
#include <string>

#ifdef __wasm__
	#define VALHALLA_IMPORT(name) __attribute__((import_module("valhalla"), import_name(#name)))
	#define VALHALLA_EXPORT(name) __attribute__((export_name(#name)))
#else
	#define VALHALLA_IMPORT(name)
	#define VALHALLA_EXPORT(name)
#endif

extern "C"
{
	// host → server (module "valhalla")
	VALHALLA_IMPORT(log)
	void vh_log(const char* text, size_t length);
	VALHALLA_IMPORT(seed)
	int64_t vh_seed(void);
	VALHALLA_IMPORT(player_count)
	int32_t vh_player_count(void);
	VALHALLA_IMPORT(player_active)
	int32_t vh_player_active(int32_t player);
	// joins counted per seat (SPEC §20.4): a leave and a rejoin within one tick are told apart
	VALHALLA_IMPORT(player_generation)
	int32_t vh_player_generation(int32_t player);
	// the manifest's requirements.tick_hz
	VALHALLA_IMPORT(tick_hz)
	int32_t vh_tick_hz(void);
	VALHALLA_IMPORT(command)
	int32_t vh_command(int32_t player, void* dst, size_t cap);
	VALHALLA_IMPORT(view_publish)
	void vh_view_publish(int32_t player, const void* data, size_t length);
	// 0, or -1 (nothing sent) when the tick is full
	VALHALLA_IMPORT(event_send)
	int32_t vh_event_send(int32_t player, const void* data, size_t length);
	// a ROM file's size or -1; the bytes read at an offset or -1
	VALHALLA_IMPORT(asset_size64)
	int64_t vh_asset_size64(const char* path, size_t length);
	VALHALLA_IMPORT(asset_read_at)
	int64_t vh_asset_read_at(const char* path, size_t length, int64_t offset, void* dst, size_t cap);
	// players' own files and large client messages arrive in one inbox (SPEC §20.11, §20.11a): at
	// the start of a server tick, the same tick on every peer; untrusted bytes
	VALHALLA_IMPORT(offered_file_count)
	int32_t vh_offered_file_count(void);
	VALHALLA_IMPORT(offered_file_info)
	int32_t vh_offered_file_info(int32_t index, void* dst, size_t cap);
	VALHALLA_IMPORT(offered_file_read)
	int32_t vh_offered_file_read(int32_t id, int64_t offset, void* dst, size_t cap);
	VALHALLA_IMPORT(offered_file_drop)
	int32_t vh_offered_file_drop(int32_t id);
	VALHALLA_IMPORT(offered_file_kind)
	int32_t vh_offered_file_kind_n(const char* kind, size_t length);

	// server → host
	VALHALLA_EXPORT(valhalla_server_init)
	void valhalla_server_init(void);
	VALHALLA_EXPORT(valhalla_server_tick)
	void valhalla_server_tick(void);
}

/** The largest server/gemrb.cfg read at init. */
constexpr int32_t ValhallaMaxConfigSize = 65536;
/** Valhalla traps on more event_send calls than this in one entry call (MAX_QUEUED_EVENTS). */
constexpr size_t ValhallaMaxEventsPerCall = 1024;

namespace GemRB {
namespace Valhalla {

	/** The server behind the exports, once valhalla_server_init() has started it. */
	Server* ExportedServer();

	/**
	 * Reads server/gemrb.cfg: KEY = VALUE lines (# comments). The Valhalla* keys configure the
	 * server (ValhallaTicksPerSimTick, ValhallaViewMax, ValhallaCommandMax, ValhallaHostSeat,
	 * ValhallaDemoParty, ValhallaAutoUnpause, ValhallaViewVersion, ValhallaDetails, ValhallaSeed: sets
	 * seedGiven); the others are
	 * engine settings (GamePath, GemRBPath, CachePath...).
	 */
	bool ParseServerConfig(const std::string& text, ServerConfig& config, bool& seedGiven, std::string* error);

}
}

#endif
