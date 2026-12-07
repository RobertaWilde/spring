#include "Sim/Misc/RangeSkillHitSet.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

namespace {

RangeSkill::Target MakeTarget(uint32_t id, const float3& pos, float radius = 0.0f) {
	RangeSkill::Target target;
	target.id = id;
	target.pos = pos;
	target.prevPos = pos;
	target.radius = radius;
	target.hasPrevPos = false;
	return target;
}

RangeSkill::Target MakeMovingTarget(uint32_t id, const float3& prevPos, const float3& pos, float radius = 0.0f) {
	RangeSkill::Target target;
	target.id = id;
	target.pos = pos;
	target.prevPos = prevPos;
	target.radius = radius;
	target.hasPrevPos = true;
	return target;
}

double MedianMilliseconds(std::vector<double>& samples) {
	std::sort(samples.begin(), samples.end());
	return samples[samples.size() / 2];
}

}

TEST_CASE("RangeSkillHitSet boundary inclusion and target radius") {
	const float3 center = ZeroVector;

	const RangeSkill::Shape shapes[] = {
		RangeSkill::MakeCircle(center, 10.0f),
		RangeSkill::MakeSphere(center, 10.0f),
		RangeSkill::MakeCylinder(center, UpVector, 10.0f, 20.0f),
		RangeSkill::MakeBox(center, float3(10.0f, 10.0f, 10.0f)),
		RangeSkill::MakeCone(center, FwdVector, 10.0f, std::atan(0.5f))
	};

	for (const RangeSkill::Shape& shape: shapes) {
		REQUIRE(RangeSkill::GetDefaultBoundaryRule(shape.type) == RangeSkill::BoundaryRule::Inclusive);

		const float radius = (shape.type == RangeSkill::ShapeType::Cone) ? 5.0f : 10.0f;
		const float axialOffset = (shape.type == RangeSkill::ShapeType::Cone) ? shape.length : 0.0f;
		const float3 onBoundary = float3(radius, 0.0f, axialOffset);
		const float3 justOutside = float3(radius + 0.5f, 0.0f, axialOffset);

		CAPTURE(RangeSkill::ShapeTypeName(shape.type));

		CHECK(RangeSkill::IsHit(shape, MakeTarget(1, onBoundary), RangeSkill::BoundaryRule::Inclusive));
		CHECK_FALSE(RangeSkill::IsHit(shape, MakeTarget(2, onBoundary), RangeSkill::BoundaryRule::Exclusive));

		CHECK(RangeSkill::IsHit(shape, MakeTarget(3, justOutside, 1.0f), RangeSkill::BoundaryRule::Inclusive));
		CHECK(RangeSkill::IsHit(shape, MakeTarget(4, justOutside, 1.0f), RangeSkill::BoundaryRule::Exclusive));
		CHECK_FALSE(RangeSkill::IsHit(shape, MakeTarget(5, justOutside, 0.25f), RangeSkill::BoundaryRule::Inclusive));
	}
}

TEST_CASE("RangeSkillHitSet rotated shapes") {
	const float3 boxPoint = float3(0.4f, 0.0f, 1.9f);
	RangeSkill::Shape box = RangeSkill::MakeBox(ZeroVector, float3(2.0f, 1.0f, 0.5f), 0.0f);

	CHECK_FALSE(RangeSkill::IsHit(box, MakeTarget(1, boxPoint), RangeSkill::BoundaryRule::Inclusive));
	box.rotationRad = math::HALFPI;
	CHECK(RangeSkill::IsHit(box, MakeTarget(1, boxPoint), RangeSkill::BoundaryRule::Inclusive));

	box.center = float3(1.0f, 2.0f, 3.0f);
	box.halfExtents = float3(1.0f, 1.0f, 1.0f);
	box.rotationRad = math::QUARTERPI;

	const float cosRot = std::cos(box.rotationRad);
	const float sinRot = std::sin(box.rotationRad);
	const float3 localX = float3(cosRot, 0.0f, -sinRot);
	const float3 localZ = float3(sinRot, 0.0f, cosRot);
	const float3 rotatedCorner = box.center + localX * 1.0f + localZ * 1.0f;
	CHECK(RangeSkill::IsHit(box, MakeTarget(2, rotatedCorner), RangeSkill::BoundaryRule::Inclusive));
	CHECK_FALSE(RangeSkill::IsHit(box, MakeTarget(3, rotatedCorner), RangeSkill::BoundaryRule::Exclusive));

	const float3 diagonal = float3(1.0f, 0.0f, 1.0f);
	RangeSkill::Shape cylinder = RangeSkill::MakeCylinder(ZeroVector, diagonal, 1.0f, 8.0f);
	CHECK(RangeSkill::IsHit(cylinder, MakeTarget(4, diagonal * 2.0f), RangeSkill::BoundaryRule::Inclusive));
	CHECK_FALSE(RangeSkill::IsHit(cylinder, MakeTarget(5, FwdVector * 2.0f), RangeSkill::BoundaryRule::Inclusive));

	RangeSkill::Shape cone = RangeSkill::MakeCone(ZeroVector, float3(1.0f, 0.0f, 1.0f), 10.0f, std::atan(0.5f));
	CHECK(RangeSkill::IsHit(cone, MakeTarget(6, float3(1.0f, 0.0f, 1.0f) * 4.0f), RangeSkill::BoundaryRule::Inclusive));
	CHECK_FALSE(RangeSkill::IsHit(cone, MakeTarget(7, FwdVector * 4.0f), RangeSkill::BoundaryRule::Inclusive));
}

TEST_CASE("RangeSkillHitSet moving targets are swept across the boundary") {
	RangeSkill::Shape circle = RangeSkill::MakeCircle(ZeroVector, 5.0f);
	CHECK(RangeSkill::IsHit(circle, MakeMovingTarget(1, float3(-6.0f, 0.0f, 0.0f), float3(6.0f, 0.0f, 0.0f)), RangeSkill::BoundaryRule::Inclusive));
	CHECK_FALSE(RangeSkill::IsHit(circle, MakeMovingTarget(2, float3(-6.0f, 0.0f, 6.0f), float3(6.0f, 0.0f, 6.0f)), RangeSkill::BoundaryRule::Inclusive, false));

	RangeSkill::Shape sphere = RangeSkill::MakeSphere(ZeroVector, 5.0f);
	CHECK(RangeSkill::IsHit(sphere, MakeMovingTarget(3, float3(-6.0f, 1.0f, 0.0f), float3(6.0f, 1.0f, 0.0f)), RangeSkill::BoundaryRule::Inclusive));

	RangeSkill::Shape box = RangeSkill::MakeBox(ZeroVector, float3(5.0f, 5.0f, 5.0f));
	CHECK(RangeSkill::IsHit(box, MakeMovingTarget(4, float3(-6.0f, 0.0f, 0.0f), float3(6.0f, 0.0f, 0.0f)), RangeSkill::BoundaryRule::Inclusive));
	CHECK_FALSE(RangeSkill::IsHit(box, MakeMovingTarget(5, float3(-6.0f, 0.0f, 6.0f), float3(6.0f, 0.0f, 6.0f)), RangeSkill::BoundaryRule::Inclusive));

	RangeSkill::Shape cylinder = RangeSkill::MakeCylinder(ZeroVector, FwdVector, 5.0f, 10.0f);
	CHECK(RangeSkill::IsHit(cylinder, MakeMovingTarget(6, float3(-6.0f, 0.0f, 0.0f), float3(6.0f, 0.0f, 0.0f)), RangeSkill::BoundaryRule::Inclusive));

	RangeSkill::Shape cone = RangeSkill::MakeCone(float3(0.0f, 0.0f, -5.0f), FwdVector, 10.0f, std::atan(0.5f));
	CHECK(RangeSkill::IsHit(cone, MakeMovingTarget(7, float3(-6.0f, 0.0f, 0.0f), float3(6.0f, 0.0f, 0.0f)), RangeSkill::BoundaryRule::Inclusive));
}

TEST_CASE("RangeSkillHitSet client and server snapshots expose differences") {
	std::vector<RangeSkill::Skill> skills(2);
	skills[0].id = 10;
	skills[0].name = "edge-pulse";
	skills[0].shape = RangeSkill::MakeBox(ZeroVector, float3(5.0f, 5.0f, 5.0f), math::QUARTERPI);
	skills[0].boundaryRule = RangeSkill::BoundaryRule::Inclusive;

	skills[1].id = 20;
	skills[1].name = "wide-cone";
	skills[1].shape = RangeSkill::MakeCone(ZeroVector, FwdVector, 10.0f, math::QUARTERPI);
	skills[1].boundaryRule = RangeSkill::BoundaryRule::Exclusive;

	std::vector<RangeSkill::Target> targets = {
		MakeTarget(1, ZeroVector),
		MakeTarget(2, float3(7.0f, 0.0f, 7.0f)),
		MakeTarget(3, float3(20.0f, 0.0f, 20.0f))
	};

	RangeSkill::Snapshot client = RangeSkill::BuildSnapshot(RangeSkill::Endpoint::Client, 123, skills, targets);
	RangeSkill::Snapshot server = RangeSkill::BuildSnapshot(RangeSkill::Endpoint::Server, 123, skills, targets);

	CHECK(client.records.size() == skills.size());
	CHECK(server.records.size() == skills.size());
	CHECK(client.records[0].shape.type == skills[0].shape.type);
	CHECK(client.records[0].boundaryRule == skills[0].boundaryRule);

	RangeSkill::DiffReport report = RangeSkill::CompareSnapshots(client, server);
	CHECK(report.consistent);
	CHECK(report.skills.empty());

	client.records[0].hitSet.erase(std::remove(client.records[0].hitSet.begin(), client.records[0].hitSet.end(), 1), client.records[0].hitSet.end());
	client.records[0].hitSet.push_back(99);
	client.records[0].shape.center.x += 1.0f;
	client.records[1].boundaryRule = RangeSkill::BoundaryRule::Inclusive;

	report = RangeSkill::CompareSnapshots(client, server);
	REQUIRE_FALSE(report.consistent);
	REQUIRE(report.skills.size() == 2);

	const RangeSkill::SkillDiff& first = report.skills[0];
	CHECK(first.skillId == 10);
	CHECK(first.shapeMismatch);
	CHECK(first.onlyOnClient.size() == 1);
	CHECK(first.onlyOnClient[0] == 99);
	CHECK(first.onlyOnServer.size() == 1);
	CHECK(first.onlyOnServer[0] == 1);

	const RangeSkill::SkillDiff& second = report.skills[1];
	CHECK(second.skillId == 20);
	CHECK(second.ruleMismatch);

	const std::string text = report.ToString();
	CHECK(text.find("skill=10") != std::string::npos);
	CHECK(text.find("shape=Box") != std::string::npos);
	CHECK(text.find("shapeMismatch=true") != std::string::npos);
	CHECK(text.find("onlyOnServer=[1]") != std::string::npos);
	CHECK(text.find("ruleMismatch=true") != std::string::npos);
}

TEST_CASE("RangeSkillHitSet 1000 targets against 50 skills stays below 5 ms") {
	std::vector<RangeSkill::Skill> skills;
	skills.reserve(50);

	for (uint32_t n = 0; n < 50; n++) {
		RangeSkill::Skill skill;
		skill.id = n;
		skill.name = "skill-" + std::to_string(n);
		skill.boundaryRule = (n % 2 == 0) ? RangeSkill::BoundaryRule::Inclusive : RangeSkill::BoundaryRule::Exclusive;

		const float3 center = float3(float(n) * 8.0f, 0.0f, float(n % 5) * 8.0f);
		switch (n % 5) {
			case 0: { skill.shape = RangeSkill::MakeCircle(center, 40.0f + n); } break;
			case 1: { skill.shape = RangeSkill::MakeSphere(center, 40.0f + n); } break;
			case 2: { skill.shape = RangeSkill::MakeCylinder(center, UpVector, 40.0f + n, 80.0f); } break;
			case 3: { skill.shape = RangeSkill::MakeBox(center, float3(40.0f + n, 30.0f, 20.0f), float(n) * 0.1f); } break;
			case 4: { skill.shape = RangeSkill::MakeCone(center, FwdVector, 100.0f, math::QUARTERPI); } break;
		}

		skills.push_back(std::move(skill));
	}

	std::vector<RangeSkill::Target> targets;
	targets.reserve(1000);
	for (uint32_t n = 0; n < 1000; n++) {
		const float x = float((n % 40) * 5) - 100.0f;
		const float z = float((n / 40) * 5) - 60.0f;
		targets.push_back(MakeTarget(n + 1, float3(x, 0.0f, z), 2.0f));
	}

	for (int warmup = 0; warmup < 2; warmup++) {
		const std::vector<RangeSkill::SkillHitRecord> records = RangeSkill::Evaluate(skills, targets);
		CHECK(records.size() == skills.size());
	}

	std::vector<double> timings;
	timings.reserve(5);
	size_t totalHits = 0;

	for (int run = 0; run < 5; run++) {
		const auto start = std::chrono::steady_clock::now();
		const std::vector<RangeSkill::SkillHitRecord> records = RangeSkill::Evaluate(skills, targets);
		const auto end = std::chrono::steady_clock::now();

		for (const RangeSkill::SkillHitRecord& record: records)
			totalHits += record.hitSet.size();

		timings.push_back(std::chrono::duration<double, std::milli>(end - start).count());
	}

	REQUIRE(totalHits > 0);
	const double medianMs = MedianMilliseconds(timings);
	const double maxMs = *std::max_element(timings.begin(), timings.end());
	INFO("range-skill evaluation time: median=" << medianMs << " ms, max=" << maxMs << " ms");
	CHECK(medianMs <= 5.0);
	CHECK(maxMs <= 5.0);
}
