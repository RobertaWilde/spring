/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "GameServer.h"

#include "GameParticipant.h"
#include "System/Log/ILog.h"
#include "System/MsgStrings.h"
#include "System/SpringFormat.h"
#include "System/Net/UnpackPacket.h"
#include "Net/Protocol/BaseNetProtocol.h"

#include <exception>
#include <limits>
#include <vector>

void CGameServer::LogCommandQueueRejection(const netcode::RejectionEvent& event)
{
	const spring_time now = spring_now();
	const bool logNow = (
		!spring_istime(lastCommandRejectionLogTime) ||
		spring_diffmsecs(now, lastCommandRejectionLogTime) >= 1000
	);

	++commandRejectionSuppressedLogs;
	if (!logNow)
		return;

	const std::uint64_t reportedEvents = commandRejectionSuppressedLogs;
	lastCommandRejectionLogTime = now;
	commandRejectionSuppressedLogs = 0;

	LOG_L(
		L_WARNING,
		"[GameServer][CommandQueue] rejected player=%u declared=%u cmd=%d reason=%s detail=%u value=%.3g events_in_window=%llu",
		event.sourceId,
		event.declaredSourceId,
		event.commandId,
		netcode::CommandRejectReasonName(event.reason),
		event.detail,
		event.value,
		static_cast<unsigned long long>(reportedEvents)
	);
}

void CGameServer::HandleNetCommandPacket(
	std::shared_ptr<const netcode::RawPacket> packet,
	unsigned playerNum
)
{
	try {
		netcode::UnpackPacket pckt(packet, 3);
		std::uint8_t wirePlayerNum = 0;
		pckt >> wirePlayerNum;

		if (wirePlayerNum != playerNum) {
			Message(spring::format(WrongPlayer, NETMSG_COMMAND, playerNum, static_cast<unsigned>(wirePlayerNum)));
			return;
		}

		std::int32_t commandID = 0;
		std::int32_t timeout = std::numeric_limits<std::int32_t>::max();
		std::uint8_t options = 0;
		std::uint32_t numParams = 0;
		pckt >> commandID;
		pckt >> timeout;
		pckt >> options;
		pckt >> numParams;

		// Layout after the 3-byte message/size header and 1-byte player ID:
		// int32 commandID, int32 timeout, uint8 options, uint32 numParams.
		constexpr std::size_t paramsOffset = 3 + sizeof(std::uint8_t) +
			sizeof(std::int32_t) + sizeof(std::int32_t) + sizeof(std::uint8_t) + sizeof(std::uint32_t);
		const std::size_t availableParamBytes =
			(packet->length >= paramsOffset ? static_cast<std::size_t>(packet->length) - paramsOffset : 0);

		if (static_cast<std::uint64_t>(numParams) > availableParamBytes / sizeof(float))
			throw netcode::UnpackPacketException("Command parameter count exceeds packet length");

		std::vector<float> parameters;
		parameters.reserve(numParams);
		for (std::uint32_t i = 0; i < numParams; ++i) {
			float parameter = 0.0f;
			pckt >> parameter;
			parameters.push_back(parameter);
		}

		netcode::CommandSubmission submission;
		submission.authenticatedSourceId = playerNum;
		submission.declaredSourceId = wirePlayerNum;
		submission.commandId = commandID;
		submission.timeout = timeout;
		submission.options = options;
		submission.parameters = parameters.data();
		submission.parameterCount = numParams;
		submission.payload = packet;

		const std::int64_t nowMs = netcode::CommandQueueValidator::NowMilliseconds();
		const netcode::CommandSubmissionResult result = commandQueueValidator->Submit(submission, nowMs);
		if (!result.accepted)
			return;

		// The server is a relay: release the admitted command immediately so the
		// bounded queue acts as a validation/backpressure boundary, not a delay.
		netcode::QueuedCommand record;
		while (commandQueueValidator->PopFront(record, nowMs)) {
			const std::shared_ptr<const netcode::RawPacket> rawPacket =
				std::static_pointer_cast<const netcode::RawPacket>(record.payload);
			if (rawPacket != nullptr)
				Broadcast(rawPacket);
		}
	} catch (const netcode::UnpackPacketException& ex) {
		Message(spring::format("Player %s sent invalid Command: %s", players[playerNum].name.c_str(), ex.what()));
	} catch (const std::exception& ex) {
		LOG_L(L_ERROR, "[GameServer::%s] command queue handling failed for player %u: %s",
			__func__, playerNum, ex.what());
		Message(spring::format("Player %s sent invalid Command: %s", players[playerNum].name.c_str(), ex.what()));
	}
}
