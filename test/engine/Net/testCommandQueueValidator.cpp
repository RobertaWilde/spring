/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

#include "Net/CommandQueueValidator.h"

#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace netcode;

namespace {

constexpr int TEST_CMD_STOP = 0;
constexpr int TEST_CMD_MOVE = 10;
constexpr int TEST_CMD_ATTACK = 20;

CommandQueueValidatorConfig TestConfig()
{
	CommandQueueValidatorConfig config;
	config.rate.enabled = false;
	config.duplicateWindowMs = 60'000;
	return config;
}

CommandSubmission MakeMoveSubmission(std::uint32_t source, int commandId, const std::vector<float>& params)
{
	CommandSubmission submission;
	submission.authenticatedSourceId = source;
	submission.declaredSourceId = source;
	submission.commandId = commandId;
	submission.parameters = params.data();
	submission.parameterCount = static_cast<std::uint32_t>(params.size());
	return submission;
}

} // namespace

TEST_CASE("small command batches remain FIFO and execute exactly once")
{
	CommandQueueValidator validator(TestConfig());
	std::vector<float> params = {12.0f, 34.0f, 56.0f};

	for (int i = 0; i < 10; ++i) {
		auto submission = MakeMoveSubmission(1, 1'000 + i, params);
		const auto result = validator.Submit(submission, 1'000);
		REQUIRE(result.accepted);
		CHECK(result.sequence == static_cast<std::uint64_t>(i + 1));
	}

	CHECK(validator.Size() == 10);

	const std::vector<QueuedCommand> ready = validator.DrainReady(1'000);
	REQUIRE(ready.size() == 10);

	for (int i = 0; i < 10; ++i) {
		CHECK(ready[i].sequence == static_cast<std::uint64_t>(i + 1));
		CHECK(ready[i].commandId == 1'000 + i);
		CHECK(ready[i].parameterCount == params.size());
		for (std::size_t p = 0; p < params.size(); ++p)
			CHECK(ready[i].GetParameters()[p] == params[p]);
	}

	const CommandQueueStatistics stats = validator.GetStatistics();
	CHECK(stats.submittedTotal == 10);
	CHECK(stats.acceptedTotal == 10);
	CHECK(stats.dispatchedTotal == 10);
	CHECK(stats.rejectedTotal == 0);
	CHECK(validator.Size() == 0);
}

TEST_CASE("individual PopFront also preserves order and ownership")
{
	CommandQueueValidator validator(TestConfig());
	std::vector<float> params = {1.0f, 2.0f};

	for (int i = 0; i < 5; ++i)
		REQUIRE(validator.Submit(MakeMoveSubmission(2, 2'000 + i, params), 0).accepted);

	for (int i = 0; i < 5; ++i) {
		QueuedCommand record;
		REQUIRE(validator.PopFront(record, 10));
		CHECK(record.commandId == 2'000 + i);
	}

	QueuedCommand missing;
	CHECK_FALSE(validator.PopFront(missing, 10));
}

TEST_CASE("flood burst is rate limited while accepted commands stay ordered")
{
	CommandQueueValidatorConfig config = TestConfig();
	config.rate.enabled = true;
	config.rate.burstPerSource = 128;
	config.rate.refillPerSecondPerSource = 1;
	CommandQueueValidator validator(config);

	std::vector<float> param = {0.0f};
	int accepted = 0;
	int rateRejected = 0;

	for (int i = 0; i < 1'000; ++i) {
		param[0] = static_cast<float>(i);
		auto submission = MakeMoveSubmission(3, 3'000 + i, param);
		const auto result = validator.Submit(submission, 0);
		if (result.accepted) {
			++accepted;
		} else {
			CHECK(result.reason == CommandRejectReason::RateLimited);
			++rateRejected;
		}
	}

	CHECK(accepted == 128);
	CHECK(rateRejected == 872);

	const std::vector<QueuedCommand> ready = validator.DrainReady(0);
	REQUIRE(ready.size() == 128);
	for (int i = 0; i < 128; ++i)
		CHECK(ready[i].commandId == 3'000 + i);

	const CommandQueueStatistics stats = validator.GetStatistics();
	CHECK(stats.rejectedByReason[static_cast<std::size_t>(CommandRejectReason::RateLimited)] == 872);
	CHECK_FALSE(validator.GetRecentRejections().empty());
}

TEST_CASE("queue has an enforced hard cap and overflow is observable")
{
	CommandQueueValidatorConfig config = TestConfig();
	config.maxQueueSize = 32;
	config.maxPerSourceQueue = 1'000;
	config.maxDedupEntries = 10'000;
	config.deduplicateContent = false;
	CommandQueueValidator validator(config);

	std::vector<float> param = {1.0f};
	int accepted = 0;
	int fullRejections = 0;

	for (int i = 0; i < 100; ++i) {
		param[0] = static_cast<float>(i);
		auto submission = MakeMoveSubmission(4, 4'000 + i, param);
		const auto result = validator.Submit(submission, 100);
		if (result.accepted)
			++accepted;
		else {
			CHECK(result.reason == CommandRejectReason::QueueFull);
			++fullRejections;
		}
	}

	CHECK(accepted == 32);
	CHECK(fullRejections == 68);
	CHECK(validator.Size() == 32);
	CHECK(validator.PendingForSource(4) == 32);

	const auto events = validator.GetRecentRejections();
	REQUIRE(events.size() == 68);
	CHECK(events.back().reason == CommandRejectReason::QueueFull);
	CHECK(std::string(CommandRejectReasonName(events.back().reason)) == "QUEUE_FULL");

	CommandQueueValidatorConfig oversized;
	oversized.maxQueueSize = 1'000'000;
	oversized.maxPerSourceQueue = 1'000'000;
	oversized.maxDedupEntries = 1'000'000;
	CommandQueueValidator absoluteCapValidator(oversized);
	CHECK(absoluteCapValidator.GetConfig().maxQueueSize == CommandQueueValidator::ABSOLUTE_MAX_QUEUE_SIZE);
	CHECK(absoluteCapValidator.GetConfig().maxPerSourceQueue == CommandQueueValidator::ABSOLUTE_MAX_PER_SOURCE_QUEUE);
	CHECK(absoluteCapValidator.GetConfig().maxDedupEntries == CommandQueueValidator::ABSOLUTE_MAX_DEDUP_ENTRIES);
}

TEST_CASE("exact duplicate commands are coalesced and can be accepted after the dedup window")
{
	CommandQueueValidatorConfig config = TestConfig();
	config.duplicateWindowMs = 10'000;
	CommandQueueValidator validator(config);
	std::vector<float> params = {100.0f, 200.0f, 300.0f};
	const auto submission = MakeMoveSubmission(5, TEST_CMD_MOVE, params);

	REQUIRE(validator.Submit(submission, 0).accepted);
	for (int i = 0; i < 4; ++i) {
		const auto duplicate = validator.Submit(submission, 10 + i);
		CHECK_FALSE(duplicate.accepted);
		CHECK(duplicate.reason == CommandRejectReason::Duplicate);
	}

	std::vector<QueuedCommand> firstBatch = validator.DrainReady(1'000);
	REQUIRE(firstBatch.size() == 1);
	CHECK(firstBatch[0].commandId == TEST_CMD_MOVE);

	CHECK_FALSE(validator.Submit(submission, 5'000).accepted);
	CHECK(validator.Submit(submission, 11'001).accepted);

	std::vector<QueuedCommand> secondBatch = validator.DrainReady(11'001);
	REQUIRE(secondBatch.size() == 1);
	CHECK(secondBatch[0].sequence == 2);

	const CommandQueueStatistics stats = validator.GetStatistics();
	CHECK(stats.acceptedTotal == 2);
	CHECK(stats.rejectedByReason[static_cast<std::size_t>(CommandRejectReason::Duplicate)] == 5);
}

TEST_CASE("client sequence retries are idempotent and conflicting payloads are rejected")
{
	CommandQueueValidator validator(TestConfig());
	std::vector<float> firstParams = {1.0f, 2.0f};
	std::vector<float> changedParams = {3.0f, 4.0f};

	CommandSubmission retry = MakeMoveSubmission(6, TEST_CMD_ATTACK, firstParams);
	retry.clientSequence = 777;
	REQUIRE(validator.Submit(retry, 0).accepted);
	REQUIRE(validator.Submit(retry, 1).accepted == false);
	CHECK(validator.Submit(retry, 2).reason == CommandRejectReason::Duplicate);

	CommandSubmission conflict = MakeMoveSubmission(6, TEST_CMD_ATTACK, changedParams);
	conflict.clientSequence = 777;
	const auto conflictResult = validator.Submit(conflict, 3);
	CHECK_FALSE(conflictResult.accepted);
	CHECK(conflictResult.reason == CommandRejectReason::SequenceConflict);

	const auto ready = validator.DrainReady(10);
	REQUIRE(ready.size() == 1);
	CHECK(ready[0].parameterCount == firstParams.size());
	for (std::size_t p = 0; p < firstParams.size(); ++p)
		CHECK(ready[0].GetParameters()[p] == firstParams[p]);
}

TEST_CASE("expired commands are removed and counted without executing")
{
	CommandQueueValidator validator(TestConfig());
	std::vector<float> params = {1.0f};

	CommandSubmission alreadyExpired = MakeMoveSubmission(7, 701, params);
	alreadyExpired.expiresAtMs = 100;
	const auto immediate = validator.Submit(alreadyExpired, 100);
	CHECK_FALSE(immediate.accepted);
	CHECK(immediate.reason == CommandRejectReason::Expired);

	CommandSubmission first = MakeMoveSubmission(7, 702, params);
	first.expiresAtMs = 100;
	CommandSubmission surviving = MakeMoveSubmission(7, 703, params);
	CommandSubmission third = MakeMoveSubmission(7, 704, params);
	third.expiresAtMs = 50;

	REQUIRE(validator.Submit(first, 0).accepted);
	REQUIRE(validator.Submit(surviving, 0).accepted);
	REQUIRE(validator.Submit(third, 0).accepted);

	const std::size_t removed = validator.DrainExpired(100);
	CHECK(removed == 2);

	const std::vector<QueuedCommand> ready = validator.DrainReady(100);
	REQUIRE(ready.size() == 1);
	CHECK(ready[0].commandId == 703);

	const CommandQueueStatistics stats = validator.GetStatistics();
	CHECK(stats.expiredTotal == 2);
	CHECK(stats.rejectedByReason[static_cast<std::size_t>(CommandRejectReason::Expired)] == 3);
}

TEST_CASE("forged, malformed and out-of-range input is rejected without escaping")
{
	CommandQueueValidatorConfig config = TestConfig();
	config.validation.maxSourceId = 10;
	config.validation.maxParameters = 2;
	config.validation.maxAbsParameter = 10.0f;
	config.validation.allowedOptionBits = 0xFC;
	CommandQueueValidator validator(config);

	std::vector<float> params = {1.0f, 2.0f, 3.0f};

	CommandSubmission spoofed = MakeMoveSubmission(1, TEST_CMD_MOVE, params);
	spoofed.declaredSourceId = 2;
	CHECK(validator.Submit(spoofed, 0).reason == CommandRejectReason::SpoofedSource);

	CommandSubmission badSource = MakeMoveSubmission(11, TEST_CMD_MOVE, params);
	CHECK(validator.Submit(badSource, 0).reason == CommandRejectReason::InvalidSource);

	CommandSubmission nullParams;
	nullParams.authenticatedSourceId = 1;
	nullParams.declaredSourceId = 1;
	nullParams.parameterCount = 2;
	CHECK(validator.Submit(nullParams, 0).reason == CommandRejectReason::MalformedParameters);

	CommandSubmission tooMany = MakeMoveSubmission(1, TEST_CMD_MOVE, params);
	CHECK(validator.Submit(tooMany, 0).reason == CommandRejectReason::TooManyParameters);

	std::vector<float> nanParams = {std::numeric_limits<float>::quiet_NaN()};
	CHECK(validator.Submit(MakeMoveSubmission(1, TEST_CMD_MOVE, nanParams), 0).reason ==
		CommandRejectReason::NonFiniteParameter);

	std::vector<float> infParams = {std::numeric_limits<float>::infinity()};
	CHECK(validator.Submit(MakeMoveSubmission(1, TEST_CMD_MOVE, infParams), 0).reason ==
		CommandRejectReason::NonFiniteParameter);

	std::vector<float> outOfRange = {11.0f};
	CHECK(validator.Submit(MakeMoveSubmission(1, TEST_CMD_MOVE, outOfRange), 0).reason ==
		CommandRejectReason::ParameterOutOfRange);

	CommandSubmission badOptions = MakeMoveSubmission(1, TEST_CMD_MOVE, outOfRange);
	badOptions.parameters = params.data();
	badOptions.parameterCount = 0;
	badOptions.options = 0x01;
	CHECK(validator.Submit(badOptions, 0).reason == CommandRejectReason::InvalidOptions);

	CommandSubmission badCommand = MakeMoveSubmission(1, 2'000'000, outOfRange);
	CHECK(validator.Submit(badCommand, 0).reason == CommandRejectReason::CommandOutOfRange);

	CHECK(validator.Size() == 0);
	const CommandQueueStatistics stats = validator.GetStatistics();
	CHECK(stats.acceptedTotal == 0);
	CHECK(stats.rejectedTotal >= 9);
}

TEST_CASE("rejection observation is bounded and observer exceptions are isolated")
{
	int observedEvents = 0;
	CommandQueueValidatorConfig config = TestConfig();
	config.maxRetainedRejections = 3;
	config.validation.maxSourceId = 10;

	CommandQueueValidator validator(config, [&](const RejectionEvent& event) {
		++observedEvents;
		CHECK(event.reason == CommandRejectReason::InvalidSource);
		throw std::runtime_error("observer failure must not escape Submit");
	});

	for (std::uint32_t source = 11; source < 16; ++source) {
		CommandSubmission submission;
		submission.authenticatedSourceId = source;
		submission.declaredSourceId = source;
		const auto result = validator.Submit(submission, source);
		CHECK_FALSE(result.accepted);
		CHECK(result.reason == CommandRejectReason::InvalidSource);
	}

	CHECK(observedEvents == 5);
	const std::vector<RejectionEvent> events = validator.GetRecentRejections();
	REQUIRE(events.size() == 3);
	CHECK(events.front().eventSequence == 3);
	CHECK(events.back().eventSequence == 5);
	CHECK(validator.GetStatistics().observerErrors == 5);
}

TEST_CASE("payload ownership is preserved through the queue")
{
	CommandQueueValidator validator(TestConfig());
	auto payload = std::make_shared<int>('S');
	CommandSubmission submission = MakeMoveSubmission(8, TEST_CMD_STOP, {});
	submission.payload = payload;
	REQUIRE(validator.Submit(submission, 0).accepted);

	const auto ready = validator.DrainReady(0);
	REQUIRE(ready.size() == 1);
	auto restored = std::static_pointer_cast<const int>(ready[0].payload);
	REQUIRE(restored != nullptr);
	CHECK(*restored == 'S');
}

TEST_CASE("one hundred concurrent players submit without loss or per-player reordering")
{
	CommandQueueValidatorConfig config;
	config.maxQueueSize = CommandQueueValidator::ABSOLUTE_MAX_QUEUE_SIZE;
	config.maxPerSourceQueue = CommandQueueValidator::ABSOLUTE_MAX_PER_SOURCE_QUEUE;
	config.maxDedupEntries = CommandQueueValidator::ABSOLUTE_MAX_DEDUP_ENTRIES;
	config.maxRetainedRejections = 0;
	config.rate.enabled = false;
	config.duplicateWindowMs = 60'000;
	CommandQueueValidator validator(config);

	constexpr int players = 100;
	constexpr int commandsPerPlayer = 200;
	std::vector<std::thread> producers;
	producers.reserve(players);
	std::atomic<int> acceptedCount{0};
	std::atomic<int> rejectedCount{0};

	for (int player = 0; player < players; ++player) {
		producers.emplace_back([&, player]() {
			std::vector<float> parameters(2);
			for (int index = 0; index < commandsPerPlayer; ++index) {
				parameters[0] = static_cast<float>(player);
				parameters[1] = static_cast<float>(index);

				CommandSubmission submission;
				submission.authenticatedSourceId = static_cast<std::uint32_t>(player);
				submission.declaredSourceId = static_cast<std::uint32_t>(player);
				submission.clientSequence = static_cast<std::uint64_t>(index + 1);
				submission.commandId = 100'000 + player * 1'000 + index;
				submission.parameters = parameters.data();
				submission.parameterCount = static_cast<std::uint32_t>(parameters.size());

				const auto result = validator.Submit(submission, 1'000);
				if (result.accepted)
					++acceptedCount;
				else
					++rejectedCount;
			}
		});
	}

	for (std::thread& thread : producers)
		thread.join();

	CHECK(acceptedCount.load() == players * commandsPerPlayer);
	CHECK(rejectedCount.load() == 0);
	CHECK(validator.Size() == static_cast<std::size_t>(players * commandsPerPlayer));

	const std::vector<QueuedCommand> ready = validator.DrainReady(1'000);
	REQUIRE(ready.size() == static_cast<std::size_t>(players * commandsPerPlayer));

	std::map<std::uint32_t, std::vector<std::uint64_t>> sequencesByPlayer;
	std::map<std::uint32_t, std::vector<std::int32_t>> commandsByPlayer;
	for (const QueuedCommand& record : ready) {
		sequencesByPlayer[record.authenticatedSourceId].push_back(record.clientSequence);
		commandsByPlayer[record.authenticatedSourceId].push_back(record.commandId);
	}

	REQUIRE(sequencesByPlayer.size() == players);
	for (int player = 0; player < players; ++player) {
		const auto& sequences = sequencesByPlayer[static_cast<std::uint32_t>(player)];
		const auto& commands = commandsByPlayer[static_cast<std::uint32_t>(player)];
		REQUIRE(sequences.size() == commandsPerPlayer);
		REQUIRE(commands.size() == commandsPerPlayer);
		for (int index = 0; index < commandsPerPlayer; ++index) {
			CHECK(sequences[index] == static_cast<std::uint64_t>(index + 1));
			CHECK(commands[index] == 100'000 + player * 1'000 + index);
		}
	}

	CHECK(validator.GetStatistics().acceptedTotal == players * commandsPerPlayer);
	CHECK(validator.GetStatistics().dispatchedTotal == players * commandsPerPlayer);
}

TEST_CASE("concurrent consumers drain every accepted command exactly once")
{
	CommandQueueValidatorConfig config;
	config.maxQueueSize = CommandQueueValidator::ABSOLUTE_MAX_QUEUE_SIZE;
	config.maxPerSourceQueue = CommandQueueValidator::ABSOLUTE_MAX_PER_SOURCE_QUEUE;
	config.maxDedupEntries = CommandQueueValidator::ABSOLUTE_MAX_DEDUP_ENTRIES;
	config.rate.enabled = false;
	CommandQueueValidator validator(config);

	constexpr int producers = 8;
	constexpr int perProducer = 500;
	std::vector<std::thread> producerThreads;
	std::atomic<std::uint64_t> producerAccepted{0};
	std::atomic<std::uint64_t> producerRejected{0};
	for (int producer = 0; producer < producers; ++producer) {
		producerThreads.emplace_back([&, producer]() {
			std::vector<float> params = {static_cast<float>(producer)};
			for (int i = 0; i < perProducer; ++i) {
				params[0] = static_cast<float>(producer * perProducer + i);
				auto submission = MakeMoveSubmission(
					static_cast<std::uint32_t>(producer), 500'000 + producer * perProducer + i, params);
				submission.clientSequence = static_cast<std::uint64_t>(i + 1);
				const auto result = validator.Submit(submission, 0);
				if (result.accepted)
					++producerAccepted;
				else
					++producerRejected;
			}
		});
	}
	for (std::thread& thread : producerThreads)
		thread.join();
	REQUIRE(producerAccepted.load() == static_cast<std::uint64_t>(producers * perProducer));
	CHECK(producerRejected.load() == 0);

	constexpr int consumers = 8;
	std::vector<std::vector<QueuedCommand>> output(consumers);
	std::vector<std::thread> consumerThreads;
	std::atomic<std::uint64_t> consumed{0};

	for (int consumer = 0; consumer < consumers; ++consumer) {
		consumerThreads.emplace_back([&, consumer]() {
			QueuedCommand record;
			while (validator.PopFront(record, 1'000)) {
				output[consumer].push_back(record);
				++consumed;
			}
		});
	}
	for (std::thread& thread : consumerThreads)
		thread.join();

	CHECK(consumed.load() == producers * perProducer);

	std::unordered_set<std::uint64_t> sequences;
	sequences.reserve(producers * perProducer);
	for (const auto& batch : output) {
		for (const QueuedCommand& record : batch) {
			CHECK(sequences.insert(record.sequence).second);
		}
	}
	CHECK(sequences.size() == producers * perProducer);
}
