// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// 5e (2024) character creation (core/Chargen5e.h, fork/5e/README.md "Character creation" and "Pre-generated
// characters"): point buy, the standard array, background increases, and the record a pre-generated character keeps,
// with its bounded parsing and its refusals. The real-data checks (a whole character made, saved, edited and imported)
// are in Test_Bg5eRealData.cpp.

#include "../../core/Chargen5e.h"

#include <cstring>
#include <gtest/gtest.h>

namespace GemRB {

using namespace Chargen5e;

TEST(Chargen5e, PointBuyCostsAndLimits)
{
	EXPECT_EQ(PointBuyCost(8), 0);
	EXPECT_EQ(PointBuyCost(13), 5);
	EXPECT_EQ(PointBuyCost(14), 7);
	EXPECT_EQ(PointBuyCost(15), 9);
	EXPECT_EQ(PointBuyCost(7), -1);
	EXPECT_EQ(PointBuyCost(16), -1);
	std::string why;
	EXPECT_TRUE(CheckPointBuy({ 15, 15, 15, 8, 8, 8 }, &why)) << why; // 27
	EXPECT_TRUE(CheckPointBuy({ 15, 14, 13, 12, 10, 8 }, &why)) << why; // 27, the array is a point buy too
	EXPECT_TRUE(CheckPointBuy({ 8, 8, 8, 8, 8, 8 }, &why)) << "points may be left";
	EXPECT_FALSE(CheckPointBuy({ 15, 15, 15, 9, 8, 8 }, &why)) << "28 points";
	EXPECT_FALSE(CheckPointBuy({ 16, 8, 8, 8, 8, 8 }, &why)) << "above 15";
	EXPECT_FALSE(CheckPointBuy({ 7, 15, 15, 8, 8, 8 }, &why)) << "below 8";
}

TEST(Chargen5e, StandardArray)
{
	std::string why;
	EXPECT_TRUE(CheckStandardArray({ 8, 10, 12, 13, 14, 15 }, &why)) << why;
	EXPECT_TRUE(CheckStandardArray({ 15, 14, 13, 12, 10, 8 }, &why)) << why;
	EXPECT_FALSE(CheckStandardArray({ 15, 15, 13, 12, 10, 8 }, &why));
	EXPECT_FALSE(CheckStandardArray({ 15, 14, 13, 12, 10, 9 }, &why));
}

static FifthEditionRules::Background Soldier()
{
	FifthEditionRules::Background b;
	b.name = "SOLDIER";
	b.abilities = { 0, 1, 2 }; // STR, DEX, CON
	return b;
}

TEST(Chargen5e, BackgroundIncreases)
{
	const auto soldier = Soldier();
	const std::array<int, 6> base { 15, 14, 13, 12, 10, 8 };
	std::string why;
	EXPECT_TRUE(CheckBackgroundIncreases(soldier, base, { 2, 1, 0, 0, 0, 0 }, 20, &why)) << why;
	EXPECT_TRUE(CheckBackgroundIncreases(soldier, base, { 0, 1, 2, 0, 0, 0 }, 20, &why)) << why;
	EXPECT_TRUE(CheckBackgroundIncreases(soldier, base, { 1, 1, 1, 0, 0, 0 }, 20, &why)) << why;
	EXPECT_FALSE(CheckBackgroundIncreases(soldier, base, { 2, 0, 0, 1, 0, 0 }, 20, &why)) << "INT is not the soldier's";
	EXPECT_FALSE(CheckBackgroundIncreases(soldier, base, { 2, 2, 0, 0, 0, 0 }, 20, &why)) << "+2/+2";
	EXPECT_FALSE(CheckBackgroundIncreases(soldier, base, { 2, 0, 0, 0, 0, 0 }, 20, &why)) << "+2 alone";
	EXPECT_FALSE(CheckBackgroundIncreases(soldier, base, { 3, 0, 0, 0, 0, 0 }, 20, &why));
	EXPECT_FALSE(CheckBackgroundIncreases(soldier, base, { -1, 2, 2, 0, 0, 0 }, 20, &why));
	EXPECT_FALSE(CheckBackgroundIncreases(soldier, { 19, 8, 8, 8, 8, 8 }, { 2, 1, 0, 0, 0, 0 }, 20, &why)) << "21 is above the cap";
	EXPECT_TRUE(CheckBackgroundIncreases(soldier, { 18, 8, 8, 8, 8, 8 }, { 2, 1, 0, 0, 0, 0 }, 20, &why)) << why;
}

TEST(Chargen5e, ChoiceRoundTripAndBounds)
{
	Choice choice;
	choice.background = "SOLDIER";
	choice.increases = { 2, 1, 0, 0, 0, 0 };
	Choice parsed;
	std::string why;
	ASSERT_TRUE(ParseChoice(EncodeChoice(choice), parsed, &why)) << why;
	EXPECT_EQ(parsed, choice);
	ASSERT_TRUE(ParseChoice("", parsed, &why)) << "no background";
	EXPECT_TRUE(parsed.background.empty());
	for (const char* bad : { "SOLDIER", "SOLDIER:2,1,0,0,0", "SOLDIER:2,1,0,0,0,0,0", "SOLDIER:3,0,0,0,0,0", "SOLDIER:-1,0,0,0,0,0",
				 "../X:1,1,1,0,0,0", "SOL DIER:1,1,1,0,0,0", ":1,1,1,0,0,0", "SOLDIER:a,1,1,0,0,0" }) {
		EXPECT_FALSE(ParseChoice(bad, parsed, &why)) << bad;
	}
	EXPECT_FALSE(ParseChoice(std::string(100, 'A') + ":1,1,1,0,0,0", parsed, &why)) << "too long";
}

class Chargen5eRecord : public testing::Test {
protected:
	FifthEditionRules rules;
	Record record;

	void SetUp() override
	{
		rules.backgrounds.push_back(Soldier());
		rules.abilityScoreMethod = int(Method::PointBuy);
		record.method = Method::PointBuy;
		record.scores = { 17, 15, 13, 8, 8, 8 }; // 15 15 13 + soldier's +2 STR +1 DEX... (base 15, 14, 13)
		record.background.background = "SOLDIER";
		record.background.increases = { 2, 1, 0, 0, 0, 0 };
		record.race = "HUMAN";
		record.classRow = "FIGHTER";
		record.kit = 0;
		record.rules = RulesKey(rules);
		record.seal = Seal(record);
	}

	bool Check(const Record& r, std::string* why) const
	{
		return CheckRecord(r, rules, "HUMAN", "FIGHTER", 0, r.scores, r.strExtra, why);
	}
};

TEST_F(Chargen5eRecord, AValidPointBuyIsTaken)
{
	std::string why;
	EXPECT_TRUE(Check(record, &why)) << why;
	// the encoded record reads back the same, seal and all
	Record decoded;
	ASSERT_TRUE(DecodeRecord(EncodeRecord(record), decoded, &why)) << why;
	EXPECT_EQ(EncodeRecord(decoded), EncodeRecord(record));
	EXPECT_TRUE(Check(decoded, &why)) << why;
}

TEST_F(Chargen5eRecord, EditsAreRefused)
{
	std::string why;
	Record edited = record;
	edited.scores[0] = 18; // the scores edited, the seal not
	EXPECT_FALSE(Check(edited, &why));
	EXPECT_NE(why.find("changed"), std::string::npos) << why;

	// a record resealed by hand still has to be a point buy
	edited.seal = Seal(edited);
	EXPECT_FALSE(Check(edited, &why));

	// the creature's scores no longer those of its record
	EXPECT_FALSE(CheckRecord(record, rules, "HUMAN", "FIGHTER", 0, { 18, 15, 13, 8, 8, 8 }, 0, &why));
	EXPECT_NE(why.find("ability scores were changed"), std::string::npos) << why;
	EXPECT_FALSE(CheckRecord(record, rules, "ELF", "FIGHTER", 0, record.scores, 0, &why)) << "another race";
}

TEST_F(Chargen5eRecord, TheHostsMethodAndRulesMustMatch)
{
	std::string why;
	rules.abilityScoreMethod = int(Method::Rolled);
	EXPECT_FALSE(Check(record, &why));
	EXPECT_EQ(why, "this game's ability scores are rolled, but this character's are point buy");
	rules.abilityScoreMethod = int(Method::StandardArray);
	EXPECT_FALSE(Check(record, &why));
	rules.abilityScoreMethod = int(Method::PointBuy);
	rules.characterLevelCap = 0; // uncapped levels
	EXPECT_FALSE(Check(record, &why));
	EXPECT_NE(why.find("uncapped character levels"), std::string::npos) << why;
	rules.characterLevelCap = 20;
	rules.multiclassTogether = !rules.multiclassTogether;
	EXPECT_FALSE(Check(record, &why));
	EXPECT_NE(why.find("multiclasses"), std::string::npos) << why;
}

TEST_F(Chargen5eRecord, StandardArrayRecords)
{
	rules.abilityScoreMethod = int(Method::StandardArray);
	record.method = Method::StandardArray;
	record.scores = { 17, 15, 13, 12, 10, 8 };
	record.seal = Seal(record);
	std::string why;
	EXPECT_TRUE(Check(record, &why)) << why;
	record.scores = { 17, 15, 14, 12, 10, 8 };
	record.seal = Seal(record);
	EXPECT_FALSE(Check(record, &why)) << "not the array";
}

static std::vector<uint8_t> FakeCharacter(size_t creature)
{
	std::vector<uint8_t> bytes(0x64 + creature, 0);
	std::memcpy(bytes.data(), "CHR V2.0", 8);
	const uint32_t offset = 0x64;
	const uint32_t length = uint32_t(creature);
	std::memcpy(bytes.data() + 0x28, &offset, 4);
	std::memcpy(bytes.data() + 0x2C, &length, 4);
	return bytes;
}

TEST_F(Chargen5eRecord, TheTrailerIsReadWithBounds)
{
	std::string why;
	Record out;
	std::vector<uint8_t> file = FakeCharacter(200);
	EXPECT_EQ(ReadRecord(file.data(), file.size(), out, &why), 0) << "no record";
	const std::vector<uint8_t> trailer = Trailer(record);
	file.insert(file.end(), trailer.begin(), trailer.end());
	ASSERT_EQ(ReadRecord(file.data(), file.size(), out, &why), 1) << why;
	EXPECT_EQ(EncodeRecord(out), EncodeRecord(record));

	// cut short, one byte too many, or a length that lies
	std::vector<uint8_t> cut(file.begin(), file.end() - 5);
	EXPECT_EQ(ReadRecord(cut.data(), cut.size(), out, &why), -1);
	std::vector<uint8_t> longer = file;
	longer.push_back('x');
	EXPECT_EQ(ReadRecord(longer.data(), longer.size(), out, &why), -1);
	std::vector<uint8_t> lying = file;
	const uint32_t huge = 0xFFFFFFF0u;
	std::memcpy(lying.data() + 0x64 + 200 + 8, &huge, 4);
	EXPECT_EQ(ReadRecord(lying.data(), lying.size(), out, &why), -1);
	// a creature length past the end: no record, nothing read
	std::vector<uint8_t> past = file;
	std::memcpy(past.data() + 0x2C, &huge, 4);
	EXPECT_EQ(ReadRecord(past.data(), past.size(), out, &why), 0);
	EXPECT_EQ(ReadRecord(nullptr, 0, out, &why), 0);

	// a text edited inside the trailer: decoded, then refused by its seal
	std::vector<uint8_t> edited = file;
	const std::string text(edited.begin() + 0x64 + 200 + 12, edited.end());
	const size_t at = text.find("ab=17");
	ASSERT_NE(at, std::string::npos) << text;
	edited[0x64 + 200 + 12 + at + 4] = '8'; // STR 18
	ASSERT_EQ(ReadRecord(edited.data(), edited.size(), out, &why), 1) << why;
	EXPECT_FALSE(Check(out, &why));
}

TEST(Chargen5e, MalformedRecordsAreRefused)
{
	Record out;
	std::string why;
	for (const char* bad : { "", "v=1", "v=2\nm=1", "garbage", "v=1\nm=9\nab=8,8,8,8,8,8\nstrx=0\nbg=\nrs=0,0,0,0\nrace=HUMAN\nclass=FIGHTER\nkit=0\nrules=\nseal=0" }) {
		EXPECT_FALSE(DecodeRecord(bad, out, &why)) << bad;
	}
	EXPECT_FALSE(DecodeRecord(std::string(MaxRecordText + 1, 'v'), out, &why));
}

}
