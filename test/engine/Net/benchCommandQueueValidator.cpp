/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Net/CommandQueueValidator.h"
#include "System/Net/LoopbackConnection.h"
#include "System/Net/UnpackPacket.h"
#include "Net/Protocol/NetMessageTypes.h"

#define private public
#include "Sim/Units/CommandAI/CommandQueue.h"
#undef private

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <vector>

using namespace netcode;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int MICRO_COMMANDS = 4000;
constexpr int RELAY_COMMANDS = 1000;
constexpr int RELAY_PLAYERS = 100;
constexpr int REPETITIONS = 11;

double NanosecondsPerCommand(Clock::time_point start, Clock::time_point finish, int commands)
{
	return std::chrono::duration_cast<std::chrono::duration<double, std::nano>>(finish - start).count() / commands;
}

double Median(std::vector<double> values)
{
	std::sort(values.begin(), values.end());
	return values[values.size() / 2];
}

std::shared_ptr<RawPacket> MakeCommandPacket(int seed)
{
	constexpr std::uint32_t parameterCount = 3;
	const std::uint32_t packetSize =
		3 + sizeof(std::uint8_t) + sizeof(std::int32_t) * 2 + sizeof(std::uint8_t) +
		sizeof(std::uint32_t) + parameterCount * sizeof(float);

	auto packet = std::make_shared<RawPacket>(packetSize, NETMSG_COMMAND);
	const std::uint16_t wireSize = static_cast<std::uint16_t>(packetSize);
	const std::uint8_t playerNum = 7;
	const std::uint8_t options = 0;
	const std::int32_t commandID = CMD_MOVE;
	const std::int32_t timeout = std::numeric_limits<std::int32_t>::max();

	*packet << wireSize << playerNum << commandID << timeout << options << parameterCount;
	const std::array<float, parameterCount> parameters = {
		static_cast<float>(seed), 2.0f, 3.0f
	};
	for (float parameter : parameters)
		*packet << parameter;

	return packet;
}

std::vector<std::shared_ptr<CLoopbackConnection>> MakeLoopbackPlayers()
{
	std::vector<std::shared_ptr<CLoopbackConnection>> players;
	players.reserve(RELAY_PLAYERS);
	for (int i = 0; i < RELAY_PLAYERS; ++i)
		players.emplace_back(std::make_shared<CLoopbackConnection>());
	return players;
}

void BenchmarkMicroQueue(std::uint64_t& sink)
{
	std::vector<double> legacySamples;
	std::vector<double> validatorSamples;
	legacySamples.reserve(REPETITIONS);
	validatorSamples.reserve(REPETITIONS);

	CommandQueueValidatorConfig config;
	config.rate.enabled = false;
	config.maxQueueSize = CommandQueueValidator::ABSOLUTE_MAX_QUEUE_SIZE;
	config.maxPerSourceQueue = CommandQueueValidator::ABSOLUTE_MAX_PER_SOURCE_QUEUE;
	config.maxDedupEntries = CommandQueueValidator::ABSOLUTE_MAX_DEDUP_ENTRIES;
	config.maxRetainedRejections = 0;
	config.duplicateWindowMs = 60'000;

	for (int repetition = 0; repetition < REPETITIONS; ++repetition) {
		{
			CCommandQueue legacyQueue;
			Command templateCommand(CMD_MOVE, 0, float3(1.0f, 2.0f, 3.0f));

			const auto start = Clock::now();
			for (int i = 0; i < MICRO_COMMANDS; ++i) {
				Command command = templateCommand;
				command.SetParam(0, static_cast<float>(i));
				legacyQueue.push_back(command);
			}
			const auto finish = Clock::now();
			legacySamples.push_back(NanosecondsPerCommand(start, finish, MICRO_COMMANDS));
			sink += legacyQueue.size();
		}

		{
			CommandQueueValidator validator(config);
			std::array<float, 3> parameters = {0.0f, 2.0f, 3.0f};
			const std::int64_t nowMs = 1'000 + repetition * 100'000;

			const auto start = Clock::now();
			for (int i = 0; i < MICRO_COMMANDS; ++i) {
				parameters[0] = static_cast<float>(i);
				CommandSubmission submission;
				submission.authenticatedSourceId = 1;
				submission.declaredSourceId = 1;
				submission.commandId = CMD_MOVE;
				submission.parameters = parameters.data();
				submission.parameterCount = static_cast<std::uint32_t>(parameters.size());

				const CommandSubmissionResult result = validator.Submit(submission, nowMs + i);
				if (!result.accepted) {
					std::fprintf(stderr, "validator micro benchmark rejected command %d: %s\n", i, result.code);
					std::exit(2);
				}
			}
			const auto finish = Clock::now();
			validatorSamples.push_back(NanosecondsPerCommand(start, finish, MICRO_COMMANDS));
			sink += validator.Size();
			validator.DrainReady(nowMs + MICRO_COMMANDS);
		}
	}

	const double legacyMedian = Median(legacySamples);
	const double validatorMedian = Median(validatorSamples);
	std::printf("micro_existing_CCommandQueue_push_back_ns=%.3f\n", legacyMedian);
	std::printf("micro_CommandQueueValidator_Submit_ns=%.3f\n", validatorMedian);
	std::printf("micro_overhead_ratio=%.4f gate=1.1000 result=%s\n",
		validatorMedian / legacyMedian,
		(validatorMedian / legacyMedian <= 1.1 ? "PASS" : "REPORT_ONLY"));
}

void BenchmarkServerRelay(std::uint64_t& sink)
{
	std::vector<double> legacySamples;
	std::vector<double> validatedSamples;
	legacySamples.reserve(REPETITIONS);
	validatedSamples.reserve(REPETITIONS);

	CommandQueueValidatorConfig config;
	config.rate.enabled = true;
	config.rate.burstPerSource = 512;
	config.rate.refillPerSecondPerSource = 512;
	config.maxQueueSize = 4096;
	config.maxPerSourceQueue = 256;
	config.maxDedupEntries = 16384;
	config.maxRetainedRejections = 0;
	config.duplicateWindowMs = 60'000;

	for (int repetition = 0; repetition < REPETITIONS; ++repetition) {
		std::vector<std::shared_ptr<RawPacket>> packets(RELAY_COMMANDS);
		for (int i = 0; i < RELAY_COMMANDS; ++i)
			packets[i] = MakeCommandPacket(repetition * RELAY_COMMANDS + i);

		{
			std::vector<std::shared_ptr<CLoopbackConnection>> players = MakeLoopbackPlayers();
			const auto start = Clock::now();

			for (const std::shared_ptr<RawPacket>& packet : packets) {
				UnpackPacket pckt(packet, 3);
				std::uint8_t playerNum = 0;
				pckt >> playerNum;
				if (playerNum != 7)
					std::abort();

				for (const std::shared_ptr<CLoopbackConnection>& player : players)
					player->SendData(packet);
			}

			const auto finish = Clock::now();
			legacySamples.push_back(NanosecondsPerCommand(start, finish, RELAY_COMMANDS));
			for (const auto& player : players)
				sink += player->GetPacketQueueSize();
		}

		{
			std::vector<std::shared_ptr<CLoopbackConnection>> players = MakeLoopbackPlayers();
			CommandQueueValidator validator(config);
			std::array<float, 3> parameters{};
			const std::int64_t baseNowMs = 1'000 + repetition * 100'000;

			const auto start = Clock::now();
			for (int i = 0; i < RELAY_COMMANDS; ++i) {
				const std::shared_ptr<RawPacket>& packet = packets[i];
				UnpackPacket pckt(packet, 3);
				std::uint8_t wirePlayerNum = 0;
				std::int32_t commandID = 0;
				std::int32_t timeout = 0;
				std::uint8_t options = 0;
				std::uint32_t numParams = 0;
				pckt >> wirePlayerNum;
				pckt >> commandID;
				pckt >> timeout;
				pckt >> options;
				pckt >> numParams;
				for (std::uint32_t p = 0; p < numParams; ++p)
					pckt >> parameters[p];

				CommandSubmission submission;
				submission.authenticatedSourceId = 7;
				submission.declaredSourceId = wirePlayerNum;
				submission.commandId = commandID;
				submission.timeout = timeout;
				submission.options = options;
				submission.parameters = parameters.data();
				submission.parameterCount = numParams;
				submission.payload = packet;

				const std::int64_t nowMs = baseNowMs + i;
				const CommandSubmissionResult result = validator.Submit(submission, nowMs);
				if (!result.accepted) {
					std::fprintf(stderr, "relay benchmark rejected command %d: %s\n", i, result.code);
					std::exit(2);
				}

				QueuedCommand record;
				while (validator.PopFront(record, nowMs)) {
					const std::shared_ptr<const RawPacket> rawPacket =
						std::static_pointer_cast<const RawPacket>(record.payload);
					for (const std::shared_ptr<CLoopbackConnection>& player : players)
						player->SendData(rawPacket);
				}
			}

			const auto finish = Clock::now();
			validatedSamples.push_back(NanosecondsPerCommand(start, finish, RELAY_COMMANDS));
			for (const auto& player : players)
				sink += player->GetPacketQueueSize();
		}
	}

	const double legacyMedian = Median(legacySamples);
	const double validatedMedian = Median(validatedSamples);
	const double ratio = validatedMedian / legacyMedian;
	std::printf("server_relay_100_players_existing_ns=%.3f\n", legacyMedian);
	std::printf("server_relay_100_players_validated_ns=%.3f\n", validatedMedian);
	std::printf("server_relay_overhead_ratio=%.4f gate=1.1000 result=%s\n",
		ratio, ratio <= 1.1 ? "PASS" : "FAIL");
}

} // namespace

int main()
{
	std::uint64_t sink = 0;
	BenchmarkMicroQueue(sink);
	BenchmarkServerRelay(sink);
	std::printf("checksum_sink=%llu\n", static_cast<unsigned long long>(sink));
	return 0;
}
