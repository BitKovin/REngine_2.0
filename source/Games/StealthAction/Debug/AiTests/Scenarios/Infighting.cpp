// Tier "infighting": M6 of NPC_AI_DESIGN.md (Phase J, §17 generalised). NPCs of factions that are enemies fight each other with the one combat
// there is: they find each other through sight and hearing and the two-stage meter (never psychically), take the same situations, and
// shoot or swing at each other; what is only the player's (the shooters' tokens, the damage a second) is not there for a target that is not
// him. A fight between NPCs leaves no body to look into for the one that won.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/Combat/NpcSituation.h"
#include "../../../Entities/Player/Player.hpp"

#include <string>

namespace AiTest
{
	namespace
	{
		using Kit::FightsOver;
		using Kit::FloorOf;

		float Yaw(const glm::vec3& from, const glm::vec3& to)
		{
			return World::YawDegrees(glm::vec3(to.x - from.x, 0.0f, to.z - from.z));
		}

		// Two NPCs a few metres apart on open ground with a view of each other, facing each other, and the player far away.
		struct Duel
		{
			glm::vec3 floorA{};
			glm::vec3 floorB{};
			NpcBase* a = nullptr;
			NpcBase* b = nullptr;
		};

		Duel MakeDuel(Ctx& ctx, const char* classA, const char* classB, float distance, bool inView = true)
		{
			Duel duel;
			duel.floorA = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(duel.floorA + Kit::FarAway);
			ctx.puppet.SetLoadout(Loadout::Unarmed);

			if (ctx.world.SpawnZone("", duel.floorA, glm::vec3(120.0f, 12.0f, 120.0f), "public") == nullptr)
				ctx.Abort("could not spawn the ground zone");

			glm::vec3 spot;
			if (inView)
			{
				// On the same level, and open ground between them: a clear line for a bullet at every height of a gun and a head, along a lane of
				// 6 m (they take posts to either side), not only a view over a low wall.
				bool found = false;
				for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				{
					if (ctx.world.FindClearSpot(duel.floorA, distance, yaw, 10.0f, spot, 1.0f) == false) continue;
					if (std::abs(FloorOf(spot).y - duel.floorA.y) > 0.2f) continue;

					const glm::vec3 across = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), FloorOf(spot) - duel.floorA));

					found = true;
					for (const float side : { -3.0f, -1.5f, 0.0f, 1.5f, 3.0f })
					{
						for (const float height : { 0.2f, 0.5f, 0.8f, 1.1f, 1.4f, 1.7f })
						{
							const glm::vec3 lift = across * side + glm::vec3(0.0f, height, 0.0f);
							found = found && ctx.world.HasLineOfSight(duel.floorA + lift, FloorOf(spot) + lift);
						}
					}
				}
				if (found == false)
					ctx.Abort("no open ground %.0f m from the start with a clear line", distance);
			}
			else
			{
				if (ctx.world.FindHiddenSpot(duel.floorA + glm::vec3(0.0f, 1.6f, 0.0f), distance, distance + 15.0f, spot) == false)
					ctx.Abort("no place out of sight %.0f m from the start", distance);
			}
			duel.floorB = FloorOf(spot);

			duel.a = ctx.world.SpawnNpc(classA, "a", duel.floorA + Kit::CentreOffset, Yaw(duel.floorA, duel.floorB));
			duel.b = ctx.world.SpawnNpc(classB, "b", duel.floorB + Kit::CentreOffset, Yaw(duel.floorB, duel.floorA));
			if (duel.a == nullptr || duel.b == nullptr)
				ctx.Abort("could not spawn the npcs");

			return duel;
		}

		bool Down(const NpcBase& npc) { return npc.CanAct() == false; }

		// Nobody holds the shooters' token in a fight with somebody who is not the player: the token is how a player is not shot at by all of them.
		bool HoldsToken(const NpcBase& npc)
		{
			const NpcSituation* situation = CombatCoordinator::Get()->FindSituation(SituationKind::Combat, npc.Id);
			if (situation == nullptr) return false;
			for (const SituationMember& member : situation->Members())
			{
				if (member.order.role == NpcRole::Shooter) return true;
			}
			return false;
		}

		float Meter(const NpcBase& npc, const std::string& subject)
		{
			for (const NpcBase::HudMeter& meter : npc.GetHudMeters())
			{
				if (meter.subject == subject) return meter.value;
			}
			return 0.0f;
		}

		// ── Who fights whom ──────────────────────────────────────────────────────────────────────────────────────────

		// Guards of two factions at war that see each other: the same combat as against the player. Both open fire and the bullets hurt the one
		// they are aimed at (a shot lands on an NPC as on the player); nobody is held to the shooters' ration, which is a rule for a player.
		// The duel ends: one goes down, and the one that is left goes back to its routine.
		void EnemiesFight(Ctx& ctx)
		{
			const Duel duel = MakeDuel(ctx, "npc_guard", "npc_bandit", 14.0f);
			const double start = Time::GameTime;
			const float healthA = duel.a->Health;
			const float healthB = duel.b->Health;

			double meterAt = -1.0;
			double combatAt = -1.0;
			double hurtAt = -1.0;
			bool token = false;

			const bool ended = ctx.WaitUntil([&]
			{
				if (meterAt < 0.0 && (Meter(*duel.a, duel.b->Id) > 0.0f || Meter(*duel.b, duel.a->Id) > 0.0f))
					meterAt = Time::GameTime;
				if (combatAt < 0.0 && (FightsOver(duel.a->Id) || FightsOver(duel.b->Id)))
					combatAt = Time::GameTime;
				if (hurtAt < 0.0 && (duel.a->Health < healthA || duel.b->Health < healthB))
					hurtAt = Time::GameTime;
				token = token || HoldsToken(*duel.a) || HoldsToken(*duel.b);
				return Down(*duel.a) || Down(*duel.b);
			}, 120.0f);

			ctx.Metric("seconds_to_combat", combatAt - start);
			ctx.Metric("seconds_to_first_hit", hurtAt - start);
			ctx.Metric("seconds_to_down", Time::GameTime - start);
			ctx.Metric("shots_of_a", duel.a->GetFightStats()->shots);
			ctx.Metric("shots_of_b", duel.b->GetFightStats()->shots);
			ctx.Metric("kicks_of_a", duel.a->GetFightStats()->shoves);
			ctx.Metric("kicks_of_b", duel.b->GetFightStats()->shoves);
			ctx.Metric("health_of_a", duel.a->Health);
			ctx.Metric("health_of_b", duel.b->Health);

			ctx.Check(combatAt >= 0.0, "the enemies fight (%.1f s after they were in view)", combatAt - start);
			ctx.Check(meterAt >= 0.0 && meterAt <= combatAt, "each noticed the other through its awareness meter first (%.1f s before the fight)", combatAt - meterAt);
			ctx.Check(hurtAt >= 0.0, "a shot lands on an NPC (%.1f s)", hurtAt - start);
			ctx.Check(token == false, "and nobody was held to the shooters' ration: it is for a player");
			ctx.Check(ended, "one of them goes down (%.1f s)", Time::GameTime - start);
			if (ended == false) return;

			const NpcBase& winner = Down(*duel.a) ? *duel.b : *duel.a;
			const NpcBase& loser = Down(*duel.a) ? *duel.a : *duel.b;
			ctx.Wait(20.0f);

			// The last bullets of two guns can be in the air together: both go down, and nobody is left to be out of the fight.
			const bool traded = Down(*duel.a) && Down(*duel.b);
			ctx.Metric("traded_kill", traded ? 1.0 : 0.0);
			if (traded) return;

			ctx.Check(winner.CanAct() && FightsOver(loser.Id) == false, "the fight is over for the one that is left (%s)", winner.CurrentSkillId());
			ctx.Check(winner.GetMind().alert < NpcAlert::Combat, "and it is out of combat (%s: the area keeps its own alert for a while)", NpcAlertName(winner.GetMind().alert));
		}

		// Blades settle it: one of them goes down, and the one that is left has nothing more to do about it.
		void MeleeEnemiesFight(Ctx& ctx)
		{
			const Duel duel = MakeDuel(ctx, "npc_guard_melee", "npc_bandit_melee", 8.0f);
			const double start = Time::GameTime;

			const bool ended = ctx.WaitUntil([&] { return Down(*duel.a) || Down(*duel.b); }, 120.0f);
			ctx.Metric("seconds_to_down", Time::GameTime - start);
			ctx.Check(ended, "swordsmen of two enemy factions fight until one of them goes down (%.1f s)", Time::GameTime - start);
			if (ended == false) return;

			const NpcBase& winner = Down(*duel.a) ? *duel.b : *duel.a;
			const NpcBase& loser = Down(*duel.a) ? *duel.a : *duel.b;
			ctx.Wait(20.0f);
			ctx.Check(winner.CanAct() && FightsOver(loser.Id) == false, "the fight is over for the one that is left (%s)", winner.CurrentSkillId());
			ctx.Check(winner.GetMind().memory.Find(loser.Id, NpcRecordKind::Person) == nullptr && winner.GetMind().memory.Find(loser.Id, NpcRecordKind::Body) == nullptr,
				"it holds no record of the one it put down, and no body to look into");
			ctx.Check(winner.GetMind().alert < NpcAlert::Combat, "and is out of combat (%s: the area keeps its own alert for a while)", NpcAlertName(winner.GetMind().alert));
		}


		// A dog with an owner: it keeps close behind the guard while he walks his round, and when a bandit opens up on them it goes for him.
		void DogFollowsOwner(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			if (ctx.world.SpawnZone("", floor, glm::vec3(120.0f, 12.0f, 120.0f), "public") == nullptr)
				ctx.Abort("could not spawn the ground zone");

			glm::vec3 spot;
			float yaw = 0.0f;
			bool foundEnd = false;
			for (float tryYaw = 0.0f; tryYaw < 360.0f; tryYaw += 45.0f)
			{
				glm::vec3 candidate;
				if (ctx.world.FindClearSpot(floor + Kit::CentreOffset, 20.0f, tryYaw, 30.0f, candidate, 1.5f) == false) continue;
				if (Kit::Flat(floor, Kit::FloorOf(candidate)) < 15.0f) continue;
				spot = candidate;
				yaw = tryYaw;
				foundEnd = true;
				break;
			}
			if (foundEnd == false)
				ctx.Abort("no open ground 20 m from the start to walk to");

			Kit::SpawnTaskPoint(ctx, "dog_a", floor, "dog_b", 1.0f);
			Kit::SpawnTaskPoint(ctx, "dog_b", Kit::FloorOf(spot), "", 1.0f);

			NpcBase& owner = Kit::SpawnGuard(ctx, "handler", floor, yaw, "dog_a");

			NpcBase* dog = ctx.world.SpawnNpc("npc_guard_dog", "rex", floor + glm::vec3(-1.5f, 0.0f, 0.0f) + Kit::CentreOffset, yaw,
				{ { "owner", "handler" } });
			if (dog == nullptr)
				ctx.Abort("could not spawn the dog");

			float worst = 0.0f;
			bool followed = false;
			const bool walked = ctx.WaitUntil([&]
			{
				worst = std::max(worst, Kit::Flat(dog->Position, owner.Position));
				followed = followed || std::string(dog->CurrentSkillId()) == "follow_owner";
				return Kit::Flat(owner.Position, Kit::FloorOf(spot)) < 1.5f;
			}, 40.0f);

			ctx.Check(walked, "the guard walked his round (%.1f s)", ctx.Now());
			ctx.Check(worst <= 5.0f, "the dog stayed within 5 m of him all the way (worst %.1f m)", worst);
			ctx.Check(followed, "the dog ran its follow skill");

			// A bandit in the guard's view, 12 to 16 m from him: the dog's owner's fight reaches it through the news friendly fighters share.
			glm::vec3 banditSpot;
			bool found = false;
			for (float step = 0.0f; step < 360.0f && found == false; step += 45.0f)
			{
				const float tryYaw = owner.Rotation.y + step;   // in the guard's view first
				glm::vec3 candidate;
				if (ctx.world.FindClearSpot(owner.Position, 12.5f, tryYaw, 30.0f, candidate, 1.5f) == false) continue;
				if (Kit::Flat(owner.Position, candidate) < 12.0f || Kit::Flat(owner.Position, candidate) > 16.0f) continue;
				if (ctx.world.HasLineOfSight(owner.Position, candidate) == false) continue;

				// Not straight past the guard's shoulder: the dog does not have to go round him.
				const glm::vec3 way = candidate - dog->Position;
				const float length = glm::length(way);
				const float along = std::min(std::max(glm::dot(owner.Position - dog->Position, way / length), 0.0f), length);
				if (glm::length(owner.Position - dog->Position - (way / length) * along) < 2.0f) continue;
				if (ctx.world.HasLineOfSight(dog->Position, candidate) == false) continue;

				banditSpot = candidate;
				found = true;
			}
			if (found == false)
				ctx.Abort("no open ground with a view of the guard to put the bandit on");

			const float banditYaw = World::YawDegrees(owner.Position - banditSpot);
			NpcBase& bandit = Kit::SpawnGuard(ctx, "bandit", Kit::FloorOf(banditSpot), banditYaw, "", "npc_bandit");
			// The clock runs from his first shot: until then the dog has nothing to go for.
			const bool shot = ctx.WaitUntil([&] { const NpcFightStats* stats = bandit.GetFightStats(); return stats != nullptr && stats->shots > 0; }, 15.0f);
			ctx.Check(shot, "the bandit opens fire on them");
			if (shot == false) return;
			const double start = ctx.Now();

			const bool reached = ctx.WaitUntil([&] { return Kit::Flat(dog->Position, bandit.Position) < 2.0f || bandit.IsDead(); }, 6.0f);
			ctx.Check(reached, "the dog is on him within 6 s of the first shot (%.1f s)", ctx.Now() - start);

			const bool bit = ctx.WaitUntil([&] { return dog->GetMeleeStats().hits > 0 || bandit.IsDead(); }, 6.0f);
			ctx.Check(bit, "and bites him (%d bites)", dog->GetMeleeStats().hits);
		}

		// ── Who does not ─────────────────────────────────────────────────────────────────────────────────────────────

		void FriendsDoNotFight(Ctx& ctx)
		{
			const Duel duel = MakeDuel(ctx, "npc_guard", "npc_civilian", 10.0f);
			ctx.Check(ctx.HoldsFor([&] { return FightsOver(duel.a->Id) == false && FightsOver(duel.b->Id) == false; }, 30.0f), "the watch and a citizen, friends, do not fight");
		}

		void NeutralsDoNotFight(Ctx& ctx)
		{
			const Duel duel = MakeDuel(ctx, "npc_civilian", "npc_bandit", 10.0f);
			ctx.Check(ctx.HoldsFor([&] { return FightsOver(duel.a->Id) == false && FightsOver(duel.b->Id) == false; }, 30.0f), "a citizen and a bandit owe each other nothing: no fight");
		}

		// An enemy that cannot be seen or heard is not known of: nothing finds it for them.
		void EnemiesOutOfSightAreNotKnown(Ctx& ctx)
		{
			const Duel duel = MakeDuel(ctx, "npc_guard", "npc_bandit", 10.0f, false);

			ctx.Check(ctx.HoldsFor([&] { return FightsOver(duel.a->Id) == false && FightsOver(duel.b->Id) == false; }, 30.0f), "enemies behind a wall do not fight");
			ctx.Check(duel.a->GetMind().memory.Find(duel.b->Id, NpcRecordKind::Person) == nullptr && duel.b->GetMind().memory.Find(duel.a->Id, NpcRecordKind::Person) == nullptr,
				"and neither knows the other is there");
		}
	}

	void RegisterInfightingScenarios()
	{
		Scenario scenario;
		scenario.tier = "infighting";
		scenario.timeLimit = 240.0f;
		scenario.watchKnowledge = true;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "infighting_enemies_fight", EnemiesFight },
			{ "infighting_melee_enemies_fight", MeleeEnemiesFight },
			{ "infighting_friends_do_not", FriendsDoNotFight },
			{ "infighting_neutrals_do_not", NeutralsDoNotFight },
			{ "infighting_unseen_enemies_are_not_known", EnemiesOutOfSightAreNotKnown },
			{ "dog_follows_owner", DogFollowsOwner }
		};

		for (const auto& item : list)
		{
			scenario.name = item.name;
			scenario.run = item.run;
			Register(scenario);
		}
	}
}

#endif
