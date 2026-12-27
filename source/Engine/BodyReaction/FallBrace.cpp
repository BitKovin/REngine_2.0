#include "FallBrace.h"

#include <algorithm>

#include "../MathHelper.hpp"
#include "../Physics.h"

namespace
{
	const glm::vec3 Up = glm::vec3(0.0f, 1.0f, 0.0f);
	const glm::vec3 ModelForward = glm::vec3(0.0f, 0.0f, 1.0f);
	const glm::vec3 ModelRight = glm::vec3(-1.0f, 0.0f, 0.0f);
}

void FallBrace::LoadAssets(const std::unordered_map<hashed_string, glm::mat4>& restModel)
{
	rest = restModel;
}

glm::quat FallBrace::Rest(const hashed_string& bone) const
{
	auto it = rest.find(bone);
	return it != rest.end() ? AnimationPose::DecomposeBone(it->second).rotation : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

glm::vec3 FallBrace::RestPosition(const hashed_string& bone) const
{
	auto it = rest.find(bone);
	return it != rest.end() ? glm::vec3(it->second[3]) : glm::vec3(0.0f);
}

Body* FallBrace::Find(const hashed_string& bone) const
{
	return mesh->IsHitboxActive(bone) ? mesh->FindHitboxByName(bone.str()) : nullptr;
}

void FallBrace::Begin(const std::vector<ReactionPart>& parts)
{
	active = true;
	time = 0.0f;
	sinceLanding = -1.0f;

	held.assign(parts.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
	for (size_t i = 0; i < parts.size(); ++i)
	{
		const Body* body = Find(parts[i].bone);
		const Body* parent = parts[i].parent >= 0 ? Find(parts[parts[i].parent].bone) : nullptr;
		if (body != nullptr && parent != nullptr)
			held[i] = glm::inverse(FromPhysics(parent->GetRotation())) * FromPhysics(body->GetRotation());
	}
}

void FallBrace::End(const std::vector<ReactionPart>& parts)
{
	if (!active)
		return;

	active = false;
	for (const ReactionPart& part : parts)
	{
		if (part.parent >= 0)
			mesh->SetHitboxMotor(part.bone, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 0.0f);
	}
}

void FallBrace::Update(float dt, const std::vector<ReactionPart>& parts)
{
	if (!active)
		return;

	const Body* trunk = Find(rig.spineUpper);
	if (trunk == nullptr || !mesh->InRagdoll)
	{
		End(parts);
		return;
	}

	time += dt;
	const glm::vec3 position = FromPhysics(trunk->GetPosition());
	const glm::vec3 velocity = FromPhysics(trunk->GetLinearVelocity());
	if (sinceLanding < 0.0f && Physics::LineTrace(position, position - Up * tuning.braceLandHeight, BodyType::World).hasHit)
		sinceLanding = 0.0f;
	else if (sinceLanding >= 0.0f)
		sinceLanding += dt;

	const float givenOut = glm::smoothstep(0.0f, tuning.braceGiveOutTime, time);
	const float landed = glm::smoothstep(0.0f, tuning.braceRelaxTime, sinceLanding);
	if (landed >= 1.0f && givenOut >= 1.0f)
	{
		End(parts);
		return;
	}

	chest = FromPhysics(trunk->GetRotation()) * glm::inverse(Rest(rig.spineUpper));
	const glm::vec3 flat = MathHelper::XZ(velocity);
	onto = glm::normalize((glm::length(flat) > 1.0f ? glm::normalize(flat) : flat) * 0.6f - Up);
	faceDown = glm::dot(chest * ModelForward, onto);

	for (size_t i = 0; i < parts.size(); ++i)
	{
		if (parts[i].parent >= 0)
			mesh->SetHitboxMotor(parts[i].bone, held[i], parts[i].torque * tuning.braceHold * (1.0f - givenOut), 4.0f);
	}

	const float effort = glm::smoothstep(0.0f, tuning.braceReachTime, time) * (1.0f - landed);
	Reach(parts, effort);
	HoldHead(parts, effort);
}

void FallBrace::Drive(const std::vector<ReactionPart>& parts, const hashed_string& bone, const glm::quat& target, float effort)
{
	for (const ReactionPart& part : parts)
	{
		if (part.bone == bone && part.parent >= 0)
			mesh->SetHitboxMotor(bone, target, part.torque * tuning.braceEffort * effort, 6.0f);
	}
}

void FallBrace::Reach(const std::vector<ReactionPart>& parts, float effort)
{
	const glm::vec3 front = chest * ModelForward;
	for (int i = 0; i < 2; ++i)
	{
		const hashed_string& upper = i == 0 ? rig.upperArmL : rig.upperArmR;
		const hashed_string& lower = i == 0 ? rig.lowerArmL : rig.lowerArmR;
		const hashed_string& hand = i == 0 ? rig.handL : rig.handR;
		const glm::vec3 out = chest * ModelRight * (i == 0 ? -1.0f : 1.0f);

		// Out ahead of the chest, which brings them down onto the ground as it falls; what lies behind the back is reached
		// past the sides. The elbows stay bent and give when the hands land.
		const float behind = glm::clamp(-faceDown, 0.0f, 1.0f);
		const glm::vec3 reach = glm::normalize(onto * 0.35f + front * glm::mix(0.9f, -0.1f, behind) + out * glm::mix(0.25f, 0.9f, behind));
		const glm::vec3 bent = glm::normalize(reach + front * glm::mix(0.2f, 0.5f, behind) - chest * Up * 0.25f);

		// The rotation that points a bone of the rest pose, carried along by the chest, that way.
		const auto pointed = [&](const hashed_string& from, const hashed_string& to, const glm::vec3& direction)
		{
			const glm::vec3 bone = chest * (RestPosition(to) - RestPosition(from));
			const glm::quat carried = chest * Rest(from);
			return glm::length(bone) > 0.001f ? glm::rotation(glm::normalize(bone), direction) * carried : carried;
		};
		const glm::quat upperTurn = pointed(upper, lower, reach);
		const glm::quat lowerTurn = pointed(lower, hand, bent);
		Drive(parts, upper, glm::inverse(chest * Rest(rig.spineUpper)) * upperTurn, effort);
		Drive(parts, lower, glm::inverse(upperTurn) * lowerTurn, effort);
	}
}

void FallBrace::HoldHead(const std::vector<ReactionPart>& parts, float effort)
{
	// Back from the ground in front of the face, chin on the chest when it goes over backwards.
	const auto bend = [&](float share) { return glm::angleAxis(-faceDown * tuning.braceHeadAngle * share, -ModelRight); };
	const glm::quat neck = bend(0.5f) * Rest(rig.neck);
	Drive(parts, rig.neck, glm::inverse(Rest(rig.spineUpper)) * neck, effort);
	Drive(parts, rig.head, glm::inverse(neck) * bend(1.0f) * Rest(rig.head), effort);
}
