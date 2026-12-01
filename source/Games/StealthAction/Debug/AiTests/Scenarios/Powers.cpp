// Tier "powers": M6 of NPC_AI_DESIGN.md (Phase J, §16). Who somebody is (the face the player wears, an acquaintance greeting it,
// a possessed body), what the player's powers are to the NPCs that see them (fear, a crime on the name of the face, rumours), the
// hunters (an aura, a ward, no fear) and the dogs (a nose). The powers themselves are the director's verb (NpcDirector::UsePower): the
// scenarios call it as the player's code will, and what is measured is what the NPCs make of it.
//
// Every number a check compares against comes from GameData/ai/*.json. The map has no zones of its own: each scenario builds the ones
// it needs, and the place is empty of the map's own NPCs.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/AreaZone.h"
#include "../../../Entities/Player/Player.hpp"

#include <string>

namespace AiTest
{
	namespace
	{
		using Kit::BarkTime;
		using Kit::FightsOver;
		using Kit::FloorOf;
		using Kit::Flat;

		const NpcFactionTable& Table() { return NpcFactionTable::Get(); }
		const NpcPerceptionTuning& Tuning() { return NpcPerceptionTuning::Get(); }

		float Yaw(const glm::vec3& from, const glm::vec3& to)
		{
			return World::YawDegrees(glm::vec3(to.x - from.x, 0.0f, to.z - from.z));
		}

		// ── The stage ────────────────────────────────────────────────────────────────────────────────────────────────

		// A watcher on its post that looks at a place across open ground, and somebody else out of its sight whose face the player may take.
		struct Stage
		{
			glm::vec3 floor{};       // the watcher's post
			glm::vec3 spot{};        // the floor of the place where the player stands, `distance` from the post, in view of it
			Npc* watcher = nullptr;
			Npc* bob = nullptr;
		};

		// `keys` are the map keys of the watcher; `bobKeys` those of Bob (a citizen of the town), "" for no Bob. The ground is a public zone.
		Stage MakeStage(Ctx& ctx, const char* profile, float distance, std::map<std::string, std::string> keys = {}, bool withBob = true,
			std::map<std::string, std::string> bobKeys = {})
		{
			Stage stage;
			stage.floor = Kit::CleanRoom(ctx);
			ctx.puppet.GetPlayer()->Teleport(stage.floor + Kit::FarAway);
			ctx.puppet.SetLoadout(Loadout::Unarmed);

			if (ctx.world.SpawnZone("", stage.floor, glm::vec3(120.0f, 12.0f, 120.0f), "public") == nullptr)
				ctx.Abort("could not spawn the ground zone");

			bool found = false;
			for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(stage.floor, distance, yaw, 10.0f, spot, 1.0f) == false) continue;
				stage.spot = FloorOf(spot);
				found = true;
			}
			if (found == false)
				ctx.Abort("no open ground %.0f m from the post with a view", distance);

			keys["profile"] = profile;
			stage.watcher = ctx.world.SpawnNpc("npc", "watcher", stage.floor + Kit::CentreOffset, Yaw(stage.floor, stage.spot), keys);
			if (stage.watcher == nullptr)
				ctx.Abort("could not spawn the watcher");

			if (withBob)
			{
				glm::vec3 hidden;
				if (ctx.world.FindHiddenSpot(stage.floor + glm::vec3(0.0f, 1.6f, 0.0f), 10.0f, 30.0f, hidden) == false)
					ctx.Abort("no place out of the watcher's sight for Bob");

				bobKeys["profile"] = "civilian";
				stage.bob = ctx.world.SpawnNpc("npc", "bob", hidden + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, bobKeys);
				if (stage.bob == nullptr)
					ctx.Abort("could not spawn Bob");
			}

			ctx.Wait(2.0f);
			return stage;
		}

		void Step(Ctx& ctx, const Stage& stage, Posture posture = Posture::Still)
		{
			ctx.puppet.TeleportTo(stage.spot);
			ctx.puppet.Hold(posture);
		}

		void TakeFace(Ctx& ctx, const Stage& stage)
		{
			// Out of everybody's sight: nobody sees it done.
			if (NpcDirector::Get()->UsePower(NpcPower::Likeness, ctx.puppet.Id(), stage.spot, stage.bob->Id) == false)
				ctx.Abort("the likeness could not be taken");
		}

		float Meter(Ctx& ctx, const Npc& npc, const std::string& subject)
		{
			for (const Npc::HudMeter& meter : npc.GetHudMeters())
			{
				if (meter.subject == subject) return meter.value;
			}
			return 0.0f;
		}

		bool Knows(const Npc& npc, const std::string& id, const char* detail)
		{
			const NpcRecord* record = npc.GetMind().memory.Find(id, NpcRecordKind::Identity);
			return record != nullptr && record->detail == detail;
		}

		float StandingOf(const std::string& id, const char* faction)
		{
			return NpcDirector::Get()->Reputation(id, faction);
		}

		// ── The face (16.1, 16.2) ────────────────────────────────────────────────────────────────────────────────────

		// A stranger is stopped where only the house's own people may go; the same stranger wearing a face that may be there is not.
		void RestrictedStage(Ctx& ctx, Stage& stage, bool face, std::map<std::string, std::string> keys = {})
		{
			stage = MakeStage(ctx, "guard", 9.0f, keys, true);
			if (ctx.world.SpawnZone("house", stage.spot, glm::vec3(8.0f, 4.0f, 8.0f), "restricted", "", "bob") == nullptr)
				ctx.Abort("could not spawn the zone");
			if (face)
				TakeFace(ctx, stage);

			Step(ctx, stage);
		}

		void FaceOpensTheDoor(Ctx& ctx)
		{
			Stage stage;
			RestrictedStage(ctx, stage, true);

			ctx.Check(ctx.HoldsFor([&] { return FightsOver(ctx.puppet.Id()) == false && Kit::BarkTime("confront_warn") < 0.0; }, 25.0f),
				"a guard lets a stranger in a house where Bob's face may go, when he wears it");
			ctx.Check(Meter(ctx, *stage.watcher, ctx.puppet.Id()) <= Tuning().meter.suspect, "its meter stays below the question (%.2f)", Meter(ctx, *stage.watcher, ctx.puppet.Id()));
			ctx.Check(StandingOf(ctx.puppet.Id(), "watch") == 0.0f && StandingOf(stage.bob->Id, "watch") == 0.0f, "and nobody has a mark against any name");
		}

		void FaceIsNoStrangerControl(Ctx& ctx)
		{
			Stage stage;
			RestrictedStage(ctx, stage, false);

			ctx.Check(ctx.WaitUntil([&] { return BarkTime("confront_warn", stage.watcher->Id) >= 0.0; }, 20.0f), "the same stranger with his own face is warned off the house");
		}

		// ── Acquaintances (16.3) ─────────────────────────────────────────────────────────────────────────────────────

		void AcquaintanceGreets(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 4.0f, { { "squad", "crew" } }, true, { { "squad", "crew" } });
			TakeFace(ctx, stage);
			Step(ctx, stage);

			ctx.Check(ctx.WaitUntil([&] { return BarkTime("greet", stage.watcher->Id) >= 0.0; }, 10.0f), "a colleague of Bob's greets him when he comes near");
			ctx.Check(ctx.HoldsFor([&] { return Knows(*stage.watcher, stage.bob->Id, "blown") == false && FightsOver(ctx.puppet.Id()) == false; }, 25.0f),
				"he stands and answers: nothing is wrong");
			ctx.Check(BarkTime("greet_check", stage.watcher->Id) < 0.0, "so it does not ask who he is");
		}

		void AcquaintanceAsksThenCompromises(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 5.0f, { { "squad", "crew" } }, true, { { "squad", "crew" } });
			TakeFace(ctx, stage);
			Step(ctx, stage);
			ctx.puppet.MoveTo(stage.spot + glm::vec3(2.0f, 0.0f, 0.0f), Posture::Run);

			// Bob does not run about with a sword out in a calm house.
			bool toggle = false;
			const bool asked = ctx.WaitUntil([&]
			{
				if (ctx.puppet.Arrived())
				{
					toggle = !toggle;
					ctx.puppet.MoveTo(stage.spot + glm::vec3(toggle ? -2.0f : 2.0f, 0.0f, 0.0f), Posture::Run);
				}
				return BarkTime("greet_check", stage.watcher->Id) >= 0.0;
			}, 60.0f);
			ctx.Check(asked, "a colleague that sees Bob run in a calm place asks what is the matter");
			ctx.Metric("seconds_to_question", Time::GameTime - BarkTime("greet", stage.watcher->Id));

			const bool blown = ctx.WaitUntil([&]
			{
				if (ctx.puppet.Arrived())
				{
					toggle = !toggle;
					ctx.puppet.MoveTo(stage.spot + glm::vec3(toggle ? -2.0f : 2.0f, 0.0f, 0.0f), Posture::Run);
				}
				return Knows(*stage.watcher, stage.bob->Id, "blown");
			}, 60.0f);
			ctx.Check(blown, "and when the answer is more of the same, the face is false for it");
			ctx.Check(ctx.WaitUntil([&] { return FightsOver(ctx.puppet.Id()); }, 10.0f), "he is a hostile, and it fights him");
		}

		// ── Possession (16.5) ────────────────────────────────────────────────────────────────────────────────────────

		Npc& SpawnHost(Ctx& ctx, const Stage& stage)
		{
			glm::vec3 near;
			if (ctx.world.FindClearSpot(stage.spot, 2.5f, Yaw(stage.spot, stage.floor) + 90.0f, 60.0f, near, 1.0f) == false)
				ctx.Abort("no place next to the player for a host");

			Npc* host = ctx.world.SpawnNpc("npc", "host", near + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, { { "profile", "civilian" }, { "faction", "watch" } });
			if (host == nullptr)
				ctx.Abort("could not spawn the host");
			return *host;
		}

		void PossessionSeen(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 8.0f, {}, false);
			Npc& host = SpawnHost(ctx, stage);
			ctx.Wait(1.0f);
			Step(ctx, stage);
			ctx.Wait(1.0f);

			ctx.Check(NpcDirector::Get()->UsePower(NpcPower::Possession, ctx.puppet.Id(), host.Position, host.Id), "the power works on a guest of the house");
			ctx.Check(host.IsPossessed() && host.CanAct() == false, "the host is off: it does not act");

			ctx.Check(ctx.WaitUntil([&] { return Knows(*stage.watcher, host.Id, "possessed"); }, 3.0f), "the watcher knows the body is not its own");
			ctx.Check(BarkTime("possession_seen", stage.watcher->Id) >= 0.0, "and says so");
			ctx.Check(FightsOver(host.Id) || stage.watcher->GetMind().IsHostile(host.Id), "the host is a hostile for it, and the player too: %s", FightsOver(ctx.puppet.Id()) ? "fights" : "not yet");
			ctx.Check(ctx.WaitUntil([&] { return FightsOver(ctx.puppet.Id()); }, 5.0f), "it fights the one who did it");

			const float rep = Table().crimes.at("powerUse").reputation;
			ctx.Check(StandingOf(ctx.puppet.Id(), "watch") <= rep + 0.01f, "the watch holds it against him (%.0f, the data says %.0f)", StandingOf(ctx.puppet.Id(), "watch"), rep);
		}

		void ReleaseForgivesTheHost(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 8.0f, {}, false);
			Npc& host = SpawnHost(ctx, stage);
			ctx.Wait(1.0f);
			Step(ctx, stage);
			ctx.Wait(1.0f);

			NpcDirector::Get()->UsePower(NpcPower::Possession, ctx.puppet.Id(), host.Position, host.Id);
			ctx.Wait(2.0f);
			ctx.Check(Knows(*stage.watcher, host.Id, "possessed"), "the watcher took it for a possessed body");

			NpcDirector::Get()->UsePower(NpcPower::Release, ctx.puppet.Id(), host.Position, host.Id);
			ctx.Check(host.IsPossessed() == false, "the host is free");
			ctx.Check(host.IsOff(), "and still off for a moment (disoriented)");
			ctx.Wait(Tuning().powers.disoriented + 2.0f);
			ctx.Check(host.CanAct(), "it acts again after %.0f s", Tuning().powers.disoriented);

			ctx.Check(Knows(*stage.watcher, host.Id, "possessed") == false && stage.watcher->GetMind().IsHostile(host.Id) == false, "the watcher knows it was a victim: the host is no hostile for it");
			ctx.Check(FightsOver(host.Id) == false, "nobody fights the host");
		}

		void PossessedHostIsOff(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 8.0f, {}, false);
			Npc& host = SpawnHost(ctx, stage);
			ctx.Wait(1.0f);

			ctx.Check(NpcDirector::Get()->UsePower(NpcPower::Possession, ctx.puppet.Id(), host.Position, host.Id), "possession of a host out of sight");
			ctx.Check(host.IsPossessed() && host.IsOff() && host.CanAct() == false, "it is off");
			ctx.Check(ctx.HoldsFor([&] { return host.CanAct() == false; }, Tuning().powers.disoriented + 4.0f), "and stays off as long as it is possessed");

			NpcDirector::Get()->UsePower(NpcPower::Release, ctx.puppet.Id(), host.Position, host.Id);
			ctx.Wait(Tuning().powers.disoriented + 2.0f);
			ctx.Check(host.CanAct(), "released, it is itself again");
			ctx.Check(stage.watcher->GetMind().memory.Find(host.Id, NpcRecordKind::Identity) == nullptr, "and nobody saw any of it");
		}

		void MesmerizeHoldsThenFrees(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 8.0f, {}, false);
			Npc& host = SpawnHost(ctx, stage);
			ctx.Wait(1.0f);

			ctx.Check(NpcDirector::Get()->UsePower(NpcPower::Mesmerize, ctx.puppet.Id(), host.Position, host.Id), "mesmerizing works on a guest");
			ctx.Check(host.IsOff() && host.IsPossessed() == false, "it stands off");
			ctx.Wait(Tuning().powers.mesmerize - 1.0f);
			ctx.Check(host.IsOff(), "for %.0f s", Tuning().powers.mesmerize);
			ctx.Wait(3.0f);
			ctx.Check(host.CanAct(), "then it is free");
		}

		// ── What a power is to the one who sees it (16.5, 16.6) ──────────────────────────────────────────────────────

		void PowerOnTheNameOfTheFace(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "guard", 8.0f);
			TakeFace(ctx, stage);
			Step(ctx, stage);
			ctx.Wait(1.0f);

			NpcDirector::Get()->UsePower(NpcPower::Mist, ctx.puppet.Id(), stage.spot, "");
			ctx.Wait(2.0f);

			const float rep = Table().crimes.at("powerUse").reputation;
			ctx.Check(StandingOf(stage.bob->Id, "watch") <= rep + 0.01f, "the crime is held against Bob (%.0f, the data says %.0f)", StandingOf(stage.bob->Id, "watch"), rep);
			ctx.Check(StandingOf(ctx.puppet.Id(), "watch") == 0.0f, "not against the player's own name (%.0f)", StandingOf(ctx.puppet.Id(), "watch"));
			ctx.Check(ctx.WaitUntil([&] { return FightsOver(ctx.puppet.Id()); }, 5.0f), "but it is him that the watcher fights");
		}

		void IgnorantWitnessFearsAndRumourSpreads(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "civilian", 7.0f, {}, false);
			stage.watcher->TestMind().fear = 0.0f;
			Step(ctx, stage);
			ctx.Wait(1.0f);

			const NpcPowerTuning& powers = Tuning().powers;
			ctx.Check(NpcDirector::LoreOf("citizen") == NpcLore::Ignorant, "nobody of the town has heard of such things");

			NpcDirector::Get()->UsePower(NpcPower::Mist, ctx.puppet.Id(), stage.spot, "");
			ctx.Wait(0.5f);
			ctx.Metric("fear_ignorant", stage.watcher->GetMind().fear);
			ctx.Check(stage.watcher->GetMind().fear >= powers.fearIgnorant - 0.02f, "an ignorant witness is afraid (%.2f, the data says %.2f)", stage.watcher->GetMind().fear, powers.fearIgnorant);
			ctx.Check(BarkTime("unnatural", stage.watcher->Id) >= 0.0 && BarkTime("vampire", stage.watcher->Id) < 0.0, "it cries out about something unnatural, not about a vampire");

			// Once the town has had enough of them it knows what they are.
			const NpcCrimeTuning& crime = Table().crimes.at("powerUse");
			for (int i = 0; i < powers.rumourAfter; ++i)
			{
				ctx.Wait(crime.cooldown + 2.0f);
				NpcDirector::Get()->UsePower(NpcPower::Mist, ctx.puppet.Id(), stage.spot, "");
				ctx.Wait(1.0f);
			}
			ctx.Check(NpcDirector::LoreOf("citizen") == NpcLore::Rumoured, "after %d reports the town has a rumour", powers.rumourAfter);

			stage.watcher->TestMind().fear = 0.0f;
			ctx.Wait(crime.cooldown + 2.0f);
			NpcDirector::Get()->UsePower(NpcPower::Mist, ctx.puppet.Id(), stage.spot, "");
			ctx.Wait(0.5f);
			ctx.Check(BarkTime("vampire", stage.watcher->Id) >= 0.0, "and a witness then calls it by its name");
			ctx.Check(stage.watcher->GetMind().fear < powers.fearIgnorant, "with less fear (%.2f) than one that does not know what it saw", stage.watcher->GetMind().fear);
		}

		// ── Hunters (16.6) ───────────────────────────────────────────────────────────────────────────────────────────

		void HunterKnowsAtOnce(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "hunter", 8.0f, {}, false);
			Step(ctx, stage);
			ctx.Wait(1.0f);

			ctx.Check(NpcDirector::LoreOf("hunter") == NpcLore::Knows, "a hunter knows what vampires are");
			NpcDirector::Get()->UsePower(NpcPower::Mist, ctx.puppet.Id(), stage.spot, "");
			ctx.Check(ctx.WaitUntil([&] { return FightsOver(ctx.puppet.Id()); }, 3.0f), "it fights him at once");
			ctx.Check(BarkTime("vampire", stage.watcher->Id) >= 0.0, "and says what he is");
			ctx.Check(ctx.HoldsFor([&] { return std::string(stage.watcher->CurrentSkillId()) != "flee" && std::string(stage.watcher->CurrentSkillId()) != "surrender"; }, 20.0f),
				"it does not run from him (fearless)");
		}

		void HunterAuraRevealsTheFace(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "hunter", 4.0f);
			TakeFace(ctx, stage);
			Step(ctx, stage);

			const NpcProfile& profile = stage.watcher->GetProfile();
			ctx.Check(Flat(stage.floor, stage.spot) < profile.aura, "he stands within its aura (%.1f of %.1f m)", Flat(stage.floor, stage.spot), profile.aura);
			ctx.Check(ctx.WaitUntil([&] { return FightsOver(ctx.puppet.Id()); }, 10.0f), "the hunter fights him whatever face he wears");
			ctx.Check(Knows(*stage.watcher, stage.bob->Id, "blown"), "and knows the face is false");
		}

		void HunterAuraHasARange(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "hunter", 4.0f);
			const float aura = stage.watcher->GetProfile().aura;
			TakeFace(ctx, stage);

			glm::vec3 far;
			if (ctx.world.FindClearSpot(stage.floor, aura + 5.0f, Yaw(stage.floor, stage.spot), 60.0f, far, 1.5f) == false)
				ctx.Abort("no open ground %.0f m from the post", aura + 5.0f);
			ctx.puppet.TeleportTo(FloorOf(far));
			ctx.puppet.Hold(Posture::Still);

			ctx.Check(ctx.HoldsFor([&] { return FightsOver(ctx.puppet.Id()) == false && Knows(*stage.watcher, stage.bob->Id, "blown") == false; }, 20.0f),
				"beyond its aura (%.0f m) the same face passes", aura);
		}

		void HunterWardAndHolyWater(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "hunter", 10.0f, {}, false);
			Npc& guest = SpawnHost(ctx, stage);
			ctx.Wait(1.0f);

			const NpcProfile& profile = stage.watcher->GetProfile();
			NpcDirector& director = *NpcDirector::Get();

			ctx.Check(director.UsePower(NpcPower::Possession, ctx.puppet.Id(), guest.Position, guest.Id), "a power works where the hunter is far (%.0f m)", Flat(stage.floor, guest.Position));
			director.UsePower(NpcPower::Release, ctx.puppet.Id(), guest.Position, guest.Id);
			ctx.Wait(Tuning().powers.disoriented + 1.0f);

			const glm::vec3 insideWard = stage.floor + glm::vec3(profile.ward * 0.5f, 0.0f, 0.0f);
			ctx.Check(director.UsePower(NpcPower::Possession, ctx.puppet.Id(), insideWard, guest.Id) == false && guest.IsPossessed() == false,
				"and fails inside its ward (%.1f m)", profile.ward);

			ctx.Check(director.UsePower(NpcPower::Possession, ctx.puppet.Id(), guest.Position, stage.watcher->Id) == false && stage.watcher->IsPossessed() == false,
				"a hunter with holy water cannot be entered at all");
		}

		// ── Dogs (5.3) ───────────────────────────────────────────────────────────────────────────────────────────────

		void DogSmellsThroughTheFace(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "dog", 6.0f);
			Npc* guard = ctx.world.SpawnNpc("npc", "guard", stage.floor + glm::vec3(1.0f, 0.0f, 0.0f) + Kit::CentreOffset, Yaw(stage.floor, stage.spot), { { "profile", "guard" } });
			if (guard == nullptr)
				ctx.Abort("could not spawn the guard");
			TakeFace(ctx, stage);
			Step(ctx, stage);

			ctx.Check(Flat(stage.floor, stage.spot) < stage.watcher->GetProfile().smell, "he stands within its nose (%.1f of %.1f m)", Flat(stage.floor, stage.spot), stage.watcher->GetProfile().smell);
			ctx.Check(ctx.WaitUntil([&] { return Knows(*stage.watcher, stage.bob->Id, "blown"); }, 8.0f), "the dog knows the face is false");
			ctx.Check(ctx.WaitUntil([&] { return Knows(*guard, stage.bob->Id, "blown"); }, 15.0f), "and the guard at its side has been told");
			ctx.Check(ctx.WaitUntil([&] { return FightsOver(ctx.puppet.Id()); }, 10.0f), "and it is a fight");
		}

		// The nose follows the real path: a hostile that left its range and its sight is followed along what it left on the ground, up to where it
		// hides, and the dog bites when it is there.
		void DogFollowsTheTrail(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "dog", 6.0f);
			TakeFace(ctx, stage);
			Step(ctx, stage);

			ctx.Check(ctx.WaitUntil([&] { return Knows(*stage.watcher, stage.bob->Id, "blown"); }, 8.0f), "the dog knows the face is false");

			glm::vec3 away;
			if (ctx.world.FindHiddenSpot(stage.floor + glm::vec3(0.0f, 1.6f, 0.0f), 18.0f, 40.0f, away) == false)
				ctx.Abort("no hiding place 18 to 40 m from the dog");

			const double left = ctx.Now();
			const float healthBefore = ctx.puppet.DamageTaken();
			ctx.puppet.MoveTo(away, Posture::Run);

			bool smelled = false;
			double bitAt = -1.0;
			const bool arrived = ctx.WaitUntil([&]
			{
				const NpcRecord* record = stage.watcher->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
				smelled |= record != nullptr && record->source == NpcRecordSource::Smelled;

				// He faces what comes at him (a bite is never started behind his back, as no blow of a blade is).
				ctx.puppet.GetPlayer()->cameraRotation.y = World::YawDegrees(stage.watcher->Position - ctx.puppet.Position());

				if (bitAt < 0.0 && ctx.puppet.DamageTaken() > healthBefore)
					bitAt = ctx.Now();
				return ctx.puppet.Arrived() && bitAt >= 0.0;
			}, 60.0f);

			ctx.Metric("seconds_to_bite", bitAt - left);
			ctx.Check(smelled, "it learned where he went from what he left on the ground");
			ctx.Check(arrived, "it follows the trail to where he hides and bites him (%.1f s after he left)", bitAt - left);
		}

		void DogIsFooledWithoutAFaceToSmell(Ctx& ctx)
		{
			Stage stage = MakeStage(ctx, "dog", 6.0f, {}, false);
			Step(ctx, stage);

			ctx.Check(ctx.HoldsFor([&] { return FightsOver(ctx.puppet.Id()) == false; }, 20.0f), "an ordinary stranger in a public place is nothing to a dog");
		}
	}

	void RegisterPowerScenarios()
	{
		Scenario scenario;
		scenario.tier = "powers";
		scenario.timeLimit = 240.0f;
		scenario.watchKnowledge = true;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "powers_face_opens_the_door", FaceOpensTheDoor },
			{ "powers_face_control_stranger_warned", FaceIsNoStrangerControl },
			{ "powers_acquaintance_greets", AcquaintanceGreets },
			{ "powers_acquaintance_asks_then_compromises", AcquaintanceAsksThenCompromises },
			{ "powers_possession_seen", PossessionSeen },
			{ "powers_release_forgives_host", ReleaseForgivesTheHost },
			{ "powers_possessed_host_is_off", PossessedHostIsOff },
			{ "powers_mesmerize_holds_then_frees", MesmerizeHoldsThenFrees },
			{ "powers_crime_on_the_name_of_the_face", PowerOnTheNameOfTheFace },
			{ "powers_ignorant_fear_then_rumour", IgnorantWitnessFearsAndRumourSpreads },
			{ "powers_hunter_knows_at_once", HunterKnowsAtOnce },
			{ "powers_hunter_aura_reveals_face", HunterAuraRevealsTheFace },
			{ "powers_hunter_aura_has_a_range", HunterAuraHasARange },
			{ "powers_hunter_ward_and_holy_water", HunterWardAndHolyWater },
			{ "powers_dog_smells_through_face", DogSmellsThroughTheFace },
			{ "powers_dog_follows_the_trail", DogFollowsTheTrail },
			{ "powers_dog_ignores_plain_stranger", DogIsFooledWithoutAFaceToSmell }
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
