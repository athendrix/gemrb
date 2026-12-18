// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Campaign.h"

#include "GameData.h"
#include "TableMgr.h"

#include <algorithm>
#include <cctype>

namespace GemRB {

namespace Campaign {

	namespace {
		bool Unset(const std::string& value)
		{
			return value.empty() || value == "*" || value == "****";
		}

		/** A resource name a cell can hold: 1-8 characters, not a number (DESCRIPTION, MUSIC...). */
		bool ResourceName(const std::string& value)
		{
			if (Unset(value) || value.size() > 8) return false;
			const bool number = std::all_of(value.begin(), value.end(), [](char c) {
				return std::isdigit(uint8_t(c)) || c == '-' || c == 'x' || c == 'X';
			});
			return !number;
		}
	}

	bool IsTableColumn(const std::string& column)
	{
		// the columns that are not 2DA names (scripts, maps, movies, folders, strings, numbers)
		static const char* const others[] = { "WORLDSCRIPT", "DESCRIPTION", "ICON", "MUSIC", "NAME", "SAVE_DIR",
						      "WORLDMAP", "MAP_DROPSHADOW", "MAP_FONTCOLOR", "KEEP_POWERS",
						      "INTRO_MOVIE", "IMPORT" };
		for (const char* other : others) {
			if (column.size() == std::char_traits<char>::length(other) &&
			    std::equal(column.begin(), column.end(), other, [](char a, char b) { return std::toupper(uint8_t(a)) == b; })) {
				return false;
			}
		}
		return true;
	}

	bool HandledByExpansion(const ResRef& name)
	{
		return name == ResRef("SOA") || name == ResRef("TOB");
	}

	std::vector<Row> Rows()
	{
		std::vector<Row> rows;
		AutoTable table = gamedata->LoadTable("campaign", true);
		if (!table || table->GetRowCount() == 0) return rows;
		const TableMgr::index_t columns = table->GetColNamesCount();
		const TableMgr::index_t worldScript = table->GetColumnIndex("WORLDSCRIPT");
		const TableMgr::index_t worldMap = table->GetColumnIndex("WORLDMAP");
		// the default names: on BG2:EE (EET) the first row is the game's own campaign (SOA), its
		// values are the defaults; BG:EE's table has only SoD's row (BG1 itself has none), so
		// there the defaults are the columns' names (STARTARE, INTERDIA, CLASTEXT...)
		const bool firstIsDefault = table->GetRowName(0).size() <= 8 && ResRef(table->GetRowName(0)) == ResRef("SOA");
		for (TableMgr::index_t r = 0; r < table->GetRowCount(); ++r) {
			Row row;
			const std::string& rowName = table->GetRowName(r);
			if (rowName.empty() || rowName.size() > 8) continue;
			row.name = ResRef(rowName);
			if (worldScript != TableMgr::npos && ResourceName(table->QueryField(r, worldScript))) {
				row.worldScript = ResRef(table->QueryField(r, worldScript));
			}
			if (worldMap != TableMgr::npos && ResourceName(table->QueryField(r, worldMap))) {
				row.worldMap = ResRef(table->QueryField(r, worldMap));
			}
			if (!HandledByExpansion(row.name)) {
				for (TableMgr::index_t c = 0; c < columns; ++c) {
					const std::string& column = table->GetColumnName(c);
					if (!IsTableColumn(column)) continue;
					const std::string& value = table->QueryField(r, c);
					if (!ResourceName(value)) continue;
					// the default name: the first row's (the default campaign), else the column's
					const std::string& first = table->QueryField(0, c);
					const std::string key = firstIsDefault && ResourceName(first) ? first : column;
					if (key.size() > 8 || ResRef(key) == ResRef(value)) continue;
					row.tables.emplace_back(ResRef(key), ResRef(value));
				}
			}
			rows.push_back(std::move(row));
		}
		return rows;
	}

	bool Find(const ResRef& name, Row& out)
	{
		if (name.IsEmpty()) return false;
		for (Row& row : Rows()) {
			if (row.name != name) continue;
			out = std::move(row);
			return true;
		}
		return false;
	}

	bool Has(const ResRef& name)
	{
		Row row;
		return Find(name, row);
	}
}

}
