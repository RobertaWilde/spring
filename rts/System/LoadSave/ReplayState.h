#ifndef REPLAY_STATE_H
#define REPLAY_STATE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace ReplayState {

enum UnitField : std::uint16_t {
	FIELD_POS        = 1u << 0,
	FIELD_SPEED      = 1u << 1,
	FIELD_HEALTH     = 1u << 2,
	FIELD_MAX_HEALTH = 1u << 3,
	FIELD_ALIVE      = 1u << 4,
	FIELD_ALL        = 0x001Fu,
	FIELD_REMOVED    = 0x8000u,
};

enum MatchField : std::uint16_t {
	MATCH_GAME_OVER  = 1u << 0,
	MATCH_WINNERS    = 1u << 1,
	MATCH_ALL        = 0x0003u,
};

struct UnitState {
	std::uint32_t unitID = 0;
	float pos[3] = {0.0f, 0.0f, 0.0f};
	float speed[3] = {0.0f, 0.0f, 0.0f};
	float health = 0.0f;
	float maxHealth = 0.0f;
	std::uint8_t alive = 0;
};

struct MatchState {
	bool gameOver = false;
	std::vector<std::uint8_t> winningAllyTeams;

	bool operator==(const MatchState& other) const
	{
		return gameOver == other.gameOver && winningAllyTeams == other.winningAllyTeams;
	}
	bool operator!=(const MatchState& other) const { return !(*this == other); }
};

inline std::uint32_t FloatBits(float value)
{
	std::uint32_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	return bits;
}

inline float BitsFloat(std::uint32_t bits)
{
	float value = 0.0f;
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

inline bool BitsEqual(float a, float b)
{
	return FloatBits(a) == FloatBits(b);
}

inline bool Equal(const float* a, const float* b, std::size_t count)
{
	for (std::size_t i = 0; i < count; ++i) {
		if (!BitsEqual(a[i], b[i]))
			return false;
	}
	return true;
}

inline std::uint16_t ChangedFields(const UnitState& a, const UnitState& b)
{
	std::uint16_t fields = 0;

	if (!Equal(a.pos, b.pos, 3))
		fields |= FIELD_POS;
	if (!Equal(a.speed, b.speed, 3))
		fields |= FIELD_SPEED;
	if (!BitsEqual(a.health, b.health))
		fields |= FIELD_HEALTH;
	if (!BitsEqual(a.maxHealth, b.maxHealth))
		fields |= FIELD_MAX_HEALTH;
	if (a.alive != b.alive)
		fields |= FIELD_ALIVE;

	return fields;
}

inline void CopyField(UnitState& dst, const UnitState& src, std::uint16_t field)
{
	switch (field) {
		case FIELD_POS:
			std::memcpy(dst.pos, src.pos, sizeof(dst.pos));
			break;
		case FIELD_SPEED:
			std::memcpy(dst.speed, src.speed, sizeof(dst.speed));
			break;
		case FIELD_HEALTH:
			dst.health = src.health;
			break;
		case FIELD_MAX_HEALTH:
			dst.maxHealth = src.maxHealth;
			break;
		case FIELD_ALIVE:
			dst.alive = src.alive;
			break;
		default:
			break;
	}
}

inline void CopyFields(UnitState& dst, const UnitState& src, std::uint16_t fields)
{
	std::uint16_t remaining = static_cast<std::uint16_t>(fields & FIELD_ALL);
	while (remaining != 0) {
		const std::uint16_t field = static_cast<std::uint16_t>(remaining & (~remaining + 1));
		CopyField(dst, src, field);
		remaining = static_cast<std::uint16_t>(remaining & (remaining - 1));
	}
}

inline std::uint64_t HashBytes(const void* data, std::size_t size, std::uint64_t hash = 1469598103934665603ull)
{
	const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
	for (std::size_t i = 0; i < size; ++i) {
		hash ^= bytes[i];
		hash *= 1099511628211ull;
	}
	return hash;
}

inline std::uint64_t ComputeDigest(const std::vector<UnitState>& states, const MatchState& match)
{
	std::uint64_t digest = 1469598103934665603ull;

	for (const UnitState& state: states) {
		digest = HashBytes(&state.unitID, sizeof(state.unitID), digest);
		digest = HashBytes(state.pos, sizeof(state.pos), digest);
		digest = HashBytes(state.speed, sizeof(state.speed), digest);
		digest = HashBytes(&state.health, sizeof(state.health), digest);
		digest = HashBytes(&state.maxHealth, sizeof(state.maxHealth), digest);
		digest = HashBytes(&state.alive, sizeof(state.alive), digest);
	}

	const std::uint8_t gameOver = match.gameOver ? 1u : 0u;
	digest = HashBytes(&gameOver, sizeof(gameOver), digest);
	const std::uint32_t winnerCount = static_cast<std::uint32_t>(match.winningAllyTeams.size());
	digest = HashBytes(&winnerCount, sizeof(winnerCount), digest);
	if (!match.winningAllyTeams.empty())
		digest = HashBytes(match.winningAllyTeams.data(), match.winningAllyTeams.size(), digest);

	return digest;
}

class Journal {
public:
	static constexpr std::uint32_t FORMAT_VERSION = 2;
	static constexpr std::uint32_t DEFAULT_KEYFRAME_INTERVAL = 300;
	static constexpr std::uint32_t MAX_FRAME_COUNT = 20000000u;
	static constexpr std::uint32_t MAX_CHANGES_PER_FRAME = 1u << 20;
	static constexpr std::uint32_t MAX_UNIT_ID = 1u << 20;
	static constexpr std::uint32_t MAX_WINNERS = 255;
	static constexpr char BLOB_MAGIC[4] = {'R', 'P', 'S', 'J'};
	static constexpr char FOOTER_MAGIC[8] = {'R', 'P', 'S', 'J', 'N', 'L', '0', '2'};
	static constexpr std::size_t FOOTER_SIZE = sizeof(FOOTER_MAGIC) + sizeof(std::uint64_t) + sizeof(std::uint64_t);

	struct Change {
		std::uint32_t unitID = 0;
		std::uint16_t fields = 0;
		UnitState state;
	};

	struct Frame {
		std::int32_t frameNum = 0;
		std::uint64_t digest = 0;
		std::uint16_t matchFields = 0;
		MatchState match;
		bool keyframe = false;
		std::vector<Change> changes;
	};

	Journal() { Reset(); }

	void Reset()
	{
		frames.clear();
		keyframes.clear();
		currentStates.clear();
		currentMatch = MatchState();
		hasFrames = false;
		firstFrame = 0;
		lastFrame = -1;
		visitIndex = 0;
		visitFrame = -1;
	}

	bool Empty() const { return frames.empty(); }
	std::size_t NumFrames() const { return frames.size(); }
	std::int32_t FirstFrame() const { return firstFrame; }
	std::int32_t LastFrame() const { return lastFrame; }
	std::uint32_t KeyframeInterval() const { return keyframeInterval; }

	bool RecordFrame(std::int32_t frameNum, const std::vector<UnitState>& inputStates, const MatchState& match)
	{
		if (hasFrames && frameNum <= lastFrame)
			return false;

		std::vector<UnitState> states = inputStates;
		std::sort(states.begin(), states.end(), [](const UnitState& a, const UnitState& b) {
			return a.unitID < b.unitID;
		});

		for (std::size_t i = 1; i < states.size(); ++i) {
			if (states[i - 1].unitID == states[i].unitID)
				return false;
		}
		for (const UnitState& state: states) {
			if (state.unitID >= MAX_UNIT_ID)
				return false;
		}

		const bool keyframe = !hasFrames || ((frameNum - firstFrame) % static_cast<std::int32_t>(keyframeInterval) == 0);
		if (!hasFrames) {
			firstFrame = frameNum;
			hasFrames = true;
		}

		std::vector<Change> changes;
		changes.reserve(states.size() + currentStates.size());
		const auto hasUnit = [&states](std::uint32_t unitID) {
			const auto it = std::lower_bound(states.begin(), states.end(), unitID, [](const UnitState& state, std::uint32_t id) {
				return state.unitID < id;
			});
			return (it != states.end() && it->unitID == unitID);
		};

		if (keyframe) {
			changes.reserve(states.size() + currentStates.size());
			for (const UnitState& state: states) {
				Change change;
				change.unitID = state.unitID;
				change.fields = FIELD_ALL;
				change.state = state;
				changes.push_back(change);
			}

			for (const auto& pair: currentStates) {
				if (hasUnit(pair.first))
					continue;

				Change change;
				change.unitID = pair.first;
				change.fields = FIELD_REMOVED;
				change.state.unitID = pair.first;
				changes.push_back(change);
			}

			currentStates.clear();
			for (const UnitState& state: states)
				currentStates[state.unitID] = state;
		} else {
			for (const UnitState& state: states) {
				const auto it = currentStates.find(state.unitID);
				if (it == currentStates.end()) {
					Change change;
					change.unitID = state.unitID;
					change.fields = FIELD_ALL;
					change.state = state;
					changes.push_back(change);
					currentStates[state.unitID] = state;
					continue;
				}

				const std::uint16_t fields = ChangedFields(it->second, state);
				if (fields == 0)
					continue;

				Change change;
				change.unitID = state.unitID;
				change.fields = fields;
				change.state = state;
				changes.push_back(change);
				CopyFields(currentStates[state.unitID], state, fields);
			}

			for (auto it = currentStates.begin(); it != currentStates.end(); ) {
				const std::uint32_t unitID = it->first;
				auto next = std::next(it);

				if (!hasUnit(unitID)) {
					Change change;
					change.unitID = unitID;
					change.fields = FIELD_REMOVED;
					change.state.unitID = unitID;
					changes.push_back(change);
					currentStates.erase(it);
				}

				it = next;
			}

		}

		std::sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
			return a.unitID < b.unitID;
		});

		std::uint16_t matchFields = 0;
		if (keyframe) {
			matchFields = MATCH_ALL;
		} else {
			if (currentMatch.gameOver != match.gameOver)
				matchFields |= MATCH_GAME_OVER;
			if (currentMatch.winningAllyTeams != match.winningAllyTeams)
				matchFields |= MATCH_WINNERS;
			}
		currentMatch = match;

		Frame frame;
		frame.frameNum = frameNum;
		frame.digest = ComputeDigest(states, match);
		frame.matchFields = matchFields;
		frame.match = match;
		frame.keyframe = keyframe;
		frame.changes = std::move(changes);

		frames.push_back(std::move(frame));
		if (keyframe)
			keyframes.push_back(frames.size() - 1);

		lastFrame = frameNum;
		return true;
	}

	bool RecordMatch(std::int32_t frameNum, const MatchState& match)
	{
		if (frames.empty() || frameNum != lastFrame)
			return false;

		std::uint16_t matchFields = 0;
		if (currentMatch.gameOver != match.gameOver)
			matchFields |= MATCH_GAME_OVER;
		if (currentMatch.winningAllyTeams != match.winningAllyTeams)
			matchFields |= MATCH_WINNERS;
		if (matchFields == 0)
			return false;

		Frame& frame = frames.back();
		frame.matchFields = static_cast<std::uint16_t>(frame.matchFields | matchFields);
		frame.match = match;
		currentMatch = match;

		std::vector<UnitState> states;
		states.reserve(currentStates.size());
		for (const auto& pair: currentStates)
			states.push_back(pair.second);
		frame.digest = ComputeDigest(states, currentMatch);
		return true;
	}

	bool GetFinalMatch(MatchState& match) const
	{
		for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
			if ((it->matchFields & MATCH_GAME_OVER) != 0 && it->match.gameOver) {
				match = it->match;
				return true;
			}
		}
		return false;
	}

	bool GetFrame(std::int32_t frameNum, std::vector<UnitState>& states, MatchState& match) const
	{
		const std::size_t frameIndex = FindFrameIndex(frameNum);
		if (frameIndex == frames.size())
			return false;

		const std::size_t keyframeIndex = FindKeyframeIndex(frameIndex);
		std::map<std::uint32_t, UnitState> working;
		MatchState workingMatch;

		for (std::size_t i = keyframeIndex; i <= frameIndex; ++i) {
			const Frame& frame = frames[i];
			ApplyMatchFields(workingMatch, frame);
			ApplyChanges(working, frame.changes);
		}

		states.clear();
		states.reserve(working.size());
		for (const auto& pair: working)
			states.push_back(pair.second);

		match = workingMatch;
		return true;
	}

	bool GetSnapshot(std::int32_t frameNum, std::vector<UnitState>& states, MatchState& match) const
	{
		return GetFrame(frameNum, states, match);
	}

	bool GetFrameDigest(std::int32_t frameNum, std::uint64_t& digest) const
	{
		const std::size_t frameIndex = FindFrameIndex(frameNum);
		if (frameIndex == frames.size())
			return false;

		digest = frames[frameIndex].digest;
		return true;
	}

	template<typename UnitFunc, typename MatchFunc>
	bool VisitFrame(std::int32_t frameNum, UnitFunc&& unitFunc, MatchFunc&& matchFunc)
	{
		std::size_t frameIndex = FindFrameIndex(frameNum);
		if (frameIndex == frames.size())
			return false;

		if (frameIndex != visitIndex) {
			std::vector<UnitState> states;
			MatchState match;
			if (!GetFrame(frameNum, states, match))
				return false;

			for (const UnitState& state: states)
				unitFunc(state.unitID, FIELD_ALL, state);
			matchFunc(match, MATCH_ALL);
			visitIndex = frameIndex + 1;
			visitFrame = frameNum;
			return true;
		}

		const Frame& frame = frames[frameIndex];
		for (const Change& change: frame.changes)
			unitFunc(change.unitID, change.fields, change.state);
		if (frame.matchFields != 0)
			matchFunc(frame.match, frame.matchFields);

		visitFrame = frameNum;
		++visitIndex;
		return true;
	}

	template<typename UnitFunc>
	bool VisitFrameChanges(std::int32_t frameNum, UnitFunc&& unitFunc) const
	{
		const std::size_t frameIndex = FindFrameIndex(frameNum);
		if (frameIndex == frames.size())
			return false;

		for (const Change& change: frames[frameIndex].changes)
			unitFunc(change.unitID, change.fields, change.state);
		return true;
	}

	void Rewind()
	{
		visitIndex = 0;
		visitFrame = -1;
	}

	std::vector<std::uint8_t> Serialize() const
	{
		std::vector<std::uint8_t> data;
		data.reserve(32 + frames.size() * 16);

		WriteBytes(data, BLOB_MAGIC, sizeof(BLOB_MAGIC));
		WriteU32(data, FORMAT_VERSION);
		WriteI32(data, firstFrame);
		WriteI32(data, lastFrame);
		WriteU32(data, static_cast<std::uint32_t>(frames.size()));
		WriteU32(data, keyframeInterval);

		for (const Frame& frame: frames) {
			WriteI32(data, frame.frameNum);
			WriteU64(data, frame.digest);
			WriteU8(data, frame.keyframe ? 1u : 0u);
			WriteU16(data, frame.matchFields);

			if ((frame.matchFields & MATCH_GAME_OVER) != 0)
				WriteU8(data, frame.match.gameOver ? 1u : 0u);
			if ((frame.matchFields & MATCH_WINNERS) != 0) {
				WriteU32(data, static_cast<std::uint32_t>(frame.match.winningAllyTeams.size()));
				WriteBytes(data, frame.match.winningAllyTeams.data(), frame.match.winningAllyTeams.size());
			}

			WriteU32(data, static_cast<std::uint32_t>(frame.changes.size()));
			for (const Change& change: frame.changes) {
				WriteU32(data, change.unitID);
				WriteU16(data, change.fields);
				WriteChangeValues(data, change);
			}
		}

		return data;
	}

	bool Deserialize(const std::uint8_t* data, std::size_t size)
	{
		Reset();
		if (data == nullptr || size < 24)
			return false;

		Reader reader(data, size);
		char magic[sizeof(BLOB_MAGIC)] = {};
		if (!reader.ReadBytes(magic, sizeof(magic)) || std::memcmp(magic, BLOB_MAGIC, sizeof(magic)) != 0)
			return false;

		std::uint32_t version = 0;
		std::int32_t serializedFirstFrame = 0;
		std::int32_t serializedLastFrame = 0;
		std::uint32_t frameCount = 0;
		std::uint32_t interval = 0;
		if (
			!reader.ReadU32(version) ||
			version != FORMAT_VERSION ||
			!reader.ReadI32(serializedFirstFrame) ||
			!reader.ReadI32(serializedLastFrame) ||
			!reader.ReadU32(frameCount) ||
			!reader.ReadU32(interval)
		) {
			return false;
		}
		if (frameCount > MAX_FRAME_COUNT || interval == 0 || interval > MAX_FRAME_COUNT)
			return false;
		if (frameCount == 0)
			return (serializedLastFrame == -1 && reader.Eof());

		keyframeInterval = interval;
		frames.reserve(frameCount);

		std::int32_t previousFrameNum = std::numeric_limits<std::int32_t>::min();
		for (std::uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex) {
			Frame frame;
			std::uint8_t keyframe = 0;
			if (
				!reader.ReadI32(frame.frameNum) ||
				!reader.ReadU64(frame.digest) ||
				!reader.ReadU8(keyframe) ||
				!reader.ReadU16(frame.matchFields)
			) {
				Reset();
				return false;
			}
			if (frame.frameNum <= previousFrameNum)
				return FailReset();
			if ((frame.matchFields & ~MATCH_ALL) != 0)
				return FailReset();

			frame.keyframe = (keyframe != 0);
			if ((frame.matchFields & MATCH_GAME_OVER) != 0) {
				std::uint8_t gameOver = 0;
				if (!reader.ReadU8(gameOver) || gameOver > 1)
					return FailReset();
				frame.match.gameOver = (gameOver != 0);
			}
			if ((frame.matchFields & MATCH_WINNERS) != 0) {
				std::uint32_t winnerCount = 0;
				if (!reader.ReadU32(winnerCount) || winnerCount > MAX_WINNERS)
					return FailReset();
				frame.match.winningAllyTeams.resize(winnerCount);
				if (winnerCount != 0 && !reader.ReadBytes(frame.match.winningAllyTeams.data(), winnerCount))
					return FailReset();
			}

			std::uint32_t changeCount = 0;
			if (!reader.ReadU32(changeCount) || changeCount > MAX_CHANGES_PER_FRAME)
				return FailReset();
			frame.changes.resize(changeCount);

			std::uint32_t previousUnitID = 0;
			bool havePreviousUnitID = false;
			for (std::uint32_t changeIndex = 0; changeIndex < changeCount; ++changeIndex) {
				Change& change = frame.changes[changeIndex];
				if (!reader.ReadU32(change.unitID) || !reader.ReadU16(change.fields))
					return FailReset();
				change.state.unitID = change.unitID;
				if (change.unitID >= MAX_UNIT_ID || (havePreviousUnitID && change.unitID <= previousUnitID))
					return FailReset();
				if ((change.fields & ~(FIELD_ALL | FIELD_REMOVED)) != 0)
					return FailReset();
				if ((change.fields & FIELD_REMOVED) != 0 && (change.fields & FIELD_ALL) != 0)
					return FailReset();
				if (!ReadChangeValues(reader, change))
					return FailReset();
				previousUnitID = change.unitID;
				havePreviousUnitID = true;
			}

			frames.push_back(std::move(frame));
			if (frame.keyframe)
				keyframes.push_back(frames.size() - 1);

			previousFrameNum = frame.frameNum;
		}

		if (!reader.Eof())
			return FailReset();
		if (frames.empty() || frames.front().frameNum != serializedFirstFrame || frames.back().frameNum != serializedLastFrame)
			return FailReset();
		if (!frames.front().keyframe)
			return FailReset();

		firstFrame = serializedFirstFrame;
		lastFrame = serializedLastFrame;
		hasFrames = true;
		RebuildCurrentState();
		Rewind();
		return true;
	}

	static void EncodeFooter(std::uint64_t offset, std::uint64_t size, std::uint8_t* footer)
	{
		std::memcpy(footer, FOOTER_MAGIC, sizeof(FOOTER_MAGIC));
		std::memcpy(footer + sizeof(FOOTER_MAGIC), &offset, sizeof(offset));
		std::memcpy(footer + sizeof(FOOTER_MAGIC) + sizeof(offset), &size, sizeof(size));
	}

	static bool DecodeFooter(const std::uint8_t* footer, std::size_t footerSize, std::uint64_t& offset, std::uint64_t& size)
	{
		if (footer == nullptr || footerSize < FOOTER_SIZE)
			return false;
		if (std::memcmp(footer, FOOTER_MAGIC, sizeof(FOOTER_MAGIC)) != 0)
			return false;

		std::memcpy(&offset, footer + sizeof(FOOTER_MAGIC), sizeof(offset));
		std::memcpy(&size, footer + sizeof(FOOTER_MAGIC) + sizeof(offset), sizeof(size));
		return true;
	}

private:
	class Reader {
	public:
		Reader(const std::uint8_t* data, std::size_t size): data(data), size(size) {}

		bool ReadBytes(void* dst, std::size_t count)
		{
			if (offset > size || count > size - offset)
				return false;
			if (count != 0)
				std::memcpy(dst, data + offset, count);
			offset += count;
			return true;
		}

		bool ReadU8(std::uint8_t& value) { return ReadBytes(&value, sizeof(value)); }
		bool ReadU16(std::uint16_t& value) { return ReadBytes(&value, sizeof(value)); }
		bool ReadU32(std::uint32_t& value) { return ReadBytes(&value, sizeof(value)); }
		bool ReadI32(std::int32_t& value) { return ReadBytes(&value, sizeof(value)); }
		bool ReadU64(std::uint64_t& value) { return ReadBytes(&value, sizeof(value)); }

		bool ReadFloat(float& value)
		{
			std::uint32_t bits = 0;
			if (!ReadU32(bits))
				return false;
			value = BitsFloat(bits);
			return true;
		}

		bool Eof() const { return offset == size; }

	private:
		const std::uint8_t* data = nullptr;
		std::size_t size = 0;
		std::size_t offset = 0;
	};

private:
	static void WriteBytes(std::vector<std::uint8_t>& data, const void* bytes, std::size_t count)
	{
		if (count == 0)
			return;

		const std::size_t oldSize = data.size();
		data.resize(oldSize + count);
		std::memcpy(data.data() + oldSize, bytes, count);
	}

	static void WriteU8(std::vector<std::uint8_t>& data, std::uint8_t value) { WriteBytes(data, &value, sizeof(value)); }
	static void WriteU16(std::vector<std::uint8_t>& data, std::uint16_t value) { WriteBytes(data, &value, sizeof(value)); }
	static void WriteU32(std::vector<std::uint8_t>& data, std::uint32_t value) { WriteBytes(data, &value, sizeof(value)); }
	static void WriteI32(std::vector<std::uint8_t>& data, std::int32_t value) { WriteBytes(data, &value, sizeof(value)); }
	static void WriteU64(std::vector<std::uint8_t>& data, std::uint64_t value) { WriteBytes(data, &value, sizeof(value)); }
	static void WriteFloat(std::vector<std::uint8_t>& data, float value) { WriteU32(data, FloatBits(value)); }

	static void WriteChangeValues(std::vector<std::uint8_t>& data, const Change& change)
	{
		if ((change.fields & FIELD_POS) != 0) {
			WriteFloat(data, change.state.pos[0]);
			WriteFloat(data, change.state.pos[1]);
			WriteFloat(data, change.state.pos[2]);
		}
		if ((change.fields & FIELD_SPEED) != 0) {
			WriteFloat(data, change.state.speed[0]);
			WriteFloat(data, change.state.speed[1]);
			WriteFloat(data, change.state.speed[2]);
		}
		if ((change.fields & FIELD_HEALTH) != 0)
			WriteFloat(data, change.state.health);
		if ((change.fields & FIELD_MAX_HEALTH) != 0)
			WriteFloat(data, change.state.maxHealth);
		if ((change.fields & FIELD_ALIVE) != 0)
			WriteU8(data, change.state.alive);
	}

	static bool ReadChangeValues(Reader& reader, Change& change)
	{
		if ((change.fields & FIELD_POS) != 0) {
			for (float& value: change.state.pos) {
				if (!reader.ReadFloat(value))
					return false;
			}
		}
		if ((change.fields & FIELD_SPEED) != 0) {
			for (float& value: change.state.speed) {
				if (!reader.ReadFloat(value))
					return false;
			}
		}
		if ((change.fields & FIELD_HEALTH) != 0 && !reader.ReadFloat(change.state.health))
			return false;
		if ((change.fields & FIELD_MAX_HEALTH) != 0 && !reader.ReadFloat(change.state.maxHealth))
			return false;
		if ((change.fields & FIELD_ALIVE) != 0 && !reader.ReadU8(change.state.alive))
			return false;
		return true;
	}

	static void ApplyChanges(std::map<std::uint32_t, UnitState>& states, const std::vector<Change>& changes)
	{
		for (const Change& change: changes) {
			if ((change.fields & FIELD_REMOVED) != 0) {
				states.erase(change.unitID);
				continue;
			}

			UnitState& state = states[change.unitID];
			state.unitID = change.unitID;
			CopyFields(state, change.state, change.fields);
		}
	}

	static void ApplyMatchFields(MatchState& match, const Frame& frame)
	{
		if ((frame.matchFields & MATCH_GAME_OVER) != 0)
			match.gameOver = frame.match.gameOver;
		if ((frame.matchFields & MATCH_WINNERS) != 0)
			match.winningAllyTeams = frame.match.winningAllyTeams;
	}

	bool FailReset()
	{
		Reset();
		return false;
	}

	std::size_t FindFrameIndex(std::int32_t frameNum) const
	{
		if (frames.empty() || frameNum < frames.front().frameNum || frameNum > frames.back().frameNum)
			return frames.size();

		const auto it = std::lower_bound(frames.begin(), frames.end(), frameNum, [](const Frame& frame, std::int32_t value) {
			return frame.frameNum < value;
		});
		if (it == frames.end() || it->frameNum != frameNum)
			return frames.size();
		return static_cast<std::size_t>(it - frames.begin());
	}

	std::size_t FindKeyframeIndex(std::size_t frameIndex) const
	{
		const auto it = std::upper_bound(keyframes.begin(), keyframes.end(), frameIndex);
		if (it == keyframes.begin())
			return 0;
		return *(it - 1);
	}

	void RebuildCurrentState()
	{
		currentStates.clear();
		currentMatch = MatchState();
		if (frames.empty())
			return;

		const std::size_t lastIndex = frames.size() - 1;
		const std::size_t keyframeIndex = FindKeyframeIndex(lastIndex);
		for (std::size_t i = keyframeIndex; i <= lastIndex; ++i) {
			ApplyMatchFields(currentMatch, frames[i]);
			ApplyChanges(currentStates, frames[i].changes);
		}
	}

private:
	std::vector<Frame> frames;
	std::vector<std::size_t> keyframes;
	std::map<std::uint32_t, UnitState> currentStates;
	MatchState currentMatch;
	std::uint32_t keyframeInterval = DEFAULT_KEYFRAME_INTERVAL;
	bool hasFrames = false;
	std::int32_t firstFrame = 0;
	std::int32_t lastFrame = -1;
	std::size_t visitIndex = 0;
	std::int32_t visitFrame = -1;
};

}

#endif
