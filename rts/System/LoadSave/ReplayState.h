#ifndef REPLAY_STATE_H
#define REPLAY_STATE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ReplayState {

enum UnitField : std::uint16_t {
	FIELD_POS        = 1u << 0,
	FIELD_SPEED      = 1u << 1,
	FIELD_FRONT_DIR  = 1u << 2,
	FIELD_UP_DIR     = 1u << 3,
	FIELD_RIGHT_DIR  = 1u << 4,
	FIELD_HEADING    = 1u << 5,
	FIELD_BUILD_DIR  = 1u << 6,
	FIELD_ALL        = 0x007Fu,
	FIELD_REMOVED    = 0x8000u,
};

struct UnitState {
	std::uint32_t unitID = 0;
	float pos[3] = {0.0f, 0.0f, 0.0f};
	float speed[4] = {0.0f, 0.0f, 0.0f, 0.0f};
	float frontDir[3] = {0.0f, 0.0f, 0.0f};
	float upDir[3] = {0.0f, 0.0f, 0.0f};
	float rightDir[3] = {0.0f, 0.0f, 0.0f};
	std::int16_t heading = 0;
	std::int16_t buildFacing = 0;
};

inline bool BitsEqual(float a, float b)
{
	std::uint32_t ai = 0;
	std::uint32_t bi = 0;
	std::memcpy(&ai, &a, sizeof(ai));
	std::memcpy(&bi, &b, sizeof(bi));
	return ai == bi;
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
	if (!Equal(a.speed, b.speed, 4))
		fields |= FIELD_SPEED;
	if (!Equal(a.frontDir, b.frontDir, 3))
		fields |= FIELD_FRONT_DIR;
	if (!Equal(a.upDir, b.upDir, 3))
		fields |= FIELD_UP_DIR;
	if (!Equal(a.rightDir, b.rightDir, 3))
		fields |= FIELD_RIGHT_DIR;
	if (a.heading != b.heading)
		fields |= FIELD_HEADING;
	if (a.buildFacing != b.buildFacing)
		fields |= FIELD_BUILD_DIR;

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
		case FIELD_FRONT_DIR:
			std::memcpy(dst.frontDir, src.frontDir, sizeof(dst.frontDir));
			break;
		case FIELD_UP_DIR:
			std::memcpy(dst.upDir, src.upDir, sizeof(dst.upDir));
			break;
		case FIELD_RIGHT_DIR:
			std::memcpy(dst.rightDir, src.rightDir, sizeof(dst.rightDir));
			break;
		case FIELD_HEADING:
			dst.heading = src.heading;
			break;
		case FIELD_BUILD_DIR:
			dst.buildFacing = src.buildFacing;
			break;
		default:
			break;
	}
}

inline void CopyFields(UnitState& dst, const UnitState& src, std::uint16_t fields)
{
	while (fields != 0) {
		const std::uint16_t field = static_cast<std::uint16_t>(fields & (~fields + 1));
		CopyField(dst, src, field);
		fields = static_cast<std::uint16_t>(fields & (fields - 1));
	}
}

class Journal {
public:
	static constexpr std::uint32_t FORMAT_VERSION = 1;
	static constexpr std::uint32_t KEYFRAME_INTERVAL = 300;
	static constexpr std::uint32_t MAX_UNIT_ID = 1u << 20;
	static constexpr char BLOB_MAGIC[4] = {'R', 'P', 'S', 'J'};
	static constexpr char FOOTER_MAGIC[8] = {'R', 'P', 'S', 'J', 'N', 'L', '0', '1'};
	static constexpr std::size_t FOOTER_SIZE = sizeof(FOOTER_MAGIC) + sizeof(std::uint64_t) + sizeof(std::uint64_t);

	struct Change {
		std::uint32_t unitID = 0;
		std::uint16_t fields = 0;
		UnitState state;
	};

	struct Frame {
		std::int32_t frameNum = 0;
		std::uint64_t digest = 0;
		bool keyframe = false;
		std::vector<Change> changes;
	};

public:
	void Clear()
	{
		frames.clear();
		keyframes.clear();
		recordStates.clear();
		currentStates.clear();
		currentSlots.clear();
		cursor = 0;
		lastFrame = -1;
		lastRecordedFrame = -1;
	}

	bool Empty() const { return frames.empty(); }
	std::size_t NumFrames() const { return frames.size(); }

	void RecordFrame(std::int32_t frameNum, const std::vector<UnitState>& states)
	{
		std::vector<UnitState> sorted = states;
		std::sort(sorted.begin(), sorted.end(), [](const UnitState& a, const UnitState& b) {
			return a.unitID < b.unitID;
		});

		Frame frame;
		frame.frameNum = frameNum;
		frame.digest = ComputeDigest(frameNum, sorted);
		frame.keyframe = (
			frames.empty() ||
			frameNum != (lastRecordedFrame + 1) ||
			(frameNum % KEYFRAME_INTERVAL) == 0
		);

		if (frame.keyframe) {
			frame.changes.reserve(sorted.size());
			for (const UnitState& state: sorted) {
				frame.changes.push_back({state.unitID, FIELD_ALL, state});
			}
		} else {
			frame.changes.reserve(sorted.size());

			for (const UnitState& state: sorted) {
				const auto it = recordStates.find(state.unitID);

				if (it == recordStates.end()) {
					frame.changes.push_back({state.unitID, FIELD_ALL, state});
					continue;
				}

				const std::uint16_t fields = ChangedFields(it->second, state);
				if (fields != 0)
					frame.changes.push_back({state.unitID, fields, state});
			}

			std::vector<std::uint32_t> removedIDs;
			removedIDs.reserve(recordStates.size());

			for (const auto& pair: recordStates) {
				const auto it = std::lower_bound(
					sorted.begin(),
					sorted.end(),
					pair.first,
					[](const UnitState& state, std::uint32_t id) { return state.unitID < id; }
				);
				if (it != sorted.end() && it->unitID == pair.first) {
					continue;
				}

				removedIDs.push_back(pair.first);
			}

			std::sort(removedIDs.begin(), removedIDs.end());
			frame.changes.reserve(frame.changes.size() + removedIDs.size());

			for (std::uint32_t unitID: removedIDs) {
				UnitState removed;
				removed.unitID = unitID;
				frame.changes.push_back({unitID, FIELD_REMOVED, removed});
			}
		}

		if (frame.keyframe)
			keyframes.push_back(frames.size());

		recordStates.clear();
		recordStates.reserve(sorted.size());
		for (const UnitState& state: sorted) {
			recordStates[state.unitID] = state;
		}

		lastRecordedFrame = frameNum;
		frames.push_back(std::move(frame));
	}

	bool HasFrame(std::int32_t frameNum) const
	{
		if (frames.empty() || frameNum < frames.front().frameNum || frameNum > frames.back().frameNum)
			return false;

		const auto it = std::lower_bound(
			frames.begin(),
			frames.end(),
			frameNum,
			[](const Frame& frame, std::int32_t value) { return frame.frameNum < value; }
		);
		return (it != frames.end() && it->frameNum == frameNum);
	}

	bool GetFrameDigest(std::int32_t frameNum, std::uint64_t& digest) const
	{
		if (!HasFrame(frameNum))
			return false;

		const auto it = std::lower_bound(
			frames.begin(),
			frames.end(),
			frameNum,
			[](const Frame& frame, std::int32_t value) { return frame.frameNum < value; }
		);
		digest = it->digest;
		return true;
	}

	bool GetFrame(std::int32_t frameNum, std::vector<UnitState>& out)
	{
		if (!AdvanceTo(frameNum))
			return false;

		out.clear();
		out.reserve(currentStates.size());
		for (const UnitState& state: currentStates) {
			out.push_back(state);
		}

		std::sort(out.begin(), out.end(), [](const UnitState& a, const UnitState& b) {
			return a.unitID < b.unitID;
		});
		return true;
	}

	template<typename Func>
	bool VisitFrame(std::int32_t frameNum, Func&& func)
	{
		if (!AdvanceTo(frameNum))
			return false;

		for (const UnitState& state: currentStates) {
			func(state);
		}
		return true;
	}

	void Rewind()
	{
		currentStates.clear();
		currentSlots.clear();
		cursor = 0;
		lastFrame = -1;
	}

	std::vector<std::uint8_t> Serialize() const
	{
		std::vector<std::uint8_t> out;
		out.reserve(16 + frames.size() * 32);

		for (char c: BLOB_MAGIC)
			out.push_back(static_cast<std::uint8_t>(c));
		AppendU32(out, FORMAT_VERSION);
		AppendU32(out, static_cast<std::uint32_t>(frames.size()));
		AppendU32(out, KEYFRAME_INTERVAL);

		for (const Frame& frame: frames) {
			AppendI32(out, frame.frameNum);
			AppendU64(out, frame.digest);
			out.push_back(frame.keyframe ? 1u : 0u);
			AppendU32(out, static_cast<std::uint32_t>(frame.changes.size()));

			for (const Change& change: frame.changes) {
				AppendU32(out, change.unitID);
				AppendU16(out, change.fields);
				AppendFields(out, change.state, change.fields);
			}
		}

		return out;
	}

	bool Deserialize(const std::uint8_t* data, std::size_t size)
	{
		Clear();

		if (data == nullptr || size < 16)
			return false;
		if (std::memcmp(data, BLOB_MAGIC, sizeof(BLOB_MAGIC)) != 0)
			return false;

		Reader reader(data + sizeof(BLOB_MAGIC), size - sizeof(BLOB_MAGIC));

		std::uint32_t version = 0;
		std::uint32_t frameCount = 0;
		std::uint32_t keyInterval = 0;
		if (!reader.ReadU32(version) || !reader.ReadU32(frameCount) || !reader.ReadU32(keyInterval))
			return false;
		if (version != FORMAT_VERSION || frameCount > (1u << 24) || keyInterval == 0)
			return false;

		frames.reserve(frameCount);

		for (std::uint32_t i = 0; i < frameCount; ++i) {
			Frame frame;
			std::uint8_t keyframe = 0;
			std::uint32_t changeCount = 0;

			if (!reader.ReadI32(frame.frameNum) || !reader.ReadU64(frame.digest))
				return false;
			if (!reader.ReadU8(keyframe) || !reader.ReadU32(changeCount))
				return false;
			if (changeCount > (1u << 24))
				return false;

			frame.keyframe = (keyframe != 0);
			frame.changes.reserve(changeCount);

			for (std::uint32_t c = 0; c < changeCount; ++c) {
				Change change;
				if (!reader.ReadU32(change.unitID) || !reader.ReadU16(change.fields))
					return false;
				if (change.unitID >= MAX_UNIT_ID)
					return false;
				if ((change.fields & ~(FIELD_ALL | FIELD_REMOVED)) != 0)
					return false;
				if (!reader.ReadFields(change.state, change.fields))
					return false;
				change.state.unitID = change.unitID;
				frame.changes.push_back(change);
			}

			if (frame.keyframe)
				keyframes.push_back(frames.size());
			frames.push_back(std::move(frame));
		}

		if (!frames.empty())
			lastRecordedFrame = frames.back().frameNum;
		return true;
	}

	static std::uint64_t ComputeDigest(std::int32_t frameNum, const std::vector<UnitState>& states)
	{
		std::uint64_t hash = 1469598103934665603ull;
		HashBytes(hash, &frameNum, sizeof(frameNum));

		for (const UnitState& state: states) {
			HashBytes(hash, &state.unitID, sizeof(state.unitID));
			HashBytes(hash, state.pos, sizeof(state.pos));
			HashBytes(hash, state.speed, sizeof(state.speed));
			HashBytes(hash, state.frontDir, sizeof(state.frontDir));
			HashBytes(hash, state.upDir, sizeof(state.upDir));
			HashBytes(hash, state.rightDir, sizeof(state.rightDir));
			HashBytes(hash, &state.heading, sizeof(state.heading));
			HashBytes(hash, &state.buildFacing, sizeof(state.buildFacing));
		}

		return hash;
	}

	static void EncodeFooter(std::uint64_t offset, std::uint64_t size, std::uint8_t* footer)
	{
		std::memcpy(footer, FOOTER_MAGIC, sizeof(FOOTER_MAGIC));

		for (int i = 0; i < 8; ++i)
			footer[8 + i] = static_cast<std::uint8_t>((offset >> (i * 8)) & 0xFFu);
		for (int i = 0; i < 8; ++i)
			footer[16 + i] = static_cast<std::uint8_t>((size >> (i * 8)) & 0xFFu);
	}

	static bool DecodeFooter(const std::uint8_t* footer, std::size_t size, std::uint64_t& offset, std::uint64_t& dataSize)
	{
		if (footer == nullptr || size < FOOTER_SIZE)
			return false;
		if (std::memcmp(footer, FOOTER_MAGIC, sizeof(FOOTER_MAGIC)) != 0)
			return false;

		offset = 0;
		dataSize = 0;
		for (int i = 0; i < 8; ++i)
			offset |= (static_cast<std::uint64_t>(footer[8 + i]) << (i * 8));
		for (int i = 0; i < 8; ++i)
			dataSize |= (static_cast<std::uint64_t>(footer[16 + i]) << (i * 8));
		return true;
	}

private:
	class Reader {
	public:
		Reader(const std::uint8_t* inputData, std::size_t inputSize)
			: data(inputData)
			, size(inputSize)
		{}

		bool ReadU8(std::uint8_t& value)
		{
			if ((pos + sizeof(value)) > size)
				return false;
			value = data[pos++];
			return true;
		}

		bool ReadU16(std::uint16_t& value)
		{
			if ((pos + sizeof(value)) > size)
				return false;
			value = static_cast<std::uint16_t>(data[pos + 0]) |
			        (static_cast<std::uint16_t>(data[pos + 1]) << 8);
			pos += sizeof(value);
			return true;
		}

		bool ReadU32(std::uint32_t& value)
		{
			if ((pos + sizeof(value)) > size)
				return false;
			value = static_cast<std::uint32_t>(data[pos + 0]) |
			        (static_cast<std::uint32_t>(data[pos + 1]) << 8) |
			        (static_cast<std::uint32_t>(data[pos + 2]) << 16) |
			        (static_cast<std::uint32_t>(data[pos + 3]) << 24);
			pos += sizeof(value);
			return true;
		}

		bool ReadU64(std::uint64_t& value)
		{
			std::uint32_t lo = 0;
			std::uint32_t hi = 0;
			if (!ReadU32(lo) || !ReadU32(hi))
				return false;
			value = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
			return true;
		}

		bool ReadI32(std::int32_t& value)
		{
			std::uint32_t tmp = 0;
			if (!ReadU32(tmp))
				return false;
			value = static_cast<std::int32_t>(tmp);
			return true;
		}

		bool ReadFloatBits(float& value)
		{
			std::uint32_t bits = 0;
			if (!ReadU32(bits))
				return false;
			std::memcpy(&value, &bits, sizeof(value));
			return true;
		}

		bool ReadFields(UnitState& state, std::uint16_t fields)
		{
			for (std::uint16_t field = 1; field <= FIELD_BUILD_DIR; field <<= 1) {
				if ((fields & field) == 0)
					continue;

				if (field == FIELD_HEADING) {
					std::uint16_t heading = 0;
					if (!ReadU16(heading))
						return false;
					state.heading = static_cast<std::int16_t>(heading);
					continue;
				}
				if (field == FIELD_BUILD_DIR) {
					std::uint16_t facing = 0;
					if (!ReadU16(facing))
						return false;
					state.buildFacing = static_cast<std::int16_t>(facing);
					continue;
				}

				float* dst = nullptr;
				std::size_t count = 0;
				switch (field) {
					case FIELD_POS:       dst = state.pos;      count = 3; break;
					case FIELD_SPEED:     dst = state.speed;    count = 4; break;
					case FIELD_FRONT_DIR: dst = state.frontDir; count = 3; break;
					case FIELD_UP_DIR:    dst = state.upDir;    count = 3; break;
					case FIELD_RIGHT_DIR: dst = state.rightDir; count = 3; break;
					default: break;
				}

				for (std::size_t i = 0; i < count; ++i) {
					if (!ReadFloatBits(dst[i]))
						return false;
				}
			}

			return true;
		}

	private:
		const std::uint8_t* data = nullptr;
		std::size_t size = 0;
		std::size_t pos = 0;
	};

private:
		static constexpr std::uint32_t INVALID_SLOT = 0xFFFFFFFFu;

	bool AdvanceTo(std::int32_t frameNum)
	{
		if (!HasFrame(frameNum))
			return false;
		if (lastFrame == frameNum)
			return true;

		if (lastFrame >= 0 && frameNum <= lastFrame) {
			const auto keyIt = std::upper_bound(keyframes.begin(), keyframes.end(), frameNum);
			const std::size_t start = (keyIt == keyframes.begin()) ? 0 : *(keyIt - 1);

			currentStates.clear();
			currentSlots.clear();
			lastFrame = -1;
			cursor = start;
		}

		while (cursor < frames.size() && frames[cursor].frameNum <= frameNum) {
			ApplyFrame(frames[cursor]);
			lastFrame = frames[cursor].frameNum;
			++cursor;
		}

		return (lastFrame == frameNum);
	}

	void ApplyFrame(const Frame& frame)
	{
		if (frame.keyframe)
		{
			currentStates.clear();
			currentSlots.clear();
			currentStates.reserve(frame.changes.size());
			currentSlots.reserve(frame.changes.size());
		}

		for (const Change& change: frame.changes) {
			if ((change.fields & FIELD_REMOVED) != 0) {
				if (change.unitID >= currentSlots.size())
					continue;

				const std::uint32_t slot = currentSlots[change.unitID];
				if (slot == INVALID_SLOT)
					continue;

				const std::uint32_t lastSlot = static_cast<std::uint32_t>(currentStates.size() - 1);
				if (slot != lastSlot) {
					currentStates[slot] = currentStates[lastSlot];
					currentSlots[currentStates[slot].unitID] = slot;
				}

				currentStates.pop_back();
				currentSlots[change.unitID] = INVALID_SLOT;
				continue;
			}

			if (change.unitID >= currentSlots.size())
				currentSlots.resize(change.unitID + 1, INVALID_SLOT);

			const std::uint32_t slot = currentSlots[change.unitID];
			if (slot == INVALID_SLOT) {
				UnitState state;
				if (change.fields == FIELD_ALL) {
					state = change.state;
				} else {
					state.unitID = change.unitID;
					CopyFields(state, change.state, change.fields);
				}
				currentSlots[change.unitID] = static_cast<std::uint32_t>(currentStates.size());
				currentStates.push_back(state);
				continue;
			}

			UnitState& state = currentStates[slot];
			if (change.fields == FIELD_ALL)
				state = change.state;
			else
				CopyFields(state, change.state, change.fields);
		}
	}

	static void HashBytes(std::uint64_t& hash, const void* data, std::size_t size)
	{
		const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
		for (std::size_t i = 0; i < size; ++i) {
			hash ^= bytes[i];
			hash *= 1099511628211ull;
		}
	}

	static void AppendU16(std::vector<std::uint8_t>& out, std::uint16_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
		out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
	}

	static void AppendU32(std::vector<std::uint8_t>& out, std::uint32_t value)
	{
		out.push_back(static_cast<std::uint8_t>((value >> 0) & 0xFFu));
		out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
		out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
		out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
	}

	static void AppendU64(std::vector<std::uint8_t>& out, std::uint64_t value)
	{
		AppendU32(out, static_cast<std::uint32_t>(value & 0xFFFFFFFFull));
		AppendU32(out, static_cast<std::uint32_t>((value >> 32) & 0xFFFFFFFFull));
	}

	static void AppendI32(std::vector<std::uint8_t>& out, std::int32_t value)
	{
		AppendU32(out, static_cast<std::uint32_t>(value));
	}

	static void AppendFloatBits(std::vector<std::uint8_t>& out, float value)
	{
		std::uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));
		AppendU32(out, bits);
	}

	static void AppendFields(std::vector<std::uint8_t>& out, const UnitState& state, std::uint16_t fields)
	{
		for (std::uint16_t field = 1; field <= FIELD_BUILD_DIR; field <<= 1) {
			if ((fields & field) == 0)
				continue;

			if (field == FIELD_HEADING) {
				AppendU16(out, static_cast<std::uint16_t>(state.heading));
				continue;
			}
			if (field == FIELD_BUILD_DIR) {
				AppendU16(out, static_cast<std::uint16_t>(state.buildFacing));
				continue;
			}

			const float* src = nullptr;
			std::size_t count = 0;
			switch (field) {
				case FIELD_POS:       src = state.pos;      count = 3; break;
				case FIELD_SPEED:     src = state.speed;    count = 4; break;
				case FIELD_FRONT_DIR: src = state.frontDir; count = 3; break;
				case FIELD_UP_DIR:    src = state.upDir;    count = 3; break;
				case FIELD_RIGHT_DIR: src = state.rightDir; count = 3; break;
				default: break;
			}

			for (std::size_t i = 0; i < count; ++i) {
				AppendFloatBits(out, src[i]);
			}
		}
	}

private:
	std::vector<Frame> frames;
	std::vector<std::size_t> keyframes;
	std::unordered_map<std::uint32_t, UnitState> recordStates;
	std::vector<std::uint32_t> currentSlots;
	std::vector<UnitState> currentStates;
	std::size_t cursor = 0;
	std::int32_t lastFrame = -1;
	std::int32_t lastRecordedFrame = -1;
};

}

#endif
