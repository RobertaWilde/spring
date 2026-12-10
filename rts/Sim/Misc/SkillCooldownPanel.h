#ifndef SKILL_COOLDOWN_PANEL_H
#define SKILL_COOLDOWN_PANEL_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace SkillCooldown {

inline constexpr int kDefaultFramesPerSecond = 30;
inline constexpr int kMaxFramesPerSecond = 1000;

enum class Endpoint : std::uint8_t {
	Player = 0,
	Spectator = 1
};

struct CooldownState {
	std::uint32_t unitId = 0;
	std::uint32_t skillId = 0;
	int startFrame = 0;
	int currentFrame = 0;
	int readyFrame = 0;
};

struct CooldownSnapshot {
	std::uint32_t unitId = 0;
	std::uint32_t skillId = 0;
	int startFrame = 0;
	int currentFrame = 0;
	int readyFrame = 0;
	int spanFrames = 1;
	int remainingFrames = 0;
	double remainingSeconds = 0.0;
	double elapsedRatio = 0.0;
	int completionPercent = 0;
	bool ready = true;
};

struct CooldownKey {
	std::uint32_t unitId = 0;
	std::uint32_t skillId = 0;

	bool operator==(const CooldownKey& other) const {
		return (unitId == other.unitId && skillId == other.skillId);
	}
};

struct CooldownKeyHash {
	std::size_t operator()(const CooldownKey& key) const noexcept {
		std::uint64_t value = (static_cast<std::uint64_t>(key.unitId) << 32) | key.skillId;
		value ^= value >> 33;
		value *= 0xff51afd7ed558ccdULL;
		value ^= value >> 33;
		value *= 0xc4ceb9fe1a85ec53ULL;
		value ^= value >> 33;
		return static_cast<std::size_t>(value);
	}
};

struct CooldownMismatch {
	std::uint32_t unitId = 0;
	std::uint32_t skillId = 0;
	int playerRemainingFrames = 0;
	int spectatorRemainingFrames = 0;
	double playerRemainingSeconds = 0.0;
	double spectatorRemainingSeconds = 0.0;
	std::string reason;
};

struct CooldownConsistencyReport {
	bool consistent = true;
	std::uint64_t frame = 0;
	std::vector<CooldownMismatch> mismatches;

	std::string ToString() const;
};

inline int NormalizeFramesPerSecond(int framesPerSecond) {
	if (framesPerSecond <= 0) {
		return kDefaultFramesPerSecond;
	}
	return std::min(framesPerSecond, kMaxFramesPerSecond);
}

inline int FrameDifferenceClamped(int laterFrame, int earlierFrame) {
	const std::int64_t difference = static_cast<std::int64_t>(laterFrame) - earlierFrame;
	if (difference <= 0) {
		return 0;
	}
	return static_cast<int>(std::min<std::int64_t>(difference, std::numeric_limits<int>::max()));
}

inline CooldownSnapshot ProjectCooldown(
	const CooldownState& state,
	int framesPerSecond = kDefaultFramesPerSecond
) {
	const int fps = NormalizeFramesPerSecond(framesPerSecond);
	const int remainingFrames = FrameDifferenceClamped(state.readyFrame, state.currentFrame);
	const int spanFrames = std::max(1, FrameDifferenceClamped(state.readyFrame, state.startFrame));
	const int elapsedFrames = std::clamp(
		FrameDifferenceClamped(state.currentFrame, state.startFrame),
		0,
		spanFrames
	);

	CooldownSnapshot snapshot;
	snapshot.unitId = state.unitId;
	snapshot.skillId = state.skillId;
	snapshot.startFrame = state.startFrame;
	snapshot.currentFrame = state.currentFrame;
	snapshot.readyFrame = state.readyFrame;
	snapshot.spanFrames = spanFrames;
	snapshot.remainingFrames = remainingFrames;
	snapshot.remainingSeconds = static_cast<double>(remainingFrames) / static_cast<double>(fps);
	snapshot.elapsedRatio = static_cast<double>(elapsedFrames) / static_cast<double>(spanFrames);
	snapshot.completionPercent = std::clamp(
		static_cast<int>(std::round(snapshot.elapsedRatio * 100.0)),
		0,
		100
	);
	snapshot.ready = (remainingFrames == 0);
	return snapshot;
}

inline void ProjectCooldownBatch(
	const std::vector<CooldownState>& states,
	std::vector<CooldownSnapshot>& output,
	int framesPerSecond = kDefaultFramesPerSecond
) {
	output.clear();
	output.reserve(states.size());
	for (const CooldownState& state : states) {
		output.push_back(ProjectCooldown(state, framesPerSecond));
	}
}

inline std::vector<CooldownSnapshot> RefreshPlayerPanel(
	const std::vector<CooldownState>& states,
	int framesPerSecond = kDefaultFramesPerSecond
) {
	std::vector<CooldownSnapshot> output;
	ProjectCooldownBatch(states, output, framesPerSecond);
	return output;
}

inline const CooldownSnapshot* FindCooldownSnapshot(
	const std::vector<CooldownSnapshot>& snapshots,
	std::uint32_t unitId,
	std::uint32_t skillId
) {
	for (const CooldownSnapshot& snapshot : snapshots) {
		if (snapshot.unitId == unitId && snapshot.skillId == skillId) {
			return &snapshot;
		}
	}
	return nullptr;
}

inline CooldownConsistencyReport CompareCooldownPanels(
	const std::vector<CooldownSnapshot>& playerPanel,
	const std::vector<CooldownSnapshot>& spectatorPanel,
	std::uint64_t frame = 0
) {
	CooldownConsistencyReport report;
	report.frame = frame;

	std::unordered_map<CooldownKey, const CooldownSnapshot*, CooldownKeyHash> spectatorById;
	spectatorById.reserve(spectatorPanel.size() * 2 + 1);
	for (const CooldownSnapshot& snapshot : spectatorPanel) {
		spectatorById.emplace(CooldownKey{snapshot.unitId, snapshot.skillId}, &snapshot);
	}

	for (const CooldownSnapshot& playerSnapshot : playerPanel) {
		const CooldownKey key{playerSnapshot.unitId, playerSnapshot.skillId};
		const auto spectatorIt = spectatorById.find(key);

		if (spectatorIt == spectatorById.end()) {
			report.consistent = false;
			report.mismatches.push_back(CooldownMismatch{
				playerSnapshot.unitId,
				playerSnapshot.skillId,
				playerSnapshot.remainingFrames,
				0,
				playerSnapshot.remainingSeconds,
				0.0,
				"missing_spectator_snapshot"
			});
			continue;
		}

		const CooldownSnapshot& spectatorSnapshot = *spectatorIt->second;
		if (playerSnapshot.remainingFrames != spectatorSnapshot.remainingFrames ||
			playerSnapshot.remainingSeconds != spectatorSnapshot.remainingSeconds ||
			playerSnapshot.ready != spectatorSnapshot.ready) {
			report.consistent = false;
			std::string reason = "remaining_seconds_mismatch";
			if (playerSnapshot.remainingFrames != spectatorSnapshot.remainingFrames) {
				reason = "remaining_frames_mismatch";
			} else if (playerSnapshot.ready != spectatorSnapshot.ready) {
				reason = "ready_state_mismatch";
			}

			report.mismatches.push_back(CooldownMismatch{
				playerSnapshot.unitId,
				playerSnapshot.skillId,
				playerSnapshot.remainingFrames,
				spectatorSnapshot.remainingFrames,
				playerSnapshot.remainingSeconds,
				spectatorSnapshot.remainingSeconds,
				reason
			});
		}
	}

	std::unordered_map<CooldownKey, const CooldownSnapshot*, CooldownKeyHash> playerById;
	playerById.reserve(playerPanel.size() * 2 + 1);
	for (const CooldownSnapshot& snapshot : playerPanel) {
		playerById.emplace(CooldownKey{snapshot.unitId, snapshot.skillId}, &snapshot);
	}

	for (const CooldownSnapshot& spectatorSnapshot : spectatorPanel) {
		const CooldownKey key{spectatorSnapshot.unitId, spectatorSnapshot.skillId};
		if (playerById.find(key) == playerById.end()) {
			report.consistent = false;
			report.mismatches.push_back(CooldownMismatch{
				spectatorSnapshot.unitId,
				spectatorSnapshot.skillId,
				0,
				spectatorSnapshot.remainingFrames,
				0.0,
				spectatorSnapshot.remainingSeconds,
				"missing_player_snapshot"
			});
		}
	}

	return report;
}

inline std::string CooldownConsistencyReport::ToString() const {
	if (consistent) {
		return "cooldown panels are consistent";
	}

	std::string result = "cooldown panel mismatches:";
	for (const CooldownMismatch& mismatch : mismatches) {
		result += "\nunit=" + std::to_string(mismatch.unitId);
		result += " skill=" + std::to_string(mismatch.skillId);
		result += " playerRemaining=" + std::to_string(mismatch.playerRemainingFrames);
		result += " spectatorRemaining=" + std::to_string(mismatch.spectatorRemainingFrames);
		result += " reason=" + mismatch.reason;
	}
	return result;
}

class CooldownPanelSession {
public:
	CooldownPanelSession(
		std::string sessionId,
		Endpoint endpoint = Endpoint::Spectator,
		int framesPerSecond = kDefaultFramesPerSecond
	):
		sessionId_(std::move(sessionId)),
		endpoint_(endpoint),
		framesPerSecond_(NormalizeFramesPerSecond(framesPerSecond))
	{}

	const std::string& SessionId() const noexcept { return sessionId_; }
	Endpoint GetEndpoint() const noexcept { return endpoint_; }
	int FramesPerSecond() const noexcept { return framesPerSecond_; }
	std::uint64_t RefreshCount() const noexcept { return refreshCount_; }
	std::size_t Size() const noexcept { return snapshots_.size(); }
	const std::vector<CooldownSnapshot>& Snapshots() const noexcept { return snapshots_; }

	const std::vector<CooldownSnapshot>& Refresh(const std::vector<CooldownState>& states) {
		ProjectCooldownBatch(states, snapshots_, framesPerSecond_);
		++refreshCount_;
		return snapshots_;
	}

	const CooldownSnapshot* Find(std::uint32_t unitId, std::uint32_t skillId) const {
		return FindCooldownSnapshot(snapshots_, unitId, skillId);
	}

	void Clear() {
		snapshots_.clear();
	}

private:
	std::string sessionId_;
	Endpoint endpoint_;
	int framesPerSecond_;
	std::vector<CooldownSnapshot> snapshots_;
	std::uint64_t refreshCount_ = 0;
};

class CooldownSessionRegistry {
public:
	CooldownPanelSession* OpenSession(
		const std::string& sessionId,
		Endpoint endpoint = Endpoint::Spectator,
		int framesPerSecond = kDefaultFramesPerSecond
	) {
		std::lock_guard<std::mutex> lock(mutex_);
		const auto existing = sessions_.find(sessionId);
		if (existing != sessions_.end()) {
			return existing->second.get();
		}

		auto session = std::make_unique<CooldownPanelSession>(sessionId, endpoint, framesPerSecond);
		CooldownPanelSession* pointer = session.get();
		sessions_.emplace(sessionId, std::move(session));
		return pointer;
	}

	CooldownPanelSession* GetSession(const std::string& sessionId) {
		std::lock_guard<std::mutex> lock(mutex_);
		const auto it = sessions_.find(sessionId);
		return (it == sessions_.end()) ? nullptr : it->second.get();
	}

	bool CloseSession(const std::string& sessionId) {
		std::lock_guard<std::mutex> lock(mutex_);
		return sessions_.erase(sessionId) > 0;
	}

	void CloseAll() {
		std::lock_guard<std::mutex> lock(mutex_);
		sessions_.clear();
	}

	std::size_t SessionCount() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return sessions_.size();
	}

private:
	mutable std::mutex mutex_;
	std::unordered_map<std::string, std::unique_ptr<CooldownPanelSession>> sessions_;
};

} // namespace SkillCooldown

#endif
