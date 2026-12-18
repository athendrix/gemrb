// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Chargen5e.h"

#include "ie_stats.h"

#include "EffectQueue.h"
#include "Interface.h"
#include "SessionAssets.h"
#include "SessionCharGen.h"
#include "SessionRules.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Streams/FileStream.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>

namespace GemRB {
namespace Chargen5e {

	using SessionRules::Fail;

	namespace {
		bool ParseNumber(const std::string& text, long min, long max, long& out)
		{
			if (text.empty() || text.size() > 11) return false;
			char* end = nullptr;
			const long value = std::strtol(text.c_str(), &end, 10);
			if (!end || *end != '\0' || value < min || value > max) return false;
			out = value;
			return true;
		}

		std::vector<std::string> Split(const std::string& text, char by)
		{
			std::vector<std::string> out;
			size_t at = 0;
			while (at <= text.size()) {
				size_t next = text.find(by, at);
				if (next == std::string::npos) next = text.size();
				out.push_back(text.substr(at, next - at));
				at = next + 1;
			}
			return out;
		}

		bool PlainName(const std::string& name, size_t max)
		{
			return !name.empty() && name.size() <= max && std::all_of(name.begin(), name.end(), [](char ch) { return std::isalnum(uint8_t(ch)) || ch == '_' || ch == '-'; });
		}

		bool ParseSix(const std::string& text, long min, long max, std::array<int, 6>& out)
		{
			const std::vector<std::string> parts = Split(text, ',');
			if (parts.size() != 6) return false;
			for (size_t i = 0; i < 6; ++i) {
				long n = 0;
				if (!ParseNumber(parts[i], min, max, n)) return false;
				out[i] = int(n);
			}
			return true;
		}

		std::string Six(const std::array<int, 6>& values)
		{
			return fmt::format("{},{},{},{},{},{}", values[0], values[1], values[2], values[3], values[4], values[5]);
		}

		std::vector<LoggedRoll>& Log5e()
		{
			static std::vector<LoggedRoll> log;
			return log;
		}

		// the simulation RNG is `rng` while this lives (a replay that must not draw from the game's)
		class ScopedSimulationRNG {
		public:
			explicit ScopedSimulationRNG(RNG* rng)
				: previous(const_cast<RNG*>(RNG::GetRegisteredSimulation()))
			{
				RNG::SetSimulation(rng);
			}
			~ScopedSimulationRNG() { RNG::SetSimulation(previous); }
			ScopedSimulationRNG(const ScopedSimulationRNG&) = delete;
			ScopedSimulationRNG& operator=(const ScopedSimulationRNG&) = delete;

		private:
			RNG* previous;
		};

		uint32_t Fnv(const std::string& text)
		{
			uint32_t h = 0x811C9DC5u;
			for (char ch : text) {
				h ^= uint8_t(ch);
				h *= 0x01000193u;
			}
			return h;
		}

		// the record's text without the seal (EncodeRecord adds it)
		std::string Body(const Record& r)
		{
			return fmt::format("v={}\nm={}\nab={}\nstrx={}\nbg={}\nrs={:016x},{:016x},{:016x},{:016x}\nrace={}\nclass={}\nkit={}\nrules={}\n", Record::Version,
					   int(r.method), Six(r.scores), r.strExtra, EncodeChoice(r.background), r.rollState[0], r.rollState[1], r.rollState[2], r.rollState[3],
					   r.race, r.classRow, r.kit, r.rules);
		}

		uint32_t U32(const uint8_t* p)
		{
			return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
		}

		std::map<std::string, std::string> KeyValues(const std::string& key)
		{
			std::map<std::string, std::string> out;
			for (const std::string& part : Split(key, ';')) {
				const size_t eq = part.find('=');
				if (eq != std::string::npos) out[part.substr(0, eq)] = part.substr(eq + 1);
			}
			return out;
		}
	}

	// --- ability scores ---------------------------------------------------------------------------

	int PointBuyCost(int score)
	{
		static constexpr std::array<int, 8> costs { 0, 1, 2, 3, 4, 5, 7, 9 };
		if (score < PointBuyMin || score > PointBuyMax) return -1;
		return costs[size_t(score - PointBuyMin)];
	}

	bool CheckPointBuy(const std::array<int, 6>& scores, std::string* why)
	{
		int spent = 0;
		for (int score : scores) {
			const int cost = PointBuyCost(score);
			if (cost < 0) return Fail(why, fmt::format("point buy scores are {} to {}", PointBuyMin, PointBuyMax));
			spent += cost;
		}
		if (spent > PointBuyPoints) return Fail(why, fmt::format("{} points spent of {}", spent, PointBuyPoints));
		return true;
	}

	bool CheckStandardArray(const std::array<int, 6>& scores, std::string* why)
	{
		std::array<int, 6> sorted = scores;
		std::sort(sorted.begin(), sorted.end(), std::greater<int>());
		if (sorted != StandardArray) return Fail(why, "the scores are not the standard array (15, 14, 13, 12, 10, 8)");
		return true;
	}

	bool CheckBackgroundIncreases(const FifthEditionRules::Background& background, const std::array<int, 6>& base, const std::array<int, 6>& increases, int cap, std::string* why)
	{
		std::vector<int> amounts;
		for (size_t i = 0; i < 6; ++i) {
			const int amount = increases[i];
			if (amount == 0) continue;
			if (amount < 0 || amount > 2) return Fail(why, "a background increase is +1 or +2");
			if (std::find(background.abilities.begin(), background.abilities.end(), int(i)) == background.abilities.end()) {
				return Fail(why, "a background raises only its three abilities");
			}
			if (base[i] + amount > cap) return Fail(why, fmt::format("a background increase may not raise a score above {}", cap));
			amounts.push_back(amount);
		}
		std::sort(amounts.begin(), amounts.end());
		if (amounts != std::vector<int> { 1, 2 } && amounts != std::vector<int> { 1, 1, 1 }) {
			return Fail(why, "a background gives +2 and +1, or +1 to each of its three abilities");
		}
		return true;
	}

	bool HasBackgrounds()
	{
		return !SessionRules::Rules().backgrounds.empty();
	}

	std::string EncodeChoice(const Choice& choice)
	{
		if (choice.background.empty()) return "";
		return choice.background + ":" + Six(choice.increases);
	}

	bool ParseChoice(const std::string& text, Choice& out, std::string* why)
	{
		out = Choice();
		if (text.empty()) return true;
		if (text.size() > 64) return Fail(why, "bad background");
		const size_t colon = text.find(':');
		if (colon == std::string::npos || !PlainName(text.substr(0, colon), 32) || !ParseSix(text.substr(colon + 1), 0, 2, out.increases)) {
			return Fail(why, "bad background");
		}
		out.background = text.substr(0, colon);
		std::transform(out.background.begin(), out.background.end(), out.background.begin(), [](char ch) { return char(std::toupper(uint8_t(ch))); });
		return true;
	}

	void ApplyBackground(Actor& actor, const FifthEditionRules::Background& background)
	{
		if (!background.marker.IsEmpty() && !actor.fxqueue.HasSource(background.marker)) {
			core->ApplySpell(background.marker, &actor, &actor, 0);
		}
		if (!background.feat.IsEmpty() && !actor.fxqueue.HasSource(background.feat)) {
			core->ApplySpell(background.feat, &actor, &actor, 0);
		}
	}

	// --- rolls ------------------------------------------------------------------------------------

	bool RollAbilities(const std::string& race, const std::string& classRow, int kit, LoggedRoll& out, std::string* why)
	{
		SessionCharGen::Limits limits;
		if (!SessionCharGen::AbilityLimits(race, classRow, kit, limits, why)) return false;
		out = LoggedRoll();
		out.state = RNG::Simulation().GetState();
		const SessionCharGen::Roll roll = SessionCharGen::RollAbilities(limits);
		out.scores = roll.scores;
		out.strExtra = roll.strExtra;
		out.total = roll.total;
		out.race = race;
		out.classRow = classRow;
		out.kit = kit;
		std::vector<LoggedRoll>& log = Log5e();
		log.push_back(out);
		if (log.size() > MaxLoggedRolls) log.erase(log.begin());
		return true;
	}

	const std::vector<LoggedRoll>& RollLog()
	{
		return Log5e();
	}

	void ClearRollLog()
	{
		Log5e().clear();
	}

	bool ReplayRoll(const RNG::State& state, const std::string& race, const std::string& classRow, int kit, LoggedRoll& out, std::string* why)
	{
		SessionCharGen::Limits limits;
		if (!SessionCharGen::AbilityLimits(race, classRow, kit, limits, why)) return false;
		RNG replay(0);
		replay.SetState(state);
		SessionCharGen::Roll roll;
		{
			ScopedSimulationRNG scoped(&replay);
			roll = SessionCharGen::RollAbilities(limits);
		}
		out = LoggedRoll();
		out.state = state;
		out.scores = roll.scores;
		out.strExtra = roll.strExtra;
		out.total = roll.total;
		out.race = race;
		out.classRow = classRow;
		out.kit = kit;
		return true;
	}

	// --- the record -------------------------------------------------------------------------------

	std::string RulesKey(const FifthEditionRules& rules)
	{
		return fmt::format("bg={};cap={};pcl={};mct={};dc5={};unc={}", rules.backgrounds.empty() ? 0 : 1, rules.abilityCap, rules.perClassLevels ? 1 : 0,
				   rules.multiclassTogether ? 1 : 0, rules.dualClass5e ? 1 : 0, rules.characterLevelCap == 0 ? 1 : 0);
	}

	std::string RulesDifference(const std::string& recorded, const std::string& current)
	{
		static const std::vector<std::pair<std::string, std::string>> names {
			{ "bg", "2024 backgrounds (ability increases and an origin feat)" },
			{ "cap", "the ability score cap" },
			{ "pcl", "per-class levels (5e multiclassing)" },
			{ "mct", "multiclasses levelling together" },
			{ "dc5", "5e dual-classing" },
			{ "unc", "uncapped character levels" },
		};
		const auto a = KeyValues(recorded);
		const auto b = KeyValues(current);
		std::string out;
		for (const auto& name : names) {
			const auto x = a.find(name.first);
			const auto y = b.find(name.first);
			const std::string vx = x == a.end() ? "?" : x->second;
			const std::string vy = y == b.end() ? "?" : y->second;
			if (vx == vy) continue;
			if (!out.empty()) out += ", ";
			out += name.second;
		}
		if (out.empty() && recorded != current) out = "the game's rules";
		return out;
	}

	uint32_t Seal(const Record& record)
	{
		// not a signature (the method is open): it tells a record the game wrote from one edited by hand
		return Fnv("bg5e-pregen\n" + Body(record));
	}

	std::string EncodeRecord(const Record& record)
	{
		return Body(record) + fmt::format("seal={:08x}\n", record.seal);
	}

	bool DecodeRecord(const std::string& text, Record& out, std::string* why)
	{
		out = Record();
		if (text.size() > MaxRecordText) return Fail(why, "the character's record is too long");
		static const std::vector<std::string> keys { "v", "m", "ab", "strx", "bg", "rs", "race", "class", "kit", "rules", "seal" };
		size_t at = 0;
		for (const std::string& key : keys) {
			if (text.compare(at, key.size() + 1, key + "=") != 0) return Fail(why, "the character's record is malformed");
			at += key.size() + 1;
			const size_t end = text.find('\n', at);
			if (end == std::string::npos) return Fail(why, "the character's record is cut");
			const std::string value = text.substr(at, end - at);
			at = end + 1;
			long n = 0;
			const auto bad = [why]() { return Fail(why, "the character's record is malformed"); };
			if (key == "v") {
				if (!ParseNumber(value, Record::Version, Record::Version, n)) return Fail(why, "the character's record is of an unknown version");
			} else if (key == "m") {
				if (!ParseNumber(value, 0, 2, n)) return bad();
				out.method = Method(n);
			} else if (key == "ab") {
				if (!ParseSix(value, 1, 25, out.scores)) return bad();
			} else if (key == "strx") {
				if (!ParseNumber(value, 0, 100, n)) return bad();
				out.strExtra = int(n);
			} else if (key == "bg") {
				if (!ParseChoice(value, out.background, why)) return false;
			} else if (key == "rs") {
				const std::vector<std::string> parts = Split(value, ',');
				if (parts.size() != 4) return bad();
				for (size_t i = 0; i < 4; ++i) {
					if (parts[i].size() != 16 || !std::all_of(parts[i].begin(), parts[i].end(), [](char ch) { return std::isxdigit(uint8_t(ch)); })) return bad();
					out.rollState[i] = std::strtoull(parts[i].c_str(), nullptr, 16);
				}
			} else if (key == "race" || key == "class") {
				if (!PlainName(value, 32)) return bad();
				(key == "race" ? out.race : out.classRow) = value;
			} else if (key == "kit") {
				if (!ParseNumber(value, 0, 1023, n)) return bad();
				out.kit = int(n);
			} else if (key == "rules") {
				if (value.size() > 128 || !std::all_of(value.begin(), value.end(), [](char ch) { return std::isalnum(uint8_t(ch)) || ch == '=' || ch == ';'; })) return bad();
				out.rules = value;
			} else if (key == "seal") {
				if (value.size() != 8 || !std::all_of(value.begin(), value.end(), [](char ch) { return std::isxdigit(uint8_t(ch)); })) return bad();
				out.seal = uint32_t(std::strtoul(value.c_str(), nullptr, 16));
			}
		}
		if (at != text.size()) return Fail(why, "the character's record is malformed");
		return true;
	}

	std::vector<uint8_t> Trailer(const Record& record)
	{
		const std::string text = EncodeRecord(record);
		std::vector<uint8_t> out(TrailerMagic, TrailerMagic + 8);
		const uint32_t size = uint32_t(text.size());
		for (int i = 0; i < 4; ++i) {
			out.push_back(uint8_t(size >> (8 * i)));
		}
		out.insert(out.end(), text.begin(), text.end());
		return out;
	}

	int ReadRecord(const uint8_t* data, size_t size, Record& out, std::string* why)
	{
		// the CHR header: the creature's offset and length at 0x28 and 0x2C
		if (!data || size < 0x30) return 0;
		const uint32_t offset = U32(data + 0x28);
		const uint32_t length = U32(data + 0x2C);
		if (offset > size || length > size - offset) return 0;
		const size_t at = size_t(offset) + length;
		if (size - at < 12 || std::memcmp(data + at, TrailerMagic, 8) != 0) return 0;
		const uint32_t textSize = U32(data + at + 8);
		if (textSize > MaxRecordText || textSize != size - at - 12) {
			if (why) *why = "the character's record is cut or too long";
			return -1;
		}
		const std::string text(reinterpret_cast<const char*>(data + at + 12), textSize);
		if (!DecodeRecord(text, out, why)) return -1;
		return 1;
	}

	bool CheckRecord(const Record& record, const FifthEditionRules& rules, const std::string& race, const std::string& classRow, int kit, const std::array<int, 6>& scores,
			 int strExtra, std::string* why)
	{
		static const std::array<const char*, 3> methods { "rolled", "point buy", "the standard array" };
		if (Seal(record) != record.seal) return Fail(why, "this character's record was changed after the game made it");
		if (record.scores != scores || record.strExtra != strExtra) return Fail(why, "this character's ability scores were changed after the game made it");
		if (record.race != race || record.classRow != classRow || record.kit != kit) return Fail(why, "this character's race, class or kit were changed after the game made it");
		const int hostMethod = Clamp(rules.abilityScoreMethod, 0, 2);
		if (int(record.method) != hostMethod) {
			return Fail(why, fmt::format("this game's ability scores are {}, but this character's are {}", methods[size_t(hostMethod)], methods[size_t(record.method)]));
		}
		const std::string key = RulesKey(rules);
		if (record.rules != key) {
			return Fail(why, "this character was made with other rules: " + RulesDifference(record.rules, key));
		}
		// the scores before the background
		std::array<int, 6> base = record.scores;
		if (!record.background.background.empty()) {
			const FifthEditionRules::Background* background = rules.GetBackground(record.background.background);
			if (!background) return Fail(why, "this character's background is not one of this game's");
			for (size_t i = 0; i < 6; ++i) {
				base[i] -= record.background.increases[i];
			}
			if (!CheckBackgroundIncreases(*background, base, record.background.increases, rules.abilityCap, why)) return false;
		} else if (!rules.backgrounds.empty()) {
			return Fail(why, "this character has no background");
		} else if (record.background.increases != std::array<int, 6> {}) {
			return Fail(why, "this character's record is malformed");
		}
		switch (record.method) {
			case Method::PointBuy:
				if (record.strExtra) return Fail(why, "point buy gives no exceptional strength");
				return CheckPointBuy(base, why);
			case Method::StandardArray:
				if (record.strExtra) return Fail(why, "the standard array gives no exceptional strength");
				return CheckStandardArray(base, why);
			case Method::Rolled:
			default:
				{
					LoggedRoll roll;
					if (!ReplayRoll(record.rollState, race, classRow, kit, roll, why)) return false;
					int total = 0;
					for (int score : base) {
						total += score;
					}
					if (roll.total != total || roll.strExtra != record.strExtra) return Fail(why, "this character's scores are not those of the roll the game made for it");
					return true;
				}
		}
	}

	bool MakeRecord(const Actor& actor, const std::string& classRow, const Choice& background, Record& out, std::string* why)
	{
		SessionCharGen::Description d;
		if (!SessionCharGen::Describe(actor, classRow, d, why)) return false;
		const FifthEditionRules& rules = SessionRules::Rules();
		out = Record();
		out.method = Method(Clamp(rules.abilityScoreMethod, 0, 2));
		out.scores = d.abilities;
		out.strExtra = d.strExtra;
		out.background = background;
		out.race = d.race;
		out.classRow = d.classRow;
		out.kit = d.kit;
		out.rules = RulesKey(rules);
		std::array<int, 6> base = d.abilities;
		for (size_t i = 0; i < 6; ++i) {
			base[i] -= background.increases[i];
		}
		if (out.method == Method::Rolled) {
			int total = 0;
			for (int score : base) {
				total += score;
			}
			const std::vector<LoggedRoll>& log = RollLog();
			const auto found = std::find_if(log.rbegin(), log.rend(), [&](const LoggedRoll& roll) {
				return roll.total == total && roll.strExtra == d.strExtra && roll.race == d.race && roll.classRow == d.classRow && roll.kit == d.kit;
			});
			if (found == log.rend()) return Fail(why, "the scores are not those of a roll the game made");
			out.rollState = found->state;
		}
		out.seal = Seal(out);
		// what a game will check: the record must pass it here too
		return CheckRecord(out, rules, d.race, d.classRow, d.kit, d.abilities, d.strExtra, why);
	}

	bool SavePregenerated(const Actor& actor, const std::string& name, const Record& record, std::string* why, std::vector<uint8_t>* written)
	{
		if (!SessionCharGen::ValidImportName(name)) return Fail(why, "a character file name is 1 to 8 letters, digits, _, - or #");
		path_t file;
		if (core->WriteCharacter(StringView(name), &actor, &file) < 0) return Fail(why, "the character file could not be written");
		FileStream stream;
		if (stream.Modify(file)) {
			const std::vector<uint8_t> trailer = Trailer(record);
			stream.Seek(0, GEM_STREAM_END);
			if (stream.Write(trailer.data(), trailer.size()) != static_cast<strret_t>(trailer.size())) return Fail(why, "the character's record could not be written");
			stream.Close();
			if (written) {
				written->clear();
				std::unique_ptr<DataStream> in { FileStream::OpenFile(file) };
				if (in && in->Size() <= SessionAssets::MaxCharacterFile) {
					written->resize(in->Size());
					if (!written->empty() && in->Read(written->data(), written->size()) != static_cast<strret_t>(written->size())) written->clear();
				}
			}
			return true;
		}
		return Fail(why, "the character file was not found after writing it");
	}
	// --- converting a character made elsewhere ------------------------------------------------------

	std::array<int, 6> RacialAdjustments2e(const std::string& race)
	{
		// BG2:EE's abracead.2da (MOD_STR .. MOD_CHR), which the 5e mod sets to 0: the 2024 species give none
		static const std::map<std::string, std::array<int, 6>> adjustments {
			{ "DWARF", { 0, -1, 1, 0, 0, -2 } },
			{ "ELF", { 0, 1, -1, 0, 0, 0 } },
			{ "GNOME", { 0, 0, 0, 1, -1, 0 } },
			{ "HALFLING", { -1, 1, 0, 0, -1, 0 } },
			{ "HALFORC", { 1, 0, 1, -2, 0, 0 } },
			{ "HALF_ORC", { 1, 0, 1, -2, 0, 0 } },
		};
		const auto at = adjustments.find(race);
		return at == adjustments.end() ? std::array<int, 6> {} : at->second;
	}

	std::array<int, 6> PreferenceRanks(const std::string& classRow, const std::string& race)
	{
		// the 2024 primary abilities (STR 0, DEX 1, CON 2, INT 3, WIS 4, CHA 5); a Barbarian is the fighter's kit
		static const std::map<std::string, std::vector<int>> primaries {
			{ "FIGHTER", { 0, 2, 1 } },
			{ "BARBARIAN", { 0, 2 } },
			{ "PALADIN", { 0, 5 } },
			{ "RANGER", { 1, 4 } },
			{ "CLERIC", { 4 } },
			{ "DRUID", { 4 } },
			{ "MAGE", { 3 } },
			{ "THIEF", { 1 } },
			{ "BARD", { 5 } },
			{ "SORCERER", { 5 } },
			{ "MONK", { 1, 4 } },
			{ "SHAMAN", { 4 } },
		};
		static const std::map<std::string, std::vector<int>> racial {
			{ "DWARF", { 2 } },
			{ "ELF", { 1 } },
			{ "GNOME", { 3 } },
			{ "HALFLING", { 1 } },
			{ "HALFORC", { 0, 2 } },
			{ "HALF_ORC", { 0, 2 } },
		};
		std::vector<int> order;
		const auto add = [&order](int ability) {
			if (std::find(order.begin(), order.end(), ability) == order.end()) order.push_back(ability);
		};
		for (const std::string& part : Split(classRow, '_')) {
			const auto at = primaries.find(part);
			if (at == primaries.end()) continue;
			for (int ability : at->second) add(ability);
		}
		const auto r = racial.find(race);
		if (r != racial.end()) {
			for (int ability : r->second) add(ability);
		}
		for (int ability = 0; ability < 6; ++ability) add(ability);
		std::array<int, 6> ranks {};
		for (size_t i = 0; i < 6; ++i) {
			ranks[size_t(order[i])] = int(i);
		}
		return ranks;
	}

	std::array<int, 6> OrderByScore(const std::array<int, 6>& original, const std::array<int, 6>& ranks)
	{
		std::array<int, 6> order { 0, 1, 2, 3, 4, 5 };
		std::sort(order.begin(), order.end(), [&](int a, int b) {
			if (original[size_t(a)] != original[size_t(b)]) return original[size_t(a)] > original[size_t(b)];
			return ranks[size_t(a)] < ranks[size_t(b)];
		});
		return order;
	}

	bool ScoreBounds::Inside(const std::array<int, 6>& scores) const
	{
		for (size_t i = 0; i < 6; ++i) {
			if (scores[i] < min[i] || scores[i] > max[i]) return false;
		}
		return true;
	}

	int Distance(const std::array<int, 6>& a, const std::array<int, 6>& b)
	{
		int sum = 0;
		for (size_t i = 0; i < 6; ++i) {
			sum += (a[i] - b[i]) * (a[i] - b[i]);
		}
		return sum;
	}

	bool MapToMethod(Method method, const std::array<int, 6>& original, const std::array<int, 6>& ranks, const ScoreBounds& bounds, std::array<int, 6>& out)
	{
		// the original scaled onto 8..15, in thousandths
		const int low = *std::min_element(original.begin(), original.end());
		const int high = *std::max_element(original.begin(), original.end());
		std::array<long long, 6> target {};
		for (size_t i = 0; i < 6; ++i) {
			target[i] = high == low ? 11500 : 8000 + 7000LL * (original[i] - low) / (high - low);
		}
		const std::array<int, 6> order = OrderByScore(original, ranks);
		bool found = false;
		int bestInversions = 0;
		long long bestDistance = 0;
		std::array<int, 6> best {};
		const auto consider = [&](const std::array<int, 6>& build) {
			if (!bounds.Inside(build)) return;
			int inversions = 0;
			for (size_t i = 0; i < 6; ++i) {
				for (size_t j = 0; j < 6; ++j) {
					if (original[i] > original[j] && build[i] < build[j]) ++inversions;
				}
			}
			long long distance = 0;
			for (size_t i = 0; i < 6; ++i) {
				const long long d = build[i] * 1000LL - target[i];
				distance += d * d;
			}
			bool better = !found || inversions < bestInversions || (inversions == bestInversions && distance < bestDistance);
			if (found && inversions == bestInversions && distance == bestDistance) {
				// the higher score in the more preferred ability (the abilities by score, then preference)
				better = false;
				for (int ability : order) {
					if (build[size_t(ability)] != best[size_t(ability)]) {
						better = build[size_t(ability)] > best[size_t(ability)];
						break;
					}
				}
			}
			if (!better) return;
			found = true;
			bestInversions = inversions;
			bestDistance = distance;
			best = build;
		};
		if (method == Method::StandardArray) {
			std::array<int, 6> perm = StandardArray;
			std::sort(perm.begin(), perm.end());
			do {
				consider(perm);
			} while (std::next_permutation(perm.begin(), perm.end()));
		} else if (method == Method::PointBuy) {
			// every build of exactly 27 points (8 * 8^5 = 262144 candidates)
			std::array<int, 6> build {};
			for (int n = 0; n < 262144; ++n) {
				int spent = 0;
				int rest = n;
				for (size_t i = 0; i < 6; ++i) {
					build[i] = PointBuyMin + rest % 8;
					rest /= 8;
					spent += PointBuyCost(build[i]);
				}
				if (spent == PointBuyPoints) consider(build);
			}
		} else {
			return false;
		}
		if (!found) return false;
		out = best;
		return true;
	}

	std::array<int, 6> AssignRoll(const std::array<int, 6>& roll, const std::array<int, 6>& original, const std::array<int, 6>& ranks)
	{
		std::array<int, 6> values = roll;
		std::sort(values.begin(), values.end(), std::greater<int>());
		const std::array<int, 6> order = OrderByScore(original, ranks);
		std::array<int, 6> out {};
		for (size_t k = 0; k < 6; ++k) {
			out[size_t(order[k])] = values[k];
		}
		return out;
	}

	bool BestBackground(const FifthEditionRules& rules, const std::array<int, 6>& original, const std::array<int, 6>& base, const std::array<int, 6>& ranks,
			    Choice& out)
	{
		if (rules.backgrounds.empty()) return false;
		const std::array<int, 6> order = OrderByScore(original, ranks);
		std::array<int, 6> place {}; // 6 for the strongest original ability ... 1 for the weakest
		for (size_t k = 0; k < 6; ++k) {
			place[size_t(order[k])] = 6 - int(k);
		}
		const FifthEditionRules::Background* best = nullptr;
		int bestFit = -1;
		int bestPrimary = 0;
		for (const auto& background : rules.backgrounds) {
			int fit = 0;
			int primary = 0;
			bool valid = true;
			for (int ability : background.abilities) {
				if (ability < 0 || ability > 5) {
					valid = false;
					break;
				}
				fit += place[size_t(ability)];
				primary += 6 - ranks[size_t(ability)];
			}
			if (!valid) continue;
			if (fit > bestFit || (fit == bestFit && primary > bestPrimary)) {
				best = &background;
				bestFit = fit;
				bestPrimary = primary;
			}
		}
		if (!best) return false;
		// +2 to the background's ability with the highest new base score, +1 to the next (ties by preference)
		std::array<int, 3> abilities = best->abilities;
		std::sort(abilities.begin(), abilities.end(), [&](int a, int b) {
			if (base[size_t(a)] != base[size_t(b)]) return base[size_t(a)] > base[size_t(b)];
			return ranks[size_t(a)] < ranks[size_t(b)];
		});
		const int cap = rules.abilityCap;
		std::vector<std::array<int, 6>> tries;
		std::array<int, 6> twoOne {};
		twoOne[size_t(abilities[0])] = 2;
		twoOne[size_t(abilities[1])] = 1;
		tries.push_back(twoOne);
		std::array<int, 6> oneTwo {};
		oneTwo[size_t(abilities[1])] = 2;
		oneTwo[size_t(abilities[0])] = 1;
		tries.push_back(oneTwo);
		std::array<int, 6> ones {};
		for (int ability : abilities) {
			ones[size_t(ability)] = 1;
		}
		tries.push_back(ones);
		for (const auto& increases : tries) {
			if (CheckBackgroundIncreases(*best, base, increases, cap, nullptr)) {
				out.background = best->name;
				out.increases = increases;
				return true;
			}
		}
		out.background = best->name;
		out.increases = {};
		return true;
	}
}
}
