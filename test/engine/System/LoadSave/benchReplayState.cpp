#include "System/LoadSave/ReplayState.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr int numUnits = 1024;
constexpr int numFrames = 3000;
constexpr int simIterations = 64;
constexpr int numRounds = 15;

struct Unit {
	float pos[3] = {0.0f, 0.0f, 0.0f};
	float speed[4] = {0.25f, 0.0f, 0.5f, 0.0f};
	float frontDir[3] = {1.0f, 0.0f, 0.0f};
	float upDir[3] = {0.0f, 1.0f, 0.0f};
	float rightDir[3] = {0.0f, 0.0f, -1.0f};
	float prevPos[3] = {0.0f, 0.0f, 0.0f};
	std::int16_t heading = 0;
	std::int16_t buildFacing = 0;
};

std::uint64_t Hash(std::uint64_t hash, const void* data, std::size_t size)
{
	const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
	for (std::size_t i = 0; i < size; ++i) {
		hash ^= bytes[i];
		hash *= 1099511628211ull;
	}
	return hash;
}

void SimulateUnit(Unit& unit, int frame, int index)
{
	const float scale = 0.0001f * static_cast<float>((frame + index) % 97 + 1);
	for (int i = 0; i < simIterations; ++i) {
		unit.prevPos[0] = unit.pos[0];
		unit.prevPos[1] = unit.pos[1];
		unit.prevPos[2] = unit.pos[2];
		unit.pos[0] += unit.speed[0] * scale;
		unit.pos[2] += unit.speed[2] * scale;
		unit.speed[0] += (unit.frontDir[0] - unit.speed[0]) * scale;
		unit.speed[2] += (unit.frontDir[2] - unit.speed[2]) * scale;
		unit.heading = static_cast<std::int16_t>(unit.heading + ((i + index) & 0x3));
	}
}

std::uint64_t HashUnits(const std::vector<Unit>& units)
{
	std::uint64_t hash = 1469598103934665603ull;
	for (const Unit& unit: units) {
		hash = Hash(hash, unit.pos, sizeof(unit.pos));
		hash = Hash(hash, unit.speed, sizeof(unit.speed));
		hash = Hash(hash, &unit.heading, sizeof(unit.heading));
	}
	return hash;
}

std::uint64_t RunBaseline(ReplayState::Journal&)
{
	std::vector<Unit> units(numUnits);
	std::uint64_t hash = 1469598103934665603ull;

	for (int frame = 0; frame < numFrames; ++frame) {
		for (int i = 0; i < numUnits; ++i)
			SimulateUnit(units[i], frame, i);
		hash ^= HashUnits(units);
	}

	return hash;
}

std::uint64_t RunJournal(ReplayState::Journal& journal)
{
	std::vector<Unit> units(numUnits);
	std::uint64_t hash = 1469598103934665603ull;

	for (int frame = 0; frame < numFrames; ++frame) {
		for (int i = 0; i < numUnits; ++i)
			SimulateUnit(units[i], frame, i);

		journal.VisitFrame(frame, [&units](const ReplayState::UnitState& state) {
			if (state.unitID >= units.size())
				return;

			Unit& unit = units[state.unitID];
			for (int axis = 0; axis < 3; ++axis) {
				unit.pos[axis] = state.pos[axis];
				unit.frontDir[axis] = state.frontDir[axis];
				unit.upDir[axis] = state.upDir[axis];
				unit.rightDir[axis] = state.rightDir[axis];
			}
			for (int axis = 0; axis < 4; ++axis)
				unit.speed[axis] = state.speed[axis];
			unit.heading = state.heading;
			unit.buildFacing = state.buildFacing;
		});

		journal.VisitFrame(frame, [&units](const ReplayState::UnitState& state) {
			if (state.unitID >= units.size())
				return;

			Unit& unit = units[state.unitID];
			if (
				ReplayState::BitsEqual(unit.pos[0], state.pos[0]) &&
				ReplayState::BitsEqual(unit.pos[1], state.pos[1]) &&
				ReplayState::BitsEqual(unit.pos[2], state.pos[2])
			) {
				return;
			}

			for (int axis = 0; axis < 3; ++axis) {
				unit.pos[axis] = state.pos[axis];
			}
		});

		hash ^= HashUnits(units);
	}

	return hash;
}

ReplayState::Journal MakeJournal()
{
	ReplayState::Journal journal;
	std::vector<ReplayState::UnitState> states(numUnits);
	std::vector<Unit> units(numUnits);

	for (int frame = 0; frame < numFrames; ++frame) {
		for (int i = 0; i < numUnits; ++i) {
			SimulateUnit(units[i], frame, i);

			ReplayState::UnitState& state = states[i];
			state.unitID = i;
			for (int axis = 0; axis < 3; ++axis) {
				state.pos[axis] = units[i].pos[axis];
				state.frontDir[axis] = units[i].frontDir[axis];
				state.upDir[axis] = units[i].upDir[axis];
				state.rightDir[axis] = units[i].rightDir[axis];
			}
			for (int axis = 0; axis < 4; ++axis)
				state.speed[axis] = units[i].speed[axis];
			state.heading = units[i].heading;
			state.buildFacing = units[i].buildFacing;
		}

		journal.RecordFrame(frame, states);
	}

	return journal;
}

double TimeRun(bool journaled, ReplayState::Journal& journal)
{
	const auto begin = std::chrono::steady_clock::now();
	const std::uint64_t result = journaled ? RunJournal(journal) : RunBaseline(journal);
	const auto end = std::chrono::steady_clock::now();

	if (result == 0)
		std::fprintf(stderr, "unexpected zero hash\n");

	return std::chrono::duration<double>(end - begin).count();
}

}


int main()
{
	ReplayState::Journal journal = MakeJournal();
	const std::vector<std::uint8_t> blob = journal.Serialize();

	ReplayState::Journal decoded;
	if (!decoded.Deserialize(blob.data(), blob.size())) {
		std::fprintf(stderr, "failed to decode replay journal\n");
		return 1;
	}

	(void) TimeRun(false, decoded);
	(void) TimeRun(true, decoded);

	std::vector<double> ratios;
	ratios.reserve(numRounds);

	for (int round = 0; round < numRounds; ++round) {
		decoded.Rewind();
		const double baseline = TimeRun(false, decoded);
		decoded.Rewind();
		const double journaled = TimeRun(true, decoded);
		ratios.push_back(journaled / baseline);
	}

	std::sort(ratios.begin(), ratios.end());
	const double median = ratios[ratios.size() / 2];

	std::printf("baseline_units=%d frames=%d rounds=%d median_ratio=%.6f pass=%s\n",
		numUnits, numFrames, numRounds, median, (median <= 1.10) ? "true" : "false");

	return (median <= 1.10) ? 0 : 2;
}
