/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "CrowdAvoidance.h"

#include <algorithm>
#include <array>

#include "System/SpringMath.h"

namespace CrowdAvoidance {

namespace {

constexpr float EPS = 1e-5f;

float VolumeOf(const Unit& unit) {
	if (unit.volume > 0.0f)
		return unit.volume;

	const float radius = std::max(unit.radius, EPS);
	return radius * radius * radius;
}

float SquaredDistance2D(const float3& lhs, const float3& rhs) {
	const float dx = lhs.x - rhs.x;
	const float dz = lhs.z - rhs.z;
	return dx * dx + dz * dz;
}

float Length2D(const float3& vec) {
	return math::sqrt(SquaredDistance2D(vec, ZeroVector));
}

float3 Normalize2D(const float3& vec) {
	const float len = Length2D(vec);
	if (len <= EPS)
		return ZeroVector;

	return float3(vec.x / len, 0.0f, vec.z / len);
}

float HorizontalDot(const float3& lhs, const float3& rhs) {
	return lhs.x * rhs.x + lhs.z * rhs.z;
}

float3 Tangent2D(const float3& normal) {
	return float3(-normal.z, 0.0f, normal.x);
}

} // anonymous namespace



UnitPriority Solver::ComputePriority(const Unit& unit) {
	const float speed = Length2D(unit.velocity);
	const float volume = VolumeOf(unit);

	std::uint8_t speedTier = 0;
	if (speed > 1.00f) {
		speedTier = 4;
	} else if (speed > 0.50f) {
		speedTier = 3;
	} else if (speed > 0.20f) {
		speedTier = 2;
	} else if (speed > 0.05f) {
		speedTier = 1;
	}

	std::uint8_t volumeTier = 0;
	if (volume > 64.0f) {
		volumeTier = 4;
	} else if (volume > 27.0f) {
		volumeTier = 3;
	} else if (volume > 8.0f) {
		volumeTier = 2;
	} else if (volume > 1.0f) {
		volumeTier = 1;
	}

	UnitPriority priority;
	priority.speedTier = speedTier;
	priority.volumeTier = volumeTier;
	priority.score = float(speedTier * 2 + volumeTier);
	priority.tier = static_cast<PriorityTier>(Clamp(int(priority.score / 3.0f), 0, 4));
	return priority;
}



float Solver::NeighborQueryDistance(const Unit& lhs, const Unit& rhs) const {
	return std::max(lhs.radius, 0.0f) + std::max(rhs.radius, 0.0f) + std::max(config.neighborPadding, 0.0f);
}

float Solver::ContactDistance(const Unit& lhs, const Unit& rhs) const {
	return std::max(lhs.radius, 0.0f) + std::max(rhs.radius, 0.0f) + std::max(config.contactPadding, 0.0f);
}

bool Solver::IsNeighbor(const Unit& lhs, const Unit& rhs) const {
	const float maxDistance = NeighborQueryDistance(lhs, rhs);
	return SquaredDistance2D(lhs.position, rhs.position) <= maxDistance * maxDistance;
}



bool Solver::YieldsTo(
	const Unit& self,
	const UnitPriority& selfPriority,
	const Unit& other,
	const UnitPriority& otherPriority
) {
	if (selfPriority.score != otherPriority.score)
		return selfPriority.score < otherPriority.score;

	// A moving unit has the right of way over an otherwise equivalent
	// stationary unit, even if their combined tiers are equal.
	const float selfSpeed = Length2D(self.velocity);
	const float otherSpeed = Length2D(other.velocity);
	if (selfSpeed != otherSpeed)
		return selfSpeed < otherSpeed;

	// Stable total ordering for exactly equal units.
	return self.id > other.id;
}

float3 Solver::FallbackSeparationNormal(const Unit& self, const Unit& other, std::uint32_t selfOrder, std::uint32_t otherOrder) {
	static constexpr std::array<float3, 16> directions = {{
		float3( 1.0f, 0.0f,  0.0f), float3( 0.7071f, 0.0f,  0.7071f),
		float3( 0.0f, 0.0f,  1.0f), float3(-0.7071f, 0.0f,  0.7071f),
		float3(-1.0f, 0.0f,  0.0f), float3(-0.7071f, 0.0f, -0.7071f),
		float3( 0.0f, 0.0f, -1.0f), float3( 0.7071f, 0.0f, -0.7071f),
		float3( 0.3827f, 0.0f,  0.9239f), float3(-0.3827f, 0.0f,  0.9239f),
		float3(-0.9239f, 0.0f,  0.3827f), float3(-0.9239f, 0.0f, -0.3827f),
		float3(-0.3827f, 0.0f, -0.9239f), float3( 0.3827f, 0.0f, -0.9239f),
		float3( 0.9239f, 0.0f, -0.3827f), float3( 0.9239f, 0.0f,  0.3827f),
	}};

	const std::uint32_t lo = std::min(self.id, other.id);
	const std::uint32_t hi = std::max(self.id, other.id);
	const std::uint32_t loOrder = std::min(selfOrder, otherOrder);
	const std::uint32_t hiOrder = std::max(selfOrder, otherOrder);
	const std::uint32_t hash =
		(lo * 1103515245u) ^
		(hi * 2654435761u) ^
		(loOrder * 73856093u) ^
		(hiOrder * 19349663u);
	const float3 direction = directions[hash % directions.size()];

	return (selfOrder < otherOrder)? direction: -direction;
}



void Solver::BuildNeighborhood(
	UnitFrame& frame,
	const Unit* units,
	std::size_t unitCount,
	std::uint32_t selfIndex
) const {
	frame.neighborhood.units.clear();
	frame.neighborhood.pressure = 0.0f;
	frame.neighborhood.density = 0.0f;

	const Unit& self = units[selfIndex];

	for (std::size_t i = 0; i < unitCount; ++i) {
		if (i == selfIndex)
			continue;

		const Unit& other = units[i];
		if (!IsNeighbor(self, other))
			continue;

		frame.neighborhood.units.push_back(static_cast<std::uint32_t>(i));

		const float contactDistance = ContactDistance(self, other);
		const float distance = math::sqrt(SquaredDistance2D(self.position, other.position));
		if (distance < contactDistance) {
			frame.neighborhood.pressure += (contactDistance - distance) / std::max(contactDistance, EPS);
		}
	}

	frame.neighborhood.pressure = Clamp(frame.neighborhood.pressure, 0.0f, 1.0f);

	const float countDensity = static_cast<float>(frame.neighborhood.units.size()) / std::max(config.densityNeighborCount, 1.0f);
	frame.neighborhood.density = Clamp(std::max(countDensity, frame.neighborhood.pressure), 0.0f, 1.0f);
}



void Solver::SolveUnitInternal(
	UnitFrame& frame,
	const UnitPriority& priority,
	const Unit* units,
	std::uint32_t selfIndex,
	std::size_t unitCount
) const {
	const Unit& self = units[selfIndex];
	const float desiredSpeed = Length2D(frame.desiredVelocity.velocity);
	const float desiredDirectionLength = desiredSpeed;
	const float3 desiredDir = (desiredDirectionLength > EPS)?
		(frame.desiredVelocity.velocity / desiredDirectionLength):
		ZeroVector;

	// Higher-priority units keep most of their speed, lower-priority units
	// absorb the local density and give way.
	const float priorityNorm = Clamp(priority.score / 12.0f, 0.0f, 1.0f);
	const float brakeWeight = 1.0f - 0.70f * priorityNorm;
	float speedScale = 1.0f - config.speedBrake * frame.neighborhood.density * brakeWeight;
	speedScale = Clamp(speedScale, config.minimumSpeedScale, 1.0f);

	float3 velocityDelta = ZeroVector;
	float accumulatedBrake = 0.0f;
	float accumulatedClosing = 0.0f;

	for (const std::uint32_t rawIndex: frame.neighborhood.units) {
		if (rawIndex >= unitCount)
			continue;

		const Unit& other = units[rawIndex];
		const UnitPriority otherPriority = ComputePriority(other);
		const bool selfYields = YieldsTo(self, priority, other, otherPriority);

		const float contactDistance = ContactDistance(self, other);
		const float queryDistance = NeighborQueryDistance(self, other);
		const float distanceSq = SquaredDistance2D(self.position, other.position);
		const float distance = math::sqrt(distanceSq);
		const float3 normal = (distance > config.overlapEps)?
			float3((self.position.x - other.position.x) / distance, 0.0f, (self.position.z - other.position.z) / distance):
			FallbackSeparationNormal(self, other, selfIndex, rawIndex);

		const float handoff = (queryDistance > EPS)?
			Clamp(1.0f - distance / queryDistance, 0.0f, 1.0f):
			0.0f;

		if (!self.pushResistant && distance < contactDistance) {
			const float penetration = (contactDistance - distance) / std::max(contactDistance, EPS);
			const float separationWeight = (selfYields || other.pushResistant)?
				(0.60f + 0.40f * handoff):
				0.45f;
			velocityDelta += normal * (penetration * config.separationGain * separationWeight);
		}

		if (!selfYields)
			continue;

		const float priorityGap = Clamp((otherPriority.score - priority.score + 1.0f) / 13.0f, 0.05f, 1.0f);
		const float3 otherDir = Normalize2D(other.velocity);
		const float sameHeading = HorizontalDot(desiredDir, otherDir);
		const float ahead = -HorizontalDot(desiredDir, normal);
		const float closing = std::max(0.0f, -HorizontalDot(self.velocity - other.velocity, normal));
		accumulatedClosing += closing * handoff;

		if (desiredSpeed <= EPS) {
			// Purely stationary unit: get pushed directly out of the way.
			velocityDelta += normal * (config.stationaryPushGain * handoff * priorityGap);
			continue;
		}

		if (ahead > 0.0f) {
			// Following a unit that already moves in the same direction:
			// brake instead of swerving, preserving single-file order.
			if (sameHeading > 0.25f) {
				accumulatedBrake += handoff * priorityGap;
			} else {
				// Head-on or crossing traffic: take a deterministic side.
				velocityDelta += Tangent2D(normal) * (config.lateralGain * handoff * priorityGap);
			}
		}
	}

	if (desiredSpeed <= EPS) {
		// Even when pushed, never let static units move faster than the
		// configured impulse budget.
		const float pushLengthSq = velocityDelta.SqLength2D();
		if (pushLengthSq > config.maxPushSpeed * config.maxPushSpeed) {
			const float scale = config.maxPushSpeed / math::sqrt(pushLengthSq);
			velocityDelta *= scale;
		}
	} else {
		speedScale *= 1.0f - Clamp(accumulatedBrake * 0.35f, 0.0f, 0.45f);
		speedScale = Clamp(speedScale, config.minimumSpeedScale, 1.0f);

		velocityDelta -= Normalize2D(self.velocity) * (accumulatedClosing * config.closingBrakeGain);
	}

	const float effectiveDesiredSpeed = desiredSpeed * speedScale;
	frame.adjustment.velocityDelta = velocityDelta;
	frame.adjustment.velocity = (desiredDir * effectiveDesiredSpeed) + velocityDelta;
	frame.adjustment.speedScale = speedScale;
	frame.adjustment.priorityScore = priority.score;
	frame.adjustment.priorityTier = priority.tier;
}



void Solver::SolveFrame(std::vector<UnitFrame>& frames) const {
	if (frames.empty())
		return;

	std::vector<Unit> units;
	units.reserve(frames.size());
	for (const UnitFrame& frame: frames)
		units.push_back(frame.unit);

	for (std::size_t i = 0; i < frames.size(); ++i) {
		BuildNeighborhood(frames[i], units.data(), units.size(), static_cast<std::uint32_t>(i));
		SolveUnitInternal(frames[i], ComputePriority(frames[i].unit), units.data(), static_cast<std::uint32_t>(i), units.size());
	}
}



void Solver::SolveUnit(UnitFrame& frame, const Unit* neighbors, std::size_t neighborCount) const {
	if (neighbors == nullptr || neighborCount == 0) {
		SolveUnitInArray(frame, nullptr, 0, 0);
		return;
	}

	// The first slot is reserved for the unit itself, so neighborhood
	// indices are compatible with SolveFrame's frame indices.
	std::vector<Unit> scratch;
	scratch.reserve(neighborCount + 1);
	scratch.push_back(frame.unit);
	scratch.insert(scratch.end(), neighbors, neighbors + neighborCount);

	SolveUnitInArray(frame, scratch.data(), scratch.size(), 0);
}



void Solver::SolveUnitInArray(UnitFrame& frame, const Unit* units, std::size_t unitCount, std::uint32_t selfIndex) const {
	if (units == nullptr || unitCount == 0 || selfIndex >= unitCount) {
		const UnitPriority priority = ComputePriority(frame.unit);
		frame.neighborhood.units.clear();
		frame.neighborhood.density = 0.0f;
		frame.neighborhood.pressure = 0.0f;
		frame.adjustment = Adjustment();
		frame.adjustment.velocity = frame.desiredVelocity.velocity;
		frame.adjustment.priorityScore = priority.score;
		frame.adjustment.priorityTier = priority.tier;
		return;
	}

	BuildNeighborhood(frame, units, unitCount, selfIndex);
	SolveUnitInternal(frame, ComputePriority(units[selfIndex]), units, selfIndex, unitCount);
}

} // namespace CrowdAvoidance
