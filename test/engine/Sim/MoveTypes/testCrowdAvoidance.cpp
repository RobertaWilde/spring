/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "Sim/MoveTypes/CrowdAvoidance.h"

namespace {

CrowdAvoidance::UnitFrame MakeFrame(
	std::uint32_t id,
	const float3& position,
	const float3& velocity,
	const float3& desiredVelocity,
	float radius,
	float volume = 0.0f
) {
	CrowdAvoidance::UnitFrame frame;
	frame.unit.id = id;
	frame.unit.position = position;
	frame.unit.velocity = velocity;
	frame.unit.radius = radius;
	frame.unit.volume = volume;
	frame.desiredVelocity.velocity = desiredVelocity;
	return frame;
}

bool IsFinite(const float3& vec) {
	return std::isfinite(vec.x) && std::isfinite(vec.y) && std::isfinite(vec.z);
}

} // anonymous namespace



TEST_CASE("CrowdAvoidance priority uses speed and volume") {
	CrowdAvoidance::Unit slowSmall;
	slowSmall.id = 1;
	slowSmall.position = float3(0.0f, 0.0f, 0.0f);
	slowSmall.velocity = float3(0.1f, 0.0f, 0.0f);
	slowSmall.radius = 1.0f;
	slowSmall.volume = 1.0f;

	CrowdAvoidance::Unit fastSmall = slowSmall;
	fastSmall.id = 2;
	fastSmall.velocity = float3(1.1f, 0.0f, 0.0f);

	CrowdAvoidance::Unit slowLarge = slowSmall;
	slowLarge.id = 3;
	slowLarge.radius = 5.0f;
	slowLarge.volume = 125.0f;

	const auto slowSmallPriority = CrowdAvoidance::Solver::ComputePriority(slowSmall);
	const auto fastSmallPriority = CrowdAvoidance::Solver::ComputePriority(fastSmall);
	const auto slowLargePriority = CrowdAvoidance::Solver::ComputePriority(slowLarge);

	CHECK(fastSmallPriority.score > slowSmallPriority.score);
	CHECK(slowLargePriority.score > slowSmallPriority.score);
	CHECK(fastSmallPriority.speedTier > slowSmallPriority.speedTier);
	CHECK(slowLargePriority.volumeTier > slowSmallPriority.volumeTier);
}



TEST_CASE("CrowdAvoidance complete overlap separates without NaNs") {
	const CrowdAvoidance::Solver solver;

	std::vector<CrowdAvoidance::UnitFrame> frames;
	frames.push_back(MakeFrame(0, float3(0.0f, 0.0f, 0.0f), float3(0.8f, 0.0f, 0.0f), float3(1.0f, 0.0f, 0.0f), 2.0f, 8.0f));
	frames.push_back(MakeFrame(0, float3(0.0f, 0.0f, 0.0f), float3(0.8f, 0.0f, 0.0f), float3(1.0f, 0.0f, 0.0f), 2.0f, 8.0f));

	solver.SolveFrame(frames);

	for (const auto& frame: frames) {
		CHECK(IsFinite(frame.adjustment.velocity));
		CHECK(IsFinite(frame.adjustment.velocityDelta));
		CHECK(frame.neighborhood.units.size() == 1);
	}

	CHECK(frames[0].adjustment.velocityDelta.Length2D() > 0.0f);
	CHECK(frames[1].adjustment.velocityDelta.Length2D() > 0.0f);

	// The overlap fallback must not cancel itself out.
	const float3 separation = frames[0].adjustment.velocityDelta - frames[1].adjustment.velocityDelta;
	CHECK(separation.Length2D() > 0.0f);
}



TEST_CASE("CrowdAvoidance single-file corridor keeps lane and order") {
	CrowdAvoidance::SolverConfig config;
	config.neighborPadding = 2.0f;
	const CrowdAvoidance::Solver solver(config);

	std::vector<CrowdAvoidance::UnitFrame> frames;
	frames.push_back(MakeFrame(0, float3(3.8f, 0.0f, 0.0f), float3(0.8f, 0.0f, 0.0f), float3(1.0f, 0.0f, 0.0f), 1.5f, 3.375f));
	frames.push_back(MakeFrame(1, float3(0.0f, 0.0f, 0.0f), float3(0.8f, 0.0f, 0.0f), float3(1.0f, 0.0f, 0.0f), 1.5f, 3.375f));

	solver.SolveFrame(frames);

	for (const auto& frame: frames)
		CHECK(std::fabs(frame.adjustment.velocity.z) < 1e-4f);

	// The front unit keeps more speed; the follower brakes instead of swerving.
	CHECK(frames[0].adjustment.speedScale > frames[1].adjustment.speedScale);
	CHECK(frames[1].adjustment.velocity.x > 0.0f);
	CHECK(frames[0].adjustment.velocity.x > frames[1].adjustment.velocity.x);
}



TEST_CASE("CrowdAvoidance stationary unit is pushed by faster mover") {
	const CrowdAvoidance::Solver solver;

	std::vector<CrowdAvoidance::UnitFrame> frames;
	frames.push_back(MakeFrame(0, float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), 1.0f, 1.0f));
	frames.push_back(MakeFrame(1, float3(2.0f, 0.0f, 0.0f), float3(-1.0f, 0.0f, 0.0f), float3(-1.0f, 0.0f, 0.0f), 1.0f, 1.0f));

	solver.SolveFrame(frames);

	// The pushed stationary unit moves away from the incoming unit.
	CHECK(frames[0].adjustment.velocityDelta.x < 0.0f);
	CHECK(frames[0].adjustment.velocity.Length2D() > 0.0f);
	CHECK(frames[0].adjustment.velocity.Length2D() <= solver.GetConfig().maxPushSpeed);
	CHECK(frames[0].adjustment.priorityTier < frames[1].adjustment.priorityTier);
}



TEST_CASE("CrowdAvoidance neighborhood query boundary is inclusive") {
	CrowdAvoidance::SolverConfig config;
	config.neighborPadding = 2.0f;
	const CrowdAvoidance::Solver solver(config);

	std::vector<CrowdAvoidance::UnitFrame> frames;
	frames.push_back(MakeFrame(0, float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), 1.0f, 1.0f));
	frames.push_back(MakeFrame(1, float3(4.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), 1.0f, 1.0f));

	solver.SolveFrame(frames);
	CHECK(frames[0].neighborhood.units.size() == 1);
	CHECK(frames[1].neighborhood.units.size() == 1);

	std::vector<CrowdAvoidance::Unit> units = {frames[0].unit, frames[1].unit};
	solver.SolveUnitInArray(frames[0], units.data(), units.size(), 0);
	CHECK(frames[0].neighborhood.units.size() == 1);

	frames[1].unit.position.x = 4.0001f;
	solver.SolveFrame(frames);
	CHECK(frames[0].neighborhood.units.empty());
	CHECK(frames[1].neighborhood.units.empty());

	units[1].position.x = 4.0001f;
	solver.SolveUnitInArray(frames[0], units.data(), units.size(), 0);
	CHECK(frames[0].neighborhood.units.empty());
}



TEST_CASE("CrowdAvoidance 500 units frame stays below 4 ms") {
	CrowdAvoidance::SolverConfig config;
	config.neighborPadding = 2.0f;
	const CrowdAvoidance::Solver solver(config);

	std::vector<CrowdAvoidance::UnitFrame> frames;
	frames.reserve(500);

	// Dense 20x25 grid; adjacent units overlap their contact shells and
	// repeatedly request the same direction.
	for (std::uint32_t i = 0; i < 500; ++i) {
		const float x = float(i % 20) * 0.8f;
		const float z = float(i / 20) * 0.8f;
		frames.push_back(MakeFrame(i, float3(x, 0.0f, z), float3(0.6f, 0.0f, 0.0f), float3(1.0f, 0.0f, 0.0f), 0.5f, 0.125f));
	}

	for (int i = 0; i < 5; ++i)
		solver.SolveFrame(frames);

	std::vector<double> durations;
	durations.reserve(31);

	volatile float checksum = 0.0f;
	for (int i = 0; i < 31; ++i) {
		const auto start = std::chrono::steady_clock::now();
		solver.SolveFrame(frames);
		const auto end = std::chrono::steady_clock::now();

		durations.push_back(std::chrono::duration<double, std::milli>(end - start).count());
		checksum += frames[i % frames.size()].adjustment.velocity.x;
	}

	std::sort(durations.begin(), durations.end());
	const double medianMs = durations[durations.size() / 2];
	CHECK(medianMs < 4.0);
	CHECK(checksum != 123456.0f);
}
