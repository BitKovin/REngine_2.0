#include "NpcAnimRival.h"

#ifndef DISTRIBUTION

#include <AnimStudio/PreviewRival.h>
#include <Time.hpp>

#include "../Entities/Npc/Animators/NpcHybridAnimator.h"
#include "../Entities/Npc/NpcBase.h"

namespace
{
	class NpcAnimRival : public AnimStudio::PreviewRival
	{
	public:

		explicit NpcAnimRival(Entity* owner) : animator(owner)
		{
			animator.LoadAssetsIfNeeded();
		}

		// What NpcBase::UpdateAnimations tells the graph, for the animator the NPCs had before.
		AnimationPose Update(const AnimInstance& values, float deltaTime) override
		{
			const WeaponPose weapon = values.Get<WeaponPose>("weapon");

			animator.movementSpeed = values.Get<float>("speed");
			animator.moveForward = values.Get<float>("moveForward");
			animator.moveRight = values.Get<float>("moveRight");
			animator.crouched = values.Get<bool>("crouched");
			animator.scared = values.Get<bool>("scared");

			animator.targetCombatMode = weapon == WeaponPose::Sword || weapon == WeaponPose::SwordHeld ? CombatMode::Melee : CombatMode::Ranged;
			animator.blocking = values.Get<bool>("blocking");
			animator.weapon_holds = weapon != WeaponPose::Holstered;
			animator.weapon_ready = weapon == WeaponPose::Ready || weapon == WeaponPose::Aimed || weapon == WeaponPose::Sword;
			animator.weapon_aims = weapon == WeaponPose::Aimed;
			animator.spineRotation = vec3(values.Get<float>("aimPitch"), values.Get<float>("aimYaw"), 0.0f);
			animator.gazeYaw = values.Get<float>("gazeYaw");
			animator.gazePitch = values.Get<float>("gazePitch");

			// Its blends run on the game's clock, which does not know that the preview is slowed down or stands still.
			const double gameTime = Time::GameTime, gameDelta = Time::DeltaTime;
			clock += deltaTime;
			Time::GameTime = clock;
			Time::DeltaTime = deltaTime;
			Time::DeltaTimeF = deltaTime;
			animator.Update();
			const AnimationPose pose = animator.GetResultPose();
			Time::GameTime = gameTime;
			Time::DeltaTime = gameDelta;
			Time::DeltaTimeF = static_cast<float>(gameDelta);
			return pose;
		}

		void Play(const std::string& slot, const std::string& clip, bool loop, float blendIn, float blendOut) override
		{
			if (slot == "Arms") animator.weapon_pendingAttack = true;
			else if (slot == "Task") animator.PlayTaskAnimation(clip, loop);
			else if (slot == "Action") animator.PlayActionAnimation(clip, loop, blendIn, blendOut);
		}

		void Stop(const std::string& slot) override
		{
			if (slot == "Task") animator.StopTaskAnimation();
			else if (slot == "Action") animator.StopActionAnimation();
		}

	private:

		NpcHybridAnimator animator;
		double clock = Time::GameTime;
	};
}

void RegisterNpcAnimRival()
{
	AnimStudio::Rivals()["guard"] = [](Entity* owner) { return std::make_unique<NpcAnimRival>(owner); };
}

#endif
