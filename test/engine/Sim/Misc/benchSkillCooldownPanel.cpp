#include "Sim/Misc/SkillCooldownPanel.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace SkillCooldown;

namespace {

double Median(std::vector<double> samples) {
	std::sort(samples.begin(), samples.end());
	return samples[samples.size() / 2];
}

} // namespace

int main()
{
	constexpr int unitCount = 128;
	constexpr int skillCount = 8;
	constexpr int stateCount = unitCount * skillCount;
	constexpr int warmupRounds = 5;
	constexpr int measurementRounds = 21;
	constexpr int batchesPerRound = 512;

	std::vector<CooldownState> states;
	states.reserve(stateCount);
	for (int unit = 0; unit < unitCount; ++unit) {
		for (int skill = 0; skill < skillCount; ++skill) {
			CooldownState state;
			state.unitId = static_cast<std::uint32_t>(unit + 1);
			state.skillId = static_cast<std::uint32_t>(skill + 1);
			state.startFrame = 0;
			state.currentFrame = 100;
			state.readyFrame = 1000 + unit * skillCount + skill;
			states.push_back(state);
		}
	}

	CooldownPanelSession playerPanel("player-refresh", Endpoint::Player);
	CooldownPanelSession spectatorPanel("spectator-refresh", Endpoint::Spectator);

	for (int warmup = 0; warmup < warmupRounds; ++warmup) {
		for (int batch = 0; batch < batchesPerRound; ++batch) {
			spectatorPanel.Refresh(states);
			playerPanel.Refresh(states);
		}
	}

	std::vector<double> playerSamples;
	std::vector<double> spectatorSamples;
	std::vector<double> pairedRatios;
	playerSamples.reserve(measurementRounds);
	spectatorSamples.reserve(measurementRounds);
	pairedRatios.reserve(measurementRounds);

	std::uint64_t checksum = 0;
	using Clock = std::chrono::steady_clock;

	for (int round = 0; round < measurementRounds; ++round) {
		Clock::time_point start = Clock::now();
		for (int batch = 0; batch < batchesPerRound; ++batch) {
			playerPanel.Refresh(states);
		}
		Clock::time_point finish = Clock::now();
		const double playerNsPerBatch =
			std::chrono::duration<double, std::nano>(finish - start).count() / batchesPerRound;
		playerSamples.push_back(playerNsPerBatch);
		checksum += static_cast<std::uint64_t>(playerPanel.Snapshots().front().remainingFrames);

		start = Clock::now();
		for (int batch = 0; batch < batchesPerRound; ++batch) {
			spectatorPanel.Refresh(states);
		}
		finish = Clock::now();
		const double spectatorNsPerBatch =
			std::chrono::duration<double, std::nano>(finish - start).count() / batchesPerRound;
		spectatorSamples.push_back(spectatorNsPerBatch);
		pairedRatios.push_back(spectatorNsPerBatch / playerNsPerBatch);
		checksum += static_cast<std::uint64_t>(spectatorPanel.Snapshots().front().remainingFrames);
	}

	const double playerMedianNs = Median(playerSamples);
	const double spectatorMedianNs = Median(spectatorSamples);
	const double ratio = Median(pairedRatios);
	const bool passed = (ratio <= 1.10);

	std::printf(
		"SKILL_COOLDOWN_BENCH states=%d batches=%d player_median_ns_per_batch=%.3f "
		"spectator_median_ns_per_batch=%.3f paired_ratio=%.6f gate=1.10 checksum=%llu pass=%s\n",
		stateCount,
		batchesPerRound,
		playerMedianNs,
		spectatorMedianNs,
		ratio,
		static_cast<unsigned long long>(checksum),
		passed ? "true" : "false"
	);

	return passed ? 0 : 1;
}
