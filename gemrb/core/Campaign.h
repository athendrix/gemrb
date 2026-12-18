// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The EE engines' campaigns (campaign.2da, fork/BG1-EET.md): one row per campaign of the game (an EET
// install has BG1, SOD, SOA, TOB, BP1, BP2 and TUT), naming the campaign's own world script, world map
// and the tables that replace the default ones (EET's BG1 reads BGSTARTA for STARTARE, BGDIALOG for
// PDIALOG, BGBANTER for INTERDIA, ...). The first row is the game's default campaign: its values are
// the default names. Vanilla BG2:EE and BG:EE ship the table empty (no campaigns: nothing changes).
//
// Shadows of Amn and Throne of Bhaal keep GemRB's own handling (the expansion, PlayMode, the bg2
// GUI's master script), so their rows replace no tables.

#ifndef CAMPAIGN_H
#define CAMPAIGN_H

#include "exports.h"

#include "Resource.h"

#include <string>
#include <utility>
#include <vector>

namespace GemRB {

namespace Campaign {

	/** A row of campaign.2da. */
	struct GEM_EXPORT Row {
		ResRef name; // the row name (SOA, TOB, BG1...)
		ResRef worldScript; // WORLDSCRIPT, empty for *
		ResRef worldMap; // WORLDMAP, empty for *
		std::vector<std::pair<ResRef, ResRef>> tables; // default 2DA name -> the campaign's (only those that differ)
	};

	/** The campaign rows of the game's campaign.2da (none without the table or rows). */
	GEM_EXPORT std::vector<Row> Rows();
	/** The row of this campaign (case-insensitive); false if the game has none such. */
	GEM_EXPORT bool Find(const ResRef& name, Row& out);
	/** Whether GemRB's own expansion handling covers the campaign (SoA, ToB): its row replaces no tables. */
	GEM_EXPORT bool HandledByExpansion(const ResRef& name);
	/** Whether the game has this campaign (e.g. "BG1" on an EET install). */
	GEM_EXPORT bool Has(const ResRef& name);
	/** The values of a campaign row's cells that name tables (the columns that are not 2DA names excluded). */
	GEM_EXPORT bool IsTableColumn(const std::string& column);
}

}

#endif
