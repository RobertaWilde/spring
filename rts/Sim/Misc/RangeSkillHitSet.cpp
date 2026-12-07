#include "RangeSkillHitSet.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

constexpr float BOUNDARY_EPS = 1e-5f;
constexpr int MAX_SWEEP_SAMPLES = 32;

inline float Clamp01(float value) {
	return std::max(0.0f, std::min(1.0f, value));
}

inline float SafeLength(const float3& v) {
	return std::sqrt(v.SqLength());
}

inline bool VecNear(const float3& a, const float3& b, float eps = BOUNDARY_EPS) {
	return
		(std::fabs(a.x - b.x) <= eps) &&
		(std::fabs(a.y - b.y) <= eps) &&
		(std::fabs(a.z - b.z) <= eps);
}

inline float3 SafeNormalize(const float3& v) {
	const float len = SafeLength(v);
	if (len <= BOUNDARY_EPS)
		return UpVector;
	return v / len;
}

inline bool AcceptSignedDistance(float signedDistance, float targetRadius, RangeSkill::BoundaryRule rule) {
	if (rule == RangeSkill::BoundaryRule::Inclusive)
		return (signedDistance <= targetRadius + BOUNDARY_EPS);

	return (signedDistance + BOUNDARY_EPS < targetRadius);
}

inline float SqPointSegmentDistance(const float3& p0, const float3& p1, const float3& point) {
	const float3 segment = p1 - p0;
	const float segmentLengthSq = segment.SqLength();

	float t = 0.0f;
	if (segmentLengthSq > BOUNDARY_EPS)
		t = Clamp01((point - p0).dot(segment) / segmentLengthSq);

	return (p0 + segment * t).SqDistance(point);
}

inline float SqPointSegmentDistance2D(
	float px, float py,
	float ax, float ay,
	float bx, float by
) {
	const float dx = bx - ax;
	const float dy = by - ay;
	const float segmentLengthSq = dx * dx + dy * dy;

	float t = 0.0f;
	if (segmentLengthSq > BOUNDARY_EPS)
		t = Clamp01(((px - ax) * dx + (py - ay) * dy) / segmentLengthSq);

	const float cx = ax + dx * t;
	const float cy = ay + dy * t;
	return ((px - cx) * (px - cx) + (py - cy) * (py - cy));
}

inline float PointCircleSignedDistance(const RangeSkill::Shape& shape, const float3& pos) {
	const float3 delta = pos - shape.center;
	return (std::sqrt(delta.SqLength2D()) - shape.radius);
}

inline float PointSphereSignedDistance(const RangeSkill::Shape& shape, const float3& pos) {
	return (pos.distance(shape.center) - shape.radius);
}

inline float PointCylinderSignedDistance(const RangeSkill::Shape& shape, const float3& pos) {
	const float3 axis = SafeNormalize(shape.axis);
	const float3 delta = pos - shape.center;

	const float axial = delta.dot(axis);
	const float radial = SafeLength(delta - axis * axial);
	const float halfLength = shape.length * 0.5f;

	if (std::fabs(axial) <= halfLength)
		return std::max(radial - shape.radius, std::fabs(axial) - halfLength);

	const float axialGap = std::fabs(axial) - halfLength;
	const float radialGap = std::max(radial - shape.radius, 0.0f);
	return std::sqrt(axialGap * axialGap + radialGap * radialGap);
}

inline float PointBoxSignedDistance(const RangeSkill::Shape& shape, const float3& pos) {
	const float cosRot = std::cos(shape.rotationRad);
	const float sinRot = std::sin(shape.rotationRad);

	const float3 right = float3( cosRot, 0.0f, -sinRot);
	const float3 up    = UpVector;
	const float3 fwd   = float3( sinRot, 0.0f,  cosRot);

	const float3 delta = pos - shape.center;
	const float3 local = float3(delta.dot(right), delta.dot(up), delta.dot(fwd));
	const float3 extent = shape.halfExtents;

	const float insideDist = std::max(
		std::fabs(local.x) - extent.x,
		std::max(std::fabs(local.y) - extent.y, std::fabs(local.z) - extent.z)
	);

	if (insideDist <= 0.0f)
		return insideDist;

	const float3 closest = float3(
		std::max(-extent.x, std::min(extent.x, local.x)),
		std::max(-extent.y, std::min(extent.y, local.y)),
		std::max(-extent.z, std::min(extent.z, local.z))
	);

	return local.distance(closest);
}

inline float PointConeSignedDistance(const RangeSkill::Shape& shape, const float3& pos) {
	const float3 axis = SafeNormalize(shape.axis);
	const float3 delta = pos - shape.center;

	const float axial = delta.dot(axis);
	const float radial = SafeLength(delta - axis * axial);
	const float tanHalfAngle = std::tan(shape.halfAngleRad);
	const float baseRadius = shape.length * tanHalfAngle;

	const float apexU = 0.0f;
	const float apexV = 0.0f;
	const float baseCenterU = shape.length;
	const float baseCenterV = 0.0f;
	const float baseRimU = shape.length;
	const float baseRimV = baseRadius;

	const float distApexBase = SqPointSegmentDistance2D(
		axial, radial,
		apexU, apexV,
		baseCenterU, baseCenterV
	);
	const float distBaseRim = SqPointSegmentDistance2D(
		axial, radial,
		baseCenterU, baseCenterV,
		baseRimU, baseRimV
	);
	const float distSide = SqPointSegmentDistance2D(
		axial, radial,
		apexU, apexV,
		baseRimU, baseRimV
	);
	const float surfaceDistance = std::sqrt(std::min(distApexBase, std::min(distBaseRim, distSide)));

	const bool inside =
		(axial >= 0.0f) &&
		(axial <= shape.length) &&
		(radial <= axial * tanHalfAngle);

	return (inside ? -surfaceDistance : surfaceDistance);
}

inline float PointSignedDistance(const RangeSkill::Shape& shape, const float3& pos) {
	switch (shape.type) {
		case RangeSkill::ShapeType::Circle:   { return PointCircleSignedDistance(shape, pos); } break;
		case RangeSkill::ShapeType::Sphere:   { return PointSphereSignedDistance(shape, pos); } break;
		case RangeSkill::ShapeType::Cylinder: { return PointCylinderSignedDistance(shape, pos); } break;
		case RangeSkill::ShapeType::Box:      { return PointBoxSignedDistance(shape, pos); } break;
		case RangeSkill::ShapeType::Cone:     { return PointConeSignedDistance(shape, pos); } break;
	}

	return std::numeric_limits<float>::infinity();
}

inline bool HitAtPosition(
	const RangeSkill::Shape& shape,
	const float3& pos,
	float targetRadius,
	RangeSkill::BoundaryRule rule
) {
	return AcceptSignedDistance(PointSignedDistance(shape, pos), targetRadius, rule);
}

inline bool HitSweptCircle(
	const RangeSkill::Shape& shape,
	const RangeSkill::Target& target,
	RangeSkill::BoundaryRule rule
) {
	const float3 p0 = target.prevPos;
	const float3 p1 = target.pos;
	const float3 segment = p1 - p0;
	const float segmentLengthSq = segment.SqLength2D();

	float t = 0.0f;
	if (segmentLengthSq > BOUNDARY_EPS) {
		const float3 delta = shape.center - p0;
		t = Clamp01(float3(delta.x, 0.0f, delta.z).dot2D(float3(segment.x, 0.0f, segment.z)) / segmentLengthSq);
	}

	const float closestDist = (p0 + segment * t).distance2D(shape.center);
	return AcceptSignedDistance(closestDist - shape.radius, target.radius, rule);
}

inline bool HitSweptSphere(
	const RangeSkill::Shape& shape,
	const RangeSkill::Target& target,
	RangeSkill::BoundaryRule rule
) {
	const float closestDistSq = SqPointSegmentDistance(target.prevPos, target.pos, shape.center);
	return AcceptSignedDistance(std::sqrt(closestDistSq) - shape.radius, target.radius, rule);
}

inline void AddSweepSample(float t, float samples[MAX_SWEEP_SAMPLES + 1], int& numSamples) {
	if (t < 0.0f || t > 1.0f)
		return;

	for (int n = 0; n < numSamples; n++) {
		if (std::fabs(samples[n] - t) <= BOUNDARY_EPS)
			return;
	}

	if (numSamples < MAX_SWEEP_SAMPLES) {
		samples[numSamples++] = t;
	}
}

inline int BuildSweepSamples(const RangeSkill::Shape& shape, const RangeSkill::Target& target, float samples[MAX_SWEEP_SAMPLES]) {
	const float3 segment = target.pos - target.prevPos;
	const float pathLength = SafeLength(segment);

	float characteristicLength = target.radius;
	switch (shape.type) {
		case RangeSkill::ShapeType::Circle:
		case RangeSkill::ShapeType::Sphere:
		case RangeSkill::ShapeType::Cylinder: {
			characteristicLength = std::max(characteristicLength, shape.radius);
			characteristicLength = std::max(characteristicLength, shape.length);
		} break;
		case RangeSkill::ShapeType::Box: {
			characteristicLength = std::max(characteristicLength, std::max(shape.halfExtents.x, std::max(shape.halfExtents.y, shape.halfExtents.z)));
		} break;
		case RangeSkill::ShapeType::Cone: {
			characteristicLength = std::max(characteristicLength, shape.length);
		} break;
	}

	const int uniformSamples = std::max(1, std::min(8, int(std::ceil(pathLength / std::max(0.5f, characteristicLength * 0.5f)))));

	int numSamples = 0;
	for (int n = 0; n <= uniformSamples; n++) {
		AddSweepSample(float(n) / float(uniformSamples), samples, numSamples);
	}

	if (shape.type == RangeSkill::ShapeType::Box) {
		const float cosRot = std::cos(shape.rotationRad);
		const float sinRot = std::sin(shape.rotationRad);
		const float3 axes[3] = {
			float3(cosRot, 0.0f, -sinRot),
			UpVector,
			float3(sinRot, 0.0f, cosRot)
		};
		const float extents[3] = {shape.halfExtents.x, shape.halfExtents.y, shape.halfExtents.z};

		for (int axis = 0; axis < 3; axis++) {
			const float p0 = (target.prevPos - shape.center).dot(axes[axis]);
			const float dp = segment.dot(axes[axis]);

			if (std::fabs(dp) <= BOUNDARY_EPS)
				continue;

			const float expandedExtent = extents[axis] + target.radius;
			AddSweepSample((-expandedExtent - p0) / dp, samples, numSamples);
			AddSweepSample(( expandedExtent - p0) / dp, samples, numSamples);
		}
	}

	if (shape.type == RangeSkill::ShapeType::Cylinder) {
		const float3 axis = SafeNormalize(shape.axis);
		const float p0 = (target.prevPos - shape.center).dot(axis);
		const float dp = segment.dot(axis);

		if (std::fabs(dp) > BOUNDARY_EPS) {
			const float expandedHalfLength = shape.length * 0.5f + target.radius;
			AddSweepSample((-expandedHalfLength - p0) / dp, samples, numSamples);
			AddSweepSample(( expandedHalfLength - p0) / dp, samples, numSamples);
		}
	}

	if (shape.type == RangeSkill::ShapeType::Cone) {
		const float3 axis = SafeNormalize(shape.axis);
		const float p0 = (target.prevPos - shape.center).dot(axis);
		const float dp = segment.dot(axis);

		if (std::fabs(dp) > BOUNDARY_EPS) {
			AddSweepSample((0.0f - p0) / dp, samples, numSamples);
			AddSweepSample((shape.length - p0) / dp, samples, numSamples);
		}
	}

	std::sort(samples, samples + numSamples);
	return numSamples;
}

inline bool HitSweptSampled(
	const RangeSkill::Shape& shape,
	const RangeSkill::Target& target,
	RangeSkill::BoundaryRule rule
) {
	float samples[MAX_SWEEP_SAMPLES] = {};
	const int numSamples = BuildSweepSamples(shape, target, samples);
	const float3 segment = target.pos - target.prevPos;

	for (int n = 0; n < numSamples; n++) {
		const float3 pos = target.prevPos + segment * samples[n];
		if (HitAtPosition(shape, pos, target.radius, rule))
			return true;
	}

	return false;
}

bool ShapeEquals(const RangeSkill::Shape& a, const RangeSkill::Shape& b) {
	if (a.type != b.type)
		return false;

	if (!VecNear(a.center, b.center))
		return false;
	if (!VecNear(a.axis, b.axis))
		return false;
	if (!VecNear(a.halfExtents, b.halfExtents))
		return false;

	return
		(std::fabs(a.radius - b.radius) <= BOUNDARY_EPS) &&
		(std::fabs(a.length - b.length) <= BOUNDARY_EPS) &&
		(std::fabs(a.halfAngleRad - b.halfAngleRad) <= BOUNDARY_EPS) &&
		(std::fabs(a.rotationRad - b.rotationRad) <= BOUNDARY_EPS);
}

inline bool ContainsId(const std::vector<uint32_t>& ids, uint32_t id) {
	return (std::find(ids.begin(), ids.end(), id) != ids.end());
}

const RangeSkill::SkillHitRecord* FindRecord(const std::vector<RangeSkill::SkillHitRecord>& records, uint32_t skillId) {
	for (const RangeSkill::SkillHitRecord& record: records) {
		if (record.skillId == skillId)
			return &record;
	}

	return nullptr;
}

std::string IdListToString(const std::vector<uint32_t>& ids) {
	std::string result = "[";
	for (size_t n = 0; n < ids.size(); n++) {
		if (n != 0)
			result += ",";
		result += std::to_string(ids[n]);
	}
	result += "]";
	return result;
}

}

RangeSkill::Target::Target(uint32_t id_, const float3& pos_, float radius_)
: id(id_)
, pos(pos_)
, prevPos(pos_)
, radius(radius_)
, hasPrevPos(false)
{}

RangeSkill::Target::Target(uint32_t id_, const float3& prevPos_, const float3& pos_, float radius_)
: id(id_)
, pos(pos_)
, prevPos(prevPos_)
, radius(radius_)
, hasPrevPos(true)
{}

bool RangeSkill::SkillDiff::IsConsistent() const {
	return
		!missingClientRecord &&
		!missingServerRecord &&
		!shapeMismatch &&
		!ruleMismatch &&
		onlyOnClient.empty() &&
		onlyOnServer.empty();
}

RangeSkill::Shape RangeSkill::MakeCircle(const float3& center, float radius) {
	Shape shape;
	shape.type = ShapeType::Circle;
	shape.center = center;
	shape.radius = radius;
	return shape;
}

RangeSkill::Shape RangeSkill::MakeSphere(const float3& center, float radius) {
	Shape shape;
	shape.type = ShapeType::Sphere;
	shape.center = center;
	shape.radius = radius;
	return shape;
}

RangeSkill::Shape RangeSkill::MakeCylinder(const float3& center, const float3& axis, float radius, float length) {
	Shape shape;
	shape.type = ShapeType::Cylinder;
	shape.center = center;
	shape.axis = SafeNormalize(axis);
	shape.radius = radius;
	shape.length = length;
	return shape;
}

RangeSkill::Shape RangeSkill::MakeBox(const float3& center, const float3& halfExtents, float rotationRad) {
	Shape shape;
	shape.type = ShapeType::Box;
	shape.center = center;
	shape.halfExtents = halfExtents;
	shape.rotationRad = rotationRad;
	return shape;
}

RangeSkill::Shape RangeSkill::MakeCone(const float3& apex, const float3& axis, float length, float halfAngleRad) {
	Shape shape;
	shape.type = ShapeType::Cone;
	shape.center = apex;
	shape.axis = SafeNormalize(axis);
	shape.length = length;
	shape.halfAngleRad = halfAngleRad;
	return shape;
}

RangeSkill::Target RangeSkill::MakeTarget(uint32_t id, const float3& pos, float radius) {
	return Target(id, pos, radius);
}

RangeSkill::Target RangeSkill::MakeMovingTarget(uint32_t id, const float3& prevPos, const float3& pos, float radius) {
	return Target(id, prevPos, pos, radius);
}

RangeSkill::BoundaryRule RangeSkill::GetDefaultBoundaryRule(ShapeType type) {
	switch (type) {
		case ShapeType::Circle:
		case ShapeType::Sphere:
		case ShapeType::Cylinder:
		case ShapeType::Box:
		case ShapeType::Cone: {
			return BoundaryRule::Inclusive;
		} break;
	}

	return BoundaryRule::Inclusive;
}

const char* RangeSkill::ShapeTypeName(ShapeType type) {
	switch (type) {
		case ShapeType::Circle:   { return "Circle"; } break;
		case ShapeType::Sphere:   { return "Sphere"; } break;
		case ShapeType::Cylinder: { return "Cylinder"; } break;
		case ShapeType::Box:      { return "Box"; } break;
		case ShapeType::Cone:     { return "Cone"; } break;
	}

	return "Unknown";
}

const char* RangeSkill::BoundaryRuleName(BoundaryRule rule) {
	switch (rule) {
		case BoundaryRule::Inclusive: { return "Inclusive"; } break;
		case BoundaryRule::Exclusive: { return "Exclusive"; } break;
	}

	return "Unknown";
}

const char* RangeSkill::EndpointName(Endpoint endpoint) {
	switch (endpoint) {
		case Endpoint::Client: { return "Client"; } break;
		case Endpoint::Server: { return "Server"; } break;
	}

	return "Unknown";
}

bool RangeSkill::IsHit(const Shape& shape, const Target& target, BoundaryRule rule, bool sweepMovingTarget) {
	if (!sweepMovingTarget || !target.hasPrevPos)
		return HitAtPosition(shape, target.pos, target.radius, rule);

	switch (shape.type) {
		case ShapeType::Circle:   { return HitSweptCircle(shape, target, rule); } break;
		case ShapeType::Sphere:   { return HitSweptSphere(shape, target, rule); } break;
		case ShapeType::Cylinder:
		case ShapeType::Box:
		case ShapeType::Cone:     { return HitSweptSampled(shape, target, rule); } break;
	}

	return false;
}

std::vector<RangeSkill::SkillHitRecord> RangeSkill::Evaluate(
	const std::vector<Skill>& skills,
	const std::vector<Target>& targets
) {
	std::vector<SkillHitRecord> records;
	records.reserve(skills.size());

	for (const Skill& skill: skills) {
		SkillHitRecord record;
		record.skillId = skill.id;
		record.skillName = skill.name;
		record.shape = skill.shape;
		record.boundaryRule = skill.boundaryRule;
		record.hitSet.reserve(targets.size());

		for (const Target& target: targets) {
			if (IsHit(skill.shape, target, skill.boundaryRule, skill.sweepMovingTargets))
				record.hitSet.push_back(target.id);
		}

		std::sort(record.hitSet.begin(), record.hitSet.end());
		records.push_back(std::move(record));
	}

	return records;
}

RangeSkill::Snapshot RangeSkill::BuildSnapshot(
	Endpoint endpoint,
	uint64_t frame,
	const std::vector<Skill>& skills,
	const std::vector<Target>& targets
) {
	Snapshot snapshot;
	snapshot.endpoint = endpoint;
	snapshot.frame = frame;
	snapshot.records = Evaluate(skills, targets);
	return snapshot;
}

RangeSkill::DiffReport RangeSkill::CompareSnapshots(const Snapshot& client, const Snapshot& server) {
	DiffReport report;
	report.frame = client.frame;
	report.consistent = true;

	for (const SkillHitRecord& clientRecord: client.records) {
		SkillDiff diff;
		diff.skillId = clientRecord.skillId;
		diff.skillName = clientRecord.skillName;
		diff.clientShape = clientRecord.shape.type;
		diff.clientRule = clientRecord.boundaryRule;

		const SkillHitRecord* serverRecord = FindRecord(server.records, clientRecord.skillId);
		if (serverRecord == nullptr) {
			diff.missingServerRecord = true;
			diff.serverShape = clientRecord.shape.type;
			diff.serverRule = clientRecord.boundaryRule;
			diff.onlyOnClient = clientRecord.hitSet;
			report.consistent = false;
			report.skills.push_back(std::move(diff));
			continue;
		}

		diff.serverShape = serverRecord->shape.type;
		diff.serverRule = serverRecord->boundaryRule;
		diff.shapeMismatch = !ShapeEquals(clientRecord.shape, serverRecord->shape);
		diff.ruleMismatch = (clientRecord.boundaryRule != serverRecord->boundaryRule);

		for (uint32_t id: clientRecord.hitSet) {
			if (!ContainsId(serverRecord->hitSet, id))
				diff.onlyOnClient.push_back(id);
		}
		for (uint32_t id: serverRecord->hitSet) {
			if (!ContainsId(clientRecord.hitSet, id))
				diff.onlyOnServer.push_back(id);
		}

		if (!diff.IsConsistent()) {
			report.consistent = false;
			report.skills.push_back(std::move(diff));
		}
	}

	for (const SkillHitRecord& serverRecord: server.records) {
		if (FindRecord(client.records, serverRecord.skillId) != nullptr)
			continue;

		SkillDiff diff;
		diff.skillId = serverRecord.skillId;
		diff.skillName = serverRecord.skillName;
		diff.missingClientRecord = true;
		diff.clientShape = serverRecord.shape.type;
		diff.serverShape = serverRecord.shape.type;
		diff.clientRule = serverRecord.boundaryRule;
		diff.serverRule = serverRecord.boundaryRule;
		diff.onlyOnServer = serverRecord.hitSet;
		report.consistent = false;
		report.skills.push_back(std::move(diff));
	}

	std::sort(report.skills.begin(), report.skills.end(), [](const SkillDiff& a, const SkillDiff& b) {
		return (a.skillId < b.skillId);
	});

	return report;
}

std::string RangeSkill::DiffReport::ToString() const {
	if (consistent)
		return "range-skill hit sets are consistent";

	std::string result = "range-skill hit set differences:";

	for (const SkillDiff& diff: skills) {
		result += "\nskill=" + std::to_string(diff.skillId);
		if (!diff.skillName.empty())
			result += " name=" + diff.skillName;
		result += " shape=" + std::string(ShapeTypeName(diff.serverShape));
		result += " rule=" + std::string(BoundaryRuleName(diff.serverRule));

		if (diff.missingClientRecord)
			result += " missingClientRecord=true";
		if (diff.missingServerRecord)
			result += " missingServerRecord=true";
		if (diff.shapeMismatch)
			result += " shapeMismatch=true";
		if (diff.ruleMismatch)
			result += " ruleMismatch=true";

		result += " onlyOnClient=" + IdListToString(diff.onlyOnClient);
		result += " onlyOnServer=" + IdListToString(diff.onlyOnServer);
	}

	return result;
}
