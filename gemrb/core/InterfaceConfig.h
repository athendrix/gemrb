// SPDX-FileCopyrightText: 2013 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef __GemRB__InterfaceConfig__
#define __GemRB__InterfaceConfig__

#include "exports.h"

#include "Strings/StringMap.h"
#include "System/VFS.h"

#include <stdexcept>
#include <string>
#include <vector>

// This is changed by both cmake and AppVeyor (CmakeLists.txt and .appveyor.yml)
#define VERSION_GEMRB "0.9.5-git"

#define GEMRB_STRING "GemRB v" VERSION_GEMRB
#define PACKAGE      "GemRB"

//the maximum supported game CD count
#define MAX_CD 6

namespace GemRB {

class CoreInitializationException : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

#define CIE CoreInitializationException

using variables_t = StringMap<int32_t>;

struct CoreSettings {
	path_t GamePath = ".";
	path_t GameDataPath = "data";
	path_t GameOverridePath = "override";
	path_t GameSoundsPath = "sounds";
	path_t GameScriptsPath = "scripts";
	path_t GamePortraitsPath = "portraits";
	path_t GameCharactersPath = "characters";
	path_t GameLanguagePath = "lang/en_US";
	path_t GameMoviesPath = "movies";
	path_t SavePath;
	path_t CachePath = "Cache2";
	std::vector<path_t> CD[MAX_CD];
	std::vector<path_t> ModPath;
	path_t CustomFontPath = FONTS_DIR;

	path_t GemRBPath = GemDataPath();
	path_t AbsoluteGemRBPath;
	path_t GemRBOverridePath;
	path_t GemRBUnhardcodedPath;
	path_t PluginsPath;
	path_t GUIScriptsPath;
#ifdef WIN32 // TODO: we should make this a build time option
	bool CaseSensitive = false; // this is just the default value, so CD1/CD2 will be resolved
#else
	bool CaseSensitive = true;
#endif

	std::string GameName = GEMRB_STRING;
	std::string GameProfile = "gemrb";
	std::string GameType = "auto";
	std::string Encoding = "default";

	int GamepadSupport = 1;
	int GamepadPointerSpeed = 10;
	int GamepadPointerAccel = 103;
	int GamepadLDeadZone = 5000;
	int GamepadRDeadZone = 5000;
	// fork: controller mode (fork/CONTROLLER.md)
	int ControllerMode = 0;
	int ControllerCursorSpeed = 900; // px/s at full deflection
	int ControllerCameraSpeed = 1200; // px/s at full deflection
	int ControllerSnap = 1; // cursor slows down and settles on interactive objects
	int ControllerFollowSelection = 1; // centre the view when LB/RB select a party member
	unsigned short NumFingScroll = 2;
	unsigned short NumFingKboard = 3;
	unsigned short NumFingInfo = 2;
	int MouseFeedback = 0;
	int8_t EdgeScrollOffset = 5;

	int Width = 640;
	int Height = 480;
	int Bpp = 32;
	bool DrawFPS = false;
	int CapFPS = 0;
	bool FullScreen = false;
	bool SpriteFoW = false;
	uint32_t debugMode = 0;
	bool Logging = true;
	int LogColor = -1; // -1 is to automatically determine
	bool CheatFlag = true; /** Cheats enabled? */
	int MaxPartySize = 6;
	int GUIEnhancements = 23;

	bool KeepCache = false;
	// fork: keep the cache directory in memory instead of under CachePath (CacheDir.h); the
	// default in SIM_ONLY builds. MemoryCacheLimit caps it, in MiB.
#ifdef SIM_ONLY
	bool CacheInMemory = true;
#else
	bool CacheInMemory = false;
#endif
	int MemoryCacheLimit = 1024;
	// fork: the game folders do not change while the game runs (a Valhalla ROM, a read-only
	// mount), so uncached resource folders (movies, sounds) list each folder once instead of
	// probing the file system on every lookup; the default under WASI
#ifdef __wasi__
	bool ImmutableGameData = true;
#else
	bool ImmutableGameData = false;
#endif
	// fork: MiB of decompressed BIFC/BIF V1.0 blocks kept (core/Archive/BIFArchive.h)
	int DecompressedCacheSize = 16;
	bool MultipleQuickSaves = false;
	bool UseAsLibrary = false;
	// once GemRB own format is working well, this might be set to 0
	int SaveAsOriginal = 1; // if true, saves files in compatible mode
	std::string VideoDriverName = "sdl"; // consider deprecating? It's now a hidden option
	std::string AudioDriverName = "openal";
	std::string SkipPlugin;
	std::string DelayPlugin;

	int DoubleClickDelay = 250;
	uint32_t DebugFlags = 0;
	uint32_t ActionRepeatDelay = 250;
	int TouchInput = -1;
	std::string SystemEncoding = "UTF-8";
	std::string ScaleQuality = "best";

	// negative means "auto detection"; resolved to a concrete count while loading
	int PathfinderThreadsCount = -1;
	std::string PathfinderMainThreadMode = "immediate";

	// fork: deterministic simulation (see Determinism.h); forces synchronous pathfinding
	bool DeterministicMode = false;
	uint64_t DeterministicSeed = 0x47656D5242536D6DULL; // Determinism::DefaultSeed

	// fork: lockstep multiplayer prototype (fork/NETPLAY.md); a session forces deterministic mode
	int NetHost = 0; // host a session on this TCP port
	std::string NetJoin; // join the session at host:port
	int NetSeat = -1; // the seat a joiner asks for (-1: any)
	int NetInputDelay = 4; // ticks
	int NetHashEvery = 15; // ticks between state hash checks

	variables_t vars;
};

using InterfaceConfig = StringMap<std::string>;

GEM_EXPORT CoreSettings LoadFromArgs(int argc, char* argv[]);
GEM_EXPORT CoreSettings LoadFromDictionary(InterfaceConfig);
GEM_EXPORT InterfaceConfig LoadFromCFG(const path_t& file);
GEM_EXPORT void SanityCheck(const char* ver = VERSION_GEMRB);

}

#endif /* defined(__GemRB__InterfaceConfig__) */
