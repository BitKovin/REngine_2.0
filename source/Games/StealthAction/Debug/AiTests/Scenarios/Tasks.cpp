// Tier "tasks": the task points with the new NPC (NPC_AI_DESIGN.md 25.12). Task entities of the map (task_chair, task_smoke, task_chat, nav_point) are
// spawned in the test world and the NPCs that use them are put through what takes them away: death, a knock-out, being removed, a
// noise, a hit, a fight, a save and load; two NPCs that want one chair, a chat whose partner is gone, a patrol that is cut in two.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Player/Player.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace AiTest
{
	namespace
	{
		using Kit::Flat;
		using Kit::FloorOf;

		using Keys = std::map<std::string, std::string>;

		constexpr float StandUp = 2.6f;   // the chair's exit (stand_up)

		std::string Stage(NpcBase& npc) { return npc.GetTaskStateRef().TaskStage; }

		bool Waits(NpcBase& npc) { return Stage(npc) == TaskState::WaitingForTurn; }

		// The NPC is in the middle of the task of an exclusive point (sitting down, sitting, standing up, smoking, chatting).
		bool InTask(NpcBase& npc)
		{
			const std::string stage = Stage(npc);
			return stage == "entering" || stage == "loop" || stage == "exiting" || stage == "leaving" || stage == "acting";
		}

		bool WaitStage(Ctx& ctx, NpcBase& npc, const char* stage, float timeout)
		{
			return ctx.WaitUntil([&] { return Stage(npc) == stage; }, timeout);
		}

		bool Skill(const NpcBase& npc, const char* id) { return std::strcmp(npc.CurrentSkillId(), id) == 0; }

		// A floor point `distance` from `from` with a view of it, as near the direction `yaw` as the map has ground.
		glm::vec3 Away(Ctx& ctx, const glm::vec3& from, float distance, float yaw = 0.0f, float angle = 180.0f)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(from, distance, yaw, angle, spot, 1.0f) == false)
				ctx.Abort("no open ground %.1f m from the start", distance);
			return FloorOf(spot);
		}

		void Point(Ctx& ctx, const char* className, const char* name, const glm::vec3& floor, const Keys& keys = {})
		{
			if (ctx.world.SpawnEntity(className, name, floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, keys) == nullptr)
				ctx.Abort("could not spawn the task point %s", name);
		}

		// An empty level with the player far away; the observation target of the player has left its start by the time the NPCs are spawned.
		glm::vec3 Room(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);
			ctx.Wait(0.3f);
			return floor;
		}

		NpcBase& Person(Ctx& ctx, const char* name, const glm::vec3& floor, const std::string& task, const char* className = "npc_civilian")
		{
			return Kit::SpawnGuard(ctx, name, floor, 0.0f, task, className);
		}

		// The player makes a noise (a thrown object, 20 m) at a floor point `distance` from `from`, and is gone. Returns the floor of the noise.
		glm::vec3 MakeNoise(Ctx& ctx, const glm::vec3& from, float distance, float yaw, float angle = 30.0f)
		{
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(from, distance, yaw, angle, spot, 1.0f) == false)
				ctx.Abort("no open ground %.1f m from the start for a noise", distance);

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Step();
			ctx.puppet.Emit(NpcSoundType::ThrownObject, 20.0f);
			ctx.Step();
			ctx.puppet.Park(spot + Kit::FarAway);
			return FloorOf(spot);
		}

		// The angle in degrees between where the body faces and the direction to a floor point.
		float FacingError(NpcBase& npc, const glm::vec3& point)
		{
			const glm::vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation));
			const glm::vec3 toPoint = MathHelper::XZ(point - npc.Position);
			if (glm::length(forward) < 0.01f || glm::length(toPoint) < 0.01f) return 180.0f;

			return glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(forward), glm::normalize(toPoint)), -1.0f, 1.0f)));
		}

		// ── The NPC that holds a point is gone ───────────────────────────────────────────────────────────────────

		enum class Gone { Dies, KnockedOut, Destroyed };

		// A holds an exclusive point, B waits for its turn. A is gone (the way `how` says) and B has the point at once; the NPCs that come back find
		// it taken, and wait their turn: never two at one point.
		void Release(Ctx& ctx, const char* kind, Gone how)
		{
			const bool chair = std::strcmp(kind, "task_chair") == 0;
			const char* held = chair ? "loop" : "acting";

			const glm::vec3 floor = Room(ctx);
			Point(ctx, kind, "spot", floor, { { "duration", "60" } });

			NpcBase& a = Person(ctx, "a", Away(ctx, floor, 6.0f, 0.0f), "spot");
			if (WaitStage(ctx, a, held, 30.0f) == false)
			{
				ctx.Check(false, "a gets the point (%s)", Stage(a).c_str());
				return;
			}

			NpcBase& b = Person(ctx, "b", Away(ctx, floor, 5.0f, 150.0f), "spot");
			ctx.Check(ctx.HoldsFor([&] { return InTask(b) == false; }, 3.0f), "b does not take the point while a has it");
			ctx.Check(Waits(b), "it waits for its turn (%s)", Stage(b).c_str());

			switch (how)
			{
			case Gone::Dies: a.Kill(NpcBodyCause::Blade); break;
			// Hidden: b comes to look at the noise of the fall, and a civilian that finds a body flees instead of taking the point.
			case Gone::KnockedOut: a.SetBodyHidden(true); a.KnockOut(); break;
			case Gone::Destroyed: a.Destroy(); break;
			}

			const double goneAt = Time::GameTime;
			ctx.Check(ctx.WaitUntil([&] { return Waits(b) == false; }, 2.0f), "the point is b's within a moment (%.2f s)", Time::GameTime - goneAt);

			if (how != Gone::Destroyed)
				ctx.Check(a.GetTaskStateRef().TaskName.empty(), "and a holds no task any more (%s)", a.GetTaskStateRef().TaskName.c_str());


			// A body that lies there is in the way of the one that comes for the point: it gets there, it cannot use it.
			if (how != Gone::Destroyed)
				ctx.Check(ctx.WaitUntil([&] { return Flat(b.Position, floor) < 1.5f; }, 15.0f), "b walks up to the point (%.1f m, %s)", Flat(b.Position, floor), Stage(b).c_str());
			else
				ctx.Check(WaitStage(ctx, b, held, 15.0f), "b has it (%s)", Stage(b).c_str());

			if (how == Gone::Dies || how == Gone::Destroyed) return;

			// It comes back: the point is b's, a waits for its turn.
			ctx.Wait(3.0f);
			a.WakeUp();
			a.SetBodyHidden(false);

			ctx.Check(ctx.WaitUntil([&] { return a.CanAct() && Waits(a); }, 15.0f), "a is back and waits for its turn (%s)", Stage(a).c_str());
			ctx.Check(WaitStage(ctx, b, held, 15.0f), "b has it, now that nobody lies there (%s)", Stage(b).c_str());
			// On its feet it tells b what happened: both stop for the talk, and b goes back to the point.
			ctx.Check(ctx.HoldsFor([&] { return InTask(a) == false; }, 8.0f), "and never takes it from b");
			ctx.Check(InTask(b) && Waits(a), "b has it after their talk (a: %s, b: %s)", Stage(a).c_str(), Stage(b).c_str());
		}

		void ReleaseChairDeath(Ctx& ctx) { Release(ctx, "task_chair", Gone::Dies); }
		void ReleaseChairDespawn(Ctx& ctx) { Release(ctx, "task_chair", Gone::Destroyed); }
		void ReleaseSmokeKnockout(Ctx& ctx) { Release(ctx, "task_smoke", Gone::KnockedOut); }
		void ReleaseSmokeDespawn(Ctx& ctx) { Release(ctx, "task_smoke", Gone::Destroyed); }

		// ── What takes the body from a seated NPC ────────────────────────────────────────────────────────────────

		// A noise that three guards hear, one of them seated at 14 m: the head turns and nothing more.
		void GlanceKeepsSitting(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);

			glm::vec3 first, second, third;
			if (ctx.world.FindClearSpot(floor, 8.0f, 0.0f, 180.0f, first, 1.0f) == false
				|| ctx.world.FindClearSpot(floor, 11.0f, 120.0f, 180.0f, second, 1.0f) == false
				|| ctx.world.FindClearSpot(floor, 14.0f, 240.0f, 180.0f, third, 1.5f) == false)
				ctx.Abort("no open ground 8, 11 and 14 m from the noise");

			Point(ctx, "task_chair", "chair", FloorOf(third), { { "duration", "60" } });
			Kit::SpawnGuard(ctx, "nearest", FloorOf(first), 0.0f);
			Kit::SpawnGuard(ctx, "middle", FloorOf(second), 0.0f);
			NpcBase& seated = Person(ctx, "seated", FloorOf(third), "chair");

			if (WaitStage(ctx, seated, "loop", 20.0f) == false)
			{
				ctx.Check(false, "the seated NPC sits (%s)", Stage(seated).c_str());
				return;
			}

			const glm::vec3 chair = FloorOf(third);

			ctx.puppet.TeleportTo(floor);
			ctx.puppet.Hold(Posture::Still);
			ctx.Step();
			ctx.puppet.Emit(NpcSoundType::ThrownObject, 30.0f);
			ctx.Step();
			ctx.puppet.Park(floor + Kit::FarAway);

			bool glanced = false, stayed = true, routine = true;
			float moved = 0.0f, turned = 0.0f;

			for (int step = 0; step < 240; ++step)
			{
				ctx.Step();
				glanced |= seated.GetBody().Glancing(Time::GameTime);
				stayed &= Stage(seated) == "loop";
				routine &= Skill(seated, "routine");
				moved = std::max(moved, Flat(seated.Position, chair));
				turned = std::max(turned, std::abs(seated.GetBody().GazeYaw()));
			}

			ctx.Check(glanced, "the seated NPC looks toward the noise");
			ctx.Check(turned > 3.0f, "its head turns (%.0f degrees)", turned);
			ctx.Check(stayed && routine, "and it stays seated, its routine going on (stage kept %d, routine kept %d)", stayed ? 1 : 0, routine ? 1 : 0);
			ctx.Check(moved < 0.3f, "without moving (%.2f m)", moved);
		}

		// A noise a seated NPC is sent to look into: it stands up first (the exit of the chair), only then does it walk; afterwards it comes back and sits.
		void CuriousStandsFirst(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Point(ctx, "task_chair", "chair", floor, { { "duration", "200" } });
			NpcBase& seated = Person(ctx, "seated", floor, "chair");

			if (WaitStage(ctx, seated, "loop", 20.0f) == false)
			{
				ctx.Check(false, "the seated NPC sits (%s)", Stage(seated).c_str());
				return;
			}

			const glm::vec3 place = MakeNoise(ctx, floor, 8.5f, 90.0f, 180.0f);
			const double noiseAt = Time::GameTime;

			double standAt = -1.0, takenAt = -1.0;
			float movedBefore = 0.0f;

			const double limit = ctx.Now() + 12.0;
			while (ctx.Now() < limit && takenAt < 0.0)
			{
				ctx.Step();

				if (standAt < 0.0 && Stage(seated) == "leaving") standAt = Time::GameTime;

				if (Skill(seated, "investigate"))
					takenAt = Time::GameTime;
				else
					movedBefore = std::max(movedBefore, Flat(seated.Position, floor));
			}

			ctx.Check(standAt >= 0.0, "it starts to stand up (%.2f s after the noise)", standAt - noiseAt);
			ctx.Check(takenAt >= 0.0 && takenAt - standAt >= StandUp - 0.3, "and the walk starts after the stand-up (%.2f s later, the exit takes %.1f)", takenAt - standAt, StandUp);
			ctx.Check(movedBefore < 0.6f, "it did not move before that (%.2f m)", movedBefore);

			ctx.Wait(0.3f);
			ctx.Check(Stage(seated).empty() && seated.GetTaskStateRef().HasToLockPosition == false, "the body is free to walk (stage '%s')", Stage(seated).c_str());
			ctx.Check(ctx.WaitUntil([&] { return Flat(seated.Position, place) < 2.5f; }, 20.0f), "it walks to the noise");
			ctx.Check(WaitStage(ctx, seated, "loop", 90.0f), "and, done with it, goes back to the chair and sits again (%s)", Stage(seated).c_str());
		}

		// A hit cuts the task at once: no stand-up.
		void UrgentHitCuts(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Point(ctx, "task_chair", "chair", floor, { { "duration", "200" } });
			NpcBase& seated = Person(ctx, "seated", floor, "chair");

			if (WaitStage(ctx, seated, "loop", 20.0f) == false)
			{
				ctx.Check(false, "the seated NPC sits (%s)", Stage(seated).c_str());
				return;
			}

			ctx.Wait(1.0f);
			seated.OnDamage(5.0f, ctx.puppet.GetPlayer());
			ctx.Wait(0.25f);

			ctx.Check(Stage(seated).empty(), "a hit takes it out of the chair at once (stage '%s')", Stage(seated).c_str());
			ctx.Check(seated.GetTaskStateRef().HasToLockPosition == false, "the chair no longer holds its body");
		}

		// An armed stranger fires within a few metres of a seated guard: combat at close range does not wait for the stand-up.
		void UrgentCombatCloseCuts(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Point(ctx, "task_chair", "chair", floor, { { "duration", "200" } });
			NpcBase& seated = Person(ctx, "seated", floor, "chair", "npc_guard");

			if (WaitStage(ctx, seated, "loop", 20.0f) == false)
			{
				ctx.Check(false, "the seated guard sits (%s)", Stage(seated).c_str());
				return;
			}

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 4.0f, 0.0f, 40.0f, spot, 1.0f) == false)
				ctx.Abort("no open ground 4 m in front of the chair");

			ctx.puppet.TeleportTo(spot);
			ctx.puppet.Hold(Posture::Still);
			ctx.Step();
			ctx.puppet.Shoot();

			double leavingAt = -1.0, fightAt = -1.0;
			const double limit = ctx.Now() + 10.0;
			while (ctx.Now() < limit && fightAt < 0.0)
			{
				ctx.Step();
				if (leavingAt < 0.0 && Stage(seated) == "leaving") leavingAt = Time::GameTime;
				if (Skill(seated, "fight")) fightAt = Time::GameTime;
			}

			ctx.Check(fightAt >= 0.0, "the guard fights");
			ctx.Check(leavingAt < 0.0 || fightAt - leavingAt < StandUp - 0.4, "it did not wait for the stand-up to be over (%.2f s of %.1f)", leavingAt < 0.0 ? 0.0 : fightAt - leavingAt, StandUp);

			ctx.Wait(0.3f);
			ctx.Check(Stage(seated).empty(), "the chair is let go (stage '%s')", Stage(seated).c_str());
		}

		// ── Chat ─────────────────────────────────────────────────────────────────────────────────────────────────

		struct Chat
		{
			NpcBase* a = nullptr;
			NpcBase* b = nullptr;
			glm::vec3 floorA{};
			glm::vec3 floorB{};
		};

		// Two chat points 2.5 m apart that name each other, and an NPC for each (none for b when `withB` is false).
		Chat MakeChat(Ctx& ctx, const Keys& keys = {}, bool withB = true, const char* partnerOfA = "chat_b")
		{
			Chat chat;
			chat.floorA = Room(ctx);
			chat.floorB = Away(ctx, chat.floorA, 2.5f, 90.0f);

			Keys forA = keys, forB = keys;
			forA["partner"] = partnerOfA;
			forB["partner"] = "chat_a";

			Point(ctx, "task_chat", "chat_a", chat.floorA, forA);
			Point(ctx, "task_chat", "chat_b", chat.floorB, forB);

			chat.a = &Person(ctx, "a", Away(ctx, chat.floorA, 6.0f, 0.0f), "chat_a");
			if (withB)
				chat.b = &Person(ctx, "b", Away(ctx, chat.floorA, 6.5f, 200.0f), "chat_b");
			return chat;
		}

		bool BothAct(Chat& chat) { return Stage(*chat.a) == "acting" && Stage(*chat.b) == "acting"; }

		// Two NPCs chat, and the chat ends on its time: both are done, nobody reacted to anything.
		void ChatGoesOn(Ctx& ctx)
		{
			Chat chat = MakeChat(ctx);
			ctx.Check(ctx.WaitUntil([&] { return BothAct(chat); }, 40.0f), "both chat (%s, %s)", Stage(*chat.a).c_str(), Stage(*chat.b).c_str());

			bool reacted = false;
			const bool done = ctx.WaitUntil([&]
			{
				reacted |= Stage(*chat.a) == "reacting" || Stage(*chat.b) == "reacting";
				return Stage(*chat.a) == "done" && Stage(*chat.b) == "done";
			}, 40.0f);

			ctx.Check(done, "the chat ends on its time for both (%s, %s)", Stage(*chat.a).c_str(), Stage(*chat.b).c_str());
			ctx.Check(reacted == false, "and nobody takes the end of it for something going wrong");
		}

		// The partner is gone from the level mid-chat (nothing was seen of it): the chat stops (no timer runs on), the NPC looks to where its
		// partner stood for a moment and moves on.
		void ChatPartnerDespawned(Ctx& ctx)
		{
			const NpcTaskTuning& tuning = NpcTaskTuning::Get();
			Chat chat = MakeChat(ctx);
			ctx.Check(ctx.WaitUntil([&] { return BothAct(chat); }, 40.0f), "both chat");
			ctx.Wait(2.0f);

			chat.b->Destroy();
			ctx.Wait(0.3f);

			ctx.Check(Stage(*chat.a) == "reacting", "the chat stops at once (%s)", Stage(*chat.a).c_str());

			ctx.Wait(0.2f);
			const float timer = chat.a->GetTaskStateRef().Timer1;
			ctx.Wait(0.8f);
			ctx.Check(std::abs(chat.a->GetTaskStateRef().Timer1 - timer) < 0.01f, "the chat timer does not run on");
			ctx.Check(FacingError(*chat.a, chat.floorB) < 45.0f, "it faces where its partner stood (%.0f degrees off)", FacingError(*chat.a, chat.floorB));

			ctx.Check(ctx.WaitUntil([&] { return Stage(*chat.a) == "done"; }, tuning.partnerLookTime + 1.0f), "and it is done after a moment's look (%s)", Stage(*chat.a).c_str());
		}

		// The partner is killed in front of it: it stops chatting at once, whatever it makes of the body (a panic of its own takes it away).
		void ChatPartnerKilled(Ctx& ctx)
		{
			Chat chat = MakeChat(ctx);
			ctx.Check(ctx.WaitUntil([&] { return BothAct(chat); }, 40.0f), "both chat");
			ctx.Wait(2.0f);

			chat.b->Kill(NpcBodyCause::Blade);
			ctx.Wait(0.4f);

			ctx.Check(Stage(*chat.a) != "acting", "the chat stops at once (%s)", Stage(*chat.a).c_str());

			const float timer = chat.a->GetTaskStateRef().Timer1;
			ctx.Wait(1.0f);
			ctx.Check(std::abs(chat.a->GetTaskStateRef().Timer1 - timer) < 0.01f, "and no timer runs on");
			ctx.Check(ctx.HoldsFor([&] { return Stage(*chat.a) != "acting"; }, 15.0f), "it does not take it up again with a partner that is dead");
		}

		// One of the two is knocked down and gets up again: the other stops chatting and waits for it, looking to its point; when the first is
		// back they chat on, and the time the second had talked is kept.
		void ChatPartnerInterruptedResumes(Ctx& ctx)
		{
			Chat chat = MakeChat(ctx, { { "waitTimeout", "40" } });
			ctx.Check(ctx.WaitUntil([&] { return BothAct(chat); }, 40.0f), "both chat");
			ctx.Wait(3.0f);

			chat.a->StartStunnedRagdoll();

			ctx.Check(ctx.WaitUntil([&] { return Stage(*chat.b) == "waiting"; }, 3.0f), "the other stops chatting and waits for it (%s)", Stage(*chat.b).c_str());
			ctx.Check(Stage(*chat.a).empty() || Waits(*chat.a) == false, "while it is down (%s)", Stage(*chat.a).c_str());

			const float talked = chat.b->GetTaskStateRef().Timer1;
			ctx.Check(talked > 2.0f, "having talked for a while (%.1f s)", talked);

			const double since = Time::GameTime;
			ctx.Check(ctx.WaitUntil([&] { return BothAct(chat); }, 40.0f), "when the first is up and back, they chat on (%.1f s)", Time::GameTime - since);
			ctx.Check(chat.b->GetTaskStateRef().Timer1 >= talked, "the talk goes on from where it was (%.1f s)", chat.b->GetTaskStateRef().Timer1);
			ctx.Check(ctx.WaitUntil([&] { return Stage(*chat.a) == "done" && Stage(*chat.b) == "done"; }, 60.0f), "and ends");
		}

		// The partner never comes: it waits the time of its point and goes on.
		void ChatPartnerNeverComes(Ctx& ctx)
		{
			Chat chat = MakeChat(ctx, {}, false);

			ctx.Check(WaitStage(ctx, *chat.a, "waiting", 30.0f), "it waits at its point");
			const double since = Time::GameTime;
			bool chatted = false;
			const bool done = ctx.WaitUntil([&] { chatted |= Stage(*chat.a) == "acting"; return Stage(*chat.a) == "done"; }, 20.0f);

			ctx.Check(done && std::abs(Time::GameTime - since - 10.0) < 1.0, "and gives up after the wait of the point, 10 s (%.1f s)", Time::GameTime - since);
			ctx.Check(chatted == false, "having talked to nobody");
		}

		// A partner that does not exist: nothing to wait for.
		void ChatPartnerMissing(Ctx& ctx)
		{
			Chat chat = MakeChat(ctx, {}, false, "nobody");

			ctx.Check(ctx.WaitUntil([&] { return Flat(chat.a->Position, chat.floorA) < 0.7f; }, 30.0f), "it gets to its point");
			const double since = Time::GameTime;
			ctx.Check(WaitStage(ctx, *chat.a, "done", 5.0f) && Time::GameTime - since < 1.5, "and is done at once, not waiting for a partner that cannot come (%.1f s)", Time::GameTime - since);
		}

		// A partner that died before it got there: waiting for it is pointless.
		void ChatPartnerDeadBeforehand(Ctx& ctx)
		{
			Chat chat = MakeChat(ctx);
			chat.b->Kill(NpcBodyCause::Blade);

			ctx.Check(ctx.WaitUntil([&] { return Flat(chat.a->Position, chat.floorA) < 0.7f; }, 30.0f), "it gets to its point");
			const double since = Time::GameTime;
			ctx.Check(WaitStage(ctx, *chat.a, "done", 5.0f) && Time::GameTime - since < 1.5, "and is done at once, the partner being dead (%.1f s)", Time::GameTime - since);
		}

		// ── Waiting for a turn ───────────────────────────────────────────────────────────────────────────────────

		// An NPC that finds the chair taken walks up to it, stands a little off facing it, and takes it when it is free.
		void WaitsNearAndFaces(Ctx& ctx)
		{
			const NpcTaskTuning& tuning = NpcTaskTuning::Get();

			const glm::vec3 floor = Room(ctx);
			Point(ctx, "task_chair", "chair", floor, { { "duration", "14" } });
			NpcBase& a = Person(ctx, "a", floor, "chair");
			NpcBase& b = Person(ctx, "b", Away(ctx, floor, 7.0f, 120.0f), "chair");

			ctx.Check(WaitStage(ctx, a, "loop", 20.0f), "a sits");
			ctx.Wait(8.0f);

			const float distance = Flat(b.Position, floor);
			ctx.Check(Waits(b), "b waits for its turn (%s)", Stage(b).c_str());
			ctx.Check(distance > tuning.queueDistance - 1.0f && distance < tuning.queueDistance + tuning.queueRadius + 0.7f, "near the chair, %.1f m of it (the data says %.1f)", distance, tuning.queueDistance);
			ctx.Check(FacingError(b, floor) < 35.0f, "facing it (%.0f degrees off)", FacingError(b, floor));

			const glm::vec3 where = b.Position;
			ctx.Check(ctx.HoldsFor([&] { return Flat(b.Position, where) < 0.3f && Waits(b); }, 2.0f), "and stays there");

			bool overlap = false;
			const bool sits = ctx.WaitUntil([&] { overlap |= InTask(a) && InTask(b); return Stage(b) == "loop"; }, 30.0f);
			ctx.Check(sits, "when a is up, b sits (%s)", Stage(b).c_str());
			ctx.Check(overlap == false, "never at the same time");
		}

		// The one in the chair stays, the one that waits gives up after the time of the data and goes on to the point's target.
		void WaitTimeoutMovesOn(Ctx& ctx)
		{
			const NpcTaskTuning& tuning = NpcTaskTuning::Get();

			const glm::vec3 floor = Room(ctx);
			const glm::vec3 next = Away(ctx, floor, 6.0f, 200.0f);
			Point(ctx, "nav_point", "next", next);
			Point(ctx, "task_chair", "chair", floor, { { "duration", "200" }, { "target", "next" } });

			NpcBase& a = Person(ctx, "a", floor, "chair");
			ctx.Check(WaitStage(ctx, a, "loop", 20.0f), "a sits");

			NpcBase& b = Person(ctx, "b", Away(ctx, floor, 5.0f, 90.0f), "chair");
			ctx.Check(WaitStage(ctx, b, TaskState::WaitingForTurn, 10.0f), "b waits");

			const double since = Time::GameTime;
			const bool there = ctx.WaitUntil([&] { return Flat(b.Position, next) < 1.2f; }, tuning.queueTimeout + 25.0f);
			const double took = Time::GameTime - since;

			ctx.Metric("seconds_from_waiting_to_the_next_point", took);
			ctx.Check(there && took > tuning.queueTimeout - 1.0 && took < tuning.queueTimeout + 14.0, "after %.0f s it goes on to the next point (%.1f s)", tuning.queueTimeout, took);
			ctx.Check(Stage(a) == "loop", "and a is still in the chair");
		}

		// Three NPCs and one chair: they take it one after the other, never together.
		void ThreeOneChair(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			Point(ctx, "task_chair", "chair", floor, { { "duration", "1" } });

			NpcBase* npcs[3];
			npcs[0] = &Person(ctx, "a", Away(ctx, floor, 5.0f, 0.0f), "chair");
			npcs[1] = &Person(ctx, "b", Away(ctx, floor, 5.5f, 120.0f), "chair");
			npcs[2] = &Person(ctx, "c", Away(ctx, floor, 6.0f, 240.0f), "chair");

			bool sat[3] = { false, false, false };
			bool overlap = false;

			const bool all = ctx.WaitUntil([&]
			{
				int inTask = 0;
				for (int i = 0; i < 3; ++i)
				{
					inTask += InTask(*npcs[i]) ? 1 : 0;
					sat[i] |= Stage(*npcs[i]) == "loop";
				}
				overlap |= inTask > 1;
				return sat[0] && sat[1] && sat[2] && inTask == 0;
			}, 60.0f);

			ctx.Check(all, "all three sit in their turn (%d, %d, %d)", sat[0], sat[1], sat[2]);
			ctx.Check(overlap == false, "and never two at once");
		}

		// ── Save and load ────────────────────────────────────────────────────────────────────────────────────────

		// The NPCs are saved, the game goes on for `between` seconds, then they are loaded as the level loads them (Deserialize on the same entity, the
		// game time put back): the task they have is what it was.
		void Reload(Ctx& ctx, const std::vector<NpcBase*>& npcs, float between, bool oldSave = false)
		{
			const double savedAt = Time::GameTime;
			const double savedNoPause = Time::GameTimeNoPause;

			std::vector<json> saved(npcs.size());
			for (size_t i = 0; i < npcs.size(); ++i)
				npcs[i]->Serialize(saved[i]);

			ctx.Wait(between);

			Time::GameTime = savedAt;
			Time::GameTimeNoPause = savedNoPause;

			for (size_t i = 0; i < npcs.size(); ++i)
			{
				json load = saved[i];

				// A save of before the point was saved: no id of the point, no DoingJob.
				if (oldSave)
				{
					load.erase("taskPointId");
					if (load.contains("taskState")) load["taskState"].erase("DoingJob");
				}

				npcs[i]->Deserialize(load);

				json after;
				npcs[i]->Serialize(after);

				std::string where;
				const bool same = oldSave ? saved[i]["taskState"]["TaskStage"] == after["taskState"]["TaskStage"] && saved[i]["taskState"]["TaskName"] == after["taskState"]["TaskName"]
					: Kit::JsonNear(saved[i]["taskState"], after["taskState"], 1.0e-3, where);
				ctx.Check(same, "%s has its task as it was%s%s", npcs[i]->Name.c_str(), same ? "" : " (differs at ", same ? "" : (where + ")").c_str());
				ctx.Check(saved[i]["DesiredTask"] == after["DesiredTask"], "and wants the same task");
			}
		}

		enum class LoadAt { ChairMoving, ChairEntering, ChairLoop, Smoking, Chatting, WaitingForTurn, ChairLoopOldSave };

		void SaveLoad(Ctx& ctx, LoadAt at)
		{
			if (at == LoadAt::Chatting)
			{
				Chat chat = MakeChat(ctx);
				ctx.Check(ctx.WaitUntil([&] { return BothAct(chat); }, 40.0f), "both chat");
				ctx.Wait(2.0f);

				Reload(ctx, { chat.a, chat.b }, 2.0f);

				ctx.Check(BothAct(chat), "both chat still (%s, %s)", Stage(*chat.a).c_str(), Stage(*chat.b).c_str());
				ctx.Check(ctx.WaitUntil([&] { return Stage(*chat.a) == "done" && Stage(*chat.b) == "done"; }, 40.0f), "and the chat ends");
				return;
			}

			const bool smoke = at == LoadAt::Smoking;
			const char* held = smoke ? "acting" : "loop";

			const glm::vec3 floor = Room(ctx);
			Point(ctx, smoke ? "task_smoke" : "task_chair", "spot", floor, { { "duration", at == LoadAt::Smoking ? "8" : "10" } });

			NpcBase& a = Person(ctx, "a", Away(ctx, floor, 6.0f, 0.0f), "spot");
			NpcBase* b = nullptr;

			if (at == LoadAt::ChairMoving)
				ctx.Wait(1.5f);
			else if (at == LoadAt::ChairEntering)
				ctx.Check(WaitStage(ctx, a, "entering", 20.0f), "a sits down");
			else
				ctx.Check(WaitStage(ctx, a, held, 30.0f), "a has the point");

			b = &Person(ctx, "b", Away(ctx, floor, 5.0f, 150.0f), "spot");

			if (at == LoadAt::WaitingForTurn || at == LoadAt::ChairLoop || at == LoadAt::ChairLoopOldSave)
				ctx.Check(WaitStage(ctx, *b, TaskState::WaitingForTurn, 15.0f), "b waits");
			else
				ctx.Wait(1.0f);

			const std::string stageBefore = Stage(a);
			Reload(ctx, { &a, b }, 2.0f, at == LoadAt::ChairLoopOldSave);

			ctx.Check(a.GetTaskStateRef().TaskName == "spot", "a has the point (%s)", a.GetTaskStateRef().TaskName.c_str());

			if (at == LoadAt::ChairLoop || at == LoadAt::ChairLoopOldSave || at == LoadAt::WaitingForTurn)
			{
				ctx.Check(Stage(a) == "loop" && a.GetTaskStateRef().HasToLockPosition && Flat(a.Position, floor) < 0.3f, "a is still seated in the chair (%s)", Stage(a).c_str());
				ctx.Check(Waits(*b), "and b still waits (%s)", Stage(*b).c_str());
			}

			// Whatever stage it was saved in, a ends up with the point and b never has it at the same time.
			bool overlap = false;
			const bool took = ctx.WaitUntil([&] { overlap |= InTask(a) && InTask(*b); return Stage(*b) == held; }, 70.0f);
			ctx.Check(took, "b gets the point when a is done with it (%s)", Stage(*b).c_str());
			ctx.Check(overlap == false, "never together");
		}

		void SaveLoadChairMoving(Ctx& ctx) { SaveLoad(ctx, LoadAt::ChairMoving); }
		void SaveLoadChairEntering(Ctx& ctx) { SaveLoad(ctx, LoadAt::ChairEntering); }
		void SaveLoadChairLoop(Ctx& ctx) { SaveLoad(ctx, LoadAt::ChairLoop); }
		void SaveLoadSmoking(Ctx& ctx) { SaveLoad(ctx, LoadAt::Smoking); }
		void SaveLoadChatting(Ctx& ctx) { SaveLoad(ctx, LoadAt::Chatting); }
		void SaveLoadWaiting(Ctx& ctx) { SaveLoad(ctx, LoadAt::WaitingForTurn); }
		void SaveLoadOldSave(Ctx& ctx) { SaveLoad(ctx, LoadAt::ChairLoopOldSave); }

		// ── Patrols ──────────────────────────────────────────────────────────────────────────────────────────────

		// Three corners of a loop, 8 m apart, and the task points on them (p0 -> p1 -> p2 -> p0, a second's wait at each).
		void MakeLoop(Ctx& ctx, glm::vec3 floors[3])
		{
			floors[0] = Room(ctx);
			floors[1] = Away(ctx, floors[0], 8.0f, 0.0f);

			bool found = false;
			glm::vec3 third;
			for (const float turn : { 110.0f, -110.0f, 70.0f, -70.0f, 150.0f, -150.0f })
			{
				if (ctx.world.FindClearSpot(floors[1], 8.0f, World::YawDegrees(floors[1] - floors[0]) + turn, 25.0f, third, 2.0f))
				{
					found = true;
					break;
				}
			}
			if (found == false)
				ctx.Abort("no third corner for a patrol");
			floors[2] = FloorOf(third);

			const char* names[3] = { "p0", "p1", "p2" };
			for (int i = 0; i < 3; ++i)
				Kit::SpawnTaskPoint(ctx, names[i], floors[i], names[(i + 1) % 3], 1.0f);
		}

		// The corner of the loop the NPC is within a metre of, -1 when none.
		int CornerOf(const NpcBase& npc, const glm::vec3 floors[3])
		{
			for (int i = 0; i < 3; ++i)
			{
				if (Flat(npc.Position, floors[i]) < 1.0f) return i;
			}
			return -1;
		}

		// Cut in two on the way to the third corner, the patrol goes on to the third corner, not back to the first.
		void PatrolResumesAtTheRightPoint(Ctx& ctx)
		{
			glm::vec3 floors[3];
			MakeLoop(ctx, floors);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floors[0], 0.0f, "p0");

			ctx.Check(ctx.WaitUntil([&] { return guard.GetTaskStateRef().TaskName == "p2"; }, 40.0f), "the guard heads for the third corner");
			ctx.Wait(1.5f);

			const glm::vec3 here = FloorOf(guard.Position);
			MakeNoise(ctx, here, 8.5f, 0.0f, 180.0f);

			ctx.Check(ctx.WaitUntil([&] { return Skill(guard, "investigate"); }, 5.0f), "a noise takes it off the patrol");
			ctx.Check(guard.GetTaskStateRef().TaskName == "p2", "it keeps the corner it was heading for (%s)", guard.GetTaskStateRef().TaskName.c_str());
			ctx.Check(ctx.WaitUntil([&] { return Skill(guard, "routine"); }, 60.0f), "and when it is done it is on its routine again");

			int first = -1;
			ctx.WaitUntil([&] { const int corner = CornerOf(guard, floors); if (corner == 0 || corner == 2) first = corner; return first >= 0; }, 60.0f);
			ctx.Check(first == 2, "the first corner it gets to is the third, the one it was going to (%d)", first);
		}

		// Three laps of the loop take the same time each.
		void PatrolThreeLaps(Ctx& ctx)
		{
			glm::vec3 floors[3];
			MakeLoop(ctx, floors);
			const float length = Flat(floors[0], floors[1]) + Flat(floors[1], floors[2]) + Flat(floors[2], floors[0]);

			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floors[0], 0.0f, "p0");
			const float walk = guard.GetProfile().walkSpeed;

			std::vector<double> starts;
			int last = -1;
			const double limit = ctx.Now() + 4.0 * (length / walk + 3.0) * 1.8 + 20.0;

			while (starts.size() < 4 && ctx.Now() < limit)
			{
				ctx.Step();
				const int corner = CornerOf(guard, floors);
				if (corner == 0 && last != 0) starts.push_back(ctx.Now());
				if (corner >= 0) last = corner;
			}

			ctx.Check(starts.size() == 4, "the guard comes back to the start four times, three laps (%d)", static_cast<int>(starts.size()));
			if (starts.size() < 4) return;

			double shortest = 1.0e9, longest = 0.0;
			for (size_t i = 1; i < starts.size(); ++i)
			{
				const double lap = starts[i] - starts[i - 1];
				shortest = std::min(shortest, lap);
				longest = std::max(longest, lap);
				ctx.Metric("lap_" + std::to_string(i) + "_seconds", lap);
			}

			ctx.Check(longest - shortest <= 1.5, "the laps take the same time (%.1f to %.1f s)", shortest, longest);
			ctx.Check(longest <= (length / walk + 3.0) * 1.5 + 3.0, "and about what the pace says (%.1f s for %.0f m and three waits)", longest, length);
		}

		// Points without a wait: the NPC goes on to the next one at once, also from a point it already stands on.
		void PatrolWithoutWaits(Ctx& ctx)
		{
			const glm::vec3 floor = Room(ctx);
			const glm::vec3 far = Away(ctx, floor, 6.0f, 0.0f);

			Kit::SpawnTaskPoint(ctx, "near_point", floor, "far_point", 0.0f);
			Kit::SpawnTaskPoint(ctx, "far_point", far, "near_point", 0.0f);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f, "near_point");

			for (int lap = 1; lap <= 2; ++lap)
			{
				ctx.Check(ctx.WaitUntil([&] { return Flat(guard.Position, far) < 1.0f; }, 15.0f), "lap %d: it walks to the far point (%.1f m away, %s)", lap, Flat(guard.Position, far), Stage(guard).c_str());
				ctx.Check(ctx.WaitUntil([&] { return Flat(guard.Position, floor) < 1.0f; }, 15.0f), "lap %d: and back (%.1f m away, %s)", lap, Flat(guard.Position, floor), Stage(guard).c_str());
			}
		}

		// A chain that ends at a target that is not there, or at itself: the NPC stays at the last point and goes back to it after an interruption.
		void ChainEnd(Ctx& ctx, const char* target)
		{
			const glm::vec3 floor = Room(ctx);
			const glm::vec3 last = Away(ctx, floor, 6.0f, 0.0f);

			Kit::SpawnTaskPoint(ctx, "first", floor, "last", 1.0f);
			if (ctx.world.SpawnEntity("nav_point", "last", last + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, { { "waitTime", "1" }, { "target", std::string(target) == "self" ? "last" : target } }) == nullptr)
				ctx.Abort("could not spawn the last point");

			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f, "first");

			ctx.Check(ctx.WaitUntil([&] { return Flat(guard.Position, last) < 1.0f && Stage(guard) == "done"; }, 40.0f), "the guard walks the chain to its end (%s)", Stage(guard).c_str());
			ctx.Check(ctx.HoldsFor([&] { return Stage(guard) == "done" && Flat(guard.Position, last) < 1.0f; }, 10.0f), "and stays there");
			ctx.Check(guard.GetTaskStateRef().TaskName == "last", "its task is the last point (%s)", guard.GetTaskStateRef().TaskName.c_str());

			MakeNoise(ctx, last, 8.5f, 90.0f, 180.0f);
			ctx.Check(ctx.WaitUntil([&] { return Skill(guard, "investigate"); }, 5.0f), "a noise takes it away");
			ctx.Check(ctx.WaitUntil([&] { return Skill(guard, "routine") && Flat(guard.Position, last) < 1.0f; }, 70.0f), "and it goes back to the last point");
		}

		void ChainEndMissingTarget(Ctx& ctx) { ChainEnd(ctx, "nowhere"); }
		void ChainEndSelfTarget(Ctx& ctx) { ChainEnd(ctx, "self"); }

		// ── The weapon ───────────────────────────────────────────────────────────────────────────────────────────

		// An armed NPC that is Wary does not smoke: it holds its weapon, goes to the point and waits there, and smokes once it is calm again.
		void WaryDoesNotSmoke(Ctx& ctx)
		{
			const NpcAlertTuning& alert = NpcPerceptionTuning::Get().alert;

			const glm::vec3 floor = Room(ctx);
			Point(ctx, "task_smoke", "smoke", floor, { { "duration", "10" } });
			NpcBase& guard = Person(ctx, "guard", floor, "smoke", "npc_guard");

			ctx.Check(WaitStage(ctx, guard, "acting", 20.0f), "the calm guard smokes");

			MakeNoise(ctx, floor, 8.5f, 90.0f, 180.0f);
			ctx.Check(ctx.WaitUntil([&] { return Skill(guard, "investigate"); }, 5.0f), "a noise takes it away");
			ctx.Check(ctx.WaitUntil([&] { return Skill(guard, "routine") && Flat(guard.Position, floor) < 1.0f; }, 70.0f), "and it is back at the smoking place");
			ctx.Check(guard.GetMind().alert >= NpcAlert::Wary, "wary (%s)", NpcAlertName(guard.GetMind().alert));

			bool smoked = false, weaponAway = false;
			const double wariness = Time::GameTime;
			const double limit = ctx.Now() + alert.wearyToCalm + 20.0;

			while (guard.GetMind().alert >= NpcAlert::Wary && ctx.Now() < limit)
			{
				ctx.Step();
				smoked |= Stage(guard) == "acting" && guard.GetMind().alert >= NpcAlert::Wary;
				weaponAway |= guard.GetMind().alert >= NpcAlert::Wary && (guard.GetBody().Weapon() != NpcWeaponState::Held || guard.GetTaskStateRef().AllowWeapon == false);
			}

			ctx.Check(smoked == false, "it does not smoke while wary");
			ctx.Check(weaponAway == false, "and its weapon is in its hand, not put away (%.0f s wary)", Time::GameTime - wariness);

			ctx.Check(ctx.WaitUntil([&] { return Stage(guard) == "acting"; }, alert.wearyToCalm + 20.0f), "calm again, it smokes");
		}
	}

	void RegisterTaskScenarios()
	{
		Scenario scenario;
		scenario.tier = "tasks";
		scenario.timeLimit = 400.0f;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "tasks_release_chair_death", ReleaseChairDeath },
			{ "tasks_release_chair_despawn", ReleaseChairDespawn },
			{ "tasks_release_smoke_knockout", ReleaseSmokeKnockout },
			{ "tasks_release_smoke_despawn", ReleaseSmokeDespawn },
			{ "tasks_glance_keeps_sitting", GlanceKeepsSitting },
			{ "tasks_curious_stands_first", CuriousStandsFirst },
			{ "tasks_urgent_hit_cuts", UrgentHitCuts },
			{ "tasks_urgent_combat_close_cuts", UrgentCombatCloseCuts },
			{ "tasks_chat_goes_on", ChatGoesOn },
			{ "tasks_chat_partner_despawned", ChatPartnerDespawned },
			{ "tasks_chat_partner_killed", ChatPartnerKilled },
			{ "tasks_chat_partner_interrupted_resumes", ChatPartnerInterruptedResumes },
			{ "tasks_chat_partner_never_comes", ChatPartnerNeverComes },
			{ "tasks_chat_partner_missing", ChatPartnerMissing },
			{ "tasks_chat_partner_dead_beforehand", ChatPartnerDeadBeforehand },
			{ "tasks_waits_near_and_faces", WaitsNearAndFaces },
			{ "tasks_wait_timeout_moves_on", WaitTimeoutMovesOn },
			{ "tasks_three_npcs_one_chair", ThreeOneChair },
			{ "tasks_save_load_chair_moving", SaveLoadChairMoving },
			{ "tasks_save_load_chair_entering", SaveLoadChairEntering },
			{ "tasks_save_load_chair_loop", SaveLoadChairLoop },
			{ "tasks_save_load_smoking", SaveLoadSmoking },
			{ "tasks_save_load_chatting", SaveLoadChatting },
			{ "tasks_save_load_waiting_for_turn", SaveLoadWaiting },
			{ "tasks_save_load_old_save", SaveLoadOldSave },
			{ "tasks_patrol_resumes_at_the_right_point", PatrolResumesAtTheRightPoint },
			{ "tasks_patrol_three_laps", PatrolThreeLaps },
			{ "tasks_patrol_without_waits", PatrolWithoutWaits },
			{ "tasks_chain_end_missing_target", ChainEndMissingTarget },
			{ "tasks_chain_end_self_target", ChainEndSelfTarget },
			{ "tasks_wary_does_not_smoke", WaryDoesNotSmoke }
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
