/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef CROWD_AVOIDANCE_H
#define CROWD_AVOIDANCE_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "System/float3.h"

namespace CrowdAvoidance {

enum class PriorityTier : std::uint8_t {
	Yield = 0,
	Defer = 1,
	Normal = 2,
	Advance = 3,
	Lead = 4,
};

struct Unit {
	std::uint32_t id = 0;
	float3 position;
	float3 velocity;
	float radius = 0.0f;
	float volume = 0.0f;
	bool pushResistant = false;
};

struct UnitPriority {
	PriorityTier tier = PriorityTier::Yield;
	std::uint8_t speedTier = 0;
	std::uint8_t volumeTier = 0;
	float score = 0.0f;
};

struct Neighborhood {
	std::vector<std::uint32_t> units;
	float density = 0.0f;
	float pressure = 0.0f;
};

struct DesiredVelocity {
	float3 velocity;
};

struct Adjustment {
	float3 velocityDelta;
	float3 velocity;
	float speedScale = 1.0f;
	float priorityScore = 0.0f;
	PriorityTier priorityTier = PriorityTier::Yield;
};

// Per-frame pipeline: physical unit -> local neighborhood -> requested
// velocity -> solved velocity adjustment.
struct UnitFrame {
	Unit unit;
	Neighborhood neighborhood;
	DesiredVelocity desiredVelocity;
	Adjustment adjustment;
};

struct SolverConfig {
	// Query padding is measured in elmos and is added to both radii.
	float neighborPadding = 2.0f;
	// Units start giving way once their contact shells overlap by this much.
	float contactPadding = 0.75f;
	float densityNeighborCount = 8.0f;
	float speedBrake = 0.45f;
	float minimumSpeedScale = 0.35f;
	float separationGain = 0.20f;
	float lateralGain = 0.16f;
	float stationaryPushGain = 0.22f;
	float closingBrakeGain = 0.10f;
	float maxPushSpeed = 1.25f;
	float overlapEps = 1e-4f;
};

class Solver {
public:
	explicit Solver(const SolverConfig& solverConfig = SolverConfig()): config(solverConfig) {}

	// Solves the complete frame; neighborhood indices refer to <frames>.
	void SolveFrame(std::vector<UnitFrame>& frames) const;
	// Solves one unit whose neighbors are already contiguous in <units>.
	void SolveUnitInArray(UnitFrame& frame, const Unit* units, std::size_t unitCount, std::uint32_t selfIndex) const;
	// Solves one unit from an externally supplied (e.g. QuadField-backed) list.
	void SolveUnit(UnitFrame& frame, const Unit* neighbors, std::size_t neighborCount) const;

	const SolverConfig& GetConfig() const { return config; }

	static UnitPriority ComputePriority(const Unit& unit);

private:
	float NeighborQueryDistance(const Unit& lhs, const Unit& rhs) const;
	float ContactDistance(const Unit& lhs, const Unit& rhs) const;
	bool IsNeighbor(const Unit& lhs, const Unit& rhs) const;

	void BuildNeighborhood(UnitFrame& frame, const Unit* units, std::size_t unitCount, std::uint32_t selfIndex) const;
	void SolveUnitInternal(UnitFrame& frame, const UnitPriority& priority, const Unit* units, std::uint32_t selfIndex, std::size_t unitCount) const;

	static bool YieldsTo(const Unit& self, const UnitPriority& selfPriority, const Unit& other, const UnitPriority& otherPriority);
	static float3 FallbackSeparationNormal(const Unit& self, const Unit& other, std::uint32_t selfOrder, std::uint32_t otherOrder);

private:
	SolverConfig config;
};

} // namespace CrowdAvoidance

#endif // CROWD_AVOIDANCE_H
