#include "NpcDog.h"

#include "Animators/NpcDogAnimator.h"

#include <Level.hpp>
#include <RegisterLevelObject.h>

NpcDog::NpcDog()
{
	animator = std::make_unique<NpcDogAnimator>(this);

	profile.faction = "watch";
	profile.model = "GameData/models/enemies/dog/dog.glb";
	profile.voice = "Dog";
	profile.skills = { "melee", "flee", "chase", "support", "search", "investigate", "follow_owner", "routine" };
	profile.acuity = 1.5f;
	profile.walkSpeed = 3.0f;
	profile.runSpeed = 7.0f;
	profile.glanceTime = 0.8f;
	profile.eyeHeight = 0.2f;
	profile.armed = false;
	profile.reports = false;
	profile.height = 0.9f;
	profile.radius = 0.35f;

	profile.body.headYawLimit = 20.0f;
	profile.body.headPitchLimit = 20.0f;
	profile.body.turnRateStand = 300.0f;
	profile.body.turnRateWalk = 200.0f;

	profile.investigate.speed = 3.0f;
	profile.investigate.arriveRadius = 1.0f;
	profile.investigate.postMin = 1.0f;
	profile.investigate.postMax = 2.5f;

	profile.pursuit.chaseSpeed = 7.0f;
	profile.pursuit.searchSpeed = 3.5f;
	profile.pursuit.arriveRadius = 1.2f;

	profile.melee.approachSpeed = 6.0f;
	profile.melee.attackRange = 1.3f;
	profile.melee.ringMin = 1.2f;
	profile.melee.ringMax = 2.0f;
	profile.melee.ringSpeed = 3.0f;
	profile.melee.startAngle = 30.0f;
	profile.melee.windupTurnRate = 360.0f;

	NpcMeleeAttack& bite = profile.melee.attacks["slash"];
	bite.clip = "attack";
	bite.commit = 0.1f;
	bite.hit = 0.3f;
	bite.activeHalf = 0.1f;
	bite.reach = 1.2f;
	bite.arc = 50.0f;
	bite.damage = 8.0f;
	bite.recovery = 0.5f;
	bite.cooldown = 1.0f;

	profile.pain.falterDamage = 30.0f;
	profile.pain.staggerDamage = 60.0f;
	profile.pain.knockdownDamage = 1000.0f;
	profile.pain.poise = 80.0f;
}

void NpcDog::FromData(EntityData data)
{
	NpcBase::FromData(data);
	ownerName = data.GetPropertyString("owner");
}

const NpcBase* NpcDog::Owner() const
{
	if (ownerName.empty() || Level::Current == nullptr) return nullptr;

	// `Start` is not virtual, so the id is found here the first time the dog looks for his owner.
	if (ownerId.empty())
	{
		if (const Entity* owner = Level::Current->FindEntityWithName(ownerName))
			ownerId = owner->Id;
	}
	if (ownerId.empty()) return nullptr;

	const NpcBase* owner = dynamic_cast<const NpcBase*>(Level::Current->FindEntityWithId(ownerId));
	return owner != nullptr && owner->IsDead() == false && owner->Destroyed == false ? owner : nullptr;
}

REGISTER_ENTITY(NpcDog, "npc_guard_dog")
