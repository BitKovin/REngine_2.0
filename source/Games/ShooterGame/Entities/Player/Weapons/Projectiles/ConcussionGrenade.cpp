#include "ThrownProjectileBase.h"

#include "../../Player.hpp"
#include "../../Combat/LaunchBlast.h"
#include "../../Combat/LaunchState.h"
#include "../../Combat/LaunchTuning.h"
#include "../../../Enemy/Enemies/NpcHumanBase.h"

#include <Entities/SoundPlayer.h>

#include <algorithm>

// The off-hand grenade launcher's round (COMBAT_REDESIGN_PLAN.md section 6): no fuse, no bounce, it goes off on the first
// thing it touches. The blast is for the launch: it throws every enemy near and the player, and hardly hurts (the player
// not at all). A direct hit on an enemy that is already flying is the Super-Launch. Numbers: LaunchTuning (Grenade*).
class ConcussionGrenade : public ThrownProjectileBase
{
public:

	ConcussionGrenade()
	{
		ClassName = "concussionGrenade";
		SaveGame = false;   // gone in a moment, never saved

		// Placeholder: the thrown dynamite's model.
		modelPath = "GameData/models/player/weapons/dynamite/dynamite_thrown.glb";
		modelScale = 1.8f;
		radius = 0.12f;
		gravity = LaunchTuning::GrenadeGravity;
		maxLifetime = 10.0f;
	}

	void LoadAssets() override
	{
		ThrownProjectileBase::LoadAssets();
		PreloadEntityType("explosion");
	}

	void Update() override
	{
		if (exploded || TryDirectHit())
			return;

		ThrownProjectileBase::Update();
	}

protected:

	bool OnImpact(const Physics::HitResult& hit, float speed) override
	{
		NpcHumanBase* npc = dynamic_cast<NpcHumanBase*>(hit.entity);
		Explode(npc != nullptr && npc->CanBeKicked() ? npc : nullptr);
		return true;
	}

private:

	bool exploded = false;

	// The base sweeps the grenade's own small sphere; enemies are easier to hit than that. False when it goes on flying.
	bool TryDirectHit()
	{
		vec3 target = Position + velocity * Time::DeltaTimeF;

		// Not through a wall.
		const Physics::HitResult wall = Physics::SphereTrace(Position, target, radius, BodyType::World | BodyType::WorldSkybox);
		if (wall.hasHit)
			target = wall.shapePosition;

		if (glm::distance(Position, target) < 0.001f)
			return false;

		const Physics::HitResult hit = Physics::SphereTrace(Position, target, LaunchTuning::GrenadeHitRadius,
			BodyType::CharacterCapsule | BodyType::HitBox, {}, { static_cast<Entity*>(Player::Instance) });
		NpcHumanBase* npc = hit.hasHit ? dynamic_cast<NpcHumanBase*>(hit.entity) : nullptr;
		if (npc == nullptr || !npc->CanBeKicked())
			return false;

		Position = hit.shapePosition;
		Explode(npc);
		return true;
	}

	void Explode(NpcHumanBase* direct)
	{
		if (exploded) return;
		exploded = true;

		const vec3 center = Position;

		if (direct != nullptr)
		{
			const bool flying = direct->IsLaunched();
			const vec3 motion = direct->launch.GetMotion();

			LaunchBlast::Damage(direct, LaunchTuning::GrenadeDamage);
			if (flying)
				SuperLaunch(direct, motion);
			else
				LaunchBlast::Throw(direct, center, velocity, LaunchTuning::GrenadeSplashSpeed, LaunchTuning::GrenadeSplashUpSpeed);
		}

		for (NpcHumanBase* npc : LaunchBlast::FindEnemies(center, LaunchTuning::GrenadeSplashRadius, direct))
		{
			const bool flying = npc->IsLaunched();

			LaunchBlast::Damage(npc, LaunchTuning::GrenadeDamage);
			if (flying)
				npc->RefreshLaunch();   // only kept up: the big launch needs the direct hit
			else
				LaunchBlast::Throw(npc, center, vec3(0.0f), LaunchTuning::GrenadeSplashSpeed, LaunchTuning::GrenadeSplashUpSpeed);
		}

		LaunchPlayer(center);

		LaunchBlast::ShowPop(center, LaunchTuning::GrenadeSplashRadius);
		Finish();
	}

	// Faster the way it was already going, higher, and it hangs longer. It bowls into others like a kicked one.
	static void SuperLaunch(NpcHumanBase* npc, const vec3& motion)
	{
		const float maxSpeed = LaunchTuning::GrenadeSplashSpeed * LaunchTuning::GrenadeSuperLaunchMul;

		vec3 launchVelocity = motion * LaunchTuning::GrenadeSuperLaunchMul;
		const float flatSpeed = glm::length(MathHelper::XZ(launchVelocity));
		if (flatSpeed > maxSpeed)
		{
			launchVelocity.x *= maxSpeed / flatSpeed;
			launchVelocity.z *= maxSpeed / flatSpeed;
		}
		launchVelocity.y = std::clamp(launchVelocity.y, LaunchTuning::GrenadeSuperMinUpSpeed, maxSpeed);

		npc->LaunchBallistic(launchVelocity, LaunchTuning::BlastGravityScale / LaunchTuning::GrenadeSuperHangMul);
		npc->ArmBowling();

		// The ding (placeholder: the parry's ring).
		SoundPlayer::PlayOneshot("event:/Weapons/cane/cane_parry", 1.0f, 1.0f, true);
		Time::AddTimeScaleEffect(LaunchTuning::GrenadeSuperHitStopTime, LaunchTuning::KickHitStopScale, true, "ding", 0.0f, LaunchTuning::KickHitStopBlendOut);
	}

	// Away from the blast, straight up when it is under or on top of the player. Never any damage.
	static void LaunchPlayer(const vec3& center)
	{
		Player* player = Player::Instance;
		if (player == nullptr || player->kick.OwnsMovement())
			return;

		// From the nearest point of the body: a grenade at the feet is close.
		const float halfHeight = player->controller.height * 0.5f;
		const vec3 body(player->Position.x, std::clamp(center.y, player->Position.y - halfHeight, player->Position.y + halfHeight), player->Position.z);
		if (glm::distance(body, center) > LaunchTuning::GrenadePlayerSplashRadius)
			return;

		vec3 away = player->Position - center;
		if (glm::length(MathHelper::XZ(away)) < 1.0f && away.y > -0.5f)
			away = vec3(0.0f, 1.0f, 0.0f);
		else if (player->OnGround())
			away.y = std::max(away.y, 0.0f);   // not into the floor

		player->Launch(LaunchState::MakePushVelocity(away, LaunchTuning::GrenadePlayerSpeed));
	}
};

REGISTER_ENTITY(ConcussionGrenade, "concussionGrenade")
