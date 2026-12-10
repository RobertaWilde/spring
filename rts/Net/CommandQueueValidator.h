/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SPRING_NET_COMMAND_QUEUE_VALIDATOR_H
#define SPRING_NET_COMMAND_QUEUE_VALIDATOR_H

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace netcode {

enum class CommandRejectReason : std::uint8_t {
	None = 0,
	InvalidSource,
	SpoofedSource,
	MalformedParameters,
	TooManyParameters,
	NonFiniteParameter,
	ParameterOutOfRange,
	CommandOutOfRange,
	InvalidOptions,
	Expired,
	Duplicate,
	SequenceConflict,
	RateLimited,
	PerSourceQueueFull,
	QueueFull,
	InternalError,
	Count
};

inline const char* CommandRejectReasonName(CommandRejectReason reason)
{
	switch (reason) {
		case CommandRejectReason::None:                return "OK";
		case CommandRejectReason::InvalidSource:       return "INVALID_SOURCE";
		case CommandRejectReason::SpoofedSource:       return "SPOOFED_SOURCE";
		case CommandRejectReason::MalformedParameters: return "MALFORMED_PARAMETERS";
		case CommandRejectReason::TooManyParameters:   return "TOO_MANY_PARAMETERS";
		case CommandRejectReason::NonFiniteParameter:  return "NON_FINITE_PARAMETER";
		case CommandRejectReason::ParameterOutOfRange: return "PARAMETER_OUT_OF_RANGE";
		case CommandRejectReason::CommandOutOfRange:   return "COMMAND_OUT_OF_RANGE";
		case CommandRejectReason::InvalidOptions:      return "INVALID_OPTIONS";
		case CommandRejectReason::Expired:             return "EXPIRED";
		case CommandRejectReason::Duplicate:            return "DUPLICATE";
		case CommandRejectReason::SequenceConflict:    return "SEQUENCE_CONFLICT";
		case CommandRejectReason::RateLimited:        return "RATE_LIMITED";
		case CommandRejectReason::PerSourceQueueFull:  return "PER_SOURCE_QUEUE_FULL";
		case CommandRejectReason::QueueFull:           return "QUEUE_FULL";
		case CommandRejectReason::InternalError:        return "INTERNAL_ERROR";
		case CommandRejectReason::Count:               break;
	}
	return "UNKNOWN_REJECTION";
}

struct CommandSubmission {
	/// Authenticated connection/player number supplied by the transport layer.
	std::uint32_t authenticatedSourceId = 0;
	/// Player number embedded in the packet. UINT32_MAX means the caller did not provide one.
	std::uint32_t declaredSourceId = std::numeric_limits<std::uint32_t>::max();
	/// Optional client-generated idempotency token. Zero means absent.
	std::uint64_t clientSequence = 0;

	std::int32_t commandId = 0;
	std::int32_t timeout = std::numeric_limits<std::int32_t>::max();
	std::uint8_t options = 0;

	/// Milliseconds since a monotonic epoch. Zero is replaced with the submission clock.
	std::int64_t issuedAtMs = 0;
	/// Inclusive expiry deadline. Zero means the command does not expire in this component.
	std::int64_t expiresAtMs = 0;

	const float* parameters = nullptr;
	std::uint32_t parameterCount = 0;

	/// Optional transport-owned payload, for example shared_ptr<const RawPacket>.
	std::shared_ptr<const void> payload;
};

struct CommandRecord {
	std::uint64_t sequence = 0;
	std::uint64_t fingerprint = 0;

	std::uint32_t authenticatedSourceId = 0;
	std::uint32_t declaredSourceId = std::numeric_limits<std::uint32_t>::max();
	std::uint64_t clientSequence = 0;

	std::int32_t commandId = 0;
	std::int32_t timeout = std::numeric_limits<std::int32_t>::max();
	std::uint8_t options = 0;

	std::int64_t issuedAtMs = 0;
	std::int64_t expiresAtMs = 0;

	static constexpr std::uint32_t INLINE_PARAMETER_CAPACITY = 16;
	std::uint32_t parameterCount = 0;
	std::array<float, INLINE_PARAMETER_CAPACITY> inlineParameters{};
	std::vector<float> extraParameters;
	std::shared_ptr<const void> payload;

	const float* GetParameters() const
	{
		return (parameterCount <= INLINE_PARAMETER_CAPACITY ? inlineParameters.data() : extraParameters.data());
	}

	void SetParameters(const float* source, std::uint32_t count)
	{
		parameterCount = count;
		inlineParameters.fill(0.0f);
		extraParameters.clear();

		if (count <= INLINE_PARAMETER_CAPACITY) {
			for (std::uint32_t i = 0; i < count; ++i)
				inlineParameters[i] = source[i];
		} else {
			extraParameters.assign(source, source + count);
		}
	}
};

struct CommandQueueRateConfig {
	bool enabled = true;
	std::uint32_t burstPerSource = 256;
	std::uint32_t refillPerSecondPerSource = 256;
};

struct CommandValidationRules {
	std::uint32_t maxSourceId = 255;
	std::int32_t minCommandId = -1'000'000;
	std::int32_t maxCommandId = 1'000'000;
	std::uint32_t maxParameters = 16;
	float maxAbsParameter = 1.0e7f;
	/// Bits that are allowed in the command options byte. Unlisted bits are rejected.
	std::uint8_t allowedOptionBits = 0xFC;
};

struct CommandQueueValidatorConfig {
	/// Hard pending-queue capacity before the absolute implementation cap is applied.
	std::size_t maxQueueSize = 4096;
	std::size_t maxPerSourceQueue = 256;
	std::size_t maxDedupEntries = 16384;
	std::size_t maxRetainedRejections = 256;

	/// How long an accepted command fingerprint/idempotency token remains active.
	std::int64_t duplicateWindowMs = 1000;
	bool deduplicateContent = true;
	bool deduplicateSequences = true;

	CommandQueueRateConfig rate;
	CommandValidationRules validation;
};

struct RejectionEvent {
	std::uint64_t eventSequence = 0;
	std::int64_t atMs = 0;
	std::uint32_t sourceId = 0;
	std::uint32_t declaredSourceId = std::numeric_limits<std::uint32_t>::max();
	std::uint64_t clientSequence = 0;
	std::int32_t commandId = 0;
	CommandRejectReason reason = CommandRejectReason::None;
	std::uint32_t detail = 0;
	float value = 0.0f;
};

struct CommandSubmissionResult {
	bool accepted = false;
	CommandRejectReason reason = CommandRejectReason::None;
	const char* code = CommandRejectReasonName(CommandRejectReason::None);
	std::uint64_t sequence = 0;
	std::uint64_t rejectionSequence = 0;
	std::size_t queueSize = 0;
};

struct CommandQueueStatistics {
	std::uint64_t submittedTotal = 0;
	std::uint64_t acceptedTotal = 0;
	std::uint64_t rejectedTotal = 0;
	std::uint64_t expiredTotal = 0;
	std::uint64_t dispatchedTotal = 0;
	std::uint64_t observerErrors = 0;
	std::size_t queuedSize = 0;
	std::size_t dedupEntries = 0;
	std::array<std::uint64_t, static_cast<std::size_t>(CommandRejectReason::Count)> rejectedByReason{};
};

using CommandRejectionObserver = std::function<void(const RejectionEvent&)>;
using QueuedCommand = CommandRecord;

class CommandQueueValidator {
public:
	static constexpr std::size_t ABSOLUTE_MAX_QUEUE_SIZE = 65536;
	static constexpr std::size_t ABSOLUTE_MAX_PER_SOURCE_QUEUE = 4096;
	static constexpr std::size_t ABSOLUTE_MAX_DEDUP_ENTRIES = 65536;
	static constexpr std::uint32_t ABSOLUTE_MAX_PARAMETERS = 256;

	explicit CommandQueueValidator(
		CommandQueueValidatorConfig config = CommandQueueValidatorConfig{},
		CommandRejectionObserver rejectionObserver = {}
	)
		: config_(NormalizeConfig(std::move(config)))
		, rejectionObserver_(std::move(rejectionObserver))
	{
		sequenceIndex_.max_load_factor(0.7f);
		dedupTable_.Configure(config_.maxDedupEntries);
		sequenceIndex_.reserve(config_.maxDedupEntries);
	}

	static std::int64_t NowMilliseconds()
	{
		using namespace std::chrono;
		return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
	}

	const CommandQueueValidatorConfig& GetConfig() const { return config_; }

	CommandSubmissionResult Submit(const CommandSubmission& submission, std::int64_t nowMs = NowMilliseconds())
	{
		CommandSubmissionResult result;
		RejectionEvent rejection;
		bool emitRejection = false;

		try {
			{
				std::lock_guard<std::mutex> lock(mutex_);
				result = SubmitLocked(submission, nowMs, rejection);
				emitRejection = !result.accepted;
			}
		} catch (const std::exception&) {
			RejectionEvent fallback;
			fallback.atMs = nowMs;
			fallback.sourceId = submission.authenticatedSourceId;
			fallback.declaredSourceId = submission.declaredSourceId;
			fallback.clientSequence = submission.clientSequence;
			fallback.commandId = submission.commandId;
			fallback.reason = CommandRejectReason::InternalError;
			EmitRejection(fallback);
			return CommandSubmissionResult{
				false,
				CommandRejectReason::InternalError,
				CommandRejectReasonName(CommandRejectReason::InternalError),
				0,
				0,
				Size()
			};
		}

		if (emitRejection)
			EmitRejection(rejection);

		return result;
	}

	bool PopFront(QueuedCommand& record, std::int64_t nowMs = NowMilliseconds())
	{
		std::vector<RejectionEvent> expiredEvents;
		bool popped = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			ExpireLocked(nowMs, expiredEvents);
			if (!queue_.empty()) {
				record = std::move(queue_.front());
				queue_.pop_front();

				DecrementSourceQueueLocked(record.authenticatedSourceId);
				MarkDispatchedLocked(record, nowMs);
				++dispatchedTotal_;
				popped = true;
			}
		}
		for (const RejectionEvent& event : expiredEvents)
			EmitRejection(event);
		return popped;
	}

	std::vector<QueuedCommand> DrainReady(std::int64_t nowMs = NowMilliseconds())
	{
		std::vector<RejectionEvent> expiredEvents;
		std::vector<QueuedCommand> ready;

		{
			std::lock_guard<std::mutex> lock(mutex_);
			ExpireLocked(nowMs, expiredEvents);
			ready.reserve(queue_.size());

			while (!queue_.empty()) {
				QueuedCommand record = std::move(queue_.front());
				queue_.pop_front();

				DecrementSourceQueueLocked(record.authenticatedSourceId);
				MarkDispatchedLocked(record, nowMs);
				++dispatchedTotal_;
				ready.push_back(std::move(record));
			}

		}

		for (const RejectionEvent& event : expiredEvents)
			EmitRejection(event);

		return ready;
	}

	std::size_t DrainExpired(std::int64_t nowMs = NowMilliseconds())
	{
		std::vector<RejectionEvent> expiredEvents;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			ExpireLocked(nowMs, expiredEvents);
		}
		for (const RejectionEvent& event : expiredEvents)
			EmitRejection(event);
		return expiredEvents.size();
	}

	std::size_t Size() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return queue_.size();
	}

	std::size_t PendingForSource(std::uint32_t sourceId) const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return (sourceId <= 255 ? sourceQueueSizes_[sourceId] : 0);
	}

	CommandQueueStatistics GetStatistics() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		CommandQueueStatistics stats;
		stats.submittedTotal = submittedTotal_;
		stats.acceptedTotal = acceptedTotal_;
		stats.rejectedTotal = rejectedTotal_;
		stats.expiredTotal = expiredTotal_;
		stats.dispatchedTotal = dispatchedTotal_;
		stats.observerErrors = observerErrorCount_.load(std::memory_order_relaxed);
		stats.queuedSize = queue_.size();
		stats.dedupEntries = dedupTable_.size() + sequenceIndex_.size();
		stats.rejectedByReason = rejectedByReason_;
		return stats;
	}

	std::vector<RejectionEvent> GetRecentRejections() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return std::vector<RejectionEvent>(recentRejections_.begin(), recentRejections_.end());
	}

private:
	struct RateState {
		double tokens = 0.0;
		std::int64_t lastRefillMs = -1;
	};

	struct DedupKey {
		std::uint32_t sourceId = 0;
		std::uint32_t declaredSourceId = std::numeric_limits<std::uint32_t>::max();
		std::uint64_t clientSequence = 0;
		std::int32_t commandId = 0;
		std::int32_t timeout = std::numeric_limits<std::int32_t>::max();
		std::uint8_t options = 0;
		std::uint32_t parameterCount = 0;
		std::array<float, CommandRecord::INLINE_PARAMETER_CAPACITY> inlineParameters{};
		std::vector<float> extraParameters;

		void SetParameters(const float* source, std::uint32_t count)
		{
			parameterCount = count;
			inlineParameters.fill(0.0f);
			extraParameters.clear();
			if (count <= CommandRecord::INLINE_PARAMETER_CAPACITY) {
				for (std::uint32_t i = 0; i < count; ++i)
					inlineParameters[i] = source[i];
			} else {
				extraParameters.assign(source, source + count);
			}
		}

		const float* GetParameters() const
		{
			return (parameterCount <= CommandRecord::INLINE_PARAMETER_CAPACITY ?
				inlineParameters.data() : extraParameters.data());
		}

		static DedupKey FromSubmission(const CommandSubmission& submission)
		{
			DedupKey key;
			key.sourceId = submission.authenticatedSourceId;
			key.declaredSourceId = submission.declaredSourceId;
			key.clientSequence = submission.clientSequence;
			key.commandId = submission.commandId;
			key.timeout = submission.timeout;
			key.options = submission.options;
			key.SetParameters(submission.parameters, submission.parameterCount);
			return key;
		}

		static DedupKey FromRecord(const CommandRecord& record)
		{
			DedupKey key;
			key.sourceId = record.authenticatedSourceId;
			key.declaredSourceId = record.declaredSourceId;
			key.clientSequence = record.clientSequence;
			key.commandId = record.commandId;
			key.timeout = record.timeout;
			key.options = record.options;
			key.parameterCount = record.parameterCount;
			if (record.parameterCount <= CommandRecord::INLINE_PARAMETER_CAPACITY)
				key.inlineParameters = record.inlineParameters;
			else
				key.extraParameters = record.extraParameters;
			return key;
		}

		bool operator==(const DedupKey& other) const
		{
			if (sourceId != other.sourceId || declaredSourceId != other.declaredSourceId ||
				clientSequence != other.clientSequence || commandId != other.commandId ||
				timeout != other.timeout || options != other.options || parameterCount != other.parameterCount)
			{
				return false;
			}
			const float* left = GetParameters();
			const float* right = other.GetParameters();
			for (std::uint32_t i = 0; i < parameterCount; ++i) {
				if (left[i] != right[i])
					return false;
			}
			return true;
		}
	};

	struct DedupKeyHash {
		std::size_t operator()(const DedupKey& key) const noexcept
		{
			std::uint64_t hash = 0xcbf29ce484222325ULL;
			auto feed = [&](const void* data, std::size_t size) {
				const auto* bytes = static_cast<const std::uint8_t*>(data);
				for (std::size_t i = 0; i < size; ++i) {
					hash ^= static_cast<std::uint64_t>(bytes[i]);
					hash *= 0x100000001b3ULL;
				}
			};
			feed(&key.sourceId, sizeof(key.sourceId));
			feed(&key.declaredSourceId, sizeof(key.declaredSourceId));
			feed(&key.clientSequence, sizeof(key.clientSequence));
			feed(&key.commandId, sizeof(key.commandId));
			feed(&key.timeout, sizeof(key.timeout));
			feed(&key.options, sizeof(key.options));
			feed(&key.parameterCount, sizeof(key.parameterCount));
			feed(key.GetParameters(), key.parameterCount * sizeof(float));
			return static_cast<std::size_t>(hash);
		}
	};

	struct DedupState {
		std::int64_t retainUntilMs = 0;
	};

	class DedupTable {
	public:
		void Configure(std::size_t maxEntries)
		{
			maxEntries_ = std::max<std::size_t>(1, maxEntries);
			std::size_t capacity = 1;
			while (capacity < maxEntries_ * 2)
				capacity <<= 1;

			slots_.assign(capacity, Slot{});
			mask_ = capacity - 1;
			count_ = 0;
		}

		bool IsDuplicate(const DedupKey& key, std::int64_t nowMs) const
		{
			const std::size_t home = DedupKeyHash{}(key) & mask_;
			for (std::size_t probe = 0; probe < slots_.size(); ++probe) {
				const Slot& slot = slots_[(home + probe) & mask_];
				if (!slot.occupied)
					return false;
				if (slot.key == key)
					return slot.retainUntilMs > nowMs;
			}
			return false;
		}

		void InsertOrUpdate(const DedupKey& key, std::int64_t nowMs, std::int64_t retainUntilMs)
		{
			const std::size_t home = DedupKeyHash{}(key) & mask_;
			const std::size_t noSlot = slots_.size();
			std::size_t reusable = noSlot;

			for (std::size_t probe = 0; probe < slots_.size(); ++probe) {
				const std::size_t index = (home + probe) & mask_;
				Slot& slot = slots_[index];

				if (!slot.occupied) {
					const std::size_t target = (reusable == noSlot ? index : reusable);
					Slot& targetSlot = slots_[target];
					if (!targetSlot.occupied)
						++count_;
					targetSlot.key = key;
					targetSlot.retainUntilMs = retainUntilMs;
					targetSlot.occupied = true;
					return;
				}

				if (slot.key == key) {
					slot.retainUntilMs = retainUntilMs;
					return;
				}

				if (slot.retainUntilMs <= nowMs && reusable == noSlot)
					reusable = index;
			}

			const std::size_t target = (reusable == noSlot ? home : reusable);
			Slot& targetSlot = slots_[target];
			if (!targetSlot.occupied)
				++count_;
			targetSlot.key = key;
			targetSlot.retainUntilMs = retainUntilMs;
			targetSlot.occupied = true;
		}

		void UpdateRetain(const DedupKey& key, std::int64_t retainUntilMs)
		{
			const std::size_t home = DedupKeyHash{}(key) & mask_;
			for (std::size_t probe = 0; probe < slots_.size(); ++probe) {
				Slot& slot = slots_[(home + probe) & mask_];
				if (!slot.occupied)
					return;
				if (slot.key == key) {
					slot.retainUntilMs = retainUntilMs;
					return;
				}
			}
		}

		std::size_t size() const { return count_; }

	private:
		struct Slot {
			DedupKey key;
			std::int64_t retainUntilMs = 0;
			bool occupied = false;
		};

		std::vector<Slot> slots_;
		std::size_t mask_ = 0;
		std::size_t count_ = 0;
		std::size_t maxEntries_ = 1;
	};

	struct SequenceKey {
		std::uint32_t sourceId = 0;
		std::uint64_t clientSequence = 0;

		bool operator==(const SequenceKey& other) const
		{
			return sourceId == other.sourceId && clientSequence == other.clientSequence;
		}
	};

	struct SequenceKeyHash {
		std::size_t operator()(const SequenceKey& key) const noexcept
		{
			std::uint64_t hash = 0x9e3779b97f4a7c15ULL;
			hash ^= static_cast<std::uint64_t>(key.sourceId) + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
			hash ^= key.clientSequence;
			hash *= 0x9e3779b97f4a7c15ULL;
			return static_cast<std::size_t>(hash);
		}
	};

	struct SequenceIndexEntry {
		std::uint64_t fingerprint = 0;
		std::int64_t retainUntilMs = 0;
	};

	static CommandQueueValidatorConfig NormalizeConfig(CommandQueueValidatorConfig config)
	{
		config.maxQueueSize = ClampSize(config.maxQueueSize, 1, ABSOLUTE_MAX_QUEUE_SIZE);
		config.maxPerSourceQueue = ClampSize(config.maxPerSourceQueue, 1, ABSOLUTE_MAX_PER_SOURCE_QUEUE);
		config.maxDedupEntries = ClampSize(config.maxDedupEntries, 1, ABSOLUTE_MAX_DEDUP_ENTRIES);
		config.maxRetainedRejections = ClampSize(config.maxRetainedRejections, 0, 4096);
		config.duplicateWindowMs = std::clamp(config.duplicateWindowMs, std::int64_t{0}, std::int64_t{3'600'000});

		config.rate.burstPerSource = static_cast<std::uint32_t>(
			std::clamp<std::uint64_t>(config.rate.burstPerSource, 1, 1'000'000));
		config.rate.refillPerSecondPerSource = static_cast<std::uint32_t>(
			std::clamp<std::uint64_t>(config.rate.refillPerSecondPerSource, 1, 1'000'000));

		config.validation.maxSourceId = std::min(config.validation.maxSourceId, std::uint32_t{255});
		config.validation.maxParameters = std::min(config.validation.maxParameters, ABSOLUTE_MAX_PARAMETERS);
		if (!(config.validation.maxAbsParameter > 0.0f) || !std::isfinite(config.validation.maxAbsParameter))
			config.validation.maxAbsParameter = 1.0e7f;

		return config;
	}

	static std::size_t ClampSize(std::size_t value, std::size_t minimum, std::size_t maximum)
	{
		return std::clamp(value, minimum, maximum);
	}

	static std::uint64_t ComputeFingerprint(const CommandSubmission& submission)
	{
		std::uint64_t hash = 0xcbf29ce484222325ULL;
		auto feedBytes = [&](const void* data, std::size_t size) {
			const auto* bytes = static_cast<const std::uint8_t*>(data);
			for (std::size_t i = 0; i < size; ++i) {
				hash ^= static_cast<std::uint64_t>(bytes[i]);
				hash *= 0x100000001b3ULL;
			}
		};

		feedBytes(&submission.authenticatedSourceId, sizeof(submission.authenticatedSourceId));
		feedBytes(&submission.declaredSourceId, sizeof(submission.declaredSourceId));
		feedBytes(&submission.clientSequence, sizeof(submission.clientSequence));
		feedBytes(&submission.commandId, sizeof(submission.commandId));
		feedBytes(&submission.timeout, sizeof(submission.timeout));
		feedBytes(&submission.options, sizeof(submission.options));
		feedBytes(&submission.parameterCount, sizeof(submission.parameterCount));
		for (std::uint32_t i = 0; i < submission.parameterCount; ++i)
			feedBytes(&submission.parameters[i], sizeof(float));

		return hash;
	}

	static bool SameCommand(const CommandRecord& record, const CommandSubmission& submission)
	{
		if (record.authenticatedSourceId != submission.authenticatedSourceId ||
			record.declaredSourceId != submission.declaredSourceId ||
			record.clientSequence != submission.clientSequence ||
			record.commandId != submission.commandId ||
			record.timeout != submission.timeout ||
			record.options != submission.options ||
			record.parameterCount != submission.parameterCount)
		{
			return false;
		}

		for (std::uint32_t i = 0; i < submission.parameterCount; ++i) {
			if (record.GetParameters()[i] != submission.parameters[i])
				return false;
		}
		return true;
	}

	CommandSubmissionResult SubmitLocked(
		const CommandSubmission& submission,
		std::int64_t nowMs,
		RejectionEvent& rejectionEvent
	)
	{
		++submittedTotal_;

		const auto reject = [&](CommandRejectReason reason, std::uint32_t detail = 0, float value = 0.0f) {
			return StoreRejectionLocked(submission, nowMs, reason, detail, value, rejectionEvent);
		};

		if (submission.parameterCount > 0 && submission.parameters == nullptr)
			return reject(CommandRejectReason::MalformedParameters, submission.parameterCount);

		if (submission.authenticatedSourceId > config_.validation.maxSourceId)
			return reject(CommandRejectReason::InvalidSource, submission.authenticatedSourceId);

		if (submission.declaredSourceId != std::numeric_limits<std::uint32_t>::max() &&
			submission.declaredSourceId != submission.authenticatedSourceId)
		{
			return reject(CommandRejectReason::SpoofedSource, submission.declaredSourceId);
		}

		if (submission.commandId < config_.validation.minCommandId ||
			submission.commandId > config_.validation.maxCommandId)
		{
			return reject(CommandRejectReason::CommandOutOfRange, static_cast<std::uint32_t>(submission.commandId));
		}

		if (submission.parameterCount > config_.validation.maxParameters)
			return reject(CommandRejectReason::TooManyParameters, submission.parameterCount);

		if ((submission.options & static_cast<std::uint8_t>(~config_.validation.allowedOptionBits)) != 0)
			return reject(CommandRejectReason::InvalidOptions, submission.options);

		for (std::uint32_t i = 0; i < submission.parameterCount; ++i) {
			const float parameter = submission.parameters[i];
			if (!std::isfinite(parameter))
				return reject(CommandRejectReason::NonFiniteParameter, i, parameter);
			if (std::fabs(parameter) > config_.validation.maxAbsParameter)
				return reject(CommandRejectReason::ParameterOutOfRange, i, parameter);
		}

		if (submission.expiresAtMs != 0 && submission.expiresAtMs <= nowMs)
			return reject(CommandRejectReason::Expired, 0, static_cast<float>(submission.expiresAtMs - nowMs));

		const std::uint64_t fingerprint = ComputeFingerprint(submission);
		const SequenceKey sequenceKey{submission.authenticatedSourceId, submission.clientSequence};

		if (config_.deduplicateSequences && submission.clientSequence != 0) {
			const auto sequenceIt = sequenceIndex_.find(sequenceKey);
			if (sequenceIt != sequenceIndex_.end() && sequenceIt->second.retainUntilMs > nowMs) {
				if (sequenceIt->second.fingerprint == fingerprint)
					return reject(CommandRejectReason::Duplicate, static_cast<std::uint32_t>(submission.clientSequence));
				return reject(CommandRejectReason::SequenceConflict, static_cast<std::uint32_t>(submission.clientSequence));
			}
			if (sequenceIt != sequenceIndex_.end())
				sequenceIndex_.erase(sequenceIt);
		}

		if (config_.deduplicateContent && submission.clientSequence == 0) {
			const DedupKey dedupKey = DedupKey::FromSubmission(submission);
			if (dedupTable_.IsDuplicate(dedupKey, nowMs))
				return reject(CommandRejectReason::Duplicate);
		}

		const std::size_t sourceQueued = PendingForSourceLocked(submission.authenticatedSourceId);
		if (sourceQueued >= config_.maxPerSourceQueue)
			return reject(CommandRejectReason::PerSourceQueueFull, static_cast<std::uint32_t>(sourceQueued));

		if (queue_.size() >= config_.maxQueueSize)
			return reject(CommandRejectReason::QueueFull, static_cast<std::uint32_t>(queue_.size()));

		if (!AllowRateLocked(submission.authenticatedSourceId, nowMs))
			return reject(CommandRejectReason::RateLimited, config_.rate.burstPerSource);

		CommandRecord record;
		record.sequence = ++nextSequence_;
		record.fingerprint = fingerprint;
		record.authenticatedSourceId = submission.authenticatedSourceId;
		record.declaredSourceId = submission.declaredSourceId;
		record.clientSequence = submission.clientSequence;
		record.commandId = submission.commandId;
		record.timeout = submission.timeout;
		record.options = submission.options;
		record.issuedAtMs = (submission.issuedAtMs == 0 ? nowMs : submission.issuedAtMs);
		record.expiresAtMs = submission.expiresAtMs;
		record.SetParameters(submission.parameters, submission.parameterCount);
		record.payload = submission.payload;

		queue_.push_back(std::move(record));
		const CommandRecord& queuedRecord = queue_.back();
		++sourceQueueSizes_[queuedRecord.authenticatedSourceId];

		const std::int64_t retainUntilMs = nowMs + config_.duplicateWindowMs;
		if (config_.deduplicateContent && queuedRecord.clientSequence == 0) {
			DedupKey dedupKey = DedupKey::FromRecord(queuedRecord);
			dedupTable_.InsertOrUpdate(dedupKey, nowMs, retainUntilMs);
		}

		if (config_.deduplicateSequences && submission.clientSequence != 0) {
			const auto insertResult = sequenceIndex_.emplace(
				sequenceKey, SequenceIndexEntry{fingerprint, retainUntilMs});
			if (insertResult.second)
				sequenceOrder_.push_back(sequenceKey);
			else
				insertResult.first->second = SequenceIndexEntry{fingerprint, retainUntilMs};
		}

		EvictDedupEntriesLocked();

		++acceptedTotal_;
		CommandSubmissionResult result;
		result.accepted = true;
		result.reason = CommandRejectReason::None;
		result.code = CommandRejectReasonName(CommandRejectReason::None);
		result.sequence = queuedRecord.sequence;
		result.queueSize = queue_.size();
		return result;
	}

	CommandSubmissionResult StoreRejectionLocked(
		const CommandSubmission& submission,
		std::int64_t nowMs,
		CommandRejectReason reason,
		std::uint32_t detail,
		float value,
		RejectionEvent& event
	)
	{
		event = RejectionEvent{};
		event.eventSequence = ++nextRejectionSequence_;
		event.atMs = nowMs;
		event.sourceId = submission.authenticatedSourceId;
		event.declaredSourceId = submission.declaredSourceId;
		event.clientSequence = submission.clientSequence;
		event.commandId = submission.commandId;
		event.reason = reason;
		event.detail = detail;
		event.value = value;

		if (config_.maxRetainedRejections > 0) {
			recentRejections_.push_back(event);
			while (recentRejections_.size() > config_.maxRetainedRejections)
				recentRejections_.pop_front();
		}

		++rejectedTotal_;
		++rejectedByReason_[static_cast<std::size_t>(reason)];

		CommandSubmissionResult result;
		result.accepted = false;
		result.reason = reason;
		result.code = CommandRejectReasonName(reason);
		result.rejectionSequence = event.eventSequence;
		result.queueSize = queue_.size();
		return result;
	}

	bool AllowRateLocked(std::uint32_t sourceId, std::int64_t nowMs)
	{
		if (!config_.rate.enabled)
			return true;

		RateState& state = rateStatesBySource_[sourceId];
		if (state.lastRefillMs < 0) {
			state.tokens = static_cast<double>(config_.rate.burstPerSource);
			state.lastRefillMs = nowMs;
		} else if (nowMs > state.lastRefillMs) {
			const double elapsedSeconds = static_cast<double>(nowMs - state.lastRefillMs) / 1000.0;
			state.tokens = std::min(
				static_cast<double>(config_.rate.burstPerSource),
				state.tokens + elapsedSeconds * static_cast<double>(config_.rate.refillPerSecondPerSource)
			);
			state.lastRefillMs = nowMs;
		}

		if (state.tokens < 1.0)
			return false;

		state.tokens -= 1.0;
		return true;
	}

	std::size_t PendingForSourceLocked(std::uint32_t sourceId) const
	{
		return (sourceId <= 255 ? sourceQueueSizes_[sourceId] : 0);
	}

	void DecrementSourceQueueLocked(std::uint32_t sourceId)
	{
		if (sourceId > 255 || sourceQueueSizes_[sourceId] == 0)
			return;
		--sourceQueueSizes_[sourceId];
	}

	void MarkDispatchedLocked(const CommandRecord& record, std::int64_t nowMs)
	{
		const std::int64_t retainUntilMs = nowMs + config_.duplicateWindowMs;
		if (record.clientSequence == 0 && config_.deduplicateContent) {
			const DedupKey key = DedupKey::FromRecord(record);
			dedupTable_.UpdateRetain(key, retainUntilMs);
		}

		if (record.clientSequence != 0) {
			const SequenceKey key{record.authenticatedSourceId, record.clientSequence};
			const auto it = sequenceIndex_.find(key);
			if (it != sequenceIndex_.end())
				it->second.retainUntilMs = retainUntilMs;
		}
	}

	void ExpireLocked(std::int64_t nowMs, std::vector<RejectionEvent>& events)
	{
		for (auto it = queue_.begin(); it != queue_.end();) {
			const CommandRecord& record = *it;
			if (record.expiresAtMs == 0 || record.expiresAtMs > nowMs) {
				++it;
				continue;
			}

			RejectionEvent event;
			CommandSubmission expiredSubmission;
			expiredSubmission.authenticatedSourceId = record.authenticatedSourceId;
			expiredSubmission.declaredSourceId = record.declaredSourceId;
			expiredSubmission.clientSequence = record.clientSequence;
			expiredSubmission.commandId = record.commandId;
			StoreRejectionLocked(
				expiredSubmission,
				nowMs,
				CommandRejectReason::Expired,
				0,
				static_cast<float>(record.expiresAtMs - nowMs),
				event
			);
			++expiredTotal_;
			events.push_back(event);

			DecrementSourceQueueLocked(record.authenticatedSourceId);
			if (record.clientSequence != 0)
				sequenceIndex_.erase(SequenceKey{record.authenticatedSourceId, record.clientSequence});

			it = queue_.erase(it);
		}
	}

	void EvictDedupEntriesLocked()
	{
		while (sequenceIndex_.size() > config_.maxDedupEntries && !sequenceOrder_.empty()) {
			const SequenceKey oldest = sequenceOrder_.front();
			sequenceOrder_.pop_front();
			sequenceIndex_.erase(oldest);
		}
	}

	void EmitRejection(const RejectionEvent& event)
	{
		if (!rejectionObserver_)
			return;
		try {
			rejectionObserver_(event);
		} catch (...) {
			std::lock_guard<std::mutex> lock(mutex_);
			++observerErrorCount_;
		}
	}

	CommandQueueValidatorConfig config_;
	CommandRejectionObserver rejectionObserver_;

	mutable std::mutex mutex_;
	std::deque<QueuedCommand> queue_;
	std::array<std::size_t, 256> sourceQueueSizes_{};

	std::unordered_map<SequenceKey, SequenceIndexEntry, SequenceKeyHash> sequenceIndex_;
	std::deque<SequenceKey> sequenceOrder_;
	DedupTable dedupTable_;
	std::array<RateState, 256> rateStatesBySource_{};

	std::deque<RejectionEvent> recentRejections_;

	std::uint64_t nextSequence_ = 0;
	std::uint64_t nextRejectionSequence_ = 0;
	std::uint64_t submittedTotal_ = 0;
	std::uint64_t acceptedTotal_ = 0;
	std::uint64_t rejectedTotal_ = 0;
	std::uint64_t expiredTotal_ = 0;
	std::uint64_t dispatchedTotal_ = 0;
	std::atomic<std::uint64_t> observerErrorCount_{0};
	std::array<std::uint64_t, static_cast<std::size_t>(CommandRejectReason::Count)> rejectedByReason_{};
};

} // namespace netcode

#endif
