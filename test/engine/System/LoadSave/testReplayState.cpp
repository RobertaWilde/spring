#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

#include "System/LoadSave/ReplayState.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr int numUnits = 64;
constexpr int numFrames = 2400;

bool IsActive(int unitIndex, int frameNum)
{
	if (unitIndex == 7 && frameNum >= 600)
		return false;
	if (unitIndex == 19 && frameNum >= 1200)
		return false;
	if (unitIndex % 13 == 0 && frameNum < 90)
		return false;
	return true;
}

ReplayState::UnitState MakeState(int unitIndex, int frameNum)
{
	ReplayState::UnitState state;
	state.unitID = 100 + unitIndex;

	const float base = static_cast<float>(unitIndex * 37 + frameNum);
	state.pos[0] = base * 0.125f;
	state.pos[1] = (base + 2.0f) * 0.25f;
	state.pos[2] = (base + 4.0f) * 0.5f;
	state.speed[0] = 0.75f;
	state.speed[1] = -0.25f;
	state.speed[2] = 1.5f;
	state.health = std::max(0.0f, 1000.0f - frameNum * 1.25f - unitIndex * 3.0f);
	state.maxHealth = 1000.0f;
	state.alive = IsActive(unitIndex, frameNum) ? 1u : 0u;
	return state;
}

std::vector<ReplayState::UnitState> MakeFrame(int frameNum)
{
	std::vector<ReplayState::UnitState> states;
	states.reserve(numUnits);
	for (int i = 0; i < numUnits; ++i) {
		if (IsActive(i, frameNum))
			states.push_back(MakeState(i, frameNum));
	}
	return states;
}

std::vector<ReplayState::UnitState> MakeLongFrame(int frameNum)
{
	std::vector<ReplayState::UnitState> states;
	states.reserve(8);
	for (int i = 0; i < 8; ++i)
		states.push_back(MakeState(i, frameNum));
	return states;
}

ReplayState::MatchState MakeMatch(int frameNum)
{
	ReplayState::MatchState match;
	if (frameNum == numFrames - 1) {
		match.gameOver = true;
		match.winningAllyTeams = {3, 5};
	}
	return match;
}

bool SameState(const ReplayState::UnitState& a, const ReplayState::UnitState& b)
{
	if (a.unitID != b.unitID || a.alive != b.alive)
		return false;
	if (!ReplayState::Equal(a.pos, b.pos, 3))
		return false;
	if (!ReplayState::Equal(a.speed, b.speed, 3))
		return false;
	if (!ReplayState::BitsEqual(a.health, b.health))
		return false;
	return ReplayState::BitsEqual(a.maxHealth, b.maxHealth);
}

bool SameFrame(const std::vector<ReplayState::UnitState>& actual, const std::vector<ReplayState::UnitState>& expected)
{
	if (actual.size() != expected.size())
		return false;

	for (std::size_t i = 0; i < actual.size(); ++i) {
		if (!SameState(actual[i], expected[i]))
			return false;
	}
	return true;
}

ReplayState::Journal BuildJournal()
{
	ReplayState::Journal journal;
	for (int frame = 0; frame < numFrames; ++frame)
		journal.RecordFrame(frame, MakeFrame(frame), MakeMatch(frame));
	return journal;
}

}


TEST_CASE("ReplayState reconstructs position health and result exactly")
{
	ReplayState::Journal journal = BuildJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();
	REQUIRE_FALSE(blob.empty());
	REQUIRE(blob == journal.Serialize());

	ReplayState::Journal decoded;
	REQUIRE(decoded.Deserialize(blob.data(), blob.size()));
	REQUIRE(decoded.NumFrames() == static_cast<std::size_t>(numFrames));

	for (int frame = 0; frame < numFrames; ++frame) {
		std::vector<ReplayState::UnitState> actual;
		ReplayState::MatchState match;
		REQUIRE(decoded.GetFrame(frame, actual, match));
		REQUIRE(SameFrame(actual, MakeFrame(frame)));
		REQUIRE(match == MakeMatch(frame));

		std::uint64_t digest = 0;
		REQUIRE(decoded.GetFrameDigest(frame, digest));
		REQUIRE(digest == ReplayState::ComputeDigest(actual, match));
	}
}


TEST_CASE("ReplayState repeats identically after rewind")
{
	const std::vector<std::uint8_t> blob = BuildJournal().Serialize();
	ReplayState::Journal journal;
	REQUIRE(journal.Deserialize(blob.data(), blob.size()));

	std::vector<std::vector<ReplayState::UnitState>> firstRun;
	std::vector<ReplayState::MatchState> firstMatch;
	std::vector<ReplayState::UnitState> workingStates;
	ReplayState::MatchState workingMatch;

	journal.Rewind();
	for (int frame = 0; frame < numFrames; ++frame) {
		REQUIRE(journal.VisitFrame(
			frame,
			[&](std::uint32_t unitID, std::uint16_t fields, const ReplayState::UnitState& state) {
				if ((fields & ReplayState::FIELD_REMOVED) != 0) {
					for (std::size_t i = 0; i < workingStates.size(); ++i) {
						if (workingStates[i].unitID == unitID) {
							workingStates.erase(workingStates.begin() + i);
							break;
						}
					}
					return;
				}

				for (ReplayState::UnitState& current: workingStates) {
					if (current.unitID == unitID) {
						ReplayState::CopyFields(current, state, fields);
						return;
					}
				}
				workingStates.push_back(state);
			},
			[&](const ReplayState::MatchState& match, std::uint16_t) {
				workingMatch = match;
			}
		));
		std::sort(workingStates.begin(), workingStates.end(), [](const ReplayState::UnitState& a, const ReplayState::UnitState& b) {
			return a.unitID < b.unitID;
		});
		firstRun.push_back(workingStates);
		firstMatch.push_back(workingMatch);
	}

	journal.Rewind();
	for (int frame = 0; frame < numFrames; ++frame) {
		std::vector<ReplayState::UnitState> actual;
		ReplayState::MatchState match;
		REQUIRE(journal.GetFrame(frame, actual, match));
		REQUIRE(SameFrame(actual, firstRun[frame]));
		REQUIRE(match == firstMatch[frame]);
		REQUIRE(SameFrame(actual, MakeFrame(frame)));
	}
}


TEST_CASE("ReplayState supports reconnect snapshots and arbitrary seeks")
{
	const std::vector<std::uint8_t> blob = BuildJournal().Serialize();
	ReplayState::Journal journal;
	REQUIRE(journal.Deserialize(blob.data(), blob.size()));

	const int frames[] = {0, 299, 300, 301, 777, 1200, numFrames - 1};
	for (int frame: frames) {
		std::vector<ReplayState::UnitState> actual;
		ReplayState::MatchState match;
		REQUIRE(journal.GetSnapshot(frame, actual, match));
		REQUIRE(SameFrame(actual, MakeFrame(frame)));
		REQUIRE(match == MakeMatch(frame));
	}
}


TEST_CASE("ReplayState stays exact across a forty minute match")
{
	constexpr int longFrames = 40 * 60 * 30;

	ReplayState::Journal journal;
	for (int frame = 0; frame <= longFrames; ++frame) {
		ReplayState::MatchState match;
		if (frame == longFrames) {
			match.gameOver = true;
			match.winningAllyTeams = {2, 6};
		}
		REQUIRE(journal.RecordFrame(frame, MakeLongFrame(frame), match));
	}

	const std::vector<std::uint8_t> blob = journal.Serialize();
	ReplayState::Journal decoded;
	REQUIRE(decoded.Deserialize(blob.data(), blob.size()));

	const int frames[] = {0, 300, 36000, longFrames - 1, longFrames};
	for (int frame: frames) {
		std::vector<ReplayState::UnitState> states;
		ReplayState::MatchState match;
		REQUIRE(decoded.GetFrame(frame, states, match));
		REQUIRE(SameFrame(states, MakeLongFrame(frame)));
	}

	ReplayState::MatchState match;
	REQUIRE(decoded.GetFinalMatch(match));
	REQUIRE(match.gameOver);
	REQUIRE(match.winningAllyTeams == std::vector<std::uint8_t>({2, 6}));
}


TEST_CASE("ReplayState keeps authoritative match result")
{
	ReplayState::Journal journal = BuildJournal();
	ReplayState::MatchState existing;
	REQUIRE(journal.GetFinalMatch(existing));
	REQUIRE(existing == MakeMatch(numFrames - 1));

	ReplayState::MatchState match;
	match.gameOver = true;
	match.winningAllyTeams = {1, 4, 7};
	REQUIRE(journal.RecordMatch(numFrames - 1, match));

	ReplayState::MatchState stored;
	REQUIRE(journal.GetFinalMatch(stored));
	REQUIRE(stored == match);

	const std::vector<std::uint8_t> blob = journal.Serialize();
	ReplayState::Journal decoded;
	REQUIRE(decoded.Deserialize(blob.data(), blob.size()));
	REQUIRE(decoded.GetFinalMatch(stored));
	REQUIRE(stored == match);

	std::vector<ReplayState::UnitState> actual;
	REQUIRE(decoded.GetFrame(numFrames - 1, actual, stored));
	REQUIRE(stored == match);
}


TEST_CASE("ReplayState ten sessions do not accumulate state")
{
	std::vector<std::uint8_t> firstBlob;

	for (int session = 0; session < 10; ++session) {
		ReplayState::Journal journal;
		for (int frame = 0; frame < 300; ++frame)
			journal.RecordFrame(frame, MakeFrame(frame), MakeMatch(frame));

		std::vector<ReplayState::UnitState> states;
		ReplayState::MatchState match;
		REQUIRE(journal.GetFrame(299, states, match));
		REQUIRE(SameFrame(states, MakeFrame(299)));

		if (session == 0)
			firstBlob = journal.Serialize();
		if (session == 1)
			REQUIRE(journal.Serialize() == firstBlob);

		journal.Reset();
		REQUIRE(journal.Empty());
		REQUIRE_FALSE(journal.GetFrame(0, states, match));
	}
}


TEST_CASE("ReplayState rejects malformed journals")
{
	ReplayState::Journal journal = BuildJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();

	REQUIRE_FALSE(journal.Deserialize(nullptr, 0));

	std::vector<std::uint8_t> badMagic = blob;
	badMagic[0] ^= 0xFF;
	REQUIRE_FALSE(journal.Deserialize(badMagic.data(), badMagic.size()));

	std::vector<std::uint8_t> truncated(blob.begin(), blob.begin() + blob.size() / 2);
	REQUIRE_FALSE(journal.Deserialize(truncated.data(), truncated.size()));

	std::vector<std::uint8_t> trailing = blob;
	trailing.push_back(0);
	REQUIRE_FALSE(journal.Deserialize(trailing.data(), trailing.size()));
}


TEST_CASE("ReplayState footer round-trips")
{
	std::uint8_t footer[ReplayState::Journal::FOOTER_SIZE] = {};
	ReplayState::Journal::EncodeFooter(0x0123456789ABCDEFull, 0xFEDCBA9876543210ull, footer);

	std::uint64_t offset = 0;
	std::uint64_t size = 0;
	REQUIRE(ReplayState::Journal::DecodeFooter(footer, sizeof(footer), offset, size));
	REQUIRE(offset == 0x0123456789ABCDEFull);
	REQUIRE(size == 0xFEDCBA9876543210ull);

	footer[0] ^= 0xFF;
	REQUIRE_FALSE(ReplayState::Journal::DecodeFooter(footer, sizeof(footer), offset, size));
}
