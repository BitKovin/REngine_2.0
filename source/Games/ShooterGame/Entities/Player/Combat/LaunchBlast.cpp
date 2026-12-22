#include "LaunchBlast.h"
#include "LaunchTuning.h"

#include "../Player.hpp"
#include "../../Enemy/Enemies/NpcHumanBase.h"
#include "../../Explosion.h"

#include <Level.hpp>
#include <MathHelper.hpp>
#include <Physics.h>

#include <algorithm>

std::vector<NpcHumanBase*> LaunchBlast::FindEnemies(const glm::vec3& center, float radius, const Entity* ignore)
{
	const std::vector<Physics::HitResult> hits = Physics::MultiSphereOverlap(center, radius,
		BodyType::CharacterCapsule | BodyType::HitBox, {}, { static_cast<Entity*>(Player::Instance) });

	std::vector<NpcHumanBase*> found;
	for (const Physics::HitResult& hit : hits)
	{
		NpcHumanBase* npc = dynamic_cast<NpcHumanBase*>(hit.entity);
		if (npc == nullptr || npc == ignore || npc->Destroyed || !npc->CanBeKicked()) continue;

		if (std::find(found.begin(), found.end(), npc) == found.end())
			found.push_back(npc);
	}
	return found;
}

void LaunchBlast::Damage(NpcHumanBase* npc, float damage)
{
	static_cast<Entity*>(npc)->OnDamage(damage, Player::Instance, nullptr);
}

void LaunchBlast::Throw(NpcHumanBase* npc, const glm::vec3& center, const glm::vec3& carry, float speed, float upSpeed)
{
	const auto unit = [](const glm::vec3& v)
	{
		const glm::vec3 flat = MathHelper::XZ(v);
		const float length = glm::length(flat);
		return length > 0.05f ? flat / length : glm::vec3(0.0f);
	};

	// Right on top of the blast with nothing carrying it: straight up.
	const glm::vec3 direction = unit(unit(npc->Position - center) + unit(carry));
	npc->LaunchBallistic(direction * speed + glm::vec3(0.0f, upSpeed, 0.0f), LaunchTuning::BlastGravityScale);
}

void LaunchBlast::ShowPop(const glm::vec3& center, float radius)
{
	Explosion* explosion = new Explosion();
	explosion->Position = center;
	explosion->Radius = radius;
	explosion->Lifetime = 1.5f;
	explosion->visualOnly = true;
	explosion->LoadAssetsIfNeeded();

	Level::Current->AddEntity(explosion);
	explosion->Start();
}
