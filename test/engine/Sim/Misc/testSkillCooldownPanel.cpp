#include "Sim/Misc/SkillCooldownPanel.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

using namespace SkillCooldown;

namespace {

CooldownState MakeState(
	std::uint32_t unitId,
	std::uint32_t skillId,
	int startFrame,
	int currentFrame,
	int readyFrame
) {
	CooldownState state;
	state.unitId = unitId;
	state.skillId = skillId;
	state.startFrame = startFrame;
	state.currentFrame = currentFrame;
	state.readyFrame = readyFrame;
	return state;
}

void RequireSameSnapshot(const CooldownSnapshot& player, const CooldownSnapshot& spectator) {
	REQUIRE(player.unitId == spectator.unitId);
	REQUIRE(player.skillId == spectator.skillId);
	REQUIRE(player.startFrame == spectator.startFrame);
	REQUIRE(player.currentFrame == spectator.currentFrame);
	REQUIRE(player.readyFrame == spectator.readyFrame);
	REQUIRE(player.spanFrames == spectator.spanFrames);
	REQUIRE(player.remainingFrames == spectator.remainingFrames);
	REQUIRE(player.remainingSeconds == spectator.remainingSeconds);
	REQUIRE(player.elapsedRatio == spectator.elapsedRatio);
	REQUIRE(player.completionPercent == spectator.completionPercent);
	REQUIRE(player.ready == spectator.ready);
}

double MedianNanosecondsPerBatch(std::vector<double>& samples) {
	std::sort(samples.begin(), samples.end());
	return samples[samples.size() / 2];
}

} // namespace

TEST_CASE("player and spectator projections use the same frame deadline")
{
	const struct TimelineCase {
		int currentFrame;
		int expectedRemaining;
		int expectedPercent;
		bool expectedReady;
	} cases[] = {
		{100, 90, 0, false},
		{101, 89, 1, false},
		{145, 45, 50, false},
		{189, 1, 99, false},
		{190, 0, 100, true},
		{191, 0, 100, true},
		{250, 0, 100, true}
	};

	for (const TimelineCase& timelineCase : cases) {
		const CooldownState state = MakeState(42, 7, 100, timelineCase.currentFrame, 190);
		const CooldownSnapshot player = ProjectCooldown(state);
		const CooldownSnapshot spectator = ProjectCooldown(state);

		CAPTURE(timelineCase.currentFrame);
		RequireSameSnapshot(player, spectator);
		CHECK(player.remainingFrames == timelineCase.expectedRemaining);
		CHECK(player.completionPercent == timelineCase.expectedPercent);
		CHECK(player.ready == timelineCase.expectedReady);
		CHECK(player.remainingSeconds == static_cast<double>(timelineCase.expectedRemaining) / 30.0);
	}

	std::vector<CooldownState> states = {
		MakeState(1, 1, 0, 12, 90),
		MakeState(1, 2, 0, 12, 45),
		MakeState(2, 1, 20, 30, 31)
	};

	const std::vector<CooldownSnapshot> playerPanel = RefreshPlayerPanel(states);
	CooldownPanelSession spectatorSession("match-80344", Endpoint::Spectator);
	const std::vector<CooldownSnapshot> spectatorPanel = spectatorSession.Refresh(states);

	REQUIRE(playerPanel.size() == states.size());
	REQUIRE(spectatorPanel.size() == states.size());
	for (std::size_t i = 0; i < states.size(); ++i) {
		RequireSameSnapshot(playerPanel[i], spectatorPanel[i]);
	}

	const CooldownConsistencyReport report = CompareCooldownPanels(playerPanel, spectatorPanel, 30);
	CHECK(report.consistent);
	CHECK(report.mismatches.empty());
	CHECK(report.ToString().find("consistent") != std::string::npos);
}

TEST_CASE("repeated reads at one frame do not advance the cooldown")
{
	CooldownState state = MakeState(9, 3, 0, 40, 120);

	for (int read = 0; read < 1000; ++read) {
		const CooldownSnapshot first = ProjectCooldown(state);
		const CooldownSnapshot second = ProjectCooldown(state);
		RequireSameSnapshot(first, second);
		CHECK(first.remainingFrames == 80);
		CHECK(first.completionPercent == 33);
		CHECK_FALSE(first.ready);
	}

	for (int frame = 40; frame <= 125; ++frame) {
		state.currentFrame = frame;
		const CooldownSnapshot snapshot = ProjectCooldown(state);
		CHECK(snapshot.remainingFrames == std::max(0, 120 - frame));
		CHECK(snapshot.ready == (frame >= 120));
	}
}

TEST_CASE("different matches keep their cooldown panels separate")
{
	CooldownSessionRegistry registry;

	CooldownPanelSession* matchA = registry.OpenSession("match-alpha");
	CooldownPanelSession* matchB = registry.OpenSession("match-beta");
	REQUIRE(matchA != nullptr);
	REQUIRE(matchB != nullptr);
	CHECK(matchA != matchB);
	CHECK(registry.SessionCount() == 2);

	const std::vector<CooldownState> statesA = {
		MakeState(100, 1, 0, 10, 100),
		MakeState(100, 2, 0, 10, 200)
	};
	const std::vector<CooldownState> statesB = {
		MakeState(100, 1, 0, 20, 200),
		MakeState(200, 2, 0, 20, 300)
	};

	const auto& snapshotsA = matchA->Refresh(statesA);
	const auto& snapshotsB = matchB->Refresh(statesB);

	REQUIRE(snapshotsA.size() == 2);
	REQUIRE(snapshotsB.size() == 2);
	CHECK(matchA->Find(100, 1)->remainingFrames == 90);
	CHECK(matchA->Find(100, 2)->remainingFrames == 190);
	CHECK(matchB->Find(100, 1)->remainingFrames == 180);
	CHECK(matchB->Find(200, 2)->remainingFrames == 280);

	CHECK(registry.CloseSession("match-alpha"));
	CHECK(registry.GetSession("match-alpha") == nullptr);
	CHECK(registry.GetSession("match-beta") != nullptr);
	CHECK(registry.SessionCount() == 1);
	CHECK(registry.GetSession("match-beta")->Find(200, 2)->remainingFrames == 280);

	CooldownPanelSession* reopenedA = registry.OpenSession("match-alpha");
	REQUIRE(reopenedA != nullptr);
	CHECK(reopenedA->Size() == 0);
	CHECK(reopenedA->RefreshCount() == 0);

	registry.CloseAll();
	CHECK(registry.SessionCount() == 0);
}

TEST_CASE("concurrent refreshes use distinct match sessions without cross-talk")
{
	CooldownSessionRegistry registry;
	constexpr int threadCount = 8;
	constexpr int skillCount = 256;
	constexpr int refreshCount = 64;

	std::vector<std::thread> workers;
	workers.reserve(threadCount);

	for (int thread = 0; thread < threadCount; ++thread) {
		workers.emplace_back([&registry, thread]() {
			const std::string sessionId = "concurrent-match-" + std::to_string(thread);
			CooldownPanelSession* session = registry.OpenSession(sessionId);
			if (session == nullptr) {
				return;
			}

			std::vector<CooldownState> states;
			states.reserve(skillCount);
			for (int skill = 0; skill < skillCount; ++skill) {
				states.push_back(MakeState(
					static_cast<std::uint32_t>(thread + 1),
					static_cast<std::uint32_t>(skill + 1),
					0,
					50,
					500 + skill
				));
			}

			for (int refresh = 0; refresh < refreshCount; ++refresh) {
				session->Refresh(states);
			}
		});
	}

	for (std::thread& worker : workers) {
		worker.join();
	}

	CHECK(registry.SessionCount() == threadCount);
	for (int thread = 0; thread < threadCount; ++thread) {
		const std::string sessionId = "concurrent-match-" + std::to_string(thread);
		CooldownPanelSession* session = registry.GetSession(sessionId);
		REQUIRE(session != nullptr);
		CHECK(session->RefreshCount() == refreshCount);
		REQUIRE(session->Size() == skillCount);

		for (int skill = 0; skill < skillCount; ++skill) {
			const CooldownSnapshot* snapshot = session->Find(
				static_cast<std::uint32_t>(thread + 1),
				static_cast<std::uint32_t>(skill + 1)
			);
			REQUIRE(snapshot != nullptr);
			CHECK(snapshot->remainingFrames == 450 + skill);
		}
	}
}

TEST_CASE("panel comparison reports missing and divergent snapshots")
{
	std::vector<CooldownState> playerStates = {
		MakeState(1, 1, 0, 10, 100),
		MakeState(1, 2, 0, 10, 200)
	};
	std::vector<CooldownSnapshot> playerPanel = RefreshPlayerPanel(playerStates);
	std::vector<CooldownSnapshot> spectatorPanel = RefreshPlayerPanel(playerStates);

	REQUIRE(CompareCooldownPanels(playerPanel, spectatorPanel).consistent);

	spectatorPanel[0].remainingFrames -= 5;
	spectatorPanel[0].remainingSeconds -= 5.0 / 30.0;
	spectatorPanel[0].ready = false;
	spectatorPanel.push_back(ProjectCooldown(MakeState(2, 9, 0, 1, 30)));

	const CooldownConsistencyReport report = CompareCooldownPanels(playerPanel, spectatorPanel, 11);
	CHECK_FALSE(report.consistent);
	REQUIRE(report.mismatches.size() == 2);
	CHECK(report.mismatches[0].unitId == 1);
	CHECK(report.mismatches[0].skillId == 1);
	CHECK(report.mismatches[0].playerRemainingFrames == 90);
	CHECK(report.mismatches[0].spectatorRemainingFrames == 85);
	CHECK(report.mismatches[0].reason == "remaining_frames_mismatch");
	CHECK(report.mismatches[1].reason == "missing_player_snapshot");
	CHECK(report.ToString().find("unit=1") != std::string::npos);
	CHECK(report.ToString().find("remaining_frames_mismatch") != std::string::npos);
}

TEST_CASE("spectator refresh overhead stays within 1.1 times player refresh")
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
			states.push_back(MakeState(
				static_cast<std::uint32_t>(unit + 1),
				static_cast<std::uint32_t>(skill + 1),
				0,
				100,
				1000 + unit * skillCount + skill
			));
		}
	}

	CooldownPanelSession playerPanel("player-refresh", Endpoint::Player);
	CooldownPanelSession spectatorPanel("spectator-refresh", Endpoint::Spectator);

	auto runPlayerBatch = [&]() -> const std::vector<CooldownSnapshot>& {
		return playerPanel.Refresh(states);
	};
	auto runSpectatorBatch = [&]() -> const std::vector<CooldownSnapshot>& {
		return spectatorPanel.Refresh(states);
	};

	for (int warmup = 0; warmup < warmupRounds; ++warmup) {
		for (int batch = 0; batch < batchesPerRound; ++batch) {
			runPlayerBatch();
			runSpectatorBatch();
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
			const std::vector<CooldownSnapshot>& output = runPlayerBatch();
			(void)output;
		}
		Clock::time_point finish = Clock::now();
		const double elapsedNanoseconds = std::chrono::duration<double, std::nano>(finish - start).count();
		const double playerNanosecondsPerBatch = elapsedNanoseconds / static_cast<double>(batchesPerRound);
		playerSamples.push_back(playerNanosecondsPerBatch);
		checksum += static_cast<std::uint64_t>(playerPanel.Snapshots().front().remainingFrames);
		checksum += static_cast<std::uint64_t>(playerPanel.Snapshots().back().remainingFrames);

		start = Clock::now();
		for (int batch = 0; batch < batchesPerRound; ++batch) {
			const std::vector<CooldownSnapshot>& output = runSpectatorBatch();
			(void)output;
		}
		finish = Clock::now();
		const double spectatorElapsedNanoseconds = std::chrono::duration<double, std::nano>(finish - start).count();
		const double spectatorNanosecondsPerBatch = spectatorElapsedNanoseconds / static_cast<double>(batchesPerRound);
		spectatorSamples.push_back(spectatorNanosecondsPerBatch);
		pairedRatios.push_back(spectatorNanosecondsPerBatch / playerNanosecondsPerBatch);
		checksum += static_cast<std::uint64_t>(spectatorPanel.Snapshots().front().remainingFrames);
		checksum += static_cast<std::uint64_t>(spectatorPanel.Snapshots().back().remainingFrames);
	}

	const double playerNanoseconds = MedianNanosecondsPerBatch(playerSamples);
	const double spectatorNanoseconds = MedianNanosecondsPerBatch(spectatorSamples);
	const double ratio = MedianNanosecondsPerBatch(pairedRatios);

	INFO("player median=" << playerNanoseconds << " ns/batch, spectator median=" << spectatorNanoseconds
		<< " ns/batch, paired ratio=" << ratio << ", states=" << stateCount << ", checksum=" << checksum);
	REQUIRE(checksum != 0);
	CHECK(ratio <= 1.10);
}
