#include "RagdollTest.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "../MathHelper.hpp"
#include "../Physics.h"
#include "../Time.hpp"
#include "BodyBuilder.h"

namespace AnimStudio
{
	RagdollResult RunRagdollTest(const AnimModel& model, const std::vector<BodyPart>& parts, const RagdollOptions& options)
	{
		RagdollResult result;

		if (parts.empty()) return result;

		// Far above whatever the level holds.
		const float floorTop = 500.0f;

		Body* floor = Physics::CreateBoxBody(nullptr, vec3(0.0f, floorTop - 0.5f, 0.0f), vec3(40.0f, 1.0f, 40.0f), 10.0f, true);

		const quat tilt = glm::angleAxis(glm::radians(options.tilt), vec3(1.0f, 0.0f, 0.0f));

		float lowest = FLT_MAX;
		for (const BodyPart& part : parts)
		{
			PartBox box;
			if (GetPartBox(model, part, box) == false) continue;

			for (int corner = 0; corner < 8; ++corner)
			{
				const vec3 half = box.size * 0.5f * vec3(corner & 1 ? 1.0f : -1.0f, corner & 2 ? 1.0f : -1.0f, corner & 4 ? 1.0f : -1.0f);
				lowest = std::min(lowest, (tilt * (box.centre + box.rotation * half)).y);
			}
		}

		const vec3 lift = vec3(0.0f, floorTop + options.dropHeight - lowest, 0.0f);

		std::vector<Body*> bodies(parts.size(), nullptr);

		for (size_t i = 0; i < parts.size(); ++i)
		{
			const HitboxData& data = parts[i].data;
			const int bone = model.FindBone(data.boneName);
			if (bone < 0) continue;

			const float mass = options.fixedMass > 0.0f ? options.fixedMass : data.mass;

			bodies[i] = Physics::CreateHitBoxBody(nullptr, nullptr, data.boneName, data.position,
				MathHelper::GetRotationQuaternion(data.rotation), data.size, mass);

			const RigidTransform& rest = model.bones[bone].rest;
			Physics::SetBodyPositionAndRotationNoActivation(bodies[i], lift + tilt * rest.position, glm::normalize(tilt * rest.rotation));
		}

		struct Joint
		{
			int child = 0;
			int parent = 0;
			vec3 pivot = vec3(0.0f);   // in the parent body's frame
		};

		std::vector<Joint> joints;
		std::vector<TwoBodyConstraint*> constraints;

		for (size_t i = 0; i < parts.size(); ++i)
		{
			const HitboxData& data = parts[i].data;
			const int parent = data.parentBone.empty() ? -1 : FindPart(parts, data.parentBone);
			if (parent < 0 || bodies[i] == nullptr || bodies[parent] == nullptr) continue;

			TwoBodyConstraint* constraint = Physics::CreateRagdollConstraint(bodies[parent], bodies[i], data.twistParameters.x,
				data.twistParameters.y, data.twistParameters.z, ToPhysics(MathHelper::GetRotationQuaternion(data.constraintRotation)));

			Physics::ConfigureSwingTwistMotor(constraint);
			constraints.push_back(constraint);

			for (size_t s = 0; s < parts.size(); ++s)
				if (s != i && bodies[s] != nullptr && parts[s].data.parentBone == data.parentBone)
					Physics::AddIgnorePair(bodies[i]->GetID(), bodies[s]->GetID());

			const vec3 parentPosition = FromPhysics(bodies[parent]->GetPosition());
			const quat parentRotation = FromPhysics(bodies[parent]->GetRotation());

			joints.push_back({ static_cast<int>(i), parent, glm::inverse(parentRotation) * (FromPhysics(bodies[i]->GetPosition()) - parentPosition) });
		}

		// As SkeletalMesh::StartRagdoll does it.
		for (Body* body : bodies)
		{
			if (body == nullptr) continue;

			Physics::SetObjectLayer(body, Layers::MOVING);
			Physics::SetMotionType(body, JPH::EMotionType::Dynamic);
			Physics::SetCollisionMask(body, (BodyType::GroupCollisionTest | BodyType::HitBox) & ~BodyType::CharacterCapsule);
			Physics::Activate(body);
		}

		const double oldDelta = Time::DeltaTime;
		Time::DeltaTime = options.stepSeconds;

		const int steps = static_cast<int>(std::round(options.seconds / options.stepSeconds));
		int restFrom = -1;

		for (int step = 0; step < steps && result.finite; ++step)
		{
			Physics::Simulate();

			float speed = 0.0f;
			float spin = 0.0f;
			float low = FLT_MAX;

			for (Body* body : bodies)
			{
				if (body == nullptr) continue;

				const vec3 position = FromPhysics(body->GetPosition());
				const quat rotation = FromPhysics(body->GetRotation());
				const vec3 linear = body->IsActive() ? FromPhysics(body->GetLinearVelocity()) : vec3(0.0f);
				const vec3 angular = body->IsActive() ? FromPhysics(body->GetAngularVelocity()) : vec3(0.0f);

				const float sum = glm::dot(position, position) + glm::dot(rotation, rotation) + glm::dot(linear, linear) + glm::dot(angular, angular);
				result.finite = result.finite && std::isfinite(sum);

				speed = std::max(speed, glm::length(linear));
				spin = std::max(spin, glm::length(angular));
				low = std::min(low, position.y - floorTop);
			}

			result.finalSeparation = 0.0f;
			for (const Joint& joint : joints)
			{
				const vec3 held = FromPhysics(bodies[joint.parent]->GetPosition()) + FromPhysics(bodies[joint.parent]->GetRotation()) * joint.pivot;
				const float apart = glm::distance(held, FromPhysics(bodies[joint.child]->GetPosition()));

				result.finalSeparation = std::max(result.finalSeparation, apart);
				if (apart > result.separation)
				{
					result.separation = apart;
					result.worstJoint = parts[joint.child].data.boneName;
					result.worstTime = step * options.stepSeconds;
				}
			}

			result.finalSpeed = speed;
			result.finalSpin = spin;
			result.lowest = low;

			if (speed < 0.05f && spin < 0.5f)
			{
				if (restFrom < 0) restFrom = step;
			}
			else
			{
				restFrom = -1;
			}
		}

		Time::DeltaTime = oldDelta;
		result.ran = true;
		result.restTime = restFrom < 0 ? -1.0f : restFrom * options.stepSeconds;

		for (TwoBodyConstraint* constraint : constraints)
			Physics::DestroyConstraint(constraint);
		for (Body* body : bodies)
			if (body != nullptr) Physics::DestroyBody(body);
		Physics::DestroyBody(floor);

		return result;
	}
}
