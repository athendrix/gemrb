// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef SAVEGAMEITERATOR_H
#define SAVEGAMEITERATOR_H

#include "exports.h"

#include "SaveGame.h"

#include <string>
#include <vector>

namespace GemRB {

#define SAVEGAME_DIRECTORY_MATCHER "%d - %[^\n\\/]"

class GEM_EXPORT SaveGameIterator {
private:
	using charlist = std::vector<Holder<SaveGame>>;
	charlist save_slots;

public:
	SaveGameIterator() noexcept = default;
	~SaveGameIterator() noexcept = default;
	const charlist& GetSaveGames();
	void DeleteSaveGame(const Holder<SaveGame>&) const;
	int CreateSaveGame(Holder<SaveGame> save, const String& slotname, Holder<Sprite2D> preview, bool force = false) const;
	int CreateSaveGame(Holder<SaveGame>, StringView slotname, Holder<Sprite2D> preview, bool force = false) const;
	int CreateSaveGame(int index, bool mqs, Holder<Sprite2D> preview) const;
	Holder<SaveGame> GetSaveGame(const String& slotname);

	static int CanSave();
	/**
	 * A savegame in any folder (one with <GameName>.gam, .sav and the world map, e.g. a slot of
	 * the original game or one GemRB saved), for loading it without the save list. The slot
	 * number and name come from a "<number>-<name>" folder name if it has one.
	 */
	static Holder<SaveGame> OpenFolder(const path_t& folder);

	/** What a session needs to know of a savegame folder without loading it (its GAM's header). */
	struct FolderInfo {
		bool valid = false; // a <GameName>.gam with a GAME signature
		ieDword gameTime = 0; // in game seconds (GAM offset 0x08)
		ieDword expansion = 0; // GAM offset 0x64 (BG2: 5 is Throne of Bhaal)
	};
	static FolderInfo ReadFolderInfo(const path_t& folder);
	/**
	 * The savegame a session starts from in saveDir (<SavePath>/<SaveDir>): the slot the file
	 * LatestMarker names (written by Valhalla::Server when it saves or loads), if it is there; else
	 * the slot whose game time is furthest on (ties: the last by name). Deterministic: it reads
	 * only names and the GAMs. Empty if there is none.
	 */
	static path_t LatestSaveFolder(const path_t& saveDir);
	static constexpr const char* LatestMarker = "valhalla-last-save.txt";
	/**
	 * The master script and world map(s) the start screen would pick for a save of this game
	 * ("SCRIPT,WORLDMAP"): BG2's are Throne of Bhaal's for a save of the expansion, Shadows of
	 * Amn's otherwise; empty for other games (they need none).
	 */
	static std::string MasterScriptFor(const FolderInfo& info);

private:
	bool RescanSaveGames();
	static Holder<SaveGame> BuildSaveGame(std::string slotname);
	void PruneQuickSave(StringView folder) const;
};

}

#endif
