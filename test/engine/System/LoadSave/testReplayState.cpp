#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

#include "System/LoadSave/ReplayState.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace {

constexpr int numUnits = 32;
constexpr int numFrames = 240;

bool IsActive(int unitIndex, int frameNum)
{
	if (unitIndex == 5 && frameNum >= 160)
		return false;
	if (unitIndex % 7 == 0 && frameNum < 40)
		return false;
	if (unitIndex == 9 && frameNum < 80)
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
	state.speed[3] = std::sqrt(0.75f * 0.75f + 0.25f * 0.25f + 1.5f * 1.5f);
	state.frontDir[0] = 1.0f;
	state.frontDir[1] = 0.0f;
	state.frontDir[2] = 0.0f;
	state.upDir[0] = 0.0f;
	state.upDir[1] = 1.0f;
	state.upDir[2] = 0.0f;
	state.rightDir[0] = 0.0f;
	state.rightDir[1] = 0.0f;
	state.rightDir[2] = -1.0f;
	state.heading = static_cast<std::int16_t>((unitIndex * 101 + frameNum * 3) & 0x7FFF);
	state.buildFacing = static_cast<std::int16_t>((unitIndex + frameNum) & 0x3);
	return state;
}

std::vector<ReplayState::UnitState> MakeFrame(int frameNum)
{
	std::vector<ReplayState::UnitState> states;
	for (int i = 0; i < numUnits; ++i) {
		if (IsActive(i, frameNum))
			states.push_back(MakeState(i, frameNum));
	}
	return states;
}

bool SameState(const ReplayState::UnitState& a, const ReplayState::UnitState& b)
{
	if (a.unitID != b.unitID || a.heading != b.heading || a.buildFacing != b.buildFacing)
		return false;
	if (!ReplayState::Equal(a.pos, b.pos, 3))
		return false;
	if (!ReplayState::Equal(a.speed, b.speed, 4))
		return false;
	if (!ReplayState::Equal(a.frontDir, b.frontDir, 3))
		return false;
	if (!ReplayState::Equal(a.upDir, b.upDir, 3))
		return false;
	return ReplayState::Equal(a.rightDir, b.rightDir, 3);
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

ReplayState::Journal MakeJournal()
{
	ReplayState::Journal journal;
	for (int frame = 0; frame < numFrames; ++frame)
		journal.RecordFrame(frame, MakeFrame(frame));
	return journal;
}

}


TEST_CASE("ReplayState records every frame exactly")
{
	ReplayState::Journal journal = MakeJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();
	REQUIRE(blob == journal.Serialize());

	ReplayState::Journal decoded;
	REQUIRE(decoded.Deserialize(blob.data(), blob.size()));
	decoded.Rewind();

	for (int frame = 0; frame < numFrames; ++frame) {
		std::vector<ReplayState::UnitState> actual;
		REQUIRE(decoded.GetFrame(frame, actual));
		REQUIRE(SameFrame(actual, MakeFrame(frame)));

		std::uint64_t recordedDigest = 0;
		REQUIRE(decoded.GetFrameDigest(frame, recordedDigest));
		REQUIRE(recordedDigest == ReplayState::Journal::ComputeDigest(frame, actual));
	}
}


TEST_CASE("ReplayState repeats identically after rewind")
{
	ReplayState::Journal journal = MakeJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();

	ReplayState::Journal first;
	ReplayState::Journal second;
	REQUIRE(first.Deserialize(blob.data(), blob.size()));
	REQUIRE(second.Deserialize(blob.data(), blob.size()));

	std::vector<std::vector<ReplayState::UnitState>> firstRun;
	std::vector<std::vector<ReplayState::UnitState>> secondRun;

	for (int frame = 0; frame < numFrames; ++frame) {
		std::vector<ReplayState::UnitState> states;
		REQUIRE(first.GetFrame(frame, states));
		firstRun.push_back(std::move(states));
	}

	first.Rewind();

	for (int frame = 0; frame < numFrames; ++frame) {
		std::vector<ReplayState::UnitState> states;
		REQUIRE(first.GetFrame(frame, states));
		secondRun.push_back(std::move(states));
	}

	for (int frame = 0; frame < numFrames; ++frame) {
		std::vector<ReplayState::UnitState> states;
		REQUIRE(second.GetFrame(frame, states));
		REQUIRE(SameFrame(states, firstRun[frame]));
		REQUIRE(SameFrame(states, secondRun[frame]));
		REQUIRE(SameFrame(states, MakeFrame(frame)));
	}
}


TEST_CASE("ReplayState supports deterministic seeking")
{
	ReplayState::Journal journal = MakeJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();
	ReplayState::Journal decoded;
	REQUIRE(decoded.Deserialize(blob.data(), blob.size()));

	const int frames[] = {200, 50, 239, 160, 0, 120, 300};
	for (int frame: frames) {
		std::vector<ReplayState::UnitState> states;
		const bool haveFrame = decoded.GetFrame(frame, states);
		REQUIRE(haveFrame == (frame >= 0 && frame < numFrames));
		if (haveFrame)
			REQUIRE(SameFrame(states, MakeFrame(frame)));
	}
}


TEST_CASE("ReplayState rejects malformed data")
{
	ReplayState::Journal journal = MakeJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();

	REQUIRE_FALSE(journal.Deserialize(nullptr, 0));

	std::vector<std::uint8_t> badMagic = blob;
	badMagic[0] ^= 0xFF;
	REQUIRE_FALSE(journal.Deserialize(badMagic.data(), badMagic.size()));

	std::vector<std::uint8_t> truncated(blob.begin(), blob.begin() + blob.size() / 2);
	REQUIRE_FALSE(journal.Deserialize(truncated.data(), truncated.size()));

	std::vector<std::uint8_t> badMask = blob;
	constexpr std::size_t firstChangeOffset = 4 + 4 + 4 + 4 + 4 + 8 + 1 + 4;
	badMask[firstChangeOffset + 4] = 0x00;
	badMask[firstChangeOffset + 5] = 0x40;
	REQUIRE_FALSE(journal.Deserialize(badMask.data(), badMask.size()));
}


TEST_CASE("ReplayState handles empty journals")
{
	ReplayState::Journal journal;
	const std::vector<std::uint8_t> blob = journal.Serialize();
	REQUIRE_FALSE(blob.empty());

	ReplayState::Journal decoded;
	REQUIRE(decoded.Deserialize(blob.data(), blob.size()));
	REQUIRE(decoded.Empty());

	std::vector<ReplayState::UnitState> states;
	REQUIRE_FALSE(decoded.GetFrame(0, states));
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
