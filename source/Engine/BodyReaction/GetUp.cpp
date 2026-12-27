#include "GetUp.h"

#include <algorithm>
#include <cmath>

#include "../MathHelper.hpp"
#include "../Physics.h"

namespace
{
	constexpr float Gravity = 9.81f;
	const glm::vec3 Up = glm::vec3(0.0f, 1.0f, 0.0f);

	// The short way from one rotation to the other: axis times angle, world space.
	glm::vec3 TurnBetween(const glm::quat& from, const glm::quat& to)
	{
		glm::quat delta = glm::normalize(to * glm::inverse(from));
		if (delta.w < 0.0f)
			delta = -delta;
		const glm::vec3 axis(delta.x, delta.y, delta.z);
		const float sine = glm::length(axis);
		return sine > 1e-5f ? axis / sine * (2.0f * std::atan2(sine, delta.w)) : glm::vec3(0.0f);
	}

	// How a critically damped spring changes the speed within `dt`. Stable for any frame time.
	glm::vec3 SpringChange(const glm::vec3& speed, const glm::vec3& offset, float stiffness, float dt)
	{
		return (speed + offset * (stiffness * stiffness * dt)) / (1.0f + 2.0f * stiffness * dt + stiffness * stiffness * dt * dt) - speed;
	}

	glm::vec3 Limited(const glm::vec3& value, float length)
	{
		const float is = glm::length(value);
		return is > length ? value * (length / is) : value;
	}
}

bool GetUp::Begin(std::vector<ReactionPart>& parts, const std::unordered_map<hashed_string, glm::mat4>& animated)
{
	const Body* pelvis = mesh->FindHitboxByName(rig.pelvis.str());
	const Body* chest = mesh->FindHitboxByName(rig.spineUpper.str());
	auto hips = animated.find(rig.pelvis);
	if (pelvis == nullptr || chest == nullptr || hips == animated.end() || !mesh->IsHitboxActive(rig.pelvis) || !mesh->IsHitboxActive(rig.spineUpper))
		return false;

	// Just loaded, the bodies are not where the character lies yet: they are brought there at the end of this frame.
	const glm::vec3 wanted = glm::vec3(meshWorld * hips->second[3]);
	if (glm::length(FromPhysics(pelvis->GetPosition()) - wanted) > tuning.getUpStartWithin)
		return false;

	for (ReactionPart& part : parts)
	{
		part.lowStrength = 1.0f;
		part.powered = mesh->IsHitboxActive(part.bone);
		if (!part.powered)
			continue;

		mesh->SetHitboxMode(part.bone, HitboxMode::Powered);
		// The soles are put down by the animation; the floor under them would only shake them.
		if (part.bone == rig.footL || part.bone == rig.footR)
			Physics::SetCollisionMask(mesh->FindHitboxByName(part.bone.str()), BodyType::None);
	}

	active = true;
	begun = true;
	time = 0.0f;
	behind = 0.0f;
	stuck = 0.0f;
	shock = 0.0f;
	pace = 1.0f;
	return true;
}

void GetUp::Update(float dt, float timeLeft, std::vector<ReactionPart>& parts, AnimationPose& pose)
{
	if (dt <= 0.0f)
	{
		if (active)
			ReadPose(parts, pose, 1.0f);
		return;
	}

	meshWorld = mesh->GetWorldMatrix();
	meshRotation = MathHelper::DecomposeMatrix(meshWorld).RotationQuaternion;
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, model);
	if (!active && (held <= 0.0f || !Begin(parts, model)))
		return;

	time += dt;
	shock *= std::exp(-dt / tuning.getUpShockTime);

	before.swap(targets);
	targets.resize(parts.size());
	for (size_t i = 0; i < parts.size(); ++i)
	{
		auto it = model.find(parts[i].bone);
		if (it == model.end())
			continue;
		targets[i].position = glm::vec3(meshWorld * it->second[3]);
		targets[i].rotation = meshRotation * AnimationPose::DecomposeBone(it->second).rotation;
	}
	if (begun)
		before = targets;
	begun = false;

	// It gathers its strength first, and a hit takes some of it away for a moment.
	const float shaken = std::sqrt(glm::clamp(shock / tuning.getUpGivesOut, 0.0f, 1.0f));   // the first one costs the most
	const float strength = glm::mix(tuning.getUpFirstStrength, 1.0f, glm::smoothstep(0.0f, tuning.getUpGatherTime, time))
		* glm::mix(1.0f, tuning.getUpShockStrength, shaken);

	behind = 0.0f;
	for (size_t i = 0; i < parts.size(); ++i)
	{
		ReactionPart& part = parts[i];
		part.sinceHit += dt;
		if (!part.powered)
			continue;
		if (part.bone == rig.pelvis || part.bone == rig.spineUpper)
			behind = std::max(behind, glm::length(targets[i].position - FromPhysics(mesh->FindHitboxByName(part.bone.str())->GetPosition())));
		Follow(parts, i, targets[i], dt, strength);
	}

	// The animation waits for the body.
	const float wanted = glm::smoothstep(tuning.getUpBehindMost, tuning.getUpBehindFrom, behind)
		* glm::mix(1.0f, tuning.getUpShockPace, shaken);
	pace += (wanted - pace) * (1.0f - std::exp(-12.0f * dt));

	// Something it cannot push aside must not keep it on the ground for good: the animation takes it over.
	stuck = pace < 0.5f && shock < 0.2f * tuning.getUpGivesOut ? stuck + dt : std::max(0.0f, stuck - 0.5f * dt);
	if (stuck > tuning.getUpStuckTime || held < 1.0f)
	{
		held -= dt / tuning.getUpHandOver;
		pace = 1.0f - glm::clamp(held, 0.0f, 1.0f);
		if (held <= 0.0f)
		{
			End(parts);
			return;
		}
	}

	ReadPose(parts, pose, glm::smoothstep(0.0f, tuning.getUpHandOver, timeLeft) * glm::smoothstep(0.0f, 1.0f, held));
}

void GetUp::Follow(const std::vector<ReactionPart>& parts, size_t index, const Target& target, float dt, float strength)
{
	const ReactionPart& part = parts[index];
	Body* body = mesh->FindHitboxByName(part.bone.str());
	const float own = part.Strength(tuning);
	const float effort = strength * own;

	const bool trunk = part.bone == rig.pelvis || part.bone == rig.spineLower || part.bone == rig.spineUpper;
	const bool end = part.bone == rig.footL || part.bone == rig.footR || part.bone == rig.handL || part.bone == rig.handR;

	// Carried along with the animation: the trunk and what it leans on firmly, the rest hangs more on its joints.
	const glm::vec3 position = FromPhysics(body->GetPosition());
	const glm::vec3 goes = (target.position - before[index].position) / dt;
	const glm::vec3 speed = FromPhysics(body->GetLinearVelocity());
	const float hold = end ? tuning.getUpHoldEnds : trunk ? tuning.getUpHoldTrunk : tuning.getUpHoldLimbs;
	const float tight = hold * glm::mix(tuning.getUpWeakHold, 1.0f, effort);
	const glm::vec3 change = SpringChange(speed - goes, target.position - position, tight, dt);
	const float most = (end ? tuning.getUpForceEnds : tuning.getUpForce) * Gravity * effort;
	Physics::SetLinearVelocity(body, speed + Limited(change + Up * (Gravity * effort * dt), most * dt));   // weak, it sags

	const glm::vec3 turning = TurnBetween(before[index].rotation, target.rotation) / dt;
	if (trunk || end)
	{
		const glm::vec3 turns = FromPhysics(body->GetAngularVelocity());
		const glm::vec3 turn = SpringChange(turns - turning, TurnBetween(FromPhysics(body->GetRotation()), target.rotation), tight, dt);
		Physics::SetAngularVelocity(body, turns + Limited(turn, tuning.getUpTurn * effort * dt));
	}

	Physics::SetAngularDamping(body, glm::mix(tuning.hitLooseDamping, Physics::HitBoxAngularDamping, own) * 0.5f);
	if (part.parent >= 0 && parts[part.parent].powered)
	{
		mesh->SetHitboxMotor(part.bone, glm::inverse(targets[part.parent].rotation) * target.rotation, part.torque * tuning.getUpTension * effort,
			tuning.getUpSoftness * glm::mix(0.35f, 1.0f, own));
	}
}

void GetUp::ReadPose(const std::vector<ReactionPart>& parts, AnimationPose& pose, float share)
{
	if (share <= 0.0f)
		return;

	const glm::mat4 toModel = glm::inverse(meshWorld);
	const glm::quat toModelTurn = glm::inverse(meshRotation);
	const auto placeOf = [&](const hashed_string& bone) { return glm::vec3(toModel * glm::vec4(FromPhysics(mesh->FindHitboxByName(bone.str())->GetPosition()), 1.0f)); };

	rotations.clear();
	for (const ReactionPart& part : parts)
	{
		if (part.powered)
			rotations[part.bone] = toModelTurn * FromPhysics(mesh->FindHitboxByName(part.bone.str())->GetRotation());
	}

	AnimationPose::BoneTRS hips = AnimationPose::DecomposeBone(model[rig.pelvis]);
	hips.translation = placeOf(rig.pelvis);
	hips.rotation = rotations[rig.pelvis];
	rotations.erase(rig.pelvis);

	AnimationPose simulated = pose;
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), simulated, rotations, {}, rig.pelvis, AnimationPose::ComposeBone(hips));

	// What the joints give is taken up by the knees and elbows: hands and feet are drawn where they rest.
	const hashed_string* limbs[4][3] = { { &rig.thighL, &rig.calfL, &rig.footL }, { &rig.thighR, &rig.calfR, &rig.footR },
		{ &rig.upperArmL, &rig.lowerArmL, &rig.handL }, { &rig.upperArmR, &rig.lowerArmR, &rig.handR } };
	for (const auto& limb : limbs)
	{
		auto turn = rotations.find(*limb[2]);
		if (turn != rotations.end() && rotations.contains(*limb[0]) && rotations.contains(*limb[1]))
			AnimationPose::ApplyTwoBoneIKInPlace(mesh->GetRootNode(), simulated, *limb[0], *limb[1], *limb[2], placeOf(*limb[2]), 1.0f, &turn->second);
	}

	if (share >= 1.0f)
	{
		pose = simulated;
		return;
	}

	// Blended in model space at the hips: their local transform hangs on the root of either pose.
	AnimationPose::BoneTRS wanted = AnimationPose::DecomposeBone(model[rig.pelvis]);
	wanted.translation = glm::mix(wanted.translation, hips.translation, share);
	wanted.rotation = glm::slerp(wanted.rotation, hips.rotation, share);
	AnimationPose::LerpInPlace(pose, simulated, share);
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), pose, {}, {}, rig.pelvis, AnimationPose::ComposeBone(wanted));
}

glm::vec3 GetUp::Velocity() const
{
	const Body* chest = mesh->FindHitboxByName(rig.spineUpper.str());
	return chest != nullptr ? FromPhysics(chest->GetLinearVelocity()) : glm::vec3(0.0f);
}

void GetUp::End(std::vector<ReactionPart>& parts)
{
	if (!active)
		return;

	active = false;
	for (ReactionPart& part : parts)
	{
		if (!part.powered)
			continue;
		part.powered = false;
		part.sinceHit = 1000.0f;
		if (Body* body = mesh->FindHitboxByName(part.bone.str()))
			Physics::SetAngularDamping(body, Physics::HitBoxAngularDamping);
		mesh->SetHitboxMode(part.bone, HitboxMode::Kinematic);
	}
}

void GetUp::Leave(std::vector<ReactionPart>& parts)
{
	held = 1.0f;
	if (!active)
		return;

	active = false;
	for (ReactionPart& part : parts)
	{
		part.powered = false;
		part.sinceHit = 1000.0f;
	}
}
