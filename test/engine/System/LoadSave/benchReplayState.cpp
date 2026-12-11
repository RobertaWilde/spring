#include "System/LoadSave/ReplayState.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

constexpr std::uint32_t numUnits = 200;
constexpr std::uint32_t numFrames = 3000;
constexpr double frameBudgetMs = 8.0;

using Clock = std::chrono::steady_clock;

}


int main()
{
	std::vector<ReplayState::UnitState> states(numUnits);
	std::vector<double> frameTimes;
	frameTimes.reserve(numFrames);

	ReplayState::Journal journal;
	std::uint64_t checksum = 0;
	std::uint32_t visited = 0;

	for (std::uint32_t frame = 0; frame < numFrames; ++frame) {
		for (std::uint32_t i = 0; i < numUnits; ++i) {
			ReplayState::UnitState& state = states[i];
			state.unitID = 1000 + i;
			state.pos[0] = float(frame) * 0.25f + float(i) * 0.125f;
			state.pos[1] = float(frame + i) * 0.5f;
			state.pos[2] = float(frame * 2 + i) * 0.75f;
			state.speed[0] = 0.5f;
			state.speed[1] = -0.25f;
			state.speed[2] = 1.0f;
			state.health = std::max(0.0f, 1000.0f - float(frame) * 0.1f);
			state.maxHealth = 1000.0f;
			state.alive = 1;
		}

		ReplayState::MatchState match;
		match.gameOver = (frame + 1 == numFrames);
		if (match.gameOver)
			match.winningAllyTeams = {0, 2};

		const auto start = Clock::now();
		if (!journal.RecordFrame(static_cast<std::int32_t>(frame), states, match)) {
			std::fprintf(stderr, "record failed at frame %u\n", frame);
			return 1;
		}

		journal.VisitFrame(
			static_cast<std::int32_t>(frame),
			[&checksum](std::uint32_t unitID, std::uint16_t fields, const ReplayState::UnitState& state) {
				checksum += unitID + fields + static_cast<std::uint64_t>(state.alive);
			},
			[&checksum](const ReplayState::MatchState& match, std::uint16_t fields) {
				checksum += fields + static_cast<std::uint64_t>(match.gameOver);
			}
		);
		++visited;

		const auto end = Clock::now();
		frameTimes.push_back(std::chrono::duration<double, std::milli>(end - start).count());
	}

	std::sort(frameTimes.begin(), frameTimes.end());
	const double median = frameTimes[frameTimes.size() / 2];
	const double worst = frameTimes.back();
	double total = 0.0;
	for (double time: frameTimes)
		total += time;

	std::printf(
		"units=%u frames=%u visited=%u median=%.4fms p95=%.4fms max=%.4fms avg=%.4fms checksum=%llu\n",
		numUnits, numFrames, visited,
		median,
		frameTimes[static_cast<std::size_t>(frameTimes.size() * 0.95f)],
		worst,
		total / frameTimes.size(),
		static_cast<unsigned long long>(checksum)
	);

	return (worst <= frameBudgetMs) ? 0 : 1;
}
