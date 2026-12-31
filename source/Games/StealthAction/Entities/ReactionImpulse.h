#pragma once

#include <Physics.h>
#include <SkeletalMesh.hpp>

// A hitbox of a body that stands is moved by its own reaction (Engine/BodyReaction/), not by raw impulses: whether an
// impulse on this body is still to be applied.
inline bool TakesRawImpulse(const Body* body)
{
	if (body == nullptr) return false;
	const BodyData* data = Physics::GetBodyData(body);
	return data == nullptr || data->OwnerSkeletalMesh == nullptr || data->OwnerSkeletalMesh->InRagdoll;
}

// N*s a bullet gives what it hits. A person who goes down, or lies there, is only knocked by it; loose things still fly.
inline float BulletImpulse(const Body* body, float damage)
{
	const BodyData* data = Physics::GetBodyData(body);
	const bool person = data != nullptr && data->OwnerSkeletalMesh != nullptr;
	return person ? 2.0f + damage * 4.8f : (damage + 3.0f) * 10.0f;
}
