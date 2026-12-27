#include "Topple.h"

#include <algorithm>
#include <cmath>

#include "../MathHelper.hpp"
#include "../Physics.h"

namespace
{
	const glm::vec3 Up = glm::vec3(0.0f, 1.0f, 0.0f);
	constexpr float Gravity = 9.81f;
}

bool Topple::Read(const hashed_string& bone, Part& part) const
{
	part.body = mesh->IsHitboxActive(bone) ? mesh->FindHitboxByName(bone.str()) : nullptr;
	if (part.body == nullptr)
		return false;

	const glm::vec3 position = FromPhysics(part.body->GetCenterOfMassPosition());
	part.past = glm::dot(position - fall.obstaclePoint, fall.direction);
	part.above = position.y - fall.obstacleTopY;
	return true;
}

void Topple::Begin(const FallRequest& request)
{
	End();
	active = true;
	touching = false;
	time = 0.0f;
	fall = request;
	turnSpeed = glm::clamp(request.speed * tuning.toppleTurnPerSpeed, tuning.toppleTurnMin, tuning.toppleTurnMax);
	slideSpeed = glm::clamp(request.speed * 0.6f, tuning.toppleSlideMin, tuning.toppleSlideMax);
}

void Topple::End()
{
	active = false;
	// Each body gets back the friction it had: the owner may have set some of them apart from the rest.
	for (size_t i = 0; i < usualFriction.size() && i < mesh->hitboxBodies.size(); i++)
		Physics::SetFriction(mesh->hitboxBodies[i], usualFriction[i]);
	usualFriction.clear();
}

void Topple::MakeSlippery()
{
	for (const Body* body : mesh->hitboxBodies)
		usualFriction.push_back(body->GetFriction());
	for (Body* body : mesh->hitboxBodies)
		Physics::SetFriction(body, tuning.toppleFriction);
}

void Topple::Update(float dt)
{
	if (!active)
		return;

	Part hips, chest;
	if (!mesh->InRagdoll || !Read(rig.pelvis, hips) || !Read(rig.spineUpper, chest))
	{
		End();
		return;
	}

	time += dt;
	if (!touching)
	{
		// Until it is there it falls as it is.
		touching = std::max(hips.past, chest.past) > -tuning.toppleContact;
		if (!touching)
		{
			if (time > 0.6f)
				End();
			return;
		}
		time = 0.0f;
		MakeSlippery();
	}

	// How far the trunk has tipped: 0 upright, 90 degrees lying across the edge.
	const float tipped = std::atan2(chest.past - hips.past, chest.above - hips.above);
	const bool lies = fall.obstacleDepth > tuning.toppleMaxDepth;   // on top of it, not over it
	const float far = lies ? 0.15f : std::min(fall.obstacleDepth, tuning.toppleMaxDepth) + 0.05f;

	const float hold = 1.0f - std::exp(-tuning.toppleGrip * dt);
	const float legs = hold * glm::smoothstep(glm::radians(25.0f), glm::radians(75.0f), tipped);
	bool behind = false;

	const auto carry = [&](const hashed_string& bone, float grip, bool leg)
	{
		Part part;
		if (!Read(bone, part))
			return;

		if (part.past > far)
			return;
		behind = behind || !lies || !leg;

		// The edge and the far side carry it: its weight does not pull it back down on the near side. A part already well
		// above the top is not raised further.
		const float high = glm::smoothstep(leg ? 0.15f : 0.1f, leg ? 0.45f : 0.3f, part.above);
		const glm::vec3 velocity = FromPhysics(part.body->GetLinearVelocity()) + Up * (Gravity * (1.0f - high) * dt);

		// The arc about the edge, and once it is over the top along it.
		const float back = glm::clamp(-part.past, 0.0f, leg ? 0.6f : 0.3f);
		float across = turnSpeed * glm::clamp(part.above, -0.4f, 0.6f) + slideSpeed * glm::smoothstep(-0.05f, 0.1f, part.above);
		float upward = turnSpeed * back * (1.0f - high);
		if (!leg)
		{
			// The hips come up to the edge first: it bends over it at the waist, not at the neck.
			across = std::max(across, glm::clamp((-0.15f - part.past) * 10.0f, 0.0f, slideSpeed));
			upward = std::max(upward, glm::clamp((0.12f - part.above) * 6.0f, 0.0f, 1.4f))
				* glm::smoothstep(-0.6f, -0.35f, part.past);   // not before it is there
		}

		glm::vec3 change = fall.direction * (across - glm::dot(velocity, fall.direction));
		if (upward > velocity.y && high < 1.0f)
			change += Up * (upward - velocity.y);
		Physics::SetLinearVelocity(part.body, velocity + change * grip);
	};
	carry(rig.pelvis, hold, false);
	carry(rig.spineLower, hold, false);
	carry(rig.spineUpper, hold, false);
	for (const hashed_string* bone : { &rig.thighL, &rig.calfL, &rig.footL, &rig.thighR, &rig.calfR, &rig.footR })
		carry(*bone, legs, true);

	// The trunk turns with it until it hangs over.
	if (tipped < glm::radians(lies ? 75.0f : 110.0f))
	{
		const glm::vec3 axis = glm::cross(Up, fall.direction);
		for (const hashed_string* bone : { &rig.pelvis, &rig.spineLower, &rig.spineUpper })
		{
			Part part;
			if (!Read(*bone, part))
				continue;
			const glm::vec3 spin = FromPhysics(part.body->GetAngularVelocity());
			Physics::SetAngularVelocity(part.body, spin + axis * ((turnSpeed - glm::dot(spin, axis)) * hold));
		}
	}

	if (!behind || time > tuning.toppleTime)
		End();
}
