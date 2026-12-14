#include "SkillFollowOwner.h"

#include "../../NpcDog.h"

namespace
{
	constexpr float Behind = 1.5f;      // the spot: this far behind the owner
	constexpr float Aside = 0.8f;       // and this far to his right
	constexpr float SetOff = 2.5f;      // the dog sets off when the spot is this far away
	constexpr float Arrived = 0.8f;     // and stops this close to it
	constexpr float RunFrom = 8.0f;     // it runs when the spot is farther than this

	const NpcBase* OwnerOf(const NpcContext& context)
	{
		const NpcDog* dog = dynamic_cast<const NpcDog*>(&context.npc);
		return dog != nullptr ? dog->Owner() : nullptr;
	}
}

float FollowOwnerSkill::Want(const NpcContext& context) const
{
	return OwnerOf(context) != nullptr ? 15.0f : 0.0f;
}

void FollowOwnerSkill::Update(NpcContext& context)
{
	const NpcBase* owner = OwnerOf(context);
	if (owner == nullptr) return;

	const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(owner->Rotation));
	const vec3 right = MathHelper::XZ(MathHelper::GetRightVector(owner->Rotation));
	const vec3 spot = owner->Position - forward * Behind + right * Aside;
	const float distance = glm::length(MathHelper::XZ(spot - context.npc.Position));

	if (moving == false && distance > SetOff)
		moving = true;
	else if (moving && distance < Arrived)
		moving = false;

	BodyIntent& intent = context.intent;
	if (moving)
	{
		intent.move = true;
		intent.destination = spot;
		intent.acceptRadius = Arrived * 0.5f;
		intent.gait = distance > RunFrom ? NpcGait::Run : NpcGait::Walk;
	}

	intent.hasGaze = true;
	intent.gazePoint = owner->Position + forward * 6.0f;
	if (moving == false)
		intent.FacePosition(owner->Position + forward * 6.0f);
}
