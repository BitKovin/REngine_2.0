#include "ReactionDebugKeys.h"

#include <cmath>
#include <cstdio>

#include <Camera.h>
#include <Entity.h>
#include <Input.h>
#include <Logger.hpp>
#include <MathHelper.hpp>
#include <Physics.h>

#include <BodyReaction/BodyReactionTypes.h>

#include "../Entities/Npc/NpcBase.h"
#include "../Entities/Player/Player.hpp"

namespace ReactionDebugKeys
{
	namespace
	{
		bool registered = false;

		NpcBase* UnderCrosshair()
		{
			const vec3 from = Camera::position;
			const auto hit = Physics::LineTrace(from, from + Camera::Forward() * 40.0f, BodyType::GroupHitTest, {}, { Player::Instance });
			return hit.hasHit ? dynamic_cast<NpcBase*>(hit.entity) : nullptr;
		}

		void AdjustStrength()
		{
			const int steps = (Input::GetAction("reaction_stronger")->Pressed() ? 1 : 0) - (Input::GetAction("reaction_weaker")->Pressed() ? 1 : 0);
			if (steps == 0) return;

			BodyReaction::Strength = glm::clamp(std::round(BodyReaction::Strength * 10.0f + steps) / 10.0f, 0.0f, 3.0f);
			char text[48];
			std::snprintf(text, sizeof(text), "Reaction strength %.1f", BodyReaction::Strength);
			Logger::Log(text);
			Player::Instance->Hud.ShowMinorMessage(text, 1.5f);
		}

		void ShootCalf(NpcBase& npc, const vec3& direction)
		{
			Body* calf = npc.mesh->FindHitboxByName("calf_r");
			if (calf == nullptr) return;

			// The NPC reads only the class name of what hit it.
			Entity bullet;
			bullet.ClassName = "bullet";
			npc.OnPointDamage(10.0f, FromPhysics(calf->GetCenterOfMassPosition()), direction, "calf_r", nullptr, &bullet);
		}
	}

	void Register()
	{
		if (registered) return;

		Input::AddAction("reaction_push")->AddKeyboardKey(SDL_KeyCode::SDLK_F8);
		Input::AddAction("reaction_push_hard")->AddKeyboardKey(SDL_KeyCode::SDLK_F9);
		Input::AddAction("reaction_fall")->AddKeyboardKey(SDL_KeyCode::SDLK_F10);
		Input::AddAction("reaction_calf")->AddKeyboardKey(SDL_KeyCode::SDLK_F5);
		Input::AddAction("reaction_stronger")->AddKeyboardKey(SDL_KeyCode::SDLK_PAGEUP);
		Input::AddAction("reaction_weaker")->AddKeyboardKey(SDL_KeyCode::SDLK_PAGEDOWN);
		registered = true;
	}

	void Update()
	{
		if (registered == false || Player::Instance == nullptr) return;

		AdjustStrength();

		const bool push = Input::GetAction("reaction_push")->Pressed();
		const bool hard = Input::GetAction("reaction_push_hard")->Pressed();
		const bool fall = Input::GetAction("reaction_fall")->Pressed();
		const bool calf = Input::GetAction("reaction_calf")->Pressed();
		if (!push && !hard && !fall && !calf) return;

		NpcBase* npc = UnderCrosshair();
		if (npc == nullptr) return;

		const vec3 flat = MathHelper::XZ(Camera::Forward());
		if (glm::length(flat) < 0.01f) return;
		const vec3 direction = glm::normalize(flat);

		if (push)
			npc->PushBody(direction * 2.0f);
		if (hard)
			npc->PushBody(direction * 4.0f);
		if (fall)
			npc->ForceBodyFall(direction, 2.0f);
		if (calf)
			ShootCalf(*npc, direction);
	}
}
