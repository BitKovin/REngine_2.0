// Tier "combat": ranged combat of the new `npc` guards (NPC_AI_DESIGN.md §17). A squad that sees an armed player fights him:
// who may aim to hit (tokens), when they shoot, what they do when he hides, closes in, flies off or leaves. The fairness rules
// of §17.5 are checked by what the guards counted themselves (NpcFightStats) and by what the player took.
//
// The walkthroughs of §22: case 3 is `combat_target_hides` (suppression at the last place seen, the holders at the chokes,
// the others on the move, no knowledge without perception), case 8 is `combat_close_in` plus `combat_hit_chance` (aim tell,
// a running target is harder to hit, the nearest backs off and shoves). Phase E adds the pain ladder, blades, morale, blasts, dodges,
// targets out of reach, the gunfire of friends and a squad at a doorway.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/AlarmPoint.h"
#include "../../../Entities/Npc/Brain/SkillFight.h"
#include "../../../Entities/Player/Player.hpp"
#include "../../../Entities/Player/Weapons/Projectiles/ThrownProjectileBase.h"

#include <Physics.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace AiTest
{
	namespace
	{
		using Kit::FloorOf;
		using Kit::Ring;

		// ── The squad ────────────────────────────────────────────────────────────────────────────────────────────────

		struct Pack
		{
			std::vector<Npc*> guards;
			std::vector<glm::vec3> floors;   // where each stands (its post)
			glm::vec3 floor{};               // where the player stands to start the fight
		};

		// `profiles` names the role of each guard in turn; the ones it does not name are plain guards.
		void Place(Ctx& ctx, Pack& pack, const std::vector<glm::vec3>& floors, const std::vector<const char*>& profiles = {})
		{
			for (size_t i = 0; i < floors.size(); ++i)
			{
				const std::string post = "post_" + std::to_string(i);
				Kit::SpawnTaskPoint(ctx, post.c_str(), floors[i]);
				const std::string name = "gunman_" + std::to_string(i);
				pack.guards.push_back(&Kit::SpawnGuard(ctx, name.c_str(), floors[i], World::YawDegrees(pack.floor - floors[i]), post, i < profiles.size() ? profiles[i] : "guard"));
				pack.floors.push_back(floors[i]);
			}
		}

		// `count` guards round the spot the player starts on, each with a view of it and its own post, facing it.
		Pack Surround(Ctx& ctx, int count, const std::vector<float>& distances = { 12.0f, 10.0f, 8.0f }, const std::vector<const char*>& profiles = {})
		{
			Pack pack;
			pack.floor = Kit::CleanRoom(ctx);

			std::vector<glm::vec3> floors;
			bool found = false;
			for (float distance : distances)
			{
				for (float first : { 0.0f, 40.0f, 80.0f })
				{
					found = Ring(ctx, pack.floor, count, distance, first, floors);
					if (found) break;
				}
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground with a view for %d guards round the player's start", count);

			Place(ctx, pack, floors, profiles);
			ctx.Wait(3.0f); // let them settle on their posts
			return pack;
		}

		void Appear(Ctx& ctx, const Pack& pack)
		{
			ctx.puppet.TeleportTo(pack.floor);
			ctx.puppet.Hold(Posture::Still);
		}

		// A floor point none of the guards can see, near where the player stood.
		bool HidingPlace(Ctx& ctx, const Pack& pack, glm::vec3& out)
		{
			const std::vector<glm::vec3> eyes = Kit::Eyes(ctx);
			for (float distance : { 10.0f, 8.0f, 6.0f })
			{
				if (ctx.world.FindSpotHiddenFromAll(eyes, pack.floor, distance, 30.0f, out))
					return true;
			}
			return false;
		}

		const NpcSituation* Find(SituationKind kind, const std::string& subject)
		{
			const NpcDirector* director = NpcDirector::Get();
			const NpcSituation* situation = director ? director->FindSituation(kind, subject) : nullptr;
			return situation && situation->Finished() == false ? situation : nullptr;
		}

		int CountRole(SituationKind kind, NpcRole role)
		{
			int count = 0;
			if (NpcDirector::Get() == nullptr) return 0;
			for (const std::unique_ptr<NpcSituation>& situation : NpcDirector::Get()->Situations())
			{
				if (situation->Kind() != kind || situation->Finished()) continue;
				for (const SituationMember& member : situation->Members())
					count += member.order.role == role ? 1 : 0;
			}
			return count;
		}

		int Barks(const char* bark)
		{
			int count = 0;
			if (NpcDirector::Get() == nullptr) return 0;
			for (const NpcDirector::BarkEntry& entry : NpcDirector::Get()->BarkLog())
				count += entry.bark == bark ? 1 : 0;
			return count;
		}

		// What the whole squad did, counted by the guards themselves.
		struct Totals
		{
			int shots = 0, hitRolls = 0, withoutToken = 0, offscreenRolls = 0, offscreenShots = 0, firstShotRolls = 0, withoutSight = 0;
			int whileReloading = 0, suppress = 0, reloads = 0, shoves = 0, backOffs = 0, glances = 0, repositions = 0;
		};

		Totals Sum(const Pack& pack)
		{
			Totals totals;
			for (const Npc* guard : pack.guards)
			{
				const NpcFightStats* stats = guard->GetFightStats();
				if (stats == nullptr) continue;
				totals.shots += stats->shots;
				totals.hitRolls += stats->hitRolls;
				totals.withoutToken += stats->hitRollsWithoutToken;
				totals.offscreenRolls += stats->hitRollsOffscreen;
				totals.offscreenShots += stats->offscreenShots;
				totals.firstShotRolls += stats->hitRollsFirstShot;
				totals.withoutSight += stats->shotsWithoutSight;
				totals.whileReloading += stats->shotsWhileReloading;
				totals.suppress += stats->suppressShots;
				totals.reloads += stats->reloads;
				totals.shoves += stats->shoves;
				totals.backOffs += stats->backOffs;
				totals.glances += stats->glances;
				totals.repositions += stats->repositions;
			}
			return totals;
		}

		// What a run of steps looked like, step by step.
		struct Watch
		{
			struct Stand
			{
				double since = -1.0;
				int acts = 0;
			};

			std::map<std::string, Stand> stands;
			std::vector<bool> saw;           // per guard: it has seen the player at some time
			int maxShooters = 0;
			int maxWatchers = 0;
			int maxRunners = 0;
			int maxPartnered = 0;
			int standing = 0;                // times a guard stood in view for too long without any act
			std::string standingGuard;
			bool flanker = false;
			float flankerSpeed = 0.0f;
			bool aimedUp = false;
			bool runnerSkill = false;
			bool flankerMoved = false;
			bool sawFight = false;           // some guard ran the fight skill
			std::set<std::string> holders;   // the guards posted at a choke of the search map as its watchers
			int holdersOffChoke = 0;         // steps in which a watcher was posted away from a choke
			double standLimit = 0.0;

			void Observe(Ctx& ctx, const Pack& pack)
			{
				if (saw.size() != pack.guards.size()) saw.assign(pack.guards.size(), false);

				const NpcFightTuning& fight = pack.guards[0]->GetProfile().fight;
				if (standLimit <= 0.0)
					standLimit = fight.reactTime + fight.aimUp[0] + fight.burstPause[0] + 1.5;

				const double now = ctx.Now();
				int partnered = 0;

				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					Npc& guard = *pack.guards[i];
					if (guard.CanAct() == false) continue;

					const NpcFightStats* stats = guard.GetFightStats();
					const Snapshot* snapshot = ctx.probe.Find(guard.Name);
					const bool sees = guard.GetMind().Sees(ctx.puppet.Id());

					aimedUp |= stats != nullptr && stats->aimingUp;
					sawFight |= std::string(guard.CurrentSkillId()) == "fight";
					runnerSkill |= std::string(guard.CurrentSkillId()) == "raise_alarm";
					if (sees) saw[i] = true;

					NpcOrder order;
					std::string subject;
					if (NpcDirector::FindOrder(guard.Id, SituationKind::Combat, order, subject))
					{
						partnered += order.partner.empty() ? 0 : 1;
						if (order.role == NpcRole::Flanker)
						{
							flanker = true;
							if (snapshot != nullptr) flankerSpeed = std::max(flankerSpeed, snapshot->speed);
							flankerMoved |= snapshot != nullptr && snapshot->speed > 1.0f;
						}
					}

					// A watcher is posted at a doorway or a narrow passage of the search map: its post is next to it and it looks at it.
					NpcOrder watchOrder;
					std::string watchSubject;
					const NpcDirector* director = NpcDirector::Get();
					if (director != nullptr && NpcDirector::FindOrder(guard.Id, SituationKind::Search, watchOrder, watchSubject)
						&& watchOrder.role == NpcRole::Watcher && watchOrder.hasLook)
					{
						const SearchSituation* search = dynamic_cast<const SearchSituation*>(director->FindSituation(SituationKind::Search, watchSubject));
						const SearchMap* map = search != nullptr ? &search->GetMap() : nullptr;
						const int cell = map != nullptr ? map->Nearest(watchOrder.look - glm::vec3(0.0f, 1.4f, 0.0f)) : -1;

						if (cell >= 0 && map->IsChoke(cell) && Kit::Flat(map->Floor(cell), watchOrder.destination) <= 3.0f)
							holders.insert(guard.Name);
						else
							++holdersOffChoke;
					}

					// A gunman in view of its target does something: a burst, a duck, a reload, a back-off, a run, a shove.
					Stand& stand = stands[guard.Name];
					const bool busy = stats == nullptr || stats->Busy() || stats->backingOff || stats->sprinting || (snapshot != nullptr && snapshot->speed > 1.0f);
					if (sees && busy == false && std::string(guard.CurrentSkillId()) == "fight")
					{
						const int acts = stats->shots + stats->shoves;
						if (stand.since < 0.0 || acts != stand.acts)
						{
							stand.since = now;
							stand.acts = acts;
						}
						else if (now - stand.since > standLimit)
						{
							++standing;
							standingGuard = guard.Name;
							stand.since = now;
						}
					}
					else
					{
						stand.since = -1.0;
					}
				}

				maxShooters = std::max(maxShooters, CountRole(SituationKind::Combat, NpcRole::Shooter));
				maxWatchers = std::max(maxWatchers, CountRole(SituationKind::Search, NpcRole::Watcher));
				maxRunners = std::max(maxRunners, CountRole(SituationKind::Combat, NpcRole::AlarmRunner));
				maxPartnered = std::max(maxPartnered, partnered);
			}

			int Seen() const
			{
				int count = 0;
				for (bool one : saw) count += one ? 1 : 0;
				return count;
			}
		};

		void Run(Ctx& ctx, const Pack& pack, Watch& watch, float seconds)
		{
			const int steps = static_cast<int>(std::ceil(seconds / StepSeconds));
			for (int i = 0; i < steps; ++i)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
			}
		}

		bool RunUntil(Ctx& ctx, const Pack& pack, Watch& watch, const std::function<bool()>& done, float timeout)
		{
			const double started = ctx.Now();
			while (ctx.Now() - started < timeout)
			{
				if (done()) return true;
				ctx.Step();
				watch.Observe(ctx, pack);
			}
			return done();
		}

		// The rules of 17.5 that hold in every fight.
		void Fairness(Ctx& ctx, const Pack& pack, const Watch& watch, const char* what)
		{
			const Totals totals = Sum(pack);
			ctx.Check(totals.withoutToken == 0, "%s: only token holders aim to hit (%d hit rolls without a token)", what, totals.withoutToken);
			ctx.Check(totals.firstShotRolls == 0, "%s: the first shot after acquiring misses (%d hit rolls on a first shot)", what, totals.firstShotRolls);
			ctx.Check(totals.offscreenRolls == 0, "%s: nobody is accurate from off-screen (%d hit rolls)", what, totals.offscreenRolls);
			ctx.Check(totals.withoutSight == 0, "%s: no shot without a line of sight (%d)", what, totals.withoutSight);
			ctx.Check(totals.whileReloading == 0, "%s: no shot while reloading (%d)", what, totals.whileReloading);
			ctx.Check(watch.standing == 0, "%s: nobody stands in view of the player without shooting (%d times, last %s)", what, watch.standing, watch.standingGuard.c_str());
		}

		int Tokens()
		{
			return NpcSituationTuning::Get().combat.accurateShooters + NpcDifficulty::Get().extraShooters;
		}

		// ── Scenarios ───────────────────────────────────────────────────────────────────────────────────────────────

		// A guard that identifies an armed player in the open shoots within the time the data gives, after an aim-up tell, and
		// its first shot misses.
		void Engage(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1);
			Npc& guard = *pack.guards[0];
			const NpcFightTuning& fight = guard.GetProfile().fight;
			const NpcFightStats* stats = guard.GetFightStats();

			Watch watch;
			Appear(ctx, pack);

			const bool identified = RunUntil(ctx, pack, watch, [&] { return guard.GetMind().SeesHostile(); }, 15.0f);
			ctx.Check(identified, "the guard identifies the armed player in the open");
			if (identified == false) return;

			const double identifiedAt = ctx.Now();
			const bool fired = RunUntil(ctx, pack, watch, [&] { return stats->shots >= 1; }, 10.0f);
			const double seconds = ctx.Now() - identifiedAt;
			const double limit = fight.reactTime + fight.aimUp[0] + fight.shotInterval + 1.0;

			ctx.Metric("seconds_identify_to_first_shot", fired ? seconds : -1.0);
			ctx.Check(fired && seconds <= limit, "it shoots within %.2f s of identifying him (%.2f s: react %.2f + aim-up %.2f + 1 s)", limit, seconds, fight.reactTime, fight.aimUp[0]);
			ctx.Check(watch.aimedUp, "the aim-up is there to read before the first shot");
			ctx.Check(seconds >= fight.reactTime * 0.5, "and it is not instant (%.2f s)", seconds);

			Run(ctx, pack, watch, 8.0f);
			ctx.Check(stats->shots >= 4, "it keeps shooting while it sees him (%d shots in all)", stats->shots);
			ctx.Check(stats->firstShotAfterAcquire >= fight.reactTime, "the first shot came after the reaction time (%.2f s from acquiring)", stats->firstShotAfterAcquire);
			Fairness(ctx, pack, watch, "engage");
		}

		// Five guards in view: at most the token count of them aim to hit, everybody that sees him shoots, the damage the
		// player takes stays under the cap.
		void TokenHolders(Ctx& ctx)
		{
			const NpcCombatTuning& tuning = NpcSituationTuning::Get().combat;
			Pack pack = Surround(ctx, 5);

			Watch watch;
			Appear(ctx, pack);

			const float duration = 25.0f;
			const float damageBefore = ctx.puppet.DamageTaken();
			const bool started = RunUntil(ctx, pack, watch, [&] { return Sum(pack).shots >= 4; }, 15.0f);
			ctx.Check(started, "the squad opens fire");

			// What the player took in any second of it.
			const int window = static_cast<int>(1.0f / StepSeconds);
			std::vector<float> taken;
			const int steps = static_cast<int>(duration / StepSeconds);
			for (int i = 0; i < steps; ++i)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
				taken.push_back(ctx.puppet.DamageTaken());
			}

			float worstSecond = 0.0f;
			for (size_t i = static_cast<size_t>(window); i < taken.size(); ++i)
				worstSecond = std::max(worstSecond, taken[i] - taken[i - static_cast<size_t>(window)]);

			const Totals totals = Sum(pack);
			const float damage = ctx.puppet.DamageTaken() - damageBefore;
			const float cap = tuning.damagePerSecond * NpcDifficulty::Get().lethality;

			ctx.Metric("shots", totals.shots);
			ctx.Metric("hit_rolls", totals.hitRolls);
			ctx.Metric("max_shooters", watch.maxShooters);
			ctx.Metric("player_damage", damage);

			ctx.Check(watch.maxShooters >= 1 && watch.maxShooters <= Tokens(), "never more accurate shooters than tokens (%d at most, %d tokens)", watch.maxShooters, Tokens());
			ctx.Check(totals.hitRolls > 0, "the token holders do aim to hit (%d rolls)", totals.hitRolls);
			ctx.Metric("player_worst_second", worstSecond);
			ctx.Check(worstSecond <= cap + 0.01f, "the player never takes more than the damage cap in a second: %.1f at worst, %.1f in all, the cap is %.1f", worstSecond, damage, cap);
			ctx.Check(watch.Seen() >= 3, "most of the squad sees him (%d of %zu)", watch.Seen(), pack.guards.size());

			int silent = 0;
			for (size_t i = 0; i < pack.guards.size(); ++i)
			{
				const NpcFightStats* stats = pack.guards[i]->GetFightStats();
				if (watch.saw[i] && stats->shots + stats->shoves == 0) ++silent;
			}
			ctx.Check(silent == 0, "every guard that saw him shot (%d did not)", silent);
			Fairness(ctx, pack, watch, "five guards");
		}

		// A shooter whose target is not on the player's screen never aims to hit: it still shoots (near misses).
		void Offscreen(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1);
			Npc& guard = *pack.guards[0];
			const NpcFightStats* stats = guard.GetFightStats();
			Player* player = ctx.puppet.GetPlayer();

			Watch watch;
			Appear(ctx, pack);

			const float awayYaw = World::YawDegrees(pack.floor - pack.floors[0]);
			const float towardYaw = World::YawDegrees(pack.floors[0] - pack.floor);

			// The player looks away from the guard.
			auto look = [&](float yaw) { player->cameraRotation.y = yaw; };
			for (int i = 0; i < 450; ++i)
			{
				look(awayYaw);
				ctx.Step();
				watch.Observe(ctx, pack);
			}

			ctx.Check(stats->shots >= 3, "the guard shoots at a player who has his back to it (%d shots)", stats->shots);
			ctx.Check(stats->offscreenShots >= 3, "and the shots are counted as taken off-screen (%d)", stats->offscreenShots);
			ctx.Check(stats->hitRollsOffscreen == 0 && stats->hitRolls == 0, "none of them aims to hit (%d hit rolls, %d off-screen)", stats->hitRolls, stats->hitRollsOffscreen);

			// Control: the same guard, the same player, turned round: now it does.
			for (int i = 0; i < 450; ++i)
			{
				look(towardYaw);
				ctx.Step();
				watch.Observe(ctx, pack);
			}

			ctx.Check(stats->hitRolls >= 1, "control: with the player facing it the guard aims to hit (%d hit rolls)", stats->hitRolls);
			ctx.Check(stats->hitRollsOffscreen == 0, "and nothing was ever rolled off-screen (%d)", stats->hitRollsOffscreen);
			Fairness(ctx, pack, watch, "off-screen");
		}

		// The magazine runs dry: a reload is a window with the gun lowered and a bark, and nothing is fired in it.
		void Reload(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1);
			Npc& guard = *pack.guards[0];
			const NpcFightStats* stats = guard.GetFightStats();
			const NpcGunTuning& gun = guard.GetProfile().fight.gun;

			Watch watch;
			Appear(ctx, pack);

			const int barksBefore = Barks("reloading");
			const bool reloaded = RunUntil(ctx, pack, watch, [&] { return stats->reloads >= 1 && stats->reloadEndedAt >= stats->reloadStartedAt; }, 60.0f);
			ctx.Check(reloaded, "the guard reloads when the magazine is empty (%d reloads, %d shots)", stats->reloads, stats->shots);
			if (reloaded == false) return;

			const double window = stats->reloadEndedAt - stats->reloadStartedAt;
			ctx.Metric("reload_window", window);
			ctx.Check(std::abs(window - gun.reloadTime) <= 0.35, "the window is the data's %.2f s (%.2f s)", gun.reloadTime, window);
			ctx.Check(stats->shots >= gun.magazineSize, "after a whole magazine (%d shots, %d in it)", stats->shots, gun.magazineSize);
			ctx.Check(Barks("reloading") > barksBefore, "it says so (a bark)");

			Run(ctx, pack, watch, 6.0f);
			ctx.Check(stats->shots > gun.magazineSize, "and it goes on shooting after (%d shots)", stats->shots);
			Fairness(ctx, pack, watch, "reload");
		}

		// A running player is harder to hit than a standing one (§22 case 8: "while sprinting their hit chance is 0.45").
		void HitChance(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& guard = *pack.guards[0];
			const NpcFightStats* stats = guard.GetFightStats();

			// He runs towards the guard and back, so that while he runs at it he faces it (a shooter he does not face never aims to hit).
			glm::vec3 side;
			if (ctx.world.FindClearSpot(pack.floor, 4.0f, World::YawDegrees(pack.floors[0] - pack.floor), 25.0f, side, 1.5f) == false)
				ctx.Abort("no open ground 4 m from the player's start towards the guard");

			Watch watch;
			Appear(ctx, pack);

			std::vector<float> still, running;
			int rolls = 0;
			auto sample = [&] {
				if (stats->hitRolls == rolls) return;
				rolls = stats->hitRolls;
				if (stats->lastHitMotion == static_cast<int>(TargetMotion::Still)) still.push_back(stats->lastHitChance);
				if (stats->lastHitMotion == static_cast<int>(TargetMotion::Run)) running.push_back(stats->lastHitChance);
			};

			// Standing, then running to and fro, until each has a few rolls.
			const double started = ctx.Now();
			while (ctx.Now() - started < 25.0 && still.size() < 4)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
				sample();
			}

			bool toSide = true;
			ctx.puppet.MoveTo(side, Posture::Run);
			while (ctx.Now() - started < 90.0 && running.size() < 4)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
				sample();
				if (ctx.puppet.Moving() == false)
				{
					toSide = !toSide;
					ctx.puppet.MoveTo(toSide ? side : pack.floor, Posture::Run);
				}
			}

			auto mean = [](const std::vector<float>& values) {
				float sum = 0.0f;
				for (float value : values) sum += value;
				return values.empty() ? 0.0f : sum / static_cast<float>(values.size());
			};

			ctx.Check(still.size() >= 2 && running.size() >= 2, "there are hit rolls for both: %zu against a standing player, %zu against a running one", still.size(), running.size());
			if (still.empty() || running.empty()) return;

			const NpcFightTuning& fight = guard.GetProfile().fight;
			ctx.Metric("hit_chance_standing", mean(still));
			ctx.Metric("hit_chance_running", mean(running));
			ctx.Check(mean(running) < mean(still) * 0.8f, "a running player is harder to hit: %.2f against %.2f standing (the data's factor is %.2f)", mean(running), mean(still), fight.runningFactor);
			Fairness(ctx, pack, watch, "hit chance");
		}

		// The player runs at the guard: it gives ground under the back-off distance and kicks him away under the shove distance.
		void CloseIn(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& guard = *pack.guards[0];
			const NpcFightStats* stats = guard.GetFightStats();
			const NpcFightTuning& fight = guard.GetProfile().fight;

			Watch watch;
			Appear(ctx, pack);
			const bool fighting = RunUntil(ctx, pack, watch, [&] { return stats->shots >= 2; }, 15.0f);
			ctx.Check(fighting, "the guard is shooting before he comes");
			if (fighting == false) return;

			float closest = 1.0e9f;
			bool backedBeforeShove = false;
			const double started = ctx.Now();
			while (ctx.Now() - started < 30.0)
			{
				if (ctx.puppet.Moving() == false)
					ctx.puppet.MoveTo(FloorOf(guard.Position), Posture::Run);

				ctx.Step();
				watch.Observe(ctx, pack);

				closest = std::min(closest, Kit::Flat(guard.Position, ctx.puppet.Position()));
				if (stats->backOffs > 0 && stats->shoves == 0) backedBeforeShove = true;
				if (stats->shoves >= 1 && stats->backOffs >= 1) break;
			}

			ctx.Metric("closest_distance", closest);
			ctx.Check(stats->backOffs >= 1, "it backs off when he is closer than %.1f m (%d back-offs, closest %.1f m)", fight.backOffDistance, stats->backOffs, closest);
			ctx.Check(stats->shoves >= 1, "and shoves him when he is closer than %.1f m (%d shoves)", fight.shoveDistance, stats->shoves);
			ctx.Check(backedBeforeShove, "backing off came first");
			ctx.puppet.Hold(Posture::Still);
		}

		// The player ducks out of sight: nobody stands and watches the place; a few hold the way he can come by, the others move,
		// one goes round by a doorway; they fire at where he was; nobody knows where he is (the runner checks that on every step).
		void TargetHides(Ctx& ctx)
		{
			const NpcSearchTuning& search = NpcSituationTuning::Get().search;
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			Pack pack = Surround(ctx, 5);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Sum(pack).shots >= 6; }, 20.0f);
			ctx.Check(opened, "the squad is in the fight before he hides");
			if (opened == false) return;
			Run(ctx, pack, watch, 3.0f);

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);

			const int suppressBefore = Sum(pack).suppress;
			const double hiddenAt = ctx.Now();
			Run(ctx, pack, watch, combat.releaseAfter + 4.0f);

			// Several seconds on, the hunt goes on against what they believe (it may well be over a little later: they look and find nothing).
			const bool fightOn = Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr;
			const bool searchOn = Find(SituationKind::Search, ctx.puppet.Id()) != nullptr;
			ctx.Check(fightOn || searchOn, "the hunt goes on against what they believe (fight %s, search %s)", fightOn ? "yes" : "no", searchOn ? "yes" : "no");
			int standing = 0;
			for (const Npc* guard : pack.guards)
			{
				const Snapshot* snapshot = ctx.probe.Find(guard->Name);
				if (snapshot != nullptr && snapshot->speed < 0.3f && std::string(guard->CurrentSkillId()) != "fight") ++standing; // one that fires at where he was is not idle
			}
			ctx.Check(standing * 2 <= static_cast<int>(pack.guards.size()), "most of the squad is not frozen (%d of %zu stand still %.0f s after he hid)", standing, pack.guards.size(), ctx.Now() - hiddenAt);

			Run(ctx, pack, watch, 8.0f);

			const Totals totals = Sum(pack);
			ctx.Metric("suppression_shots", totals.suppress - suppressBefore);
			ctx.Metric("max_watchers", watch.maxWatchers);

			ctx.Check(totals.suppress - suppressBefore >= 1, "they fire at where he was last seen while he hides (%d near misses)", totals.suppress - suppressBefore);
			ctx.Check(watch.maxWatchers <= search.maxWatchers, "no more holders than the data allows (%d, at most %d)", watch.maxWatchers, search.maxWatchers);
			ctx.Check(watch.flanker, "one of them goes round by a route outside the fight (a flanker)");
			ctx.Check(watch.flanker == false || watch.flankerMoved, "and it moves (%.1f m/s at best)", watch.flankerSpeed);

			ctx.puppet.Park(hidden + Kit::FarAway);
			Fairness(ctx, pack, watch, "hiding");
		}

		// The player gets away: chase, search, give up, routine. Nobody is left in a fight or a search.
		void Escape(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
			const NpcSearchTuning& search = NpcSituationTuning::Get().search;

			Pack pack = Surround(ctx, 4);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return;

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			ctx.Wait(0.4f);
			ctx.puppet.Park(hidden + Kit::FarAway);

			const double lostAt = ctx.Now();
			bool chase = false, searched = false, searchOpened = false;
			double fightEnded = -1.0, ended = -1.0;
			const double limit = ctx.Now() + combat.liveTime + search.timeout + 60.0;
			while (ctx.Now() < limit && (ended < 0.0 || fightEnded < 0.0))
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				if (fightEnded < 0.0 && Find(SituationKind::Combat, ctx.puppet.Id()) == nullptr) fightEnded = ctx.Now();
				for (const Npc* guard : pack.guards)
				{
					chase |= std::string(guard->CurrentSkillId()) == "chase";
					searched |= std::string(guard->CurrentSkillId()) == "search";
				}
				searchOpened |= Find(SituationKind::Search, ctx.puppet.Id()) != nullptr;
				if (searchOpened && Find(SituationKind::Search, ctx.puppet.Id()) == nullptr) ended = ctx.Now();
			}

			ctx.Metric("seconds_lost_to_fight_over", fightEnded >= 0.0 ? fightEnded - lostAt : -1.0);
			ctx.Metric("seconds_lost_to_give_up", ended >= 0.0 ? ended - lostAt : -1.0);
			ctx.Check(fightEnded >= 0.0 && fightEnded - lostAt <= combat.liveTime + 3.0, "the fight is over within its live time (%.1f s, the data says %.0f)", fightEnded - lostAt, combat.liveTime);
			ctx.Check(chase, "somebody chases to where he went");
			ctx.Check(searched, "and the map is searched");
			ctx.Check(ended >= 0.0, "they give up (%.1f s after he was lost)", ended - lostAt);

			ctx.Wait(1.0f);
			const bool home = ctx.WaitUntil([&] {
				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					if (Kit::Flat(pack.guards[i]->Position, pack.floors[i]) > 1.5f || std::string(pack.guards[i]->CurrentSkillId()) != "routine") return false;
				}
				return true;
			}, 90.0f);
			ctx.Check(home, "every guard is back at its post, on its routine");
			ctx.Check(NpcDirector::Get()->Situations().empty(), "and no situation is left open (%zu)", NpcDirector::Get()->Situations().size());
			Fairness(ctx, pack, watch, "escape");
		}

		// He flies up out of reach, or leaves the map: the fight ends. When he is back later, he is a new sighting: the squad
		// has to detect him again.
		void GoneAndBack(Ctx& ctx, bool up)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
			const NpcSearchTuning& search = NpcSituationTuning::Get().search;

			Pack pack = Surround(ctx, 3);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 3; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return;

			ctx.puppet.Park(up ? pack.floor + glm::vec3(0.0f, 150.0f, 0.0f) : pack.floor + Kit::FarAway);

			const double goneAt = ctx.Now();
			double fightEnded = -1.0;
			const int shotsBefore = Sum(pack).shots;
			const double limit = ctx.Now() + combat.liveTime + 5.0;
			while (ctx.Now() < limit && fightEnded < 0.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
				if (Find(SituationKind::Combat, ctx.puppet.Id()) == nullptr) fightEnded = ctx.Now();
			}

			ctx.Metric("seconds_gone_to_fight_over", fightEnded >= 0.0 ? fightEnded - goneAt : -1.0);
			ctx.Check(fightEnded >= 0.0, "the fight ends within %.0f s of him %s (%.1f s)", combat.liveTime + 5.0, up ? "flying up out of reach" : "leaving the map", fightEnded - goneAt);

			auto fighting = [&] {
				int count = 0;
				for (const Npc* guard : pack.guards)
					count += std::string(guard->CurrentSkillId()) == "fight" ? 1 : 0;
				return count;
			};
			ctx.Check(ctx.WaitUntil([&] { return fighting() == 0; }, 3.0f), "and nobody is still in the fight skill a moment later (%d)", fighting());
			ctx.Check(Sum(pack).withoutSight == 0, "they never fired without a view (%d)", Sum(pack).withoutSight);
			(void)shotsBefore;

			// Everything quiet again.
			const bool calm = ctx.WaitUntil([&] {
				if (NpcDirector::Get()->Situations().empty() == false) return false;
				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					if (std::string(pack.guards[i]->CurrentSkillId()) != "routine") return false;
				}
				return true;
			}, search.timeout + 90.0f);
			ctx.Check(calm, "the squad goes back to its routine");
			if (calm == false) return;

			// Back in the open in front of them: a new sighting, with detection time.
			Appear(ctx, pack);
			const double backAt = ctx.Now();
			const bool detected = RunUntil(ctx, pack, watch, [&] {
				for (const Npc* guard : pack.guards)
				{
					if (guard->GetMind().SeesHostile()) return true;
				}
				return false;
			}, 20.0f);
			const double seconds = ctx.Now() - backAt;

			if (detected == false)
			{
				for (const Npc* guard : pack.guards)
					ctx.Info("%s: skill %s (%s), alert %s, morale %d, fear %.2f, %.1f m from him, sees %d, acts %d, gaze %.0f degrees off, line of sight %d", guard->Name.c_str(), guard->CurrentSkillId(), guard->CurrentSkillDescription(ctx.Now()).c_str(), NpcAlertName(guard->GetMind().alert),
						static_cast<int>(guard->GetMind().Morale()), guard->GetMind().fear, Kit::Flat(guard->Position, ctx.puppet.Position()), guard->GetMind().Sees(ctx.puppet.Id()) ? 1 : 0, guard->CanAct() ? 1 : 0,
						Kit::GazeError(*guard, ctx.puppet.Position() + glm::vec3(0.0f, 1.0f, 0.0f)), ctx.world.HasLineOfSight(guard->observer->position, ctx.puppet.Position() + glm::vec3(0.0f, 1.0f, 0.0f)) ? 1 : 0);
			}

			ctx.Metric("seconds_back_to_detected", detected ? seconds : -1.0);
			ctx.Check(detected, "when he comes back they detect him again");
			ctx.Check(detected && seconds >= 0.2, "it takes detection time, not an instant (%.2f s)", seconds);
			ctx.Check(RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr; }, 5.0f), "and a new fight opens");
		}

		void FlyUp(Ctx& ctx) { GoneAndBack(ctx, true); }
		void LeaveMap(Ctx& ctx) { GoneAndBack(ctx, false); }

		// A bell in reach: exactly one guard runs for it, the others fight on. No bell in reach: nobody runs.
		void AlarmRun(Ctx& ctx, bool bell)
		{
			Pack pack = Surround(ctx, 3);

			if (bell)
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(pack.floors[0], 8.0f, 90.0f, 80.0f, spot, 3.0f) == false &&
					ctx.world.FindClearSpot(pack.floors[0], 8.0f, 270.0f, 80.0f, spot, 3.0f) == false)
					ctx.Abort("no open ground 8 m from a guard for a bell");

				std::map<std::string, std::string> keys;
				keys["radius"] = "30";
				if (ctx.world.SpawnEntity("alarm_point", "bell", spot, 0.0f, keys) == nullptr)
					ctx.Abort("could not spawn an alarm point");
				ctx.Wait(1.0f);
			}

			Watch watch;
			Appear(ctx, pack);
			Run(ctx, pack, watch, 14.0f);

			ctx.Metric("max_alarm_runners", watch.maxRunners);
			if (bell)
			{
				ctx.Check(watch.maxRunners == 1, "one guard is sent to the bell, never more (%d at most)", watch.maxRunners);
				ctx.Check(watch.runnerSkill, "and it runs for it");
			}
			else
			{
				ctx.Check(watch.maxRunners == 0 && watch.runnerSkill == false, "a guard with no bell in reach does not run (%d runners)", watch.maxRunners);
			}

			int fighting = 0;
			for (const Npc* guard : pack.guards)
				fighting += std::string(guard->CurrentSkillId()) == "fight" ? 1 : 0;
			ctx.Check(fighting >= 2, "the others fight on (%d in the fight skill)", fighting);
			Fairness(ctx, pack, watch, bell ? "bell" : "no bell");
		}

		void AlarmWithBell(Ctx& ctx) { AlarmRun(ctx, true); }
		void AlarmWithoutBell(Ctx& ctx) { AlarmRun(ctx, false); }

		// Two pairs standing close: each covers the other's back (looks behind its partner now and then).
		void Pairs(Ctx& ctx)
		{
			Pack pack;
			pack.floor = Kit::CleanRoom(ctx);

			std::vector<glm::vec3> spots, floors;
			bool found = false;
			for (float first : { 0.0f, 60.0f, 120.0f })
			{
				found = Ring(ctx, pack.floor, 2, 11.0f, first, spots);
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground 11 m from the player's start in two directions");

			for (const glm::vec3& spot : spots)
			{
				glm::vec3 next;
				if (ctx.world.FindClearSpot(spot, 2.5f, World::YawDegrees(spot - pack.floor) + 90.0f, 90.0f, next, 1.0f) == false &&
					ctx.world.FindClearSpot(spot, 2.5f, World::YawDegrees(spot - pack.floor) - 90.0f, 90.0f, next, 1.0f) == false)
					ctx.Abort("no open ground 2.5 m beside a guard for its partner");
				floors.push_back(spot);
				floors.push_back(FloorOf(next));
			}

			Place(ctx, pack, floors);
			ctx.Wait(3.0f);

			Watch watch;
			Appear(ctx, pack);
			Run(ctx, pack, watch, 8.0f);

			// While they see him they shoot; it is when he is out of view that the one who covers looks behind its partner.
			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			Run(ctx, pack, watch, 12.0f);
			ctx.puppet.Park(hidden + Kit::FarAway);

			ctx.Metric("glances", Sum(pack).glances);
			ctx.Check(watch.maxPartnered >= 2, "guards standing close are paired (%d with a partner)", watch.maxPartnered);
			ctx.Check(Sum(pack).glances >= 1, "and a covering guard looks behind its partner (%d glances)", Sum(pack).glances);
			Fairness(ctx, pack, watch, "pairs");
		}

		// The puppet runs (walks) to `target` while the squad goes on; false, with a failed check, when it does not get there.
		bool GoTo(Ctx& ctx, const Pack& pack, Watch& watch, const glm::vec3& target, Posture posture, float timeout)
		{
			ctx.puppet.MoveTo(target, posture);

			const double started = ctx.Now();
			while (ctx.puppet.Moving() && ctx.Now() - started < timeout)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
			}

			ctx.Check(ctx.puppet.Arrived(), "the puppet gets to %.1f %.1f within %.0f s", target.x, target.z, timeout);
			return ctx.puppet.Arrived();
		}

		// The player runs: out over open ground, then to a place none of them can see. The fight is over within its live time of the
		// last time anybody saw him, the search gives up, and everybody is back on the routine at its post.
		void RunAway(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
			const NpcSearchTuning& search = NpcSituationTuning::Get().search;

			Pack pack = Surround(ctx, 3);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return;
			Run(ctx, pack, watch, 3.0f);

			glm::vec3 centre(0.0f);
			for (const glm::vec3& floor : pack.floors) centre += floor;
			centre /= static_cast<float>(pack.floors.size());

			// Away from the squad over open ground, then to a place nobody can see.
			const glm::vec3 from = ctx.puppet.Position();
			const float away = World::YawDegrees(from - centre);
			glm::vec3 open, hidden;
			bool found = false;
			for (const float distance : { 40.0f, 30.0f, 22.0f, 15.0f })
			{
				found = ctx.world.FindClearSpot(from, distance, away, 35.0f, open, 3.0f);
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground to run away over from the fight position");

			if (GoTo(ctx, pack, watch, open, Posture::Run, 30.0f) == false) return;

			if (ctx.world.FindSpotHiddenFromAll(Kit::Eyes(ctx), ctx.puppet.Position(), 12.0f, 60.0f, hidden) == false)
				ctx.Abort("no place within 60 m of where he ran to that none of the guards can see");

			if (GoTo(ctx, pack, watch, hidden, Posture::Run, 60.0f) == false) return;
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.puppet.Park(hidden + Kit::FarAway);

			const double limit = ctx.Now() + combat.liveTime + search.timeout + 60.0;
			double over = -1.0;
			while (ctx.Now() < limit && over < 0.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
				if (Find(SituationKind::Combat, ctx.puppet.Id()) == nullptr && Find(SituationKind::Search, ctx.puppet.Id()) == nullptr)
					over = ctx.Now();
			}

			ctx.Metric("seconds_from_last_evidence_to_fight_and_search_over", over >= 0.0 ? over - ctx.LastPerceived() : -1.0);
			ctx.Check(over >= 0.0 && over - ctx.LastPerceived() <= combat.liveTime + search.timeout + 15.0,
				"fight and search are over within their times of the last evidence of him (%.1f s, at most %.0f s)", over - ctx.LastPerceived(), combat.liveTime + search.timeout + 15.0);

			const bool home = ctx.WaitUntil([&] {
				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					if (Kit::Flat(pack.guards[i]->Position, pack.floors[i]) > 1.5f || std::string(pack.guards[i]->CurrentSkillId()) != "routine") return false;
				}
				return true;
			}, 150.0f);
			ctx.Check(home, "every guard is back at its post, on its routine");
			Fairness(ctx, pack, watch, "run away");
		}

		// Only two guards: no flanker is given (it takes `flankMinMembers`), but the hunt goes on. When he ducks out of sight close
		// by, neither stands about, and one of them is within reach of the place within the time the search takes to get there.
		void TwoGuardsHunt(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 2);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the pair is in the fight before he hides");
			if (opened == false) return;
			Run(ctx, pack, watch, 2.0f);

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			// He is seen on the way (where the guards last see him is near the place he hides in), then he is gone.
			ctx.puppet.TeleportTo(glm::mix(pack.floor, hidden, 0.7f));
			Run(ctx, pack, watch, 1.0f);
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::CrouchStill);

			std::vector<double> stillSince(pack.guards.size(), -1.0);
			double longestStill = 0.0;
			float closest = 1.0e9f;
			const double began = ctx.Now();

			while (ctx.Now() - began < 45.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					const Snapshot* snapshot = ctx.probe.Find(pack.guards[i]->Name);
					if (snapshot == nullptr || snapshot->alive == false) continue;

					closest = std::min(closest, snapshot->distanceToPlayer);

					// While the search is on (once it is over they are back on their routine and stand at their posts); a holder at
					// a doorway stands there by order.
					NpcOrder order;
					std::string subject;
					const bool holds = NpcDirector::FindOrder(pack.guards[i]->Id, SituationKind::Search, order, subject) && order.role == NpcRole::Watcher;
					if (snapshot->speed < 0.3f && holds == false && Find(SituationKind::Search, ctx.puppet.Id()) != nullptr)
					{
						if (stillSince[i] < 0.0) stillSince[i] = ctx.Now();
						longestStill = std::max(longestStill, ctx.Now() - stillSince[i]);
					}
					else
					{
						stillSince[i] = -1.0;
					}
				}
			}

			ctx.Metric("closest_guard_to_hidden_puppet_m", closest);
			ctx.Metric("longest_guard_standing_still_s", longestStill);
			ctx.Check(closest < 8.0f, "one of the two gets within 8 m of the hidden puppet within 45 s (closest %.1f m)", closest);
			ctx.Check(longestStill <= 8.0, "neither stands still more than 8 s while the search is on, unless it holds a doorway (%.1f s)", longestStill);
			ctx.puppet.Park(hidden + Kit::FarAway);
			Fairness(ctx, pack, watch, "two guards");
		}

		// ── Phase E: pain, blades, morale, blasts, dodges, targets out of reach, gunfire of friends ────────────────────

		// How long `on` stays true (stepping), at most `limit` seconds.
		double HowLong(Ctx& ctx, const std::function<bool()>& on, float limit)
		{
			const double started = ctx.Now();
			while (on() && ctx.Now() - started < limit)
				ctx.Step();
			return ctx.Now() - started;
		}

		void LookAt(Ctx& ctx, const glm::vec3& from, const glm::vec3& to)
		{
			Player* player = ctx.puppet.GetPlayer();
			if (player != nullptr) player->cameraRotation.y = World::YawDegrees(to - from);
		}

		// What a hit does to a guard, by the damage (17.8): flinch, falter, stagger, knockdown; a run of hits wears the poise down.
		void PainLadder(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);

			std::vector<glm::vec3> floors;
			bool found = false;
			for (float distance : { 7.0f, 5.0f, 9.0f })
			{
				found = Ring(ctx, floor, 6, distance, 0.0f, floors);
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground for six guards round the start");

			Npc* guards[6];
			for (int i = 0; i < 6; ++i)
			{
				const std::string name = "victim_" + std::to_string(i);
				guards[i] = &Kit::SpawnGuard(ctx, name.c_str(), floors[static_cast<size_t>(i)], World::YawDegrees(floor - floors[static_cast<size_t>(i)]));
			}
			ctx.Wait(3.0f);

			const NpcPainTuning& tuning = guards[0]->GetProfile().pain;

			auto total = [](const Npc& guard) {
				const NpcPainStats& stats = guard.GetPainStats();
				return stats.flinches + stats.falters + stats.staggers + stats.knockdowns;
			};

			// The hit, and the seconds until the guard has reacted (0 for a hit that does nothing to it).
			double slowest = 0.0;
			auto hit = [&](Npc& guard, float damage) {
				const int before = total(guard);
				const double at = ctx.Now();
				guard.OnDamage(damage, nullptr);
				ctx.WaitUntil([&] { return total(guard) != before; }, 1.0f);
				if (total(guard) != before) slowest = std::max(slowest, ctx.Now() - at);
			};

			hit(*guards[0], tuning.flinchDamage * 0.5f);
			ctx.Check(total(*guards[0]) == 0, "a scratch under %.0f damage is no reaction", tuning.flinchDamage);

			hit(*guards[0], tuning.flinchDamage + 1.0f);
			ctx.Check(guards[0]->GetPainStats().flinches == 1 && total(*guards[0]) == 1, "%.0f damage is a flinch", tuning.flinchDamage + 1.0f);

			hit(*guards[1], tuning.falterDamage + 2.0f);
			ctx.Check(guards[1]->GetPainStats().falters == 1 && total(*guards[1]) == 1, "%.0f damage is a falter", tuning.falterDamage + 2.0f);

			hit(*guards[2], tuning.staggerDamage + 2.0f);
			ctx.Check(guards[2]->GetPainStats().staggers == 1 && guards[2]->IsStaggered(), "%.0f damage is a stagger", tuning.staggerDamage + 2.0f);
			const double staggered = HowLong(ctx, [&] { return guards[2]->IsStaggered(); }, 6.0f);
			ctx.Metric("seconds_staggered", staggered);
			ctx.Check(std::abs(staggered - tuning.staggerTime) <= 0.35, "it lasts the data's %.2f s (%.2f s)", tuning.staggerTime, staggered);

			// A knockdown is a ragdoll: it comes with a hit that lands on the body (a bullet, a blade), not with a blast.
			const int downBefore = total(*guards[3]);
			guards[3]->OnPointDamage(tuning.knockdownDamage + 2.0f, guards[3]->Position, glm::vec3(0.0f, 0.0f, 1.0f), "spine_02", nullptr, nullptr);
			ctx.WaitUntil([&] { return total(*guards[3]) != downBefore; }, 1.0f);
			ctx.Check(guards[3]->GetPainStats().knockdowns == 1, "%.0f damage is a knockdown", tuning.knockdownDamage + 2.0f);
			ctx.Check(ctx.WaitUntil([&] { return guards[3]->IsKnockedDown(); }, 1.0f), "and the guard goes into a ragdoll");

			// Poise: three hits of falter size inside the pause make it stagger on the third, though none is a stagger alone.
			const float blow = tuning.falterDamage + 2.0f;
			for (int i = 0; i < 3; ++i)
			{
				hit(*guards[4], blow);
				ctx.Wait(0.3f);
			}
			ctx.Check(guards[4]->GetPainStats().falters == 2 && guards[4]->GetPainStats().staggers == 1,
				"a run of hits wears the poise (%.0f) down: %d falters, then a stagger (%d)", tuning.poise, guards[4]->GetPainStats().falters, guards[4]->GetPainStats().staggers);

			// ... and it comes back after a pause: the same blows spread out never stagger.
			for (int i = 0; i < 3; ++i)
			{
				hit(*guards[5], blow);
				ctx.Wait(tuning.regenDelay + 0.5f);
			}
			ctx.Check(guards[5]->GetPainStats().falters == 3 && guards[5]->GetPainStats().staggers == 0, "the poise is whole again after a pause (%d falters, %d staggers)", guards[5]->GetPainStats().falters, guards[5]->GetPainStats().staggers);

			ctx.Metric("seconds_to_react", slowest);
			ctx.Check(slowest <= 0.25, "every reaction came within %.2f s of the hit", slowest);
		}

		// Three swordsmen against a gunman: one swings at a time, with a gap, only at somebody who can see them, and a blow once
		// committed does not turn. A flinch does not cancel a committed blow.
		void SwordsmenAttack(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, { "swordsman", "swordsman", "swordsman" });
			const NpcMeleeTuning& tuning = pack.guards[0]->GetProfile().melee;
			Player* player = ctx.puppet.GetPlayer();

			Watch watch;
			Appear(ctx, pack);

			const size_t count = pack.guards.size();
			std::vector<double> seen(count, -1.0e9);
			std::vector<double> starts;
			int outside = 0, maxSwinging = 0, maxHolders = 0, flinchChecks = 0, flinchKept = 0;
			bool flinched = false;
			const double began = ctx.Now();

			auto attacks = [&] {
				int sum = 0;
				for (const Npc* guard : pack.guards) sum += guard->GetMeleeStats().attacks;
				return sum;
			};

			while (ctx.Now() - began < 90.0 && attacks() < 6)
			{
				// The player faces the nearest of them, as one in a fight does.
				const Npc* nearest = nullptr;
				for (const Npc* guard : pack.guards)
				{
					if (guard->CanAct() && (nearest == nullptr || Kit::Flat(guard->Position, ctx.puppet.Position()) < Kit::Flat(nearest->Position, ctx.puppet.Position())))
						nearest = guard;
				}
				if (nearest != nullptr) LookAt(ctx, ctx.puppet.Position(), nearest->Position);

				ctx.Step();
				watch.Observe(ctx, pack);

				int swinging = 0;
				for (size_t i = 0; i < count; ++i)
				{
					Npc& guard = *pack.guards[i];
					const NpcMeleeStats& stats = guard.GetMeleeStats();
					if (stats.lastStart != seen[i])
					{
						seen[i] = stats.lastStart;
						starts.push_back(stats.lastStart);
						ctx.Info("%s swings (%s) from %.1f m", guard.Name.c_str(), guard.GetBody().Melee().Attack().c_str(), Kit::Flat(guard.Position, ctx.puppet.Position()));
						if (player != nullptr && FightSkill::OutsideView(*player, guard.Position, tuning.viewAngle)) ++outside;
					}

					const MeleePhase phase = guard.GetBody().Melee().Phase();
					swinging += (phase == MeleePhase::Windup || phase == MeleePhase::Commit || phase == MeleePhase::Active) ? 1 : 0;

					// Once, in the middle of a committed blow: a flinch.
					if (flinched == false && guard.GetBody().Melee().Committed())
					{
						flinched = true;
						guard.OnDamage(guard.GetProfile().pain.flinchDamage + 1.0f, nullptr);
						ctx.Step();
						++flinchChecks;
						flinchKept += guard.GetBody().Melee().Busy() && guard.GetPainStats().flinches == 0 ? 1 : 0;
					}
				}

				maxSwinging = std::max(maxSwinging, swinging);
				maxHolders = std::max(maxHolders, CountRole(SituationKind::Combat, NpcRole::MeleeAttacker));
			}

			if (attacks() < 6)
			{
				for (const Npc* guard : pack.guards)
					ctx.Info("%s: skill %s (%s), %.1f m from him, blade %s, %s", guard->Name.c_str(), guard->CurrentSkillId(), guard->CurrentSkillDescription(ctx.Now()).c_str(), Kit::Flat(guard->Position, ctx.puppet.Position()),
						MeleePhaseName(guard->GetBody().Melee().Phase()), guard->CanAct() ? "acting" : "cannot act");
			}

			std::sort(starts.begin(), starts.end());
			double smallestGap = 1.0e9;
			for (size_t i = 1; i < starts.size(); ++i)
				smallestGap = std::min(smallestGap, starts[i] - starts[i - 1]);

			float drift = 0.0f;
			int landed = 0;
			for (const Npc* guard : pack.guards)
			{
				drift = std::max(drift, guard->GetMeleeStats().yawDriftAfterCommit);
				landed += guard->GetMeleeStats().hits;
			}

			const int limit = combat.meleeAttackers + NpcDifficulty::Get().extraAttackers;
			ctx.Metric("swings", attacks());
			ctx.Metric("smallest_gap_between_swings", starts.size() > 1 ? smallestGap : -1.0);
			ctx.Metric("most_swinging_at_once", maxSwinging);
			ctx.Metric("yaw_drift_after_commit", drift);

			ctx.Check(attacks() >= 4, "the swordsmen attack (%d swings)", attacks());
			ctx.Check(landed >= 1 && ctx.puppet.DamageTaken() > 0.0f, "and the blows land (%d hits, %.0f damage taken)", landed, ctx.puppet.DamageTaken());
			ctx.Check(maxSwinging <= limit, "never more than %d swinging at once (%d)", limit, maxSwinging);
			ctx.Check(maxHolders <= limit, "and never more than %d with the attack token (%d)", limit, maxHolders);
			ctx.Check(starts.size() < 2 || smallestGap >= combat.attackGap - 0.15, "at least %.1f s between two swings (%.2f s)", combat.attackGap, smallestGap);
			ctx.Check(outside == 0, "no swing starts at a player who cannot see the swordsman (%d did)", outside);
			ctx.Check(drift <= 4.0f, "a blow that is committed does not turn: %.1f degrees at most", drift);
			ctx.Check(flinchChecks == 1 && flinchKept == 1, "a flinch in the middle of a committed blow does not cancel it (%d of %d)", flinchKept, flinchChecks);
			ctx.Check(watch.Seen() >= 1, "they see him");
		}

		// The watchman is a gunman until the player is close: then the sword is out; it goes back when he is away.
		void WatchmanDraws(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f }, { "watchman" });
			Npc& guard = *pack.guards[0];
			const NpcMeleeTuning& tuning = guard.GetProfile().melee;

			Watch watch;
			Appear(ctx, pack);
			Run(ctx, pack, watch, 6.0f);
			ctx.Check(guard.MeleeDrawn() == false, "at %.0f m it keeps its pistol (the sword is out at under %.0f m)", Kit::Flat(guard.Position, pack.floor), tuning.drawSwordUnder);

			double drawnAt = -1.0;
			float distance = 0.0f;
			const double started = ctx.Now();
			while (ctx.Now() - started < 25.0 && drawnAt < 0.0)
			{
				if (ctx.puppet.Moving() == false)
					ctx.puppet.MoveTo(FloorOf(guard.Position), Posture::Run);

				ctx.Step();
				watch.Observe(ctx, pack);
				if (guard.MeleeDrawn())
				{
					drawnAt = ctx.Now();
					distance = Kit::Flat(guard.Position, ctx.puppet.Position());
				}
			}

			ctx.Metric("sword_drawn_at_distance", drawnAt >= 0.0 ? distance : -1.0);
			ctx.Check(drawnAt >= 0.0 && distance <= tuning.drawSwordUnder + 1.5f, "it draws the sword when he is close: %.1f m (the data says under %.0f)", distance, tuning.drawSwordUnder);

			ctx.puppet.TeleportTo(pack.floor);
			ctx.puppet.Hold(Posture::Still);
			const bool sheathed = ctx.WaitUntil([&] { return guard.MeleeDrawn() == false; }, 15.0f);
			ctx.Check(sheathed, "and puts it away when he is over %.0f m off", tuning.sheatheOver);
		}

		// Fear that passes the break level makes a guard run (to somewhere out of sight, not to nowhere), below it the guard stays
		// in the fight; the fear going down to the rally level steadies it again.
		void MoraleBreaks(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& guard = *pack.guards[0];
			const NpcMoraleTuning& morale = guard.GetProfile().morale;
			const NpcFightStats* stats = guard.GetFightStats();

			Watch watch;
			Appear(ctx, pack);
			const bool opened = RunUntil(ctx, pack, watch, [&] { return stats->shots >= 3; }, 20.0f);
			ctx.Check(opened, "the guard is in the fight before it is frightened");
			if (opened == false) return;

			guard.TestMind().fear = morale.breakAt - 0.08f;
			Run(ctx, pack, watch, 2.5f);
			ctx.Check(guard.GetMind().Morale() != NpcMorale::Broken && std::string(guard.CurrentSkillId()) == "fight",
				"below the break level (%.2f) it stays in the fight (fear %.2f, skill %s)", morale.breakAt, guard.GetMind().fear, guard.CurrentSkillId());

			const int barks = Barks("morale_break");
			const double brokeAt = ctx.Now();
			guard.TestMind().fear = morale.breakAt + 0.05f;
			const bool runs = RunUntil(ctx, pack, watch, [&] { return std::string(guard.CurrentSkillId()) == "flee"; }, 3.0f);
			ctx.Metric("seconds_break_to_flee", runs ? ctx.Now() - brokeAt : -1.0);
			ctx.Check(guard.GetMind().Morale() == NpcMorale::Broken, "past the break level it is broken");
			ctx.Check(runs, "and it flees (skill %s)", guard.CurrentSkillId());
			ctx.Check(Barks("morale_break") > barks, "and says so");
			if (runs == false) return;

			const int shotsAtBreak = stats->shots;
			const float startDistance = Kit::Flat(guard.Position, ctx.puppet.Position());
			Run(ctx, pack, watch, 8.0f);

			const glm::vec3 eye = guard.Position + glm::vec3(0.0f, 0.6f, 0.0f);
			const bool out = ctx.world.HasLineOfSight(eye, ctx.puppet.Position() + glm::vec3(0.0f, 1.0f, 0.0f)) == false;
			const float distance = Kit::Flat(guard.Position, ctx.puppet.Position());
			ctx.Metric("flee_distance_gained", distance - startDistance);
			ctx.Check(out || distance >= morale.fleeMinDistance, "it ran somewhere real: out of his sight (%s) or %.1f m from him (at least %.0f)", out ? "yes" : "no", distance, morale.fleeMinDistance);
			ctx.Check(stats->shots <= shotsAtBreak + 1, "a broken guard does not shoot (%d shots since)", stats->shots - shotsAtBreak);

			// He is gone: the fear falls with time, and at the rally level it is a guard again.
			ctx.puppet.Park(pack.floor + Kit::FarAway);
			const double calmAt = ctx.Now();
			const bool rallied = ctx.WaitUntil([&] { return guard.GetMind().Morale() != NpcMorale::Broken && std::string(guard.CurrentSkillId()) != "flee"; }, 90.0f);
			ctx.Metric("seconds_to_rally", rallied ? ctx.Now() - calmAt : -1.0);
			ctx.Check(rallied, "with him gone the fear falls and it rallies (fear %.2f, rally at %.2f)", guard.GetMind().fear, morale.rallyAt);
			Fairness(ctx, pack, watch, "morale");
		}

		// Cornered or aimed at by the one it fears: it puts its hands up and does not shoot; left alone for a while it runs.
		void Surrenders(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& guard = *pack.guards[0];
			const NpcMoraleTuning& morale = guard.GetProfile().morale;
			const NpcFightStats* stats = guard.GetFightStats();

			Watch watch;
			Appear(ctx, pack);
			const bool opened = RunUntil(ctx, pack, watch, [&] { return stats->shots >= 3; }, 20.0f);
			ctx.Check(opened, "the guard is in the fight");
			if (opened == false) return;

			// He walks up to it with his gun on it.
			glm::vec3 close;
			if (ctx.world.FindClearSpot(FloorOf(guard.Position), morale.aimedDistance * 0.6f, World::YawDegrees(pack.floor - pack.floors[0]), 40.0f, close, 1.0f) == false)
				ctx.Abort("no open ground close to the guard");
			ctx.puppet.TeleportTo(close);
			ctx.puppet.Hold(Posture::Still);

			guard.TestMind().fear = morale.breakAt + 0.1f;
			const double at = ctx.Now();
			bool up = false;
			while (ctx.Now() - at < 4.0 && up == false)
			{
				LookAt(ctx, ctx.puppet.Position(), guard.Position);
				ctx.Step();
				watch.Observe(ctx, pack);
				up = guard.GetMind().Surrendered() && std::string(guard.CurrentSkillId()) == "surrender";
			}

			ctx.Metric("seconds_to_surrender", up ? ctx.Now() - at : -1.0);
			ctx.Check(up, "a broken guard with his gun on it surrenders (skill %s)", guard.CurrentSkillId());
			if (up == false) return;

			const int shots = stats->shots;
			for (int i = 0; i < static_cast<int>(3.0f / StepSeconds); ++i)
			{
				LookAt(ctx, ctx.puppet.Position(), guard.Position);
				ctx.Step();
				watch.Observe(ctx, pack);
			}
			ctx.Check(stats->shots == shots && guard.GetMind().Surrendered(), "and stays that way while he holds his gun on it (%d shots)", stats->shots - shots);

			// He lowers it and goes: after the spare time it runs.
			ctx.puppet.Park(pack.floor + Kit::FarAway);
			const double spared = ctx.Now();
			const bool runs = ctx.WaitUntil([&] { return guard.GetMind().Surrendered() == false; }, morale.spareAfter + 6.0f);
			ctx.Metric("seconds_spare_to_up", runs ? ctx.Now() - spared : -1.0);
			ctx.Check(runs, "left alone for %.0f s it is no longer surrendering (fear %.2f, last hostile %.1f s ago, skill %s)", morale.spareAfter, guard.GetMind().fear,
				Time::GameTime - guard.GetMind().LastHostileTime(), guard.CurrentSkillId());
		}

		// What the blast of a stick of dynamite on its way looks like to the ones close to it: all of them are out of it when it goes
		// off. Followed through the hazard records the NPCs themselves keep.
		struct Stick
		{
			ThrownProjectileBase* stick = nullptr;
			std::string id;
			float radius = 0.0f;
			glm::vec3 where{};
			bool exploded = false;
			std::vector<float> clearance;   // per NPC: how far outside the blast it was at the last step the stick was there

			static const ThrownProjectileBase* Alive(const std::string& id)
			{
				return Level::Current != nullptr ? dynamic_cast<const ThrownProjectileBase*>(Level::Current->FindEntityWithId(hashed_string(id))) : nullptr;
			}

			// Which stick is in the air: the one in somebody's memory, or the one thrown by the scenario.
			bool Find(const std::vector<Npc*>& who)
			{
				if (id.empty() == false) return true;
				for (const Npc* npc : who)
				{
					for (const NpcRecord& record : npc->GetMind().memory.Records())
					{
						if (record.kind == NpcRecordKind::Hazard && Alive(record.subject) != nullptr)
						{
							id = record.subject;
							return true;
						}
					}
				}
				return false;
			}

			// One step. False once it has gone off.
			bool Observe(const std::vector<Npc*>& who)
			{
				const ThrownProjectileBase* now = Alive(id);
				if (now == nullptr)
				{
					exploded = true;
					return false;
				}

				radius = now->HazardRadius();
				where = now->Position;
				clearance.assign(who.size(), 0.0f);
				for (size_t i = 0; i < who.size(); ++i)
					clearance[i] = Kit::Flat(who[i]->Position, where) - radius;
				return true;
			}
		};

		float Worst(const std::vector<float>& clearance)
		{
			float worst = 1.0e9f;
			for (float value : clearance) worst = std::min(worst, value);
			return worst;
		}

		// A stick of dynamite the player threw lands at a guard's feet: it is out of the blast before it goes off.
		void BlastFromPlayer(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& guard = *pack.guards[0];
			const float health = guard.Health;

			glm::vec3 flat = pack.floor - FloorOf(guard.Position);
			flat.y = 0.0f;
			const glm::vec3 from = guard.Position + glm::normalize(flat) * 2.0f + glm::vec3(0.0f, 0.4f, 0.0f);

			ThrownProjectileBase* stick = dynamic_cast<ThrownProjectileBase*>(Entity::Spawn("dynamiteProjectile"));
			if (stick == nullptr)
				ctx.Abort("could not spawn a stick of dynamite");
			stick->Throw(from, glm::vec3(0.0f), 3.0f, ctx.puppet.GetPlayer());
			stick->LoadAssetsIfNeeded();
			stick->Start();

			Stick tracked;
			tracked.id = stick->Id;
			const std::vector<Npc*> who = { &guard };

			const double thrownAt = ctx.Now();
			double moved = -1.0;
			while (ctx.Now() - thrownAt < 8.0)
			{
				if (tracked.Observe(who) == false) break;
				ctx.Step();
				const Snapshot* snapshot = ctx.probe.Find(guard.Name);
				if (moved < 0.0 && snapshot != nullptr && snapshot->speed > 1.5f) moved = ctx.Now() - thrownAt;
			}

			const float worst = Worst(tracked.clearance);
			ctx.Metric("seconds_to_start_running", moved);
			ctx.Metric("blast_clearance", worst);
			ctx.Check(tracked.exploded, "the stick goes off");
			ctx.Check(moved >= 0.0 && moved <= 1.2, "the guard runs within a moment of seeing it (%.2f s)", moved);
			ctx.Check(worst >= 0.0f, "and is %.1f m outside the %.1f m blast when it goes (%.1f m clear)", worst, tracked.radius, worst);
			ctx.Check(guard.Health >= health, "unhurt (%.0f of %.0f health)", guard.Health, health);
		}

		// A thrower's stick: the target hides, the thrower lobs a stick at where he was, never within reach of its own friends, and
		// a bystander at the spot gets out of the blast like it would from a stick the player threw.
		void BlastFromThrower(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, { "thrower" });
			Npc& thrower = *pack.guards[0];
			const NpcThrowTuning& throwing = thrower.GetProfile().fight.throwing;

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(pack.floor, 2.5f, World::YawDegrees(FloorOf(thrower.Position) - pack.floor) + 90.0f, 80.0f, spot, 1.0f) == false)
				ctx.Abort("no open ground 2.5 m from the player's start for a bystander");
			Npc& bystander = Kit::SpawnGuard(ctx, "bystander", spot, 0.0f, "", "civilian");

			std::vector<Npc*> who = pack.guards;
			who.push_back(&bystander);
			std::vector<float> health;
			for (const Npc* npc : who) health.push_back(npc->Health);

			Watch watch;
			Appear(ctx, pack);
			const bool opened = RunUntil(ctx, pack, watch, [&] { return Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad is in the fight");
			if (opened == false) return;

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			const double hiddenAt = ctx.Now();

			// He stays hidden: after a while the thrower is sent to throw.
			Stick tracked;
			const NpcFightStats* stats = thrower.GetFightStats();
			const bool airborne = RunUntil(ctx, pack, watch, [&] { return tracked.Find(who); }, throwing.campAfter + 25.0f);
			ctx.Metric("seconds_hidden_to_throw", airborne ? ctx.Now() - hiddenAt : -1.0);
			ctx.Check(airborne && stats->throws >= 1, "after %.0f s without sight of him the thrower lobs a stick at the place (%d thrown)", throwing.campAfter, stats->throws);
			if (airborne == false) return;

			const double thrownAt = ctx.Now();
			while (ctx.Now() - thrownAt < 8.0)
			{
				if (tracked.Observe(who) == false) break;
				ctx.Step();
				watch.Observe(ctx, pack);
			}

			const float worst = Worst(tracked.clearance);
			ctx.Metric("blast_clearance", worst);
			ctx.Check(tracked.exploded, "the stick goes off");
			ctx.Check(worst >= 0.0f, "everybody, the bystander too, is outside the %.1f m blast when it goes (%.1f m clear)", tracked.radius, worst);
			ctx.Check(Kit::Flat(tracked.where, pack.floor) <= 8.0f, "it lands at the place he was last seen (%.1f m from it)", Kit::Flat(tracked.where, pack.floor));
			bool unhurt = true;
			for (size_t i = 0; i < who.size(); ++i)
				unhurt = unhurt && who[i]->Health >= health[i];
			ctx.Check(unhurt, "and nobody of them is hurt by it");
			ctx.puppet.Park(hidden + Kit::FarAway);
			Fairness(ctx, pack, watch, "thrower");
		}

		// A gunman whose gun is aimed at it dodges: not when it is not aimed at, and not more often than the data allows.
		void Dodges(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& guard = *pack.guards[0];
			const NpcFightStats* stats = guard.GetFightStats();
			const NpcDodgeTuning& dodge = guard.GetProfile().fight.dodge;

			Watch watch;
			Appear(ctx, pack);

			// He looks away: nothing to dodge.
			const double lookAway = ctx.Now();
			while (ctx.Now() - lookAway < 15.0)
			{
				LookAt(ctx, guard.Position, ctx.puppet.Position());
				ctx.Step();
				watch.Observe(ctx, pack);
			}
			ctx.Check(stats->dodges == 0, "a player who looks elsewhere is not dodged (%d dodges)", stats->dodges);

			float fastest = 0.0f;
			const double aimedAt = ctx.Now();
			const double seconds = 30.0;
			while (ctx.Now() - aimedAt < seconds)
			{
				LookAt(ctx, ctx.puppet.Position(), guard.Position);
				ctx.Step();
				watch.Observe(ctx, pack);
				const Snapshot* snapshot = ctx.probe.Find(guard.Name);
				if (snapshot != nullptr) fastest = std::max(fastest, snapshot->speed);
			}

			const int most = static_cast<int>(seconds / dodge.cooldown) + 1;
			ctx.Metric("dodges", stats->dodges);
			ctx.Metric("dodge_speed", fastest);
			ctx.Check(stats->dodges >= 1, "with his gun aimed at it, it dodges (%d dodges)", stats->dodges);
			ctx.Check(stats->dodges <= most, "but not more than once in %.0f s (%d in %.0f s)", dodge.cooldown, stats->dodges, seconds);
			ctx.Check(fastest >= dodge.speed * 0.5f, "the dodge is a quick step (%.1f m/s at best, the data says %.0f)", fastest, dodge.speed);
			Fairness(ctx, pack, watch, "dodge");
		}

		// He is out of reach, in view: the squad shoots what it sees, nobody paths to where he cannot be reached, and when he
		// leaves the fight ends by the normal rules.
		void OutOfReach(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			Pack pack = Surround(ctx, 4);
			Watch before;
			Appear(ctx, pack);
			const bool opened = RunUntil(ctx, pack, before, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return;

			// Up in the air five metres above where he stood, in plain view.
			ctx.puppet.Park(pack.floor + glm::vec3(0.0f, 5.0f, 0.0f));
			const int shotsBefore = Sum(pack).shots;

			Watch watch;
			double flaggedAt = -1.0;
			float closest = 1.0e9f;
			int flanking = 0, approaching = 0, lapses = 0;
			const double parkedAt = ctx.Now();
			while (ctx.Now() - parkedAt < 25.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				const NpcSituation* situation = Find(SituationKind::Combat, ctx.puppet.Id());
				const CombatSituation* fight = dynamic_cast<const CombatSituation*>(situation);
				if (fight != nullptr && fight->Unreachable() && flaggedAt < 0.0) flaggedAt = ctx.Now();
				if (flaggedAt >= 0.0 && (fight == nullptr || fight->Unreachable() == false)) ++lapses;

				if (flaggedAt >= 0.0 && ctx.Now() - flaggedAt > 2.0)
				{
					flanking += CountRole(SituationKind::Combat, NpcRole::Flanker);
					approaching += CountRole(SituationKind::Combat, NpcRole::Approacher);
					for (const Npc* guard : pack.guards)
						closest = std::min(closest, Kit::Flat(guard->Position, pack.floor));
				}
			}

			ctx.Metric("seconds_to_unreachable", flaggedAt >= 0.0 ? flaggedAt - parkedAt : -1.0);
			ctx.Metric("closest_to_under_him", closest);
			ctx.Check(flaggedAt >= 0.0 && flaggedAt - parkedAt <= combat.unreachableAfter + combat.reachInterval + 3.0, "the fight sees that he cannot be reached (%.1f s after he rose)", flaggedAt - parkedAt);
			ctx.Check(Sum(pack).shots - shotsBefore >= 4, "they shoot him while they see him (%d shots)", Sum(pack).shots - shotsBefore);
			ctx.Check(lapses == 0, "and he stays out of reach for as long as he is up there (%d steps the fight thought otherwise)", lapses);
			ctx.Check(flanking == 0 && approaching == 0, "nobody is sent to flank or to approach him (%d flanking steps, %d approaching)", flanking, approaching);
			ctx.Check(closest >= 4.0f, "and nobody paths to the place under him (%.1f m at the closest)", closest);

			// He leaves: the fight ends by the usual rules.
			ctx.puppet.Park(pack.floor + Kit::FarAway);
			double ended = -1.0;
			const double leftAt = ctx.Now();
			while (ctx.Now() - leftAt < combat.liveTime + 6.0 && ended < 0.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);
				if (Find(SituationKind::Combat, ctx.puppet.Id()) == nullptr) ended = ctx.Now();
			}
			ctx.Metric("seconds_left_to_fight_over", ended >= 0.0 ? ended - leftAt : -1.0);
			ctx.Check(ended >= 0.0, "when he is gone the fight ends within %.0f s (%.1f s)", combat.liveTime + 6.0, ended - leftAt);
			Fairness(ctx, pack, watch, "out of reach");
		}

		// A guard A fights a player; a guard B who cannot see either of them hears A's shots. B learns where the shooting is (and
		// nothing about the player), runs to a post near it to support A, and fights only once it has seen the player itself.
		void AllyGunfire(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			Npc& shooter = *pack.guards[0];

			const std::vector<glm::vec3> eyes = { shooter.observer->position, pack.floor + glm::vec3(0.0f, 1.6f, 0.0f) };
			glm::vec3 spot;
			if (ctx.world.FindSpotHiddenFromAll(eyes, FloorOf(shooter.Position), 14.0f, 30.0f, spot) == false)
				ctx.Abort("no place 14 to 30 m from the shooter that neither it nor the player can see");

			Kit::SpawnTaskPoint(ctx, "post_hearer", spot);
			Npc& hearer = Kit::SpawnGuard(ctx, "hearer", FloorOf(spot), 0.0f, "post_hearer");
			ctx.Wait(2.0f);

			const std::string player = ctx.puppet.Id();
			const std::string fightRecord = "fight:" + shooter.Id;
			const glm::vec3 hearerStart = hearer.Position;
			const float startDistance = Kit::Flat(hearer.Position, shooter.Position);
			float closest = startDistance, walked = 0.0f;
			bool heard = false, supported = false, leaked = false, sawHim = false, identified = false, fought = false, fightBeforeSight = false;
			double heardAt = -1.0, supportedAt = -1.0, sawAt = -1.0, fightAt = -1.0;

			Watch watch;
			Appear(ctx, pack);
			const double began = ctx.Now();
			while (ctx.Now() - began < 25.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				if (sawHim == false && hearer.GetMind().Sees(player))
				{
					sawHim = true;
					sawAt = ctx.Now();
				}
				identified |= hearer.GetMind().SeesHostile();
				if (sawHim == false && hearer.GetMind().memory.Find(player, NpcRecordKind::Person) != nullptr) leaked = true;

				if (heard == false && hearer.GetMind().memory.Find(fightRecord, NpcRecordKind::Person) != nullptr)
				{
					heard = true;
					heardAt = ctx.Now();
				}

				if (supportedAt < 0.0 && heard && std::string(hearer.CurrentSkillId()) == "support") supportedAt = ctx.Now();
				supported = supportedAt >= 0.0;

				if (std::string(hearer.CurrentSkillId()) == "fight")
				{
					if (fightAt < 0.0) fightAt = ctx.Now();
					fought = true;
					fightBeforeSight |= sawHim == false;
				}
				closest = std::min(closest, Kit::Flat(hearer.Position, shooter.Position));
				walked = std::max(walked, Kit::Flat(hearer.Position, hearerStart));

			}

			const float reach = hearer.GetProfile().support.postMax + 3.0f;

			ctx.Metric("seconds_to_hear_the_fight", heard ? heardAt - began : -1.0);
			ctx.Metric("seconds_to_support", supportedAt >= 0.0 ? supportedAt - began : -1.0);
			ctx.Metric("hearer_walked", walked);
			ctx.Metric("hearer_closest_to_shooter", closest);
			ctx.Metric("seconds_to_see_him", sawAt >= 0.0 ? sawAt - began : -1.0);
			ctx.Metric("seconds_to_fight", fightAt >= 0.0 ? fightAt - began : -1.0);
			ctx.Check(heard, "the guard who cannot see them hears a friend's shots and knows where the fight is");
			ctx.Check(leaked == false, "and it knows nothing of the player before it sees him");
			ctx.Check(supported, "it goes to the friend's help (skill %s)", hearer.CurrentSkillId());
			ctx.Check(closest <= std::min(reach, startDistance - 4.0f) || sawHim, "it closes on the shooter: %.1f m from it at the nearest, from %.1f m (post within %.1f m)", closest, startDistance, reach);
			ctx.Check(fightBeforeSight == false, "it fights only after it has seen the player itself (saw him at %.1f s, fought from %.1f s)", sawAt - began, fightAt - began);
			ctx.Check(identified == false || fought, "and when it has made him out as an enemy it fights");
			Fairness(ctx, pack, watch, "ally gunfire");
		}

		// A place for a crouching player and a place for a gun where the gun's line to his chest is caught by the world and the eye line to his
		// head is not: a low wall in the way.
		bool FindLowWall(Ctx& ctx, const glm::vec3& around, const NpcFightTuning& fight, glm::vec3& targetOut, glm::vec3& guardOut)
		{
			for (float dx = -12.0f; dx <= 12.0f; dx += 3.0f)
			{
				for (float dz = -12.0f; dz <= 12.0f; dz += 3.0f)
				{
					glm::vec3 target;
					if (ctx.world.SnapToFloor(around + glm::vec3(dx, 0.0f, dz), target) == false || Kit::Flat(target, around + glm::vec3(dx, 0.0f, dz)) > 1.0f) continue;

					const glm::vec3 chest = target + glm::vec3(0.0f, 0.9f, 0.0f);
					const glm::vec3 head = target + glm::vec3(0.0f, 1.2f, 0.0f);

					for (float distance : { 10.0f, 12.0f, 8.0f })
					{
						for (float yaw = 0.0f; yaw < 360.0f; yaw += 30.0f)
						{
							glm::vec3 spot;
							if (ctx.world.FindClearSpot(target, distance, yaw, 10.0f, spot, 1.0f) == false) continue;

							const glm::vec3 floor = FloorOf(spot);
							const bool seen = Physics::LineTrace(floor + glm::vec3(0.0f, 1.6f, 0.0f), head, BodyType::WorldOpaque).hasHit == false;
							const auto block = Physics::SphereTrace(floor + glm::vec3(0.0f, 1.4f, 0.0f), chest, fight.lineRadius, BodyType::World);
							if (seen && block.hasHit && glm::distance(block.position, chest) > fight.lineTolerance)
							{
								targetOut = target;
								guardOut = floor;
								return true;
							}
						}
					}
				}
			}
			return false;
		}

		// One guard, the player crouched behind a low wall that the guard's eyes see over and its gun cannot shoot through: it does not stand
		// off for ever. Another post first, then it walks up on him with the gun up, and shoots as soon as the muzzle has a line to him (or
		// kicks him when it gets that close). The same fairness as in any fight.
		void WalksUp(Ctx& ctx)
		{
			Pack pack;
			const glm::vec3 start = Kit::CleanRoom(ctx);

			glm::vec3 floor;
			if (FindLowWall(ctx, start, NpcProfile::Get("guard").fight, pack.floor, floor) == false)
				ctx.Abort("no place where a low wall hides a crouching player from a gun and not from the eyes");

			Place(ctx, pack, { floor });
			ctx.Wait(3.0f);

			Npc& guard = *pack.guards[0];
			const NpcFightTuning& fight = guard.GetProfile().fight;
			const NpcFightStats* stats = guard.GetFightStats();
			const Player* player = ctx.puppet.GetPlayer();

			Watch watch;
			ctx.puppet.TeleportTo(pack.floor);
			ctx.puppet.Hold(Posture::CrouchStill);

			const bool identified = RunUntil(ctx, pack, watch, [&] { return guard.GetMind().SeesHostile(); }, 15.0f);
			ctx.Check(identified, "the guard identifies the crouching player over the wall");
			if (identified == false) return;

			const double identifiedAt = ctx.Now();
			const auto clear = [&]
			{
				const glm::vec3 aim = guard.AimPointAt(*ctx.puppet.GetPlayer(), fight.gun.bulletSpeed);
				const auto block = Physics::SphereTrace(guard.MuzzlePosition(), aim, fight.lineRadius, BodyType::World);
				return block.hasHit == false || glm::distance(block.position, aim) <= fight.lineTolerance;
			};
			const bool blockedAtFirst = clear() == false;
			ctx.Check(blockedAtFirst, "the gun has no line to him from its post");

			double walkUpAt = -1.0;
			double clearAt = -1.0;
			double reachedAt = -1.0;
			int shotsAtClear = 0;

			const bool shot = RunUntil(ctx, pack, watch, [&]
			{
				if (walkUpAt < 0.0 && stats->walkUps > 0) walkUpAt = ctx.Now();
				if (clearAt < 0.0 && clear()) { clearAt = ctx.Now(); shotsAtClear = stats->shots; }
				if (reachedAt < 0.0 && Kit::Flat(guard.Position, player->Position) <= fight.shoveDistance) reachedAt = ctx.Now();
				return (clearAt >= 0.0 && stats->shots > shotsAtClear) || stats->shoves > 0;
			}, 40.0f);

			ctx.Metric("seconds_to_walk_up", walkUpAt >= 0.0 ? walkUpAt - identifiedAt : -1.0);
			ctx.Metric("seconds_to_clear_line", clearAt >= 0.0 ? clearAt - identifiedAt : -1.0);
			ctx.Metric("seconds_to_shot_or_shove", shot ? ctx.Now() - identifiedAt : -1.0);
			ctx.Metric("metres_walked_up", Kit::Flat(floor, guard.Position));

			ctx.Check(walkUpAt >= 0.0, "it walks up on him (%.1f s after identifying him, %d other posts first)", walkUpAt - identifiedAt, stats->repositions);
			ctx.Check(clearAt >= 0.0 || reachedAt >= 0.0, "and it gets a clear line (%.1f s) or within shove range (%.1f s)", clearAt - identifiedAt, reachedAt - identifiedAt);
			ctx.Check(shot, "and then it shoots at him or kicks him (%d shots, %d kicks)", stats->shots, stats->shoves);

			Run(ctx, pack, watch, 4.0f);
			Fairness(ctx, pack, watch, "walk up");
		}

		// Six guards, the player hides out of sight: nobody stays frozen in the open round the place he was last seen. The holders
		// stand at the doorways and narrow passages of the search map (search.maxWatchers at most), the flanker goes round by a route
		// of the approach map, and everybody else moves on to search.
		void DoorwaySquad(Ctx& ctx)
		{
			const NpcSearchTuning& search = NpcSituationTuning::Get().search;

			Pack pack = Surround(ctx, 6, { 12.0f, 10.0f, 8.0f });
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Sum(pack).shots >= 6; }, 20.0f);
			ctx.Check(opened, "the squad is in the fight before he hides");
			if (opened == false) return;
			Run(ctx, pack, watch, 2.0f);

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");
			// He is seen on the way (where the guards last see him is near the place he hides in), then he is gone.
			ctx.puppet.TeleportTo(glm::mix(pack.floor, hidden, 0.7f));
			Run(ctx, pack, watch, 1.0f);
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);

			Run(ctx, pack, watch, 2.0f);
			std::vector<glm::vec3> early;
			for (const Npc* guard : pack.guards) early.push_back(guard->Position);
			Run(ctx, pack, watch, 8.0f);

			int frozen = 0, travelled = 0;
			for (size_t i = 0; i < pack.guards.size(); ++i)
			{
				const float moved = Kit::Flat(early[i], pack.guards[i]->Position);
				frozen += moved < 1.5f ? 1 : 0;
				travelled += moved >= 4.0f ? 1 : 0;
			}

			ctx.Metric("frozen_2_to_10_s_into_search", frozen);
			ctx.Metric("max_watchers", watch.maxWatchers);
			ctx.Metric("holders_at_chokes", static_cast<double>(watch.holders.size()));
			ctx.Check(watch.maxWatchers <= search.maxWatchers, "no more holders than the data allows (%d, at most %d)", watch.maxWatchers, search.maxWatchers);
			ctx.Check(watch.holders.empty() == false, "holders are posted: %zu posted at a doorway or narrow passage of the search map, looking at it", watch.holders.size());
			ctx.Check(watch.holdersOffChoke == 0, "and no holder posted anywhere else (%d steps)", watch.holdersOffChoke);
			ctx.Check(frozen <= search.maxWatchers + 1, "the rest are not frozen: %d of %zu stood still from 2 to 10 s after the search began (holders at most %d)", frozen, pack.guards.size(), search.maxWatchers);
			ctx.Check(travelled >= 2, "several moved on to look (%d went 4 m or more)", travelled);
			ctx.Check(watch.flanker, "and one goes round by a route outside the fight");
			ctx.puppet.Park(hidden + Kit::FarAway);
			Fairness(ctx, pack, watch, "doorway squad");
		}
	}

	void RegisterCombatScenarios()
	{
		Scenario scenario;
		scenario.tier = "combat";
		scenario.timeLimit = 300.0f;
		scenario.watchKnowledge = true;

		struct Entry { const char* name; ScenarioFn run; };
		const Entry entries[] = {
			{ "combat_engage", Engage },
			{ "combat_token_holders", TokenHolders },
			{ "combat_offscreen", Offscreen },
			{ "combat_reload", Reload },
			{ "combat_hit_chance", HitChance },
			{ "combat_close_in", CloseIn },
			{ "combat_target_hides", TargetHides },
			{ "combat_escape", Escape },
			{ "combat_run_away", RunAway },
			{ "combat_two_guards_hunt", TwoGuardsHunt },
			{ "combat_fly_up", FlyUp },
			{ "combat_leave_map", LeaveMap },
			{ "combat_alarm_with_bell", AlarmWithBell },
			{ "combat_alarm_without_bell", AlarmWithoutBell },
			{ "combat_pairs", Pairs },
			{ "combat_pain_ladder", PainLadder },
			{ "combat_swordsmen_attack", SwordsmenAttack },
			{ "combat_watchman_draws", WatchmanDraws },
			{ "combat_morale_breaks", MoraleBreaks },
			{ "combat_surrenders", Surrenders },
			{ "combat_blast_from_player", BlastFromPlayer },
			{ "combat_blast_from_thrower", BlastFromThrower },
			{ "combat_dodges", Dodges },
			{ "combat_out_of_reach", OutOfReach },
			{ "combat_ally_gunfire", AllyGunfire },
			{ "combat_doorway_squad", DoorwaySquad },
			{ "combat_walks_up_on_blocked_shot", WalksUp },
		};

		for (const Entry& entry : entries)
		{
			scenario.name = entry.name;
			scenario.run = entry.run;
			Register(scenario);
		}
	}
}

#endif
