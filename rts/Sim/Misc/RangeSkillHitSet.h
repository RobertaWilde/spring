#ifndef RANGE_SKILL_HIT_SET_H
#define RANGE_SKILL_HIT_SET_H

#include "System/float3.h"

#include <cstdint>
#include <string>
#include <vector>

namespace RangeSkill {

enum class ShapeType {
	Circle,
	Sphere,
	Cylinder,
	Box,
	Cone
};

enum class BoundaryRule {
	Inclusive,
	Exclusive
};

enum class Endpoint {
	Client,
	Server
};

struct Shape {
	ShapeType type = ShapeType::Circle;

	float3 center = ZeroVector;
	float3 axis = UpVector;
	float3 halfExtents = ZeroVector;

	float radius = 0.0f;
	float length = 0.0f;
	float halfAngleRad = 0.0f;
	float rotationRad = 0.0f;
};

struct Target {
	Target() = default;
	Target(uint32_t id, const float3& pos, float radius = 0.0f);
	Target(uint32_t id, const float3& prevPos, const float3& pos, float radius = 0.0f);

	uint32_t id = 0;
	float3 pos = ZeroVector;
	float3 prevPos = ZeroVector;
	float radius = 0.0f;

	bool hasPrevPos = false;
};

struct Skill {
	uint32_t id = 0;
	std::string name;
	Shape shape;
	BoundaryRule boundaryRule = BoundaryRule::Inclusive;

	bool sweepMovingTargets = true;
};

struct SkillHitRecord {
	uint32_t skillId = 0;
	std::string skillName;
	Shape shape;
	BoundaryRule boundaryRule = BoundaryRule::Inclusive;

	std::vector<uint32_t> hitSet;
};

struct Snapshot {
	Endpoint endpoint = Endpoint::Server;
	uint64_t frame = 0;

	std::vector<SkillHitRecord> records;
};

struct SkillDiff {
	uint32_t skillId = 0;
	std::string skillName;

	ShapeType clientShape = ShapeType::Circle;
	ShapeType serverShape = ShapeType::Circle;
	BoundaryRule clientRule = BoundaryRule::Inclusive;
	BoundaryRule serverRule = BoundaryRule::Inclusive;

	std::vector<uint32_t> onlyOnClient;
	std::vector<uint32_t> onlyOnServer;

	bool missingClientRecord = false;
	bool missingServerRecord = false;
	bool shapeMismatch = false;
	bool ruleMismatch = false;

	bool IsConsistent() const;
};

struct DiffReport {
	bool consistent = true;
	uint64_t frame = 0;

	std::vector<SkillDiff> skills;

	std::string ToString() const;
};

Shape MakeCircle(const float3& center, float radius);
Shape MakeSphere(const float3& center, float radius);
Shape MakeCylinder(const float3& center, const float3& axis, float radius, float length);
Shape MakeBox(const float3& center, const float3& halfExtents, float rotationRad = 0.0f);
Shape MakeCone(const float3& apex, const float3& axis, float length, float halfAngleRad);

Target MakeTarget(uint32_t id, const float3& pos, float radius = 0.0f);
Target MakeMovingTarget(uint32_t id, const float3& prevPos, const float3& pos, float radius = 0.0f);

BoundaryRule GetDefaultBoundaryRule(ShapeType type);

const char* ShapeTypeName(ShapeType type);
const char* BoundaryRuleName(BoundaryRule rule);
const char* EndpointName(Endpoint endpoint);

bool IsHit(const Shape& shape, const Target& target, BoundaryRule rule, bool sweepMovingTarget = true);

std::vector<SkillHitRecord> Evaluate(
	const std::vector<Skill>& skills,
	const std::vector<Target>& targets
);

Snapshot BuildSnapshot(
	Endpoint endpoint,
	uint64_t frame,
	const std::vector<Skill>& skills,
	const std::vector<Target>& targets
);

DiffReport CompareSnapshots(const Snapshot& client, const Snapshot& server);

}

#endif
