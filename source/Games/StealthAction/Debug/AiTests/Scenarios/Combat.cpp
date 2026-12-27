// Tier "combat": ranged combat of the new `npc` guards (NPC_AI_DESIGN.md §17). A squad that sees an armed player fights him:
// who may aim to hit (tokens), when they shoot, what they do when he hides, closes in, flies off or leaves. The fairness rules
// of §17.5 are checked by what the guards counted themselves (NpcFightStats) and by what the player took.
//
// The walkthroughs of §22: case 3 is `combat_target_hides` (suppression at the last place seen, the holders at the chokes,
// the others on the move, no knowledge without perception), case 8 is `combat_close_in` plus `combat_hit_chance` (aim tell,
// a running target is harder to hit, the nearest backs off and shoves). Phase E adds the pain ladder, blades, blasts,
// targets out of reach, the gunfire of friends and a squad at a doorway.

#include "ScenarioKit.h"

#ifndef DISTRIBUTION

#include "../../../Entities/Npc/AlarmPoint.h"
#include "../../../Entities/Npc/Skills/SkillFight.h"
#include "../../../Entities/Npc/Spatial/PostQuery.h"
#include "../../../Entities/Player/Player.hpp"
#include "../../../Entities/Player/Weapons/Projectiles/ThrownProjectileBase.h"
#include "../../../UI/Player/UiNpcAwareness.h"

#include <MathHelper.hpp>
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
			std::vector<NpcBase*> guards;
			std::vector<glm::vec3> floors;   // where each stands (its post)
			glm::vec3 floor{};               // where the player stands to start the fight
		};

		// `classes` names the class of each guard in turn; the ones it does not name are plain guards.
		void Place(Ctx& ctx, Pack& pack, const std::vector<glm::vec3>& floors, const std::vector<const char*>& classes = {})
		{
			for (size_t i = 0; i < floors.size(); ++i)
			{
				const std::string post = "post_" + std::to_string(i);
				Kit::SpawnTaskPoint(ctx, post.c_str(), floors[i], "", 0.0f, World::YawDegrees(pack.floor - floors[i])); // the post faces the player's start, as the guard does
				const std::string name = "gunman_" + std::to_string(i);
				pack.guards.push_back(&Kit::SpawnGuard(ctx, name.c_str(), floors[i], World::YawDegrees(pack.floor - floors[i]), post, i < classes.size() ? classes[i] : "npc_guard"));
				pack.floors.push_back(floors[i]);
			}
		}

		// `count` guards round the spot the player starts on, each with a view of it and its own post, facing it. `together`: neighbours within earshot of
		// each other (a shout reaches the next, so they hunt him as one; the scenarios that count what one hunt may do need it).
		Pack Surround(Ctx& ctx, int count, const std::vector<float>& distances = { 12.0f, 10.0f, 8.0f }, const std::vector<const char*>& classes = {}, bool together = false)
		{
			Pack pack;
			pack.floor = Kit::CleanRoom(ctx);

			std::vector<glm::vec3> floors;
			bool found = false;
			for (float distance : distances)
			{
				for (float first : { 0.0f, 40.0f, 80.0f })
				{
					found = Ring(ctx, pack.floor, count, distance, first, floors, together ? NpcSituationTuning::Get().messages.shout.radius * 0.75f : 0.0f);
					if (found) break;
				}
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground with a view for %d guards round the player's start", count);

			Place(ctx, pack, floors, classes);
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

		// A hidden floor point (none of the guards sees it) between `minAway` and `maxAway` metres from `from`, found by looking round it.
		bool HiddenAway(Ctx& ctx, const glm::vec3& from, float minAway, float maxAway, glm::vec3& out)
		{
			const std::vector<glm::vec3> eyes = Kit::Eyes(ctx);
			for (float away = minAway; away <= maxAway; away += 2.0f)
			{
				for (float yaw = 0.0f; yaw < 360.0f; yaw += 30.0f)
				{
					const float angle = glm::radians(yaw);
					const glm::vec3 around = from + glm::vec3(std::sin(angle), 0.0f, std::cos(angle)) * away;
					glm::vec3 place;
					if (ctx.world.FindSpotHiddenFromAll(eyes, around, 4.0f, 2.5f, place) && Kit::Flat(place, from) >= minAway - 0.5f && Kit::Flat(place, from) <= maxAway)
					{
						out = place;
						return true;
					}
				}
			}
			return false;
		}

		const NpcSituation* Find(SituationKind kind, const std::string& subject)
		{
			const CombatCoordinator* director = CombatCoordinator::Get();
			const NpcSituation* situation = director ? director->FindSituation(kind, subject) : nullptr;
			return situation && situation->Finished() == false ? situation : nullptr;
		}

		int CountRole(SituationKind kind, NpcRole role)
		{
			int count = 0;
			if (CombatCoordinator::Get() == nullptr) return 0;
			for (const std::unique_ptr<NpcSituation>& situation : CombatCoordinator::Get()->Situations())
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
			if (CombatCoordinator::Get() == nullptr) return 0;
			for (const CombatCoordinator::BarkEntry& entry : CombatCoordinator::Get()->BarkLog())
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
			for (const NpcBase* guard : pack.guards)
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

		// The guards of the pack that are after the player are under one status.
		bool OneStatus(Ctx& ctx, const Pack& pack)
		{
			std::set<int> ids;
			for (const NpcBase* guard : pack.guards)
			{
				if (const TargetStatus* status = CombatCoordinator::Get()->StatusFor(guard->Id, ctx.puppet.Id()))
					ids.insert(status->id);
			}
			return ids.size() <= 1;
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
					NpcBase& guard = *pack.guards[i];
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
					if (CombatCoordinator::FindOrder(guard.Id, SituationKind::Combat, order, subject))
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
					const CombatCoordinator* director = CombatCoordinator::Get();
					if (director != nullptr && CombatCoordinator::FindOrder(guard.Id, SituationKind::Search, watchOrder, watchSubject)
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

				// The limits (tokens, watchers, runners) are those of one hunt: guards that each noticed him on their own are separate statuses with
				// their own situations until a shout reaches them (10.1), so they count from when the pack is one.
				if (OneStatus(ctx, pack))
				{
					maxShooters = std::max(maxShooters, CountRole(SituationKind::Combat, NpcRole::Shooter));
					maxWatchers = std::max(maxWatchers, CountRole(SituationKind::Search, NpcRole::Watcher));
					maxRunners = std::max(maxRunners, CountRole(SituationKind::Combat, NpcRole::AlarmRunner));
				}
				maxPartnered = std::max(maxPartnered, partnered);
			}

			int Seen() const
			{
				int count = 0;
				for (bool one : saw) count += one ? 1 : 0;
				return count;
			}
		};

		// Steps until none of the guards has seen him for `Kit::HideTime()` (the know window is over for all of them).
		bool WaitUnseen(Ctx& ctx, const Pack& pack, Watch& watch, float timeout)
		{
			double since = ctx.Now();
			const double start = ctx.Now();
			while (ctx.Now() - start < timeout)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				for (const NpcBase* guard : pack.guards)
				{
					if (guard->GetMind().SeesHostile()) since = ctx.Now();
				}

				if (ctx.Now() - since >= Kit::HideTime()) return true;
			}
			return false;
		}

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
			NpcBase& guard = *pack.guards[0];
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
			Pack pack = Surround(ctx, 5, { 12.0f, 10.0f, 8.0f }, {}, true);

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
			NpcBase& guard = *pack.guards[0];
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
			NpcBase& guard = *pack.guards[0];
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

		// The guard of a scenario that does not look at crouches does not hold any (the profile is put back when the scenario ends).
		struct NoDucks
		{
			NpcFightTuning& fight;
			std::array<float, 2> saved;

			explicit NoDucks(const NpcBase& guard) : fight(const_cast<NpcFightTuning&>(guard.GetProfile().fight)), saved(fight.duckTime) { fight.duckTime = { 0.0f, 0.0f }; }
			~NoDucks() { fight.duckTime = saved; }
		};

		// A gunman behind low cover crouches between bursts and when it loses its target, and every crouch is held for the data's duckTime
		// (17.7): it is not a flicker. A crouch may end early only for a hit, a shove, a new post, or a reload. No shot comes out of one.
		void DuckHolds(Ctx& ctx)
		{
			Pack pack;
			pack.floor = Kit::CleanRoom(ctx);
			const glm::vec3 playerEye = pack.floor + glm::vec3(0.0f, 1.6f, 0.0f);

			// A post with low cover from the player's eye, in his view when it stands.
			glm::vec3 post;
			bool found = false;
			for (float distance : { 9.0f, 7.0f, 11.0f, 13.0f, 6.0f })
			{
				for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 10.0f)
				{
					glm::vec3 spot;
					if (ctx.world.FindClearSpot(pack.floor, distance, yaw, 10.0f, spot, 1.0f) == false) continue;
					const glm::vec3 floor = FloorOf(spot);
					if (PostQuery::HasLowCover(floor, playerEye)) { post = floor; found = true; }
				}
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no post with low cover from the player's start");

			Place(ctx, pack, { post });
			ctx.Wait(3.0f);

			NpcBase& guard = *pack.guards[0];
			const NpcFightTuning& fight = guard.GetProfile().fight;
			const NpcFightStats* stats = guard.GetFightStats();

			Watch watch;
			Appear(ctx, pack);

			struct Episode { double since = -1.0; int shots = 0; int ends = 0; bool ended = false; };
			Episode episode;
			int episodes = 0, completed = 0, early = 0, shortHolds = 0, shotsInDucks = 0;
			double shortest = 1.0e9, longest = 0.0;
			int lastEnds = 0, lastRepositions = 0, lastShoves = 0, lastBackOffs = 0;
			glm::vec3 episodePost{};

			const int steps = static_cast<int>(120.0f / StepSeconds);
			for (int i = 0; i < steps; ++i)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				const double now = ctx.Now();
				const bool crouched = guard.CanAct() && guard.CrouchRequested() && std::string(guard.CurrentSkillId()) == "fight";
				const int ends = stats->repositions + stats->shoves + stats->backOffs + (stats->reloading ? 1000 : 0);

				NpcOrder order;
				std::string subject;
				const bool ordered = CombatCoordinator::FindOrder(guard.Id, SituationKind::Combat, order, subject);
				const glm::vec3 where = ordered ? order.destination : glm::vec3();

				if (crouched && episode.since < 0.0)
				{
					episode = Episode();
					episode.since = now;
					episode.shots = stats->shots;
					lastEnds = ends;
					episodePost = where;
					++episodes;
				}

				if (episode.since >= 0.0)
				{
					// Something that moves the body in the middle of it is a reason to end early.
					const bool reason = ends != lastEnds || ordered == false || order.cover == false || Kit::Flat(where, episodePost) > 0.5f;
					if (stats->ducked && stats->shots != episode.shots) shotsInDucks += stats->shots - episode.shots;
					episode.shots = stats->shots;

					if (reason && crouched == false)
					{
						++early;
						episode.since = -1.0;
					}
					else if (crouched == false)
					{
						const double held = now - episode.since;
						++completed;
						shortest = std::min(shortest, held);
						longest = std::max(longest, held);
						if (held < fight.duckTime[0] - 0.15) ++shortHolds;
						episode.since = -1.0;
					}
				}
			}

			ctx.Metric("duck_episodes", episodes);
			ctx.Metric("duck_completed", completed);
			ctx.Metric("duck_shortest_s", completed > 0 ? shortest : -1.0);
			ctx.Metric("duck_longest_s", completed > 0 ? longest : -1.0);
			ctx.Metric("duck_early_ends", early);

			ctx.Check(completed >= 2, "the gunman crouches behind its cover and stands up again (%d crouches seen through, %d ended early by a reason)", completed, early);
			ctx.Check(shortHolds == 0, "every crouch lasts at least %.1f s (shortest %.2f s of %d, longest %.2f s)", fight.duckTime[0], shortest, completed, longest);
			ctx.Check(shotsInDucks == 0, "no shot is fired from a crouch (%d)", shotsInDucks);
			ctx.Check(stats->shots >= 4, "it shoots between the crouches (%d shots)", stats->shots);
			Fairness(ctx, pack, watch, "duck");
		}

		// A running player is harder to hit than a standing one (§22 case 8: "while sprinting their hit chance is 0.45").
		void HitChance(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f });
			NpcBase& guard = *pack.guards[0];
			const NpcFightStats* stats = guard.GetFightStats();

			// This is about hit chances, not crouches: the guard's 3 to 5 s holds behind its cover (17.7) leave too few rolls against a runner.
			NoDucks noDucks(guard);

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
			NpcBase& guard = *pack.guards[0];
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
			for (const NpcBase* guard : pack.guards)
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
			ctx.Wait(Kit::HideTime());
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
				for (const NpcBase* guard : pack.guards)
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
			ctx.Check(CombatCoordinator::Get()->Situations().empty(), "and no situation is left open (%zu)", CombatCoordinator::Get()->Situations().size());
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
				for (const NpcBase* guard : pack.guards)
					count += std::string(guard->CurrentSkillId()) == "fight" ? 1 : 0;
				return count;
			};
			ctx.Check(ctx.WaitUntil([&] { return fighting() == 0; }, 3.0f), "and nobody is still in the fight skill a moment later (%d)", fighting());
			ctx.Check(Sum(pack).withoutSight == 0, "they never fired without a view (%d)", Sum(pack).withoutSight);
			(void)shotsBefore;

			// Everything quiet again.
			const bool calm = ctx.WaitUntil([&] {
				if (CombatCoordinator::Get()->Situations().empty() == false) return false;
				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					if (std::string(pack.guards[i]->CurrentSkillId()) != "routine") return false;
				}
				return true;
			}, search.timeout + 90.0f);
			ctx.Check(calm, "the squad goes back to its routine");
			if (calm == false) return;

			// Back in the open in front of them (in front of the first guard, along where it faces now: the search left them turned every way):
			// a new sighting, with detection time.
			{
				const NpcBase& guard = *pack.guards[0];
				const glm::vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(guard.mesh->Rotation));
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(FloorOf(guard.Position), 9.0f, World::YawDegrees(forward), 25.0f, spot, 1.5f) == false &&
					ctx.world.FindClearSpot(FloorOf(guard.Position), 6.0f, World::YawDegrees(forward), 25.0f, spot, 1.5f) == false)
					ctx.Abort("no open ground in front of the guard");
				ctx.puppet.TeleportTo(FloorOf(spot));
				ctx.puppet.Hold(Posture::Still);
			}
			const double backAt = ctx.Now();
			const bool detected = RunUntil(ctx, pack, watch, [&] {
				for (const NpcBase* guard : pack.guards)
				{
					if (guard->GetMind().SeesHostile()) return true;
				}
				return false;
			}, 20.0f);
			const double seconds = ctx.Now() - backAt;

			if (detected == false)
			{
				for (const NpcBase* guard : pack.guards)
					ctx.Info("%s: skill %s (%s), alert %s, %.1f m from him, sees %d, acts %d, gaze %.0f degrees off, line of sight %d", guard->Name.c_str(), guard->CurrentSkillId(), guard->CurrentSkillDescription(ctx.Now()).c_str(), NpcAlertName(guard->GetMind().alert),
						Kit::Flat(guard->Position, ctx.puppet.Position()), guard->GetMind().Sees(ctx.puppet.Id()) ? 1 : 0, guard->CanAct() ? 1 : 0,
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
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, {}, true);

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
			for (const NpcBase* guard : pack.guards)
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

			// The fight holds for `combatHold` after he is lost first (10.1); then the hunt: it never sends a searcher nearer than
			// `huntNoCloserThan` to where he really is, so "close" is that and a few metres.
			const NpcStatusTuning& status = NpcSituationTuning::Get().status;
			const double window = status.combatHold + 45.0;
			const float close = status.huntNoCloserThan + 4.0f;

			while (ctx.Now() - began < window)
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
					const bool holds = CombatCoordinator::FindOrder(pack.guards[i]->Id, SituationKind::Search, order, subject) && order.role == NpcRole::Watcher;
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
			ctx.Check(closest < close, "one of the two gets within %.0f m of the hidden puppet within %.0f s (closest %.1f m)", close, window, closest);
			ctx.Check(longestStill <= 8.0, "neither stands still more than 8 s while the search is on, unless it holds a doorway (%.1f s)", longestStill);
			ctx.puppet.Park(hidden + Kit::FarAway);
			Fairness(ctx, pack, watch, "two guards");
		}

		// ── Phase E: pain, blades, blasts, targets out of reach, gunfire of friends ──────────────────────────────────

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

		// What a hit does to a guard (17.8): any hit of over 50 damage throws it down; a bullet in the calf makes it limp; no bullet stuns
		// the body; a blow (a blade, a blast) plays the whole stun clip once, and a second blow while it plays does not start it again.
		void PainRules(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::CleanRoom(ctx);

			std::vector<glm::vec3> floors;
			bool found = false;
			for (float distance : { 7.0f, 5.0f, 9.0f })
			{
				found = Ring(ctx, floor, 4, distance, 0.0f, floors);
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground for four guards round the start");

			NpcBase* guards[4];
			for (int i = 0; i < 4; ++i)
			{
				const std::string name = "victim_" + std::to_string(i);
				guards[i] = &Kit::SpawnGuard(ctx, name.c_str(), floors[static_cast<size_t>(i)], World::YawDegrees(floor - floors[static_cast<size_t>(i)]));
			}
			ctx.Wait(3.0f);

			// What a hit by a gun is to the NPC: the weapon entity says it was a bullet.
			Entity bullet;
			bullet.ClassName = "bullet";
			const glm::vec3 forward(0.0f, 0.0f, 1.0f);

			guards[0]->OnPointDamage(10.0f, guards[0]->Position, forward, "calf_l", nullptr, &bullet);
			ctx.Check(ctx.WaitUntil([&] { return guards[0]->Reaction() != nullptr && guards[0]->Reaction()->Limps(); }, 0.5f), "a bullet in the calf makes the guard limp");
			ctx.Check(guards[0]->IsKnockedDown() == false && guards[0]->GetPainStats().knockdowns == 0, "and does not throw it down by itself");

			guards[1]->OnPointDamage(20.0f, guards[1]->Position, forward, "spine_02", nullptr, &bullet);
			ctx.Wait(1.0f);
			ctx.Check(guards[1]->GetPainStats().stuns == 0 && guards[1]->IsKnockedDown() == false, "a bullet in the body does nothing to it: no stun, no fall");

			guards[2]->OnPointDamage(52.0f, guards[2]->Position, forward, "spine_02", nullptr, &bullet);
			ctx.Check(guards[2]->IsDead() || ctx.WaitUntil([&] { return guards[2]->IsKnockedDown(); }, 1.0f), "a bullet of over 50 damage throws it down");

			const double at = ctx.Now();
			guards[3]->OnDamage(20.0f, nullptr);
			ctx.Check(ctx.WaitUntil([&] { return guards[3]->InPain(); }, 0.25f), "a blow stuns it at once (%.2f s)", ctx.Now() - at);
			ctx.Check(guards[3]->IsPlayingActionAnimation(), "with the stun clip");
			ctx.Wait(0.2f);
			guards[3]->OnDamage(20.0f, nullptr);
			const double stunned = ctx.Now() - at + HowLong(ctx, [&] { return guards[3]->InPain(); }, 6.0f);
			ctx.Metric("seconds_stunned", stunned);
			ctx.Check(stunned >= 0.5 && stunned <= 4.0, "the stun lasts its clip (%.2f s)", stunned);
			ctx.Check(guards[3]->GetPainStats().stuns == 2 && guards[3]->IsKnockedDown() == false, "a second blow while it plays is a stun too, but does not start the clip again");
		}

		// A blow keeps to its clip, played at its own speed (17.8): the blade can land in a window round the clip's hit event
		// (sword_attack_main: attack_sword_normal at 0.634 s), and the swing is over when the clip is.
		void MeleeLandsOnClipEvent(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 6.0f, 8.0f, 10.0f }, { "npc_guard_melee" });
			NpcBase& guard = *pack.guards[0];
			Appear(ctx, pack);

			const bool swung = ctx.WaitUntil([&] { return guard.GetBody().Melee().Phase() != MeleePhase::Idle; }, 25.0f);
			ctx.Check(swung, "the swordsman swings at him");
			if (swung == false) return;

			const double start = guard.GetBody().Melee().Stats().lastStart;
			double activeFrom = -1.0, activeTo = -1.0;
			while (guard.GetBody().Melee().Phase() != MeleePhase::Idle && ctx.Now() - start < 4.0)
			{
				if (guard.GetBody().Melee().Phase() == MeleePhase::Active)
				{
					if (activeFrom < 0.0) activeFrom = ctx.Now() - start;
					activeTo = ctx.Now() - start;
				}
				ctx.Step();
			}
			const double ended = ctx.Now() - start;

			const double middle = (activeFrom + activeTo) * 0.5;
			const double frame = 1.0 / 30.0;
			ctx.Metric("melee_hit_middle", middle);
			ctx.Check(activeFrom >= 0.0 && std::abs(middle - 0.634) <= frame * 1.5, "the blade lands round the clip's hit frame at 0.634 s (window %.3f to %.3f s)", activeFrom, activeTo);
			ctx.Check(ended > activeTo + 0.2, "and the swing lasts as long as the clip (%.2f s)", ended);
		}

		// Three swordsmen against a gunman: one swings at a time, with a gap, only at somebody who can see them, and a blow once
		// committed does not turn.
		void SwordsmenAttack(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, { "npc_guard_melee", "npc_guard_melee", "npc_guard_melee" }, true);
			const NpcMeleeTuning& tuning = pack.guards[0]->GetProfile().melee;
			Player* player = ctx.puppet.GetPlayer();

			Watch watch;
			Appear(ctx, pack);

			const size_t count = pack.guards.size();
			std::vector<double> seen(count, -1.0e9);
			std::vector<double> starts;
			int outside = 0, maxSwinging = 0, maxHolders = 0;
			const double began = ctx.Now();

			auto attacks = [&] {
				int sum = 0;
				for (const NpcBase* guard : pack.guards) sum += guard->GetMeleeStats().attacks;
				return sum;
			};

			while (ctx.Now() - began < 90.0 && attacks() < 6)
			{
				// The player faces the nearest of them, as one in a fight does.
				const NpcBase* nearest = nullptr;
				for (const NpcBase* guard : pack.guards)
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
					NpcBase& guard = *pack.guards[i];
					const NpcMeleeStats& stats = guard.GetMeleeStats();
					if (stats.lastStart != seen[i])
					{
						seen[i] = stats.lastStart;
						starts.push_back(stats.lastStart);
						ctx.Info("%s swings (%s) from %.1f m", guard.Name.c_str(), guard.GetBody().Melee().Attack().c_str(), Kit::Flat(guard.Position, ctx.puppet.Position()));

						// A swing out of his view is allowed when the blade is in reach and he has no blade in reach in his view (17.8): only the
						// swings that broke that rule are counted.
						if (player != nullptr && FightSkill::OutsideView(*player, guard.Position, tuning.viewAngle))
						{
							bool inReachInView = false;
							for (const NpcBase* other : pack.guards)
							{
								if (other->CanAct() == false || Kit::Flat(other->Position, ctx.puppet.Position()) > tuning.attackRange + 0.3f) continue;
								if (FightSkill::OutsideView(*player, other->Position, tuning.viewAngle) == false) inReachInView = true;
							}

							if (inReachInView == false) ++outside;
						}
					}

					const MeleePhase phase = guard.GetBody().Melee().Phase();
					swinging += (phase == MeleePhase::Windup || phase == MeleePhase::Commit || phase == MeleePhase::Active) ? 1 : 0;
				}

				maxSwinging = std::max(maxSwinging, swinging);
				if (OneStatus(ctx, pack)) maxHolders = std::max(maxHolders, CountRole(SituationKind::Combat, NpcRole::MeleeAttacker)); // one hunt's tokens (see Watch)
			}

			if (attacks() < 6)
			{
				for (const NpcBase* guard : pack.guards)
					ctx.Info("%s: skill %s (%s), %.1f m from him, blade %s, %s", guard->Name.c_str(), guard->CurrentSkillId(), guard->CurrentSkillDescription(ctx.Now()).c_str(), Kit::Flat(guard->Position, ctx.puppet.Position()),
						MeleePhaseName(guard->GetBody().Melee().Phase()), guard->CanAct() ? "acting" : "cannot act");
			}

			std::sort(starts.begin(), starts.end());
			double smallestGap = 1.0e9;
			for (size_t i = 1; i < starts.size(); ++i)
				smallestGap = std::min(smallestGap, starts[i] - starts[i - 1]);

			float drift = 0.0f;
			int landed = 0;
			for (const NpcBase* guard : pack.guards)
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
			ctx.Check(watch.Seen() >= 1, "they see him");
		}

		// A blade in reach always gets to swing (17.8): three swordsmen close in, the player stands still and looks away from the nearest one,
		// so the one behind him is in reach and out of his view; one of them starts a swing soon after.
		void MeleeInReachSwings(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, { "npc_guard_melee", "npc_guard_melee", "npc_guard_melee" }, true);
			const NpcMeleeTuning& tuning = pack.guards[0]->GetProfile().melee;
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			Watch watch;
			Appear(ctx, pack);

			Player* player = ctx.puppet.GetPlayer();
			const size_t count = pack.guards.size();
			std::vector<double> seen(count, -1.0e9);
			double inReachAt = -1.0;   // the first step a blade was in reach and out of his view
			double swungAt = -1.0;     // ...and one of them started a swing from there
			float closest = 1.0e9f;
			const double began = ctx.Now();

			// Whether a blade is within reach of the puppet and outside what he looks at.
			auto outOfReachView = [&](const NpcBase& guard)
			{
				return guard.CanAct() && Kit::Flat(guard.Position, ctx.puppet.Position()) <= tuning.attackRange + 0.3f
					&& player != nullptr && FightSkill::OutsideView(*player, guard.Position, tuning.viewAngle);
			};

			while (ctx.Now() - began < 60.0 && swungAt < 0.0)
			{
				// The player faces away from the nearest of them: the one behind him is in reach and out of his view.
				const NpcBase* nearest = nullptr;
				for (const NpcBase* guard : pack.guards)
				{
					if (guard->CanAct() == false) continue;
					closest = std::min(closest, Kit::Flat(guard->Position, ctx.puppet.Position()));
					if (nearest == nullptr || Kit::Flat(guard->Position, ctx.puppet.Position()) < Kit::Flat(nearest->Position, ctx.puppet.Position()))
						nearest = guard;
				}

				if (nearest != nullptr)
				{
					glm::vec3 away = ctx.puppet.Position() - nearest->Position;
					away.y = 0.0f;
					if (glm::length(away) > 0.05f)
						LookAt(ctx, ctx.puppet.Position(), ctx.puppet.Position() + glm::normalize(away) * 10.0f);
				}

				ctx.Step();
				watch.Observe(ctx, pack);

				if (inReachAt < 0.0)
				{
					for (const NpcBase* guard : pack.guards)
						if (outOfReachView(*guard)) { inReachAt = ctx.Now(); break; }
				}

				for (size_t i = 0; i < count; ++i)
				{
					NpcBase& guard = *pack.guards[i];
					if (guard.GetMeleeStats().lastStart == seen[i]) continue;
					seen[i] = guard.GetMeleeStats().lastStart;

					if (inReachAt >= 0.0 && outOfReachView(guard)) swungAt = ctx.Now();
				}
			}

			ctx.Metric("seconds_to_reach", inReachAt >= 0.0 ? inReachAt - began : -1.0);
			ctx.Metric("seconds_from_reach_to_swing", swungAt >= 0.0 && inReachAt >= 0.0 ? swungAt - inReachAt : -1.0);
			ctx.Metric("closest_m", closest);

			ctx.Check(inReachAt >= 0.0, "a swordsman gets within reach of him behind his back (the closest %.1f m, reach %.1f m)", closest, tuning.attackRange + 0.3f);
			if (inReachAt < 0.0) return;

			ctx.Check(swungAt >= 0.0, "and one of them in reach starts a swing he cannot see within %.1f s of it (%.2f s)", combat.attackGap + 2.0f, swungAt - inReachAt);
			ctx.Check(swungAt >= 0.0 && swungAt - inReachAt <= combat.attackGap + 2.0f, "and it comes within the gap between swings plus 2 s (%.2f s)", swungAt - inReachAt);
			ctx.Check(watch.Seen() >= 1, "they see him");
		}

		// The shooters are not changed by the blades (17.8): a swordsman in reach swings and the gunmen go on shooting beside him.
		void GunmenShootBesideMelee(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, { "npc_guard_melee", "npc_guard", "npc_guard" }, true);
			const NpcMeleeTuning& tuning = pack.guards[0]->GetProfile().melee;
			NpcBase& swordsman = *pack.guards[0];

			auto shots = [&]
			{
				int total = 0;
				for (size_t i = 1; i < pack.guards.size(); ++i)
					if (const NpcFightStats* stats = pack.guards[i]->GetFightStats()) total += stats->shots;
				return total;
			};

			// A gunman crouches behind cover between his bursts (17.7), so the count is taken once one of them has just fired: the six
			// seconds are then spent inside a burst and not inside a crouch.
			auto justFired = [&]
			{
				for (size_t i = 1; i < pack.guards.size(); ++i)
				{
					const NpcFightStats* stats = pack.guards[i]->GetFightStats();
					if (stats != nullptr && Time::GameTime - stats->lastShotTime < 0.5) return true;
				}
				return false;
			};

			Watch watch;
			Appear(ctx, pack);

			const bool reached = RunUntil(ctx, pack, watch, [&] { return Kit::Flat(swordsman.Position, ctx.puppet.Position()) <= tuning.attackRange + 0.3f; }, 40.0f);
			ctx.Check(reached, "the swordsman gets within reach (%.1f m, reach %.1f m)", Kit::Flat(swordsman.Position, ctx.puppet.Position()), tuning.attackRange + 0.3f);
			if (reached == false) return;

			const bool firing = RunUntil(ctx, pack, watch, justFired, 20.0f);
			ctx.Check(firing, "and the gunmen go on shooting at him while the blade is in reach");
			if (firing == false) return;

			const int before = shots();
			const double lastStart = swordsman.GetMeleeStats().lastStart;
			const bool swung = RunUntil(ctx, pack, watch, [&] { return swordsman.GetMeleeStats().lastStart != lastStart; }, 6.0f);
			const int after = shots();

			ctx.Metric("gunmen_shots_while_in_reach", after - before);
			ctx.Check(swung, "the blade in reach swings (%s)", swordsman.CurrentSkillDescription(ctx.Now()).c_str());
			ctx.Check(after > before, "and the gunmen shoot beside it (%d shots in the 6 s)", after - before);
			ctx.Check(watch.Seen() >= 1, "they see him");
		}

		// The hybrid guard is a gunman until the player is close: then the sword is out; it goes back when he is away.
		void HybridDraws(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 1, { 12.0f, 10.0f }, { "npc_guard_hybrid" });
			NpcBase& guard = *pack.guards[0];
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
			bool Find(const std::vector<NpcBase*>& who)
			{
				if (id.empty() == false) return true;
				for (const NpcBase* npc : who)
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
			bool Observe(const std::vector<NpcBase*>& who)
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
			NpcBase& guard = *pack.guards[0];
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
			const std::vector<NpcBase*> who = { &guard };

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
					for (const NpcBase* guard : pack.guards)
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
			NpcBase& shooter = *pack.guards[0];

			const std::vector<glm::vec3> eyes = { shooter.observer->position, pack.floor + glm::vec3(0.0f, 1.6f, 0.0f) };
			glm::vec3 spot;
			if (ctx.world.FindSpotHiddenFromAll(eyes, FloorOf(shooter.Position), 14.0f, 30.0f, spot) == false)
				ctx.Abort("no place 14 to 30 m from the shooter that neither it nor the player can see");

			Kit::SpawnTaskPoint(ctx, "post_hearer", spot);
			NpcBase& hearer = Kit::SpawnGuard(ctx, "hearer", FloorOf(spot), 0.0f, "post_hearer");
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

		// Places around the player's first one where he can stand (the scenario tries each: the gun's line to a crouching player is only known
		// from where the guard stands at that moment).
		std::vector<glm::vec3> CrouchSpotCandidates(Ctx& ctx, const glm::vec3& around)
		{
			std::vector<glm::vec3> spots;

			for (float distance : { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f })
			{
				for (float yaw = 0.0f; yaw < 360.0f; yaw += 15.0f)
				{
					glm::vec3 spot, floor;
					if (ctx.world.FindClearSpot(around, distance, yaw, 10.0f, spot, 1.0f) && ctx.world.SnapToFloor(spot, floor))
						spots.push_back(floor);
				}
			}
			return spots;
		}

		// One guard in a fight, the player then crouches where its eyes see him over a low wall and its gun cannot shoot through: it does not
		// stand off for ever. The shooter reports the blocked shot itself (no injection): the first report asks for another post, a second one
		// soon after (the other post was no better) makes it the checker (17.7), who goes round to a post with a line and shoots from there.
		void CheckOnBlockedShot(Ctx& ctx)
		{
			Pack pack;
			const glm::vec3 start = Kit::CleanRoom(ctx);

			glm::vec3 floor;
			if (FindLowWall(ctx, start, NpcFightTuning{}, pack.floor, floor) == false)
				ctx.Abort("no place where a low wall hides a crouching player from a gun and not from the eyes");

			Place(ctx, pack, { floor });
			ctx.Wait(3.0f);

			NpcBase& guard = *pack.guards[0];
			const NpcFightTuning& fight = guard.GetProfile().fight;
			const NpcFightStats* stats = guard.GetFightStats();
			const int reportsBefore = stats->blockedReports;

			Watch watch;
			ctx.puppet.TeleportTo(pack.floor);
			ctx.puppet.Hold(Posture::CrouchStill);

			const bool identified = RunUntil(ctx, pack, watch, [&] { return guard.GetMind().SeesHostile(); }, 15.0f);
			ctx.Check(identified, "the guard identifies the crouching player over the wall");
			if (identified == false) return;

			// It settles where it fights from; then he moves to where that post has no line to him.
			const bool settled = RunUntil(ctx, pack, watch, [&] { return stats->shots >= 1; }, 20.0f);
			ctx.Check(settled, "the guard settles at a post and shoots");
			if (settled == false) return;

			const auto clear = [&]
			{
				const glm::vec3 aim = guard.AimPointAt(*ctx.puppet.GetPlayer(), fight.gun.bulletSpeed);
				const auto block = Physics::SphereTrace(guard.MuzzlePosition(), aim, fight.lineRadius, BodyType::World);
				return block.hasHit == false || glm::distance(block.position, aim) <= fight.lineTolerance;
			};

			// A place where he, crouched, is seen over the wall and the gun cannot shoot through it.
			bool hidden = false;
			for (const glm::vec3& spot : CrouchSpotCandidates(ctx, pack.floor))
			{
				const glm::vec3 crouchAim = spot + glm::vec3(0.0f, 0.3f, 0.0f);
				const auto block = Physics::SphereTrace(guard.MuzzlePosition(), crouchAim, fight.lineRadius, BodyType::World);
				if (block.hasHit == false || glm::distance(block.position, crouchAim) <= fight.lineTolerance) continue;
				if (Physics::LineTrace(guard.Position + glm::vec3(0.0f, 0.6f, 0.0f), spot + glm::vec3(0.0f, 0.8f, 0.0f), BodyType::WorldOpaque).hasHit) continue;

				ctx.puppet.TeleportTo(spot);
				ctx.puppet.Hold(Posture::CrouchStill);
				Run(ctx, pack, watch, 1.0f);

				if (clear() == false && guard.GetMind().Sees(ctx.puppet.Id()))
				{
					hidden = true;
					break;
				}
			}
			if (hidden == false)
				ctx.Abort("no place near the guard where a low wall stops its gun and not its eyes");

			// A check sent while he was being moved about (a look where he was lost) is over before the shooter's own reports are counted.
			const auto checking = [&]
			{
				NpcOrder order;
				std::string subject;
				return CombatCoordinator::FindOrder(guard.Id, SituationKind::Combat, order, subject) && order.role == NpcRole::Checker;
			};
			RunUntil(ctx, pack, watch, [&] { return checking() == false; }, NpcSituationTuning::Get().combat.checkMaxTime);
			const double movedAt = ctx.Now();

			double checkAt = -1.0;
			double secondReportAt = -1.0;
			int shotsAtClear = -1;
			const bool shot = RunUntil(ctx, pack, watch, [&]
			{
				NpcOrder order;
				std::string subject;
				if (checkAt < 0.0 && CombatCoordinator::FindOrder(guard.Id, SituationKind::Combat, order, subject) && order.role == NpcRole::Checker && order.closeIn == false) checkAt = ctx.Now();
				if (secondReportAt < 0.0 && stats->blockedReports >= reportsBefore + 2) secondReportAt = ctx.Now();
				if (shotsAtClear < 0 && clear()) shotsAtClear = stats->shots;
				return shotsAtClear >= 0 && (stats->shots > shotsAtClear || stats->shoves > 0);
			}, 40.0f);

			ctx.Metric("blocked_reports", stats->blockedReports - reportsBefore);
			ctx.Metric("seconds_to_second_report", secondReportAt >= 0.0 ? secondReportAt - movedAt : -1.0);
			ctx.Metric("seconds_to_check", checkAt >= 0.0 ? checkAt - movedAt : -1.0);
			ctx.Metric("seconds_to_shot", shot ? ctx.Now() - movedAt : -1.0);
			ctx.Check(secondReportAt >= 0.0 && checkAt >= secondReportAt, "its own second blocked report makes it the checker (%d reports, checker %s)", stats->blockedReports - reportsBefore, checkAt >= 0.0 ? "yes" : "no");
			ctx.Check(shot, "and it does not stand off for ever: it gets a line to him and shoots (%d shots, %d kicks)", stats->shots, stats->shoves);

			Run(ctx, pack, watch, 4.0f);
			Fairness(ctx, pack, watch, "blocked shot");
		}

		// The rule of the blocked shot (17.7): the first shot reported blocked asks for another post, a second one soon after (a different post
		// was no better) makes the shooter the checker, one at a time, and the other fighters are not touched.
		void BlockedShotsSendTheChecker(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			// Side by side, so both are in one fight: far apart each opens a fight of its own, and the test would hold the other one's.
			Pack pack = Surround(ctx, 2, { 12.0f, 10.0f, 8.0f }, {}, true);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return;

			NpcSituation* fight = const_cast<NpcSituation*>(Find(SituationKind::Combat, ctx.puppet.Id()));
			CombatCoordinator& director = *CombatCoordinator::Get();
			const auto role = [&](const NpcBase& npc)
			{
				NpcOrder order;
				std::string subject;
				return CombatCoordinator::FindOrder(npc.Id, SituationKind::Combat, order, subject) ? order.role : NpcRole::None;
			};

			fight->OnProgress(director, pack.guards[0]->Id, NpcProgress::Blocked, ctx.Now());
			ctx.Check(role(*pack.guards[0]) != NpcRole::Checker, "the first blocked shot is another post, not the check");

			Run(ctx, pack, watch, 1.5f);
			fight->OnProgress(director, pack.guards[0]->Id, NpcProgress::Blocked, ctx.Now());
			ctx.Check(role(*pack.guards[0]) == NpcRole::Checker, "a second one within %.0f s makes it the checker (%s)", combat.checkBlockedWindow, NpcRoleName(role(*pack.guards[0])));

			fight->OnProgress(director, pack.guards[1]->Id, NpcProgress::Blocked, ctx.Now());
			Run(ctx, pack, watch, 0.2f);
			fight->OnProgress(director, pack.guards[1]->Id, NpcProgress::Blocked, ctx.Now());
			ctx.Check(CountRole(SituationKind::Combat, NpcRole::Checker) == 1, "only one checker at a time (%d; first %s, second %s)", CountRole(SituationKind::Combat, NpcRole::Checker), NpcRoleName(role(*pack.guards[0])), NpcRoleName(role(*pack.guards[1])));

			// The walk up ends when the checker has its line, and it fights from there; the fight goes on.
			const bool done = RunUntil(ctx, pack, watch, [&] { return role(*pack.guards[0]) != NpcRole::Checker; }, combat.checkMaxTime + 5.0f);
			ctx.Check(done, "the checker's job ends (%s)", NpcRoleName(role(*pack.guards[0])));
			ctx.puppet.Park(pack.floor + Kit::FarAway);
			Fairness(ctx, pack, watch, "checker");
		}

		// ── Phase K: losing sight, the status of the hunt, detection shared in contact ─────────────────────────────

		float MeterOf(const NpcBase& npc, const std::string& subject)
		{
			for (const NpcBase::HudMeter& meter : npc.GetHudMeters())
			{
				if (meter.subject == subject) return meter.value;
			}
			return 0.0f;
		}

		const TargetStatus* StatusOf(Ctx& ctx)
		{
			return CombatCoordinator::Get()->StatusOfSubject(ctx.puppet.Id());
		}

		// Two places out of the sight of every guard, `minAway` to `maxAway` metres apart, near where the player stood.
		bool TwoHidingPlaces(Ctx& ctx, const Pack& pack, glm::vec3& first, glm::vec3& second, float minAway = 4.5f, float maxAway = 14.0f)
		{
			if (HidingPlace(ctx, pack, first) == false) return false;

			return HiddenAway(ctx, first, minAway, maxAway, second);
		}

		// A guard that lost him to view keeps his place for the know window, then the place is frozen: what it holds is where he was a moment
		// after it lost him, and not where he is later (NPC_AI_DESIGN.md 4.1, 17.7).
		void KnowWindow(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			Pack pack = Surround(ctx, 1);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the guard fights him");
			if (opened == false) return;

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that the guard cannot see");

			// He is out of its sight at once, and a moment later a long way off (out of sight there too): inside the window it follows him.
			const glm::vec3 first = hidden + Kit::FarAway;
			const glm::vec3 second = first + glm::vec3(80.0f, 0.0f, 0.0f);

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			const double lostAt = Time::GameTime;
			Run(ctx, pack, watch, 0.4f);
			ctx.puppet.Park(first);
			Run(ctx, pack, watch, 0.5f);

			const NpcRecord* record = pack.guards[0]->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(record != nullptr, "the guard holds a record of him");
			if (record == nullptr) return;
			ctx.Check(Kit::Flat(record->position, first) <= 3.5f, "it follows him inside the window (%.1f m from where he went)", Kit::Flat(record->position, first));

			// Past the window he is somewhere else again, and it does not know.
			Run(ctx, pack, watch, combat.knowWindow);
			ctx.puppet.Park(second);
			Run(ctx, pack, watch, 1.5f);

			record = pack.guards[0]->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(record != nullptr, "the guard still holds it");
			if (record == nullptr) return;

			ctx.Metric("record_seconds_after_losing_him", record->time - lostAt);
			ctx.Check(record->time - lostAt <= combat.knowWindow + 0.5, "the place was frozen when the window ended (%.1f s after it lost him, the window is %.1f s)", record->time - lostAt, combat.knowWindow);
			ctx.Check(Kit::Flat(record->position, second) > 50.0f, "so it does not follow him where he is now (%.0f m from there)", Kit::Flat(record->position, second));
		}

		// Any sound of him puts the place right again and the clock of the unconfirmed place starts over.
		void SoundReconfirms(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			Pack pack = Surround(ctx, 1);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the guard fights him");
			if (opened == false) return;

			glm::vec3 first, second;
			if (TwoHidingPlaces(ctx, pack, first, second) == false)
				ctx.Abort("no two places near the start that the guard cannot see, 4 m apart");

			ctx.puppet.TeleportTo(first);
			ctx.puppet.Hold(Posture::Still);
			ctx.Check(WaitUnseen(ctx, pack, watch, 40.0f), "it does not see him for the know window");

			const NpcRecord* before = pack.guards[0]->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(before != nullptr, "the guard holds a record of him");
			if (before == nullptr) return;

			ctx.puppet.TeleportTo(second);
			ctx.puppet.Hold(Posture::Still);
			ctx.Step();
			ctx.puppet.Shoot();
			const double shotAt = Time::GameTime;
			Run(ctx, pack, watch, 0.8f);

			const NpcRecord* after = pack.guards[0]->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
			ctx.Check(after != nullptr && after->time >= shotAt - 0.1, "the shot is news of him: the place is confirmed again (%.1f s after the shot)", after ? after->time - shotAt : -1.0);
			ctx.Check(after != nullptr && Kit::Flat(after->position, second) <= 3.5f, "and it is the place he shot from (%.1f m)", after ? Kit::Flat(after->position, second) : -1.0f);
			const TargetStatus* status = StatusOf(ctx);
			ctx.Check(status != nullptr && status->phase == TargetPhase::Combat, "and the hunt is still Combat, not a search");
			ctx.puppet.Park(second + Kit::FarAway);
		}

		// He is out of sight and nobody confirms the place: one member walks to it (the check), finds nothing, the fight has lost him, but the
		// fight is Combat for `combatHold` after that, and the guards go on looking meanwhile (the search).
		void UncheckedPlaceIsChecked(Ctx& ctx)
		{
			const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;

			// Side by side, so both are in one fight: far apart each opens a fight of its own, and the test would hold the other one's.
			Pack pack = Surround(ctx, 2, { 12.0f, 10.0f, 8.0f }, {}, true);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Combat, ctx.puppet.Id()) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the pair fights him");
			if (opened == false) return;

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			// Poll every frame and park on the first frame no guard has seen him for more than the know window: a guard that
			// glimpsed him at the hiding place a moment ago keeps following him for the know window (TrackKnown, combat.knowWindow s),
			// so parking sooner would drag the fight's belief to the parked place 429 m away. If a guard sees him again at the hiding
			// place, move to another hiding place out of every guard's sight, away from the guard that saw him, and poll again.
			// At most 3 hiding places; each gets 10 s to go quiet.
			constexpr int kMaxPlaces = 3;          // hiding places tried before giving up
			constexpr double kQuietCap = 10.0;     // s: how long one hiding place may stay under watch before aborting
			constexpr float kSeenAtRadius = 5.0f;  // m: he stands still, so a sight of him here lands within this of the hiding place
			constexpr float kNextMinAway = 8.0f;   // m: the next hiding place is at least this far from the guard that saw him
			constexpr float kNextMaxAway = 30.0f;  // m: ... and at most this far
			const double freshFor = combat.knowWindow + 0.5;  // s: no guard has seen him for longer than this when the place is clear

			int places = 1;
			bool clear = false;
			while (clear == false)
			{
				ctx.puppet.TeleportTo(hidden);
				ctx.puppet.Hold(Posture::Still);

				const NpcBase* watcher = nullptr;
				const double parkBy = ctx.Now() + kQuietCap;
				while (ctx.Now() < parkBy)
				{
					double lastSeen = -1.0;
					for (const NpcBase* guard : pack.guards)
					{
						const NpcRecord* record = guard->GetMind().memory.Find(ctx.puppet.Id(), NpcRecordKind::Person);
						if (record != nullptr) lastSeen = std::max(lastSeen, record->time);

						// A guard that sees him at the hiding place: the guard's own perception holds a sight result of him whose
						// point is the hiding place - he stands still, so a result of him here was written here. The record alone
						// cannot tell a sight from the echo of one: a guard that saw him a moment ago keeps re-stamping it and
						// tracks its place to his real one for the know window (TrackKnown), fresh and near the hiding place
						// without seeing him, and the perception system refreshes its observers a quarter per frame, so the results
						// between refreshes are the last ones - and their point is where he was then, not where he is.
						if (guard->observer != nullptr)
						{
							for (const SightResult& result : guard->observer->sightResults)
							{
								if (result.target == nullptr || result.target->ownerId != ctx.puppet.Id()) continue;
								if (Kit::Flat(result.point, hidden) <= kSeenAtRadius) { watcher = guard; break; }
							}
						}
						if (watcher != nullptr) break;
					}
					if (watcher != nullptr) break;  // seen again at the hiding place: move out
					if (lastSeen < 0.0 || ctx.Now() - lastSeen > freshFor)
					{
						clear = true;
						break;
					}
					ctx.Step();
					watch.Observe(ctx, pack);
				}

				if (clear) break;
				if (watcher == nullptr) ctx.Abort("a guard keeps seeing the hiding place");
				if (places == kMaxPlaces) ctx.Abort("a guard keeps seeing the hiding place through %d hiding places", kMaxPlaces);
				if (HiddenAway(ctx, watcher->Position, kNextMinAway, kNextMaxAway, hidden) == false)
					ctx.Abort("no other hiding place out of every guard's sight");
				++places;
			}
			ctx.Metric("hiding_places", static_cast<double>(places));

			ctx.puppet.Park(hidden + Kit::FarAway);

			const double lostAt = ctx.Now();
			double checkerAt = -1.0, reachedAt = -1.0, lostFightAt = -1.0, searchAt = -1.0;
			float closest = 1.0e9f;
			bool regainer = false;

			while (ctx.Now() - lostAt < 60.0 && searchAt < 0.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				const CombatSituation* fight = dynamic_cast<const CombatSituation*>(Find(SituationKind::Combat, ctx.puppet.Id()));
				if (fight != nullptr)
				{
					if (lostFightAt < 0.0 && fight->Lost()) lostFightAt = ctx.Now();

					glm::vec3 believed;
					fight->Believed(believed);

					for (const SituationMember& member : fight->Members())
					{
						regainer |= member.order.role == NpcRole::Regainer;

						if (member.order.role != NpcRole::Checker) continue;
						if (checkerAt < 0.0) checkerAt = ctx.Now();
						if (const NpcBase* npc = CombatCoordinator::Get()->FindActing(member.npcId))
						{
							const float away = Kit::Flat(npc->Position, believed);
							closest = std::min(closest, away);
							if (reachedAt < 0.0 && away <= 3.5f) reachedAt = ctx.Now();
						}
					}
				}

				if (Find(SituationKind::Search, ctx.puppet.Id()) != nullptr) searchAt = ctx.Now();
			}

			ctx.Metric("seconds_to_checker", checkerAt >= 0.0 ? checkerAt - lostAt : -1.0);
			ctx.Metric("seconds_to_reached", reachedAt >= 0.0 ? reachedAt - lostAt : -1.0);
			ctx.Metric("seconds_reached_to_lost", reachedAt >= 0.0 && lostFightAt >= 0.0 ? lostFightAt - reachedAt : -1.0);
			ctx.Metric("seconds_to_lost", lostFightAt >= 0.0 ? lostFightAt - lostAt : -1.0);
			ctx.Metric("seconds_to_search", searchAt >= 0.0 ? searchAt - lostAt : -1.0);
			ctx.Check(regainer, "one of them moves to see the place (the regainer)");
			ctx.Check(checkerAt >= 0.0 && checkerAt - lostAt <= combat.knowWindow + combat.checkAfter + 3.0, "the place is not confirmed: one walks to it (%.1f s after it lost him)", checkerAt - lostAt);
			ctx.Check(closest <= 3.5f, "the checker gets to the place (%.1f m at the nearest)", closest);
			// The new rule (32f986f6e): the fight is lost when the checker finds the place empty, or when the check has run
			// checkMaxTime; it does not run out while the checker is on its way. The checker has to get within 3.5 m of the place
			// to see it empty, so the fight is lost no later than 3 s after it reached the place (measured worst of 10 runs is
			// 1.5 s); if the checker never got there, the check runs out at knowWindow + checkAfter + checkMaxTime.
			const double lostBound = reachedAt >= 0.0
				? (reachedAt - lostAt) + 3.0
				: combat.knowWindow + combat.checkAfter + combat.checkMaxTime + 1.0;
			ctx.Check(lostFightAt >= 0.0 && lostFightAt - lostAt <= lostBound, "it finds it empty or the time runs out: the fight has lost him (%.1f s after it lost him, the checker reached the place at %.1f s)", lostFightAt - lostAt, reachedAt - lostAt);
			ctx.Check(searchAt >= 0.0 && searchAt >= lostFightAt - 0.5, "and the search starts once it has (%.1f s after, status %s)", searchAt - lostFightAt, StatusOf(ctx) != nullptr && StatusOf(ctx)->phase == TargetPhase::Combat ? "still Combat" : "not Combat");
		}

		// The status of the hunt from the first shot to Rest: Combat, held for `combatHold` once he is lost (the detection stays full and the
		// banner's timer drains), then Hunting for `huntTime` with the detection at its yellow half, then gone; the banner of the HUD reads the
		// same, and its timer only drains.
		void StatusTimeline(Ctx& ctx)
		{
			const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;

			Pack pack = Surround(ctx, 2);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the fight starts a status (Combat)");
			if (opened == false) return;

			const StatusBanner fighting = NpcStatusBanner::Read(ctx.puppet.Id(), Time::GameTime);
			ctx.Check(fighting.visible && fighting.phase == TargetPhase::Combat && fighting.timer >= 0.99f, "the banner says Combat with a full timer (%.2f)", fighting.timer);

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			Run(ctx, pack, watch, Kit::HideTime());
			ctx.puppet.Park(hidden + Kit::FarAway);

			const auto strongest = [&]
			{
				float best = 0.0f;
				for (const NpcBase* guard : pack.guards) best = std::max(best, guard->GetMind().MeterValue(ctx.puppet.Id()));
				return best;
			};

			double lostAt = -1.0, huntAt = -1.0, restAt = -1.0;
			float holdMeter = -1.0f, huntMeter = -1.0f, lastTimer = 1.0f;
			int lastPhase = 0;
			bool bannerFollows = true, drains = true;
			const double began = ctx.Now();

			while (ctx.Now() - began < 40.0 + tuning.combatHold + tuning.huntTime + 60.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				const TargetStatus* status = StatusOf(ctx);
				const StatusBanner banner = NpcStatusBanner::Read(ctx.puppet.Id(), Time::GameTime);
				bannerFollows &= banner.visible == (status != nullptr) && (status == nullptr || banner.phase == status->phase);

				if (status == nullptr)
				{
					restAt = ctx.Now();
					break;
				}

				if (lostAt < 0.0 && status->lostSince >= 0.0)
					lostAt = ctx.Now() - (Time::GameTime - status->lostSince);

				if (lostAt >= 0.0 && holdMeter < 0.0f && ctx.Now() - lostAt >= tuning.combatHold * 0.5)
					holdMeter = strongest();

				if (static_cast<int>(status->phase) != lastPhase)
				{
					huntAt = ctx.Now();
					lastPhase = static_cast<int>(status->phase);
					lastTimer = banner.timer;
				}

				if (huntAt >= 0.0 && huntMeter < 0.0f && ctx.Now() - huntAt >= 1.0)
					huntMeter = strongest();

				drains &= lostAt < 0.0 || banner.timer <= lastTimer + 0.01f;
				lastTimer = banner.timer;
			}

			const double holdFor = lostAt >= 0.0 && huntAt >= 0.0 ? huntAt - lostAt : -1.0;
			const double huntFor = huntAt >= 0.0 && restAt >= 0.0 ? restAt - huntAt : -1.0;

			ctx.Metric("combat_hold_seconds", holdFor);
			ctx.Metric("hunting_seconds", huntFor);
			ctx.Metric("hunting_start_detection", huntMeter);

			ctx.Check(lostAt >= 0.0 && huntAt >= 0.0 && restAt >= 0.0, "Combat (lost), Hunting and then Rest, in that order");
			ctx.Check(holdFor >= tuning.combatHold - 0.7 && holdFor <= tuning.combatHold + 1.5, "Combat holds %.0f s after he is lost (%.1f s)", tuning.combatHold, holdFor);
			ctx.Check(holdMeter >= meter.identify, "the detection is still full half way through the hold (%.2f)", holdMeter);
			ctx.Check(huntFor >= tuning.huntTime - 2.0 && huntFor <= tuning.huntTime + 6.0, "Hunting lasts about %.0f s without a sign (%.1f s)", tuning.huntTime, huntFor);
			ctx.Check(huntMeter >= meter.suspect - 0.05f && huntMeter < meter.identify, "Hunting starts at the yellow half of the detection (%.2f)", huntMeter);
			ctx.Check(bannerFollows, "the banner is there with the status and shows its phase (Combat, then Hunted)");
			ctx.Check(drains, "and its timer only drains while he is out of sight");
			Run(ctx, pack, watch, 3.0f);
			ctx.Check(CountRole(SituationKind::Search, NpcRole::Searcher) == 0 && Find(SituationKind::Search, ctx.puppet.Id()) == nullptr, "at Rest the search is over (%d searchers)", CountRole(SituationKind::Search, NpcRole::Searcher));
		}

		// Combat is held after he is lost, and a sight of him in the hold puts the fight back on: the status is not lost any more and the banner is
		// full again, 
		void HoldResumesOnSight(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 2);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the fight starts a status (Combat)");
			if (opened == false) return;

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			Run(ctx, pack, watch, Kit::HideTime());
			ctx.puppet.Park(hidden + Kit::FarAway);

			const bool lost = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && StatusOf(ctx)->lostSince >= 0.0; }, 40.0f);
			ctx.Check(lost, "the fight loses him: the hold begins");
			if (lost == false) return;

			Run(ctx, pack, watch, 5.0f);
			const StatusBanner holding = NpcStatusBanner::Read(ctx.puppet.Id(), Time::GameTime);
			ctx.Check(StatusOf(ctx) != nullptr && StatusOf(ctx)->phase == TargetPhase::Combat && holding.phase == TargetPhase::Combat, "5 s into the hold it is still Combat");
			ctx.Check(holding.timer < 0.8f && holding.timer > 0.5f, "and the banner's timer drains over the hold (%.2f)", holding.timer);

			ctx.puppet.TeleportTo(pack.floor);
			ctx.puppet.Hold(Posture::Still);
			const bool seen = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && StatusOf(ctx)->seen; }, 8.0f);
			Run(ctx, pack, watch, 0.5f);

			const TargetStatus* status = StatusOf(ctx);
			const StatusBanner resumed = NpcStatusBanner::Read(ctx.puppet.Id(), Time::GameTime);
			ctx.Check(seen && status != nullptr && status->phase == TargetPhase::Combat && status->lostSince < 0.0, "a sight of him in the hold puts the fight back on (no longer lost)");
			ctx.Check(resumed.timer >= 0.99f, "with the banner full again (%.2f)", resumed.timer);
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}

		// The hunt leans toward him a little, never sends a searcher next to him, and what the searchers hold of him is what they knew.
		void HuntCheatIsBounded(Ctx& ctx)
		{
			const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;

			Pack pack = Surround(ctx, 3);
			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return;

			glm::vec3 hidden;
			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::CrouchStill);
			Run(ctx, pack, watch, Kit::HideTime());

			// Then he is somewhere else that none of them can see, a good way off, and stays there; the hunt goes on for as long as the status.
			glm::vec3 truth;
			if (HiddenAway(ctx, hidden, 12.0f, 40.0f, truth) == false)
				ctx.Abort("no hidden place 12 m or more from where he was lost");
			ctx.puppet.TeleportTo(truth);
			ctx.puppet.Hold(Posture::CrouchStill);
			const double lostAt = ctx.Now();
			float nearest = 1.0e9f;
			int claims = 0;
			bool hunted = false;

			while (ctx.Now() - lostAt < tuning.combatHold + 50.0)
			{
				ctx.Step();
				watch.Observe(ctx, pack);

				const TargetStatus* status = StatusOf(ctx);
				if (status == nullptr) break;
				if (status->phase == TargetPhase::Combat) continue;
				hunted = true;

				for (const SituationMember& member : CombatCoordinator::Get()->FindSituation(SituationKind::Search, ctx.puppet.Id()) ? CombatCoordinator::Get()->FindSituation(SituationKind::Search, ctx.puppet.Id())->Members() : std::vector<SituationMember>())
				{
					if (member.order.role != NpcRole::Searcher || member.order.hasDestination == false) continue;
					++claims;
					nearest = std::min(nearest, Kit::Flat(member.order.destination, ctx.puppet.Position()));
				}
			}

			ctx.Metric("nearest_claim_to_him_m", nearest);
			ctx.Check(hunted && claims > 20, "the hunt sends searchers to places (%d orders, hunted: %s, status: %s)", claims, hunted ? "yes" : "no", StatusOf(ctx) != nullptr ? "on" : "over");
			ctx.Check(nearest >= tuning.huntNoCloserThan - 1.0f, "none of them is sent to a place nearer than %.0f m to where he really is (%.1f m)", tuning.huntNoCloserThan, nearest);
			ctx.puppet.Park(truth + Kit::FarAway);
		}

		// ── The hunt sweeps (NPC_AI_DESIGN.md 25.21) ────────────────────────────────────────────────────────────────

		// One hunt of eight guards, watched step by step: the fight, he hides where none of them sees him, then he is somewhere else far off (the
		// truth) for as long as the hunt lasts. What is measured is the searchers' own doing (their stops, where they stand), never the map.
		struct HuntRun
		{
			bool ready = false;              // the fight opened and he hid
			bool hunted = false;             // the status reached Hunting
			bool found = false;              // a guard came upon him: the fight was on again
			double start = -1.0;             // game time the Hunting began
			double length = 0.0;             // how long it was watched (Hunting only)
			glm::vec3 hidden{};              // where he was lost
			glm::vec3 truth{};               // where he really is

			std::vector<glm::vec3> stops;    // where a searcher stood at a claim it had reached, in order
			int stopsOnLooked = 0;           // stops within 3 m of an earlier stop of the same hunt
			int newClaims = 0;               // places a searcher was sent to (a new destination)
			int claimsOnLooked = 0;          // ...of them on ground the hunt had already looked at (its record, 25.21)
			int claimsOnLookedWithOthersLeft = 0;   // ...of them while other ground that holds probability was left (the fallback is only for when none is)
			int claimsDropped = 0;           // claims replaced before the searcher arrived while their ground was still unlooked
			int claimsOnWalked = 0;          // ...of them within 3 m of where a searcher was at least 6 s before (seen from outside, not the record)
			std::vector<std::pair<double, glm::vec3>> walked;   // where the searchers were, every half second (time into the hunt)
			std::set<std::pair<int, int>> ground;   // the 3 m squares a searcher stood in
			std::vector<double> widenAt;
			size_t groundAtEnd = 0;
			std::vector<int> lookedAtWiden;  // how many cells the hunt had looked at when the map was made again
			std::vector<int> unlookedAtWiden;// how many it could still be sent to then
			int lookedAtTwoThirds = 0, lookedAtEnd = 0, unlookedAtEnd = 0;
			float longestStand = 0.0f;       // the longest any one searcher stood in one place (0.3 m) after the first 3 s of the hunt
			float longestNearStart = 0.0f;   // the longest any one searcher stayed within 4 m of where he was lost, after the first 10 s
			float meanFirst = -1.0f;         // mean searcher distance to him over the first 3 s of the hunt...
			float meanLast = -1.0f;          // ...and the last third
			float meanBest = -1.0f;          // the smallest mean over any 3 s
			int drifts = 0;                  // times the centre of the hunt's map moved
			float driftSteps = 0.0f;         // the longest of those moves (metres)
			float driftLeft = 0.0f;          // how much nearer to him the centre ended than it began (metres)
			float driftNearest = 1.0e9f;     // the centre's nearest approach to him (metres)
			bool driftedAway = false;        // a move that did not bring the centre nearer to him
			float nearestClaim = 1.0e9f;
			int claims = 0;
			float closestClaimPair = 1.0e9f; // the smallest gap between two searchers' claims after the first 3 s of Hunting
			double lastSensed = -1.0e9;      // the last time any guard saw him
			bool leaked = false;             // a guard holds a record of him newer than the last time any guard saw him
		};

		// How many of the navigation cells within 40 m of a floor point have a clear line to a crouching head there (every fourth is tried): how
		// likely a guard that walks about is to come upon it.
		int Exposure(const glm::vec3& floor)
		{
			std::vector<int> cells;
			NavGrid::CellsInRadius(floor, 40.0f, cells, 6.0f);

			int seen = 0;
			for (size_t i = 0; i < cells.size(); i += 4)
			{
				const glm::vec3 from = NavGrid::GetCell(cells[i]).floor + glm::vec3(0.0f, 1.6f, 0.0f);
				if (Physics::LineTrace(from, floor + glm::vec3(0.0f, 0.9f, 0.0f), BodyType::WorldOpaque).hasHit == false)
					++seen;
			}
			return seen;
		}

		// A centre point (as `FindSpotHiddenFromAll` gives it) `minAway` to `maxAway` metres from `from` that no guard sees, at least `minGuard`
		// metres from every guard, and that the fewest places of the level have a view of: a hiding place a search that walks about does not
		// come upon by chance. The farthest is taken when none is as far as `minAway`.
		bool HiddenFar(Ctx& ctx, const Pack& pack, const glm::vec3& from, float minAway, float maxAway, float minGuard, glm::vec3& out)
		{
			const std::vector<glm::vec3> eyes = Kit::Eyes(ctx);
			struct Candidate { glm::vec3 place; float away; int exposure; };
			std::vector<Candidate> candidates;

			for (float away = 20.0f; away <= maxAway; away += 4.0f)
			{
				for (float yaw = 0.0f; yaw < 360.0f; yaw += 15.0f)
				{
					const float angle = glm::radians(yaw);
					const glm::vec3 around = from + glm::vec3(std::sin(angle), 0.0f, std::cos(angle)) * away;
					glm::vec3 place;
					if (ctx.world.FindSpotHiddenFromAll(eyes, around, 4.0f, 5.0f, place) == false) continue;

					float nearest = 1.0e9f;
					for (const NpcBase* guard : pack.guards) nearest = std::min(nearest, Kit::Flat(guard->Position, place));
					if (nearest < minGuard) continue;

					candidates.push_back({ place, Kit::Flat(place, from), 0 });
				}
			}

			for (float need = minAway; need >= 20.0f; need -= 4.0f)
			{
				int fewest = 1 << 30;
				bool found = false;
				for (Candidate& candidate : candidates)
				{
					if (candidate.away < need || candidate.away > maxAway) continue;
					if (candidate.exposure == 0) candidate.exposure = Exposure(FloorOf(candidate.place)) + 1;
					if (candidate.exposure < fewest)
					{
						fewest = candidate.exposure;
						out = candidate.place;
						found = true;
					}
				}
				if (found) return true;
			}
			return false;
		}

		// `reachable`: he hides in the far place of the arena, which the hunt can find (and then the watching ends); otherwise he is held out of
		// the squad's reach above the middle of the arena for the whole hunt, so that the search is the only thing measured (the hunt's cheat
		// reads where he is, and that is a place in the middle of the arena in the flat).
		HuntRun WatchHunt(Ctx& ctx, bool reachable, float hunting)
		{
			HuntRun run;

			// The arena is small (about 65 m across): the squad stands in a far corner of it, so that he can hide further from it than a hunt
			// reaches in one sweep (`huntRadius`). The corners are tried from the farthest from the middle in.
			Pack pack;
			pack.floor = Kit::CleanRoom(ctx);

			std::vector<int> cells;
			NavGrid::CellsInRadius(pack.floor, 400.0f, cells, 0.0f);
			glm::vec3 middle(0.0f);
			for (const int cell : cells) middle += NavGrid::GetCell(cell).floor;
			middle /= static_cast<float>(std::max<size_t>(cells.size(), 1));
			std::sort(cells.begin(), cells.end(), [&](int a, int b) { return Kit::Flat(NavGrid::GetCell(a).floor, middle) > Kit::Flat(NavGrid::GetCell(b).floor, middle); });

			std::vector<glm::vec3> centres;
			for (const int cell : cells)
			{
				const glm::vec3 floor = NavGrid::GetCell(cell).floor;
				bool apart = true;
				for (const glm::vec3& other : centres) apart &= Kit::Flat(floor, other) > 12.0f;
				if (apart && centres.size() < 12) centres.push_back(floor);
			}

			// Eight posts 4 to 9 m from the centre with a clear view of it, 3 m apart (nearest first, so they stand together).
			bool placed = false;
			for (const glm::vec3& centre : centres)
			{
				std::vector<int> closeBy;
				NavGrid::CellsInRadius(centre, 9.0f, closeBy, 2.0f);
				std::sort(closeBy.begin(), closeBy.end(), [&](int a, int b) { return Kit::Flat(NavGrid::GetCell(a).floor, centre) < Kit::Flat(NavGrid::GetCell(b).floor, centre); });

				std::vector<glm::vec3> floors;
				for (const int cell : closeBy)
				{
					const glm::vec3 floor = NavGrid::GetCell(cell).floor;
					if (Kit::Flat(floor, centre) < 4.0f || floors.size() >= 8) continue;
					if (ctx.world.HasLineOfSight(floor + glm::vec3(0.0f, 1.6f, 0.0f), centre + glm::vec3(0.0f, 1.2f, 0.0f)) == false) continue;

					bool apart = true;
					for (const glm::vec3& other : floors) apart &= Kit::Flat(floor, other) >= 3.0f;
					if (apart) floors.push_back(floor);
				}

				if (floors.size() == 8)
				{
					pack.floor = centre;
					Place(ctx, pack, floors);
					placed = true;
					break;
				}
			}
			if (placed == false)
				ctx.Abort("no open ground with a view for 8 guards in a corner of the arena");
			ctx.Wait(3.0f);
			ctx.Info("the squad stands at %.0f %.0f", pack.floor.x, pack.floor.z);

			Watch watch;
			Appear(ctx, pack);

			const bool opened = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && Sum(pack).shots >= 4; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return run;

			if (HidingPlace(ctx, pack, run.hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(run.hidden);
			ctx.puppet.Hold(Posture::CrouchStill);
			Run(ctx, pack, watch, Kit::HideTime());

			if (reachable)
			{
				if (HiddenFar(ctx, pack, run.hidden, 38.0f, 70.0f, 15.0f, run.truth) == false)
					ctx.Abort("no hidden place 38 to 70 m from where he was lost and 15 m from every guard");
			}
			else
			{
				run.truth = glm::vec3(middle.x, run.hidden.y + 150.0f, middle.z);
			}
			float nearestGuard = 1.0e9f;
			for (const NpcBase* guard : pack.guards) nearestGuard = std::min(nearestGuard, Kit::Flat(guard->Position, run.truth));
			ctx.Info("he is %.1f m from where he was lost, %.1f m from the nearest guard", Kit::Flat(run.truth, run.hidden), nearestGuard);
			if (reachable)
			{
				ctx.puppet.TeleportTo(run.truth);
				ctx.puppet.Hold(Posture::CrouchStill);
			}
			else
			{
				ctx.puppet.Park(run.truth);
			}
			run.ready = true;
			run.lastSensed = ctx.Now();   // they had him until a moment ago (the know window, 4.1)

			const std::string player = ctx.puppet.Id();
			const NpcStatusTuning& status = NpcSituationTuning::Get().status;
			const double lostAt = ctx.Now();

			struct Walker
			{
				glm::vec3 destination{};
				bool stopped = false;        // this claim's stop has been counted
				bool has = false;
				glm::vec3 stillAt{};         // where it last stood still, and since when
				double stillSince = -1.0;
				double near = 0.0;           // seconds it has now been within 4 m of where he was lost (after the first 10 s of the hunt)
			};
			std::map<std::string, Walker> walkers;
			glm::vec3 centre{}, firstCentre{};
			bool haveCentre = false;
			std::vector<std::pair<double, int>> lookedByTime;
			bool trackCentre = true;
			std::vector<std::pair<double, float>> means;   // the searchers' mean distance to him, by time into the hunt
			float fraction = -1.0f;

			while (ctx.Now() - lostAt < status.combatHold + hunting + 30.0)
			{
				ctx.Step();

				for (const NpcBase* guard : pack.guards)
				{
					if (guard->GetMind().Sees(player)) run.lastSensed = ctx.Now();
					for (const NpcRecord& record : guard->GetMind().memory.Records())
					{
						if (record.subject == player && record.time > run.lastSensed + Kit::HideTime() + 0.5)
						{
							if (run.leaked == false)
								ctx.Info("record of him at %.1f s (now %.1f, last sensed %.1f): %s kind %d source %d %.1f m from him, certainty %.2f, held by %s", record.time, ctx.Now(), run.lastSensed, record.subject.c_str(), static_cast<int>(record.kind), static_cast<int>(record.source), Kit::Flat(record.position, run.truth), record.certainty, guard->Name.c_str());
							run.leaked = true;
						}
					}
				}

				const TargetStatus* now = StatusOf(ctx);
				if (now == nullptr) break;
				if (now->phase == TargetPhase::Combat)
				{
					if (run.start >= 0.0)
					{
						// Found again: the hunt is over as a measurement (his place is meant to be one nobody comes upon).
						float nearest = 1.0e9f;
						for (const NpcBase* guard : pack.guards) nearest = std::min(nearest, Kit::Flat(guard->Position, run.truth));
						ctx.Info("found again %.1f s into the hunt, the nearest guard %.1f m from him", ctx.Now() - run.start, nearest);
						for (const NpcBase* guard : pack.guards)
						{
							if (guard->GetMind().Sees(player) || guard->GetMind().SeesHostile() || Kit::Flat(guard->Position, run.truth) < nearest + 3.0f)
								ctx.Info("  %s: %.1f m, sees %d, hostile %d, skill %s, status seen %d, news age %.1f", guard->Name.c_str(), Kit::Flat(guard->Position, run.truth), guard->GetMind().Sees(player) ? 1 : 0, guard->GetMind().SeesHostile() ? 1 : 0, guard->CurrentSkillId(), now->seen ? 1 : 0, ctx.Now() - now->newsAt);
						}
						run.found = true;
						break;
					}
					continue;
				}

				if (run.start < 0.0)
				{
					run.start = ctx.Now();
					run.hunted = true;
				}
				const double since = ctx.Now() - run.start;
				if (since > hunting) break;
				run.length = since;
				if (run.lastSensed >= run.start) trackCentre = false;   // he was seen or heard: news makes the map again where it says (as ever)

				const SearchSituation* search = dynamic_cast<const SearchSituation*>(Find(SituationKind::Search, player));
				if (search == nullptr || search->GetPhase() != SearchSituation::Phase::Search) continue;

				// A new sweep: the map was made again (the part of it that is left jumps up).
				const float left = search->GetMap().RemainingFraction();
				if (fraction >= 0.0f && left > fraction + 0.5f)
				{
					run.widenAt.push_back(since);
					run.lookedAtWiden.push_back(search->LookedCount());
					run.unlookedAtWiden.push_back(search->UnlookedCells(run.truth, status.huntNoCloserThan, {}, 0.0f));
				}
				fraction = left;

				lookedByTime.push_back({ since, search->LookedCount() });
				run.lookedAtEnd = search->LookedCount();
				run.unlookedAtEnd = search->UnlookedCells(run.truth, status.huntNoCloserThan, {}, 0.0f);

				// The centre of the hunt's map (25.21): it moves from where he was lost toward where he really is, a bounded step at a time.
				if (trackCentre == false)
				{
					// not followed any more
				}
				else if (haveCentre == false)
				{
					centre = firstCentre = search->HuntCenter();
					haveCentre = true;
				}
				else if (Kit::Flat(search->HuntCenter(), centre) > 0.1f)
				{
					const float step = Kit::Flat(search->HuntCenter(), centre);
					++run.drifts;
					run.driftSteps = std::max(run.driftSteps, step);
					run.driftedAway |= Kit::Flat(search->HuntCenter(), run.truth) > Kit::Flat(centre, run.truth) + 0.01f;
					centre = search->HuntCenter();
				}
				run.driftLeft = Kit::Flat(firstCentre, run.truth) - Kit::Flat(centre, run.truth);
				run.driftNearest = std::min(run.driftNearest, Kit::Flat(centre, run.truth));

				std::vector<glm::vec3> destinations;   // where every searcher is going now
				for (const SituationMember& member : search->Members())
				{
					if (member.order.role == NpcRole::Searcher && member.order.hasDestination)
						destinations.push_back(member.order.destination);
				}

				std::vector<glm::vec3> claims;
				float sum = 0.0f;
				int count = 0;

				for (const SituationMember& member : search->Members())
				{
					if (member.order.role != NpcRole::Searcher) continue;
					const NpcBase* npc = CombatCoordinator::Get()->FindActing(member.npcId);
					if (npc == nullptr) continue;

					++count;
					sum += Kit::Flat(npc->Position, run.truth);
					if (static_cast<int>(since * 2.0) != static_cast<int>((since - StepSeconds) * 2.0))
						run.walked.push_back({ since, npc->Position });
					run.ground.insert({ static_cast<int>(std::floor(npc->Position.x / 3.0f)), static_cast<int>(std::floor(npc->Position.z / 3.0f)) });

					Walker& walker = walkers[member.npcId];
					if (since > 10.0 && Kit::Flat(npc->Position, run.hidden) <= 4.0f)
						walker.near += StepSeconds;
					else
						walker.near = 0.0;
					run.longestNearStart = std::max(run.longestNearStart, static_cast<float>(walker.near));

					if (walker.stillSince < 0.0 || Kit::Flat(walker.stillAt, npc->Position) > 0.3f)
					{
						walker.stillAt = npc->Position;
						walker.stillSince = since;
					}
					if (since > 3.0)
						run.longestStand = std::max(run.longestStand, static_cast<float>(since - walker.stillSince));

					if (member.order.hasDestination == false)
					{
						walker.has = false;
						continue;
					}

					const glm::vec3 destination = member.order.destination;
					claims.push_back(destination);
					++run.claims;
					if (since > 1.0)   // (the claims of the fight's search are made again in the first frame of the hunt)
					{
						const float toHim = Kit::Flat(destination, run.truth);
						run.nearestClaim = std::min(run.nearestClaim, toHim);
					}

					if (walker.has == false || Kit::Flat(walker.destination, destination) > 0.1f)
					{
						// A claim given up on before its searcher got there, while its ground was still unlooked: it is kept until arrival or
						// until it is seen (25.21).
						if (walker.has && walker.stopped == false && since > 1.0 && search->IsLooked(walker.destination) == false)
							++run.claimsDropped;
						walker.destination = destination;
						walker.has = true;
						walker.stopped = false;

						++run.newClaims;
						if (search->IsLooked(destination))
						{
							// Ground the hunt looked at is only sent to again when nothing else is left that holds probability (25.21).
							++run.claimsOnLooked;
							std::vector<glm::vec3> others;
							for (const glm::vec3& other : destinations)
							{
								if (Kit::Flat(other, destination) > 0.05f) others.push_back(other);
							}
							if (search->UnlookedCells(run.truth, status.huntNoCloserThan, others, status.huntClaimSpacing) >= 20)   // (a few scattered cells are what is left of a swept map)
								++run.claimsOnLookedWithOthersLeft;
						}
						for (const std::pair<double, glm::vec3>& earlier : run.walked)
						{
							if (earlier.first <= since - 6.0 && Kit::Flat(earlier.second, destination) <= 3.0f)
							{
								++run.claimsOnWalked;
								break;
							}
						}
					}

					// A stop: the searcher stands at its claim. Was the place looked at by an earlier stop of this hunt?
					if (walker.stopped == false && Kit::Flat(npc->Position, destination) <= npc->GetProfile().pursuit.arriveRadius + 0.3f)
					{
						walker.stopped = true;
						for (const glm::vec3& earlier : run.stops)
						{
							if (Kit::Flat(earlier, npc->Position) <= 3.0f)
							{
								++run.stopsOnLooked;
								break;
							}
						}
						run.stops.push_back(npc->Position);
					}
				}

				if (since > 3.0)
				{
					for (size_t i = 0; i < claims.size(); ++i)
					{
						for (size_t j = i + 1; j < claims.size(); ++j)
							run.closestClaimPair = std::min(run.closestClaimPair, Kit::Flat(claims[i], claims[j]));
					}
				}

				if (count > 0)
					means.push_back({ since, sum / static_cast<float>(count) });
			}

			run.groundAtEnd = run.ground.size();
			for (const std::pair<double, int>& at : lookedByTime)
			{
				if (at.first <= run.length * 2.0 / 3.0) run.lookedAtTwoThirds = at.second;
			}

			float sumFirst = 0.0f, sumLast = 0.0f;
			int samplesFirst = 0, samplesLast = 0;
			for (const std::pair<double, float>& mean : means)
			{
				if (mean.first <= 3.0) { sumFirst += mean.second; ++samplesFirst; }
				if (mean.first >= run.length * 2.0 / 3.0) { sumLast += mean.second; ++samplesLast; }
			}
			for (size_t i = 0; i < means.size(); ++i)
			{
				float total = 0.0f;
				int count = 0;
				for (size_t j = i; j < means.size() && means[j].first <= means[i].first + 3.0; ++j)
				{
					total += means[j].second;
					++count;
				}
				if (means[i].first + 3.0 <= run.length && (run.meanBest < 0.0f || total / static_cast<float>(count) < run.meanBest))
					run.meanBest = total / static_cast<float>(count);
			}
			if (samplesFirst > 0) run.meanFirst = sumFirst / static_cast<float>(samplesFirst);
			if (samplesLast > 0) run.meanLast = sumLast / static_cast<float>(samplesLast);
			ctx.puppet.Park(run.hidden + Kit::FarAway);
			return run;
		}

		void HuntMetrics(Ctx& ctx, const HuntRun& run)
		{
			ctx.Metric("hunt_seconds_watched", run.length);
			ctx.Metric("hunt_stops", static_cast<double>(run.stops.size()));
			ctx.Metric("hunt_stops_on_looked", static_cast<double>(run.stopsOnLooked));
			ctx.Metric("hunt_claims", static_cast<double>(run.newClaims));
			ctx.Metric("hunt_claims_on_looked", static_cast<double>(run.claimsOnLooked));
			ctx.Metric("hunt_claims_dropped", static_cast<double>(run.claimsDropped));
			ctx.Metric("hunt_claims_on_walked_ground", static_cast<double>(run.claimsOnWalked));
			ctx.Metric("hunt_sweeps", static_cast<double>(run.widenAt.size()));
			ctx.Metric("hunt_ground_squares", static_cast<double>(run.groundAtEnd));
			ctx.Metric("hunt_cells_looked_at_end", run.lookedAtEnd);
			ctx.Metric("hunt_longest_near_start_s", run.longestNearStart);
			ctx.Metric("hunt_longest_stand_s", run.longestStand);
			ctx.Metric("hunt_mean_distance_first_m", run.meanFirst);
			ctx.Metric("hunt_mean_distance_last_m", run.meanLast);
			ctx.Metric("hunt_mean_distance_best_m", run.meanBest);
			ctx.Metric("hunt_centre_moves", run.drifts);
			ctx.Metric("hunt_centre_longest_move_m", run.driftSteps);
			ctx.Metric("hunt_centre_drift_m", run.driftLeft);
			ctx.Metric("hunt_centre_nearest_to_him_m", run.driftNearest);
			ctx.Metric("hunt_closest_claim_pair_m", run.closestClaimPair);
			ctx.Metric("hunt_nearest_claim_to_him_m", run.nearestClaim);
		}

		// A hunt sweeps outward from where he was lost and does not look at the same ground again while there is other ground (decision 11).
		void HuntSweepsNewGround(Ctx& ctx)
		{
			const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;
			const HuntRun run = WatchHunt(ctx, false, 60.0f);
			if (run.ready == false) return;
			HuntMetrics(ctx, run);

			ctx.Check(run.hunted && run.length >= 25.0, "the hunt went on at least 25 s before anybody came upon him (%.0f s watched)", run.length);
			ctx.Check(run.newClaims >= 12, "the searchers were sent to places (%d)", run.newClaims);

			// The ground the hunt looked at (its record, 25.21) is not sent to again while there is other ground: the claims the director makes are
			// the stops (in the open a claim is spent when it comes in view, so a searcher often never stops at it). Seen from outside, the share
			// of claims within 3 m of where a searcher was 6 s or more ago is reported next to it.
			const float share = run.newClaims == 0 ? 1.0f : static_cast<float>(run.claimsOnLookedWithOthersLeft) / static_cast<float>(run.newClaims);
			ctx.Metric("hunt_share_of_claims_on_looked_with_others_left", share);
			ctx.Metric("hunt_share_of_claims_on_looked", run.newClaims == 0 ? 1.0 : static_cast<double>(run.claimsOnLooked) / static_cast<double>(run.newClaims));
			ctx.Metric("hunt_share_of_claims_on_walked_ground", run.newClaims == 0 ? 1.0 : static_cast<double>(run.claimsOnWalked) / static_cast<double>(run.newClaims));
			ctx.Check(share < 0.15f, "claims on ground already looked at while other ground was left: %d of %d (%.0f%%, under 15%%); on looked ground at all: %d (the oldest looked is the fallback when nothing else holds probability); stops on it: %d of %d", run.claimsOnLookedWithOthersLeft, run.newClaims, share * 100.0f, run.claimsOnLooked, run.stopsOnLooked, static_cast<int>(run.stops.size()));

			// The cells the hunt has looked at keep growing after each sweep while any ground is left to look at (the squares a searcher stood in,
			// `hunt_ground_squares`, are reported next to it: in the open most of what is looked at is seen from afar).
			for (size_t i = 0; i < run.widenAt.size(); ++i)
			{
				const bool last = i + 1 >= run.widenAt.size();
				const double until = last ? run.length : run.widenAt[i + 1];
				const int after = last ? run.lookedAtEnd : run.lookedAtWiden[i + 1];
				if (until - run.widenAt[i] < 4.0 || run.unlookedAtWiden[i] < 20) continue;
				ctx.Check(after >= run.lookedAtWiden[i] + 10, "new ground looked at after the sweep at %.0f s (%d cells looked at then, %d at the next sweep or the end; %d left to look at)", run.widenAt[i], run.lookedAtWiden[i], after, run.unlookedAtWiden[i]);
			}
			ctx.Check(run.unlookedAtEnd < 20 || run.lookedAtEnd >= run.lookedAtTwoThirds + 10, "the cells looked at keep growing to the end while ground is left (%d at two thirds, %d at the end, %d left)", run.lookedAtTwoThirds, run.lookedAtEnd, run.unlookedAtEnd);
			const float standLimit = tuning.huntStuckTime * 2.0f + NpcSituationTuning::Get().search.claimDwell + 1.5f;
			ctx.Check(run.longestStand <= standLimit, "no searcher stands in one place for over %.1f s (a stop and its look-around, and two claims given up when the way is blocked; %.1f s)", standLimit, run.longestStand);
			ctx.Check(run.longestNearStart <= 10.0f, "no searcher stays over 10 s within 4 m of where he was lost after the first 10 s (%.1f s)", run.longestNearStart);
		}

		// The meter an NPC has on the player, 0 when it has none.
		float MeterOn(Ctx& ctx, const NpcBase& npc)
		{
			for (const NpcBase::HudMeter& meter : npc.GetHudMeters())
			{
				if (meter.subject == ctx.puppet.Id()) return meter.value;
			}
			return 0.0f;
		}

		// A fight and then he hides near the squad: true when the squad fought him and he is hidden (at `hidden`).
		bool FightThenHide(Ctx& ctx, Pack& pack, Watch& watch, glm::vec3& hidden)
		{
			Appear(ctx, pack);
			const bool opened = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && Sum(pack).shots >= 3; }, 20.0f);
			ctx.Check(opened, "the squad fights him");
			if (opened == false) return false;

			if (HidingPlace(ctx, pack, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::CrouchStill);
			return true;
		}

		// The search of a fight that is still Combat presses on (4.6): the searchers guess where he went, so they run there and none stands at
		// one place for long.
		void SearchPressesOn(Ctx& ctx)
		{
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, {}, true);
			Watch watch;
			glm::vec3 lost;
			if (FightThenHide(ctx, pack, watch, lost) == false) return;
			Run(ctx, pack, watch, Kit::HideTime());

			// He slipped off while they lost him: somewhere none of them sees, a little way on.
			glm::vec3 hidden;
			if (HiddenAway(ctx, lost, 10.0f, 24.0f, hidden) == false)
				ctx.Abort("no hidden place 10 to 24 m from where he was lost");
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::CrouchStill);
			ctx.Check(StatusOf(ctx) != nullptr && StatusOf(ctx)->phase == TargetPhase::Combat, "the fight is still Combat when they lose him");

			const double lostAt = ctx.Now();
			double reached = -1.0;
			double longestStand = 0.0;
			std::vector<double> standingSince(pack.guards.size(), -1.0);
			std::vector<glm::vec3> last(pack.guards.size());
			for (size_t i = 0; i < pack.guards.size(); ++i) last[i] = pack.guards[i]->Position;

			while (ctx.Now() - lostAt < 25.0)
			{
				const TargetStatus* status = StatusOf(ctx);
				if (status == nullptr || status->phase != TargetPhase::Combat) break;

				ctx.Step();

				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					const NpcBase& guard = *pack.guards[i];
					if (reached < 0.0 && Kit::Flat(guard.Position, hidden) < 6.0f) reached = ctx.Now() - lostAt;

					const bool still = Kit::Flat(guard.Position, last[i]) < 0.01f;
					last[i] = guard.Position;
					if (still && std::string(guard.CurrentSkillId()) == "search")
					{
						if (standingSince[i] < 0.0) standingSince[i] = ctx.Now();
						longestStand = std::max(longestStand, ctx.Now() - standingSince[i]);
					}
					else
					{
						standingSince[i] = -1.0;
					}
				}

				if (reached >= 0.0) break;
			}

			ctx.Metric("seconds_to_reach_hiding_place", reached);
			ctx.Metric("longest_search_stand", longestStand);
			ctx.Check(reached >= 0.0, "a searcher comes within 6 m of where he hides while the fight is still Combat (%.1f s)", reached);
			ctx.Check(longestStand <= 1.5, "no searcher stands at one place for over 1.5 s (%.1f s)", longestStand);
		}

		// The hunt is passive (4.6): the searchers walk, and a glimpse of him is not enough; they make him out again as they would anybody.
		void HuntWalksAndMustSee(Ctx& ctx)
		{
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			Pack pack = Surround(ctx, 3, { 12.0f, 10.0f, 8.0f }, {}, true);
			Watch watch;
			glm::vec3 hidden;
			if (FightThenHide(ctx, pack, watch, hidden) == false) return;

			// Out of their reach while the fight cools into a hunt (the fight's search would find him otherwise).
			Run(ctx, pack, watch, Kit::HideTime());
			const glm::vec3 far = hidden + Kit::FarAway;
			ctx.puppet.Park(far);

			const bool hunting = RunUntil(ctx, pack, watch, [&] { return StatusOf(ctx) != nullptr && StatusOf(ctx)->phase == TargetPhase::Hunting; }, 40.0f);
			ctx.Check(hunting, "the fight turns into a hunt");
			if (hunting == false) return;

			// The searchers walk.
			float fastest = 0.0f;
			std::vector<glm::vec3> last(pack.guards.size());
			for (size_t i = 0; i < pack.guards.size(); ++i) last[i] = pack.guards[i]->Position;
			const double huntAt = ctx.Now();
			while (ctx.Now() - huntAt < 8.0)
			{
				const double before = ctx.Now();
				ctx.Step();
				const float dt = static_cast<float>(ctx.Now() - before);
				for (size_t i = 0; i < pack.guards.size(); ++i)
				{
					if (dt > 0.0f && std::string(pack.guards[i]->CurrentSkillId()) == "search")
						fastest = std::max(fastest, Kit::Flat(pack.guards[i]->Position, last[i]) / dt);
					last[i] = pack.guards[i]->Position;
				}
			}
			ctx.Metric("hunt_fastest_search_speed", fastest);
			ctx.Check(fastest > 0.5f && fastest < 2.5f, "the hunters walk (fastest %.1f m/s)", fastest);
			ctx.Check(std::all_of(pack.guards.begin(), pack.guards.end(), [&](const NpcBase* guard) { return MeterOn(ctx, *guard) <= meter.suspect + 0.01f; }),
				"what they know of him is a lead: every meter is at yellow or below");

			// A glimpse: he stands in front of the nearest hunter for a moment, then is gone again.
			NpcBase* hunter = pack.guards[0];
			for (NpcBase* guard : pack.guards)
				if (Kit::Flat(guard->Position, hidden) < Kit::Flat(hunter->Position, hidden)) hunter = guard;

			const glm::vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(hunter->mesh->Rotation));
			glm::vec3 inView;
			if (ctx.world.FindClearSpot(hunter->Position, 8.0f, World::YawDegrees(forward), 15.0f, inView, 1.0f) == false)
				ctx.Abort("no open ground 8 m in front of the hunter");

			ctx.puppet.TeleportTo(FloorOf(inView));
			ctx.puppet.Hold(Posture::Still);
			Run(ctx, pack, watch, 0.3f);
			ctx.puppet.Park(far);
			Run(ctx, pack, watch, 0.5f);
			ctx.Check(MeterOn(ctx, *hunter) < meter.identify && StatusOf(ctx) != nullptr && StatusOf(ctx)->phase == TargetPhase::Hunting,
				"a glimpse of 0.3 s does not make him out (meter %.2f)", MeterOn(ctx, *hunter));

			// A steady sight does.
			ctx.puppet.TeleportTo(FloorOf(inView));
			ctx.puppet.Hold(Posture::Still);
			const bool seen = RunUntil(ctx, pack, watch, [&] { return MeterOn(ctx, *hunter) >= meter.identify; }, 8.0f);
			ctx.Check(seen, "a steady sight does (meter %.2f)", MeterOn(ctx, *hunter));
		}

		// The hunt drifts toward where he really is, by a bounded amount, and what it holds of him is what it knew.
		void HuntDriftsTowardPlayer(Ctx& ctx)
		{
			const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;
			const HuntRun run = WatchHunt(ctx, true, 55.0f);
			if (run.ready == false) return;
			HuntMetrics(ctx, run);

			ctx.Check(run.hunted && run.meanFirst >= 0.0f && run.meanLast >= 0.0f, "the hunt began with searchers out (%.0f s, means %.1f and %.1f m)", run.length, run.meanFirst, run.meanLast);
			if (run.length < 12.0)
			{
				// A guard that happened upon him in the first seconds ends the hunt before there is any progress to see (about one run in twenty): the
				// checks that need the hunt to go on are left out, the ones that must hold at every moment are not.
				ctx.Info("a guard found him %.0f s into the hunt: the progress checks do not apply", run.length);
			}

			// A hunt that a guard happens upon within 25 s ends before the squad has walked the 40 m with its looks round at every stop: no comparison
			// is made then (the map centre checks below still hold for it).
			ctx.Check(run.length < 25.0 || run.meanBest < run.meanFirst - 8.0f, "the searchers come nearer to him: %.1f m over the first 3 s of the hunt, %.1f m at the nearest (over 3 s), %.1f m over the last third", run.meanFirst, run.meanBest, run.meanLast);
			ctx.Check(run.length < 12.0 || (run.drifts >= 1 && run.driftLeft >= 10.0f), "the hunt's map centre moved toward him (%d moves, %.1f m nearer to him than where he was lost)", run.drifts, run.driftLeft);
			ctx.Check(run.driftSteps <= tuning.huntDrift + 2.6f && run.driftedAway == false, "by at most %.0f m a move (and a cell or two for where it lands), never away from him (longest %.1f m)", tuning.huntDrift, run.driftSteps);
			ctx.Check(run.driftNearest >= tuning.huntNoCloserThan - 2.0f, "and never closer than %.0f m to him (%.1f m)", tuning.huntNoCloserThan, run.driftNearest);
			ctx.Check(run.nearestClaim >= tuning.huntNoCloserThan - 1.0f, "none is sent to a place nearer than %.0f m to where he really is (%.1f m)", tuning.huntNoCloserThan, run.nearestClaim);
			ctx.Check(run.leaked == false, "no guard holds a record of him newer than the last time one saw him");
		}

		// The searchers of a hunt keep apart.
		void HuntFansOut(Ctx& ctx)
		{
			const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;
			const HuntRun run = WatchHunt(ctx, false, 45.0f);
			if (run.ready == false) return;
			HuntMetrics(ctx, run);

			ctx.Check(run.hunted && run.claims > 50, "the hunt sends searchers to places (%d orders)", run.claims);
			ctx.Check(run.closestClaimPair >= tuning.huntClaimSpacing - 0.5f, "their claims are always at least %.0f m apart while hunting (%.1f m)", tuning.huntClaimSpacing, run.closestClaimPair);
			ctx.Check(run.claimsDropped <= 1, "and a claim is kept until the searcher arrives or its ground is seen (%d of %d dropped on unlooked ground, at most 1)", run.claimsDropped, run.newClaims);
			const float standLimit = tuning.huntStuckTime * 2.0f + NpcSituationTuning::Get().search.claimDwell + 1.5f;
			ctx.Check(run.longestStand <= standLimit, "no searcher stands in one place for over %.1f s (a stop and its look-around, and two claims given up when the way is blocked; %.1f s)", standLimit, run.longestStand);
		}

		// Contact is what shares a fight (decision 8): a guard that cannot see him but is told by the one that does has his meter full, and one that
		// is out of earshot of all of it does not. One status covers the ones in contact.
		void SharedCombatIsFullDetection(Ctx& ctx)
		{
			const float identify = NpcPerceptionTuning::Get().meter.identify;
			const std::string player = ctx.puppet.Id();

			Pack pack = Surround(ctx, 1);
			NpcBase& seer = *pack.guards[0];

			// Beside the seer with its back to the fight, and one far away from all of it.
			glm::vec3 beside, away;
			if (ctx.world.FindClearSpot(FloorOf(seer.Position), 2.5f, World::YawDegrees(FloorOf(seer.Position) - pack.floor) + 90.0f, 80.0f, beside, 1.0f) == false)
				ctx.Abort("no open ground 2.5 m from the guard");
			NpcBase& told = Kit::SpawnGuard(ctx, "told", FloorOf(beside), World::YawDegrees(FloorOf(beside) - pack.floor));

			bool found = false;
			for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				found = ctx.world.FindClearSpot(pack.floor, 45.0f, yaw, 10.0f, away, 1.0f);
			if (found == false)
				ctx.Abort("no open ground 45 m from the player's start");
			NpcBase& far = Kit::SpawnGuard(ctx, "far", FloorOf(away), World::YawDegrees(pack.floor - FloorOf(away)) + 180.0f);
			ctx.Wait(3.0f);

			Watch watch;
			Appear(ctx, pack);

			const bool identified = RunUntil(ctx, pack, watch, [&] { return seer.GetMind().SeesHostile(); }, 15.0f);
			ctx.Check(identified, "the guard that sees him identifies him");
			if (identified == false) return;

			const bool shared = RunUntil(ctx, pack, watch, [&] { return MeterOf(told, player) >= identify; }, 6.0f);
			ctx.Check(shared, "the guard beside it that never saw him has his meter full within 6 s (%.2f)", MeterOf(told, player));
			ctx.Check(told.GetMind().Sees(player) == false, "without seeing him");

			Run(ctx, pack, watch, 4.0f);
			ctx.Check(MeterOf(far, player) < identify && StatusOf(ctx) != nullptr && StatusOf(ctx)->Has(far.Id) == false, "the guard out of earshot has nothing of him (%.2f, in the status: %s)", MeterOf(far, player), StatusOf(ctx) != nullptr && StatusOf(ctx)->Has(far.Id) ? "yes" : "no");

			const TargetStatus* status = StatusOf(ctx);
			ctx.Check(status != nullptr && status->Has(seer.Id) && status->Has(told.Id), "one status covers the two that are in contact");
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}

		// The Combat and Search situations of the player, with the members of each.
		std::vector<const NpcSituation*> HuntSituations(const std::string& player)
		{
			std::vector<const NpcSituation*> list;
			for (const auto& situation : CombatCoordinator::Get()->Situations())
			{
				if (situation->Subject() == player && (situation->Kind() == SituationKind::Combat || situation->Kind() == SituationKind::Search))
					list.push_back(situation.get());
			}
			return list;
		}

		bool InHunt(const NpcSituation& situation, const std::vector<NpcBase*>& group)
		{
			return std::any_of(group.begin(), group.end(), [&](const NpcBase* npc) { return situation.FindMember(npc->Id) != nullptr; });
		}

		// Two groups far apart that each fight him on their own sight, without ever speaking to each other, keep their own status and their own
		// situations (10.1): neither moves toward the other's fight or learns where the other saw him. An officer's radio call to both then links them: one status,
		// and the situations of the two are one of each kind.
		void StatusesFollowContact(Ctx& ctx)
		{
			const std::string player = ctx.puppet.Id();

			Pack near = Surround(ctx, 2, { 7.0f, 6.0f, 5.0f });

			// Where he slips away to from the first group.
			glm::vec3 hidden;
			if (HidingPlace(ctx, near, hidden) == false)
				ctx.Abort("no place near the start that none of the guards can see");

			// A second group far from the first, out of earshot of its shouts and shots, and no nearer to where he hides than the first group's
			// start (its sight reaches 40 m on alert: the first group must not come on it by walking to the place he slipped to).
			glm::vec3 farCentre;
			std::vector<glm::vec3> floors;
			bool found = false;
			for (float reach : { 50.0f, 60.0f, 70.0f, 85.0f })
			{
				for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				{
					glm::vec3 centre;
					if (ctx.world.FindClearSpot(near.floor, reach, yaw, 10.0f, centre, 1.0f) == false) continue;
					farCentre = FloorOf(centre);
					if (Kit::Flat(hidden, farCentre) < Kit::Flat(near.floor, farCentre)) continue;

					for (float ring : { 7.0f, 6.0f, 5.0f })
					{
						for (float first : { 0.0f, 40.0f, 80.0f })
						{
							found = Ring(ctx, farCentre, 3, ring, first, floors);
							if (found) break;
						}
						if (found) break;
					}
				}
				if (found) break;
			}
			if (found == false)
				ctx.Abort("no open ground with a view for a second group 50 m or more from the first");

			Pack apart;
			apart.floor = farCentre;
			for (size_t i = 0; i < 2; ++i)
			{
				const std::string post = "far_post_" + std::to_string(i);
				Kit::SpawnTaskPoint(ctx, post.c_str(), floors[i]);
				const std::string name = "far_gunman_" + std::to_string(i);
				apart.guards.push_back(&Kit::SpawnGuard(ctx, name.c_str(), floors[i], World::YawDegrees(farCentre - floors[i]), post, "npc_guard"));
				apart.floors.push_back(floors[i]);
			}
			ctx.Wait(3.0f);

			Watch watch;
			Appear(ctx, near);

			const bool first = RunUntil(ctx, near, watch, [&] { return near.guards[0]->GetMind().SeesHostile() && near.guards[1]->GetMind().SeesHostile(); }, 15.0f);
			ctx.Check(first, "the first group identifies him");
			if (first == false) return;

			Run(ctx, near, watch, 3.0f);
			const TargetStatus* one = StatusOf(ctx);
			ctx.Metric("groups_apart_m", Kit::Flat(near.floor, farCentre));
			ctx.Check(one != nullptr && one->Has(near.guards[0]->Id) && one->Has(near.guards[1]->Id), "the two of the first group shouted to each other: one status for the pair (%d members)", one != nullptr ? static_cast<int>(one->members.size()) : -1);
			ctx.Check(CombatCoordinator::Get()->Statuses().size() == 1, "and nobody else is in it (%d status)", static_cast<int>(CombatCoordinator::Get()->Statuses().size()));

			// He slips out of the first group's sight (and its know window runs out), then turns up in front of the second group, which has
			// heard nothing of the first.
			ctx.puppet.TeleportTo(hidden);
			ctx.puppet.Hold(Posture::Still);
			Run(ctx, near, watch, Kit::HideTime());
			ctx.puppet.TeleportTo(farCentre);
			ctx.puppet.Hold(Posture::Still);
			const bool second = RunUntil(ctx, apart, watch, [&] { return apart.guards[0]->GetMind().SeesHostile(); }, 15.0f);
			ctx.Check(second, "the second group sees and identifies him (the first group is %.0f m and %.0f m away)",
				Kit::Flat(near.guards[0]->Position, farCentre), Kit::Flat(near.guards[1]->Position, farCentre));
			if (second == false) return;

			Run(ctx, apart, watch, 0.5f);

			// Both fight, and nothing was said between them: for a while nothing crosses.
			const std::vector<TargetStatus>& statuses = CombatCoordinator::Get()->Statuses();
			ctx.Check(statuses.size() == 2, "two groups that never spoke have two statuses (%d)", static_cast<int>(statuses.size()));

			float nearestApproach = 1.0e9f;
			const float startApproach = std::min(Kit::Flat(near.guards[0]->Position, farCentre), Kit::Flat(near.guards[1]->Position, farCentre));
			bool mixed = false;
			bool sharedSituation = false;
			bool nearKnowsFar = false;
			bool farKnowsNear = false;
			const auto knowsNear = [&](const NpcBase& npc)
			{
				const NpcRecord* record = npc.GetMind().memory.Find(player, NpcRecordKind::Person);
				return record != nullptr && Kit::Flat(record->position, farCentre) < Kit::Flat(near.floor, farCentre) * 0.5f;
			};

			ctx.WaitUntil([&]
			{
				for (const TargetStatus& status : CombatCoordinator::Get()->Statuses())
				{
					mixed |= (status.Has(near.guards[0]->Id) || status.Has(near.guards[1]->Id)) && (status.Has(apart.guards[0]->Id) || status.Has(apart.guards[1]->Id));
				}

				for (const NpcSituation* situation : HuntSituations(player))
				{
					sharedSituation |= InHunt(*situation, near.guards) && InHunt(*situation, apart.guards);
				}

				for (const NpcBase* guard : near.guards)
				{
					nearestApproach = std::min(nearestApproach, Kit::Flat(guard->Position, farCentre));
					nearKnowsFar |= knowsNear(*guard);
				}
				for (const NpcBase* guard : apart.guards)
					farKnowsNear |= guard->GetMind().memory.Find(player, NpcRecordKind::Person) != nullptr && Kit::Flat(guard->GetMind().memory.Find(player, NpcRecordKind::Person)->position, near.floor) < Kit::Flat(near.floor, farCentre) * 0.5f;

				return false;
			}, 20.0f);

			ctx.Metric("nearest_approach_of_first_group", nearestApproach);
			ctx.Check(mixed == false, "for 20 s neither status holds a member of the other");
			ctx.Check(sharedSituation == false, "and no situation holds members of both groups");
			ctx.Check(nearKnowsFar == false && farKnowsNear == false, "and neither group learns where the other saw him (first group: %s, second: %s)", nearKnowsFar ? "yes" : "no", farKnowsNear ? "yes" : "no");
			ctx.Check(nearestApproach >= startApproach - 12.0f, "the first group does not go toward the other's fight (%.0f m at the nearest, %.0f m at the start)", nearestApproach, startApproach);

			// An officer turns up in front of him: it identifies him, and its radio call (an officer has one) reaches the first group and the second.
			// It stands beyond the share radius of every gunman of the second group (25.20): a friend within it and in sight of a fighter takes the fight
			// over without identifying him itself, and the radio call is made at the officer's own identification.
			const float shareRadius = NpcSituationTuning::Get().share.radius;
			glm::vec3 officerFloor = floors[2];
			bool officerFound = false;
			for (float distance : { 16.0f, 18.0f, 20.0f, 22.0f, 24.0f })
			{
				glm::vec3 spot;
				if (ctx.world.FindClearSpot(farCentre, distance, Kit::Yaw(farCentre, floors[2]), 20.0f, spot, 1.0f) == false) continue;
				const glm::vec3 candidate = FloorOf(spot);
				if (Kit::Flat(candidate, apart.guards[0]->Position) <= shareRadius + 2.0f || Kit::Flat(candidate, apart.guards[1]->Position) <= shareRadius + 2.0f) continue;

				officerFloor = candidate;
				officerFound = true;
				break;
			}
			if (officerFound == false)
				ctx.Abort("no open ground with a view of the player for an officer beyond the share radius of the second group");
			Kit::SpawnTaskPoint(ctx, "officer_post", officerFloor, "", 0.0f, World::YawDegrees(farCentre - officerFloor)); // it stays where it is until it has made him out
			NpcBase& officer = Kit::SpawnGuard(ctx, "officer", officerFloor, World::YawDegrees(farCentre - officerFloor), "officer_post", "npc_officer");
			ctx.WaitUntil([&] { return CombatCoordinator::Get()->Statuses().size() == 1; }, 15.0f);

			const TargetStatus* joined = StatusOf(ctx);
			ctx.Check(CombatCoordinator::Get()->Statuses().size() == 1 && joined != nullptr && joined->Has(near.guards[0]->Id) && joined->Has(apart.guards[0]->Id),
				"the officer's radio call links them: one status of both groups (%d status)", static_cast<int>(CombatCoordinator::Get()->Statuses().size()));

			int combats = 0;
			int searches = 0;
			bool foreign = false;
			for (const NpcSituation* situation : HuntSituations(player))
			{
				(situation->Kind() == SituationKind::Combat ? combats : searches) += 1;
				foreign |= joined == nullptr || situation->StatusId() != joined->id;
			}
			ctx.Check(combats <= 1 && searches <= 1 && foreign == false, "and their situations are one of each kind, under that status (%d fights, %d searches)", combats, searches);
			ctx.puppet.Park(farCentre + Kit::FarAway);
		}

		// Six guards, the player hides out of sight: nobody stays frozen in the open round the place he was last seen. The holders
		// stand at the doorways and narrow passages of the search map (search.maxWatchers at most), the flanker goes round by a route
		// of the approach map, and everybody else moves on to search.
		void DoorwaySquad(Ctx& ctx)
		{
			const NpcSearchTuning& search = NpcSituationTuning::Get().search;

			Pack pack = Surround(ctx, 6, { 12.0f, 10.0f, 8.0f }, {}, true);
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

			// The fight has lost him after the know window (10.1) and the guards go on to search while the status is still Combat; he is gone
			// from the place by then: what follows is measured from the start of the search.
			Run(ctx, pack, watch, Kit::HideTime());
			ctx.puppet.Park(hidden + Kit::FarAway);

			const bool searching = RunUntil(ctx, pack, watch, [&] { return Find(SituationKind::Search, ctx.puppet.Id()) != nullptr; }, 30.0f);
			ctx.Check(searching, "the search begins");
			if (searching == false) return;

			Run(ctx, pack, watch, 2.0f);
			std::vector<glm::vec3> early;
			for (const NpcBase* guard : pack.guards) early.push_back(guard->Position);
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
			Fairness(ctx, pack, watch, "doorway squad");
		}

		// ── A fight that is shared (NPC_AI_DESIGN.md 25.20) ─────────────────────────────────────────────────────────────

		// One guard (the spotter) that faces the player's start, with everything for the others to be put round it. Index 0 of the pack is the spotter.
		// The share radius the scenarios lay their guards out against: every distance below is a part of it, so the scenarios hold for whatever
		// `share.radius` the data has (they were first laid out for 15 m).
		float ShareRadius() { return NpcSituationTuning::Get().share.radius; }

		// How near a guard of the group stands to the spotter: at least this (no nearer than 3 m, so they do not stand shoulder to shoulder)...
		float ShareNear() { return std::min(3.0f, 0.4f * ShareRadius()); }
		// ...and at most this, well inside the radius.
		float ShareFar() { return 0.73f * ShareRadius(); }

		// The share scenarios test the rule, not the radius the game is tuned to: they run at the 15 m they were laid out for (the map has no cover near
		// enough to a spotter for a much smaller one), whatever `share.radius` the data has, and put the data back after.
		template <void (*Scenario)(Ctx&)>
		void AtShareRadius(Ctx& ctx)
		{
			struct Scope
			{
				float kept = NpcSituationTuning::ForTests().share.radius;
				Scope() { NpcSituationTuning::ForTests().share.radius = 15.0f; }
				~Scope() { NpcSituationTuning::ForTests().share.radius = kept; }
			} scope;

			Scenario(ctx);
		}

		struct ShareStage
		{
			Pack pack;
			glm::vec3 spotter{};     // its floor point
			float away = 0.0f;       // the way from the player's start through the spotter and on: the others stand there with their backs to the player
		};

		ShareStage ShareSpotter(Ctx& ctx)
		{
			ShareStage stage;
			stage.pack = Surround(ctx, 1);
			stage.spotter = stage.pack.floors[0];
			stage.away = Kit::Yaw(stage.pack.floor, stage.spotter);
			return stage;
		}

		// No line from anywhere within 1.5 m of the floor point `source` (eye heights) to the floor point `floor`: a wall stands between them whatever a fight moves
		// the one at `source` to.
		bool WalledFrom(const glm::vec3& source, const glm::vec3& floor)
		{
			for (float dx : { -1.5f, 0.0f, 1.5f })
			{
				for (float dz : { -1.5f, 0.0f, 1.5f })
				{
					for (float fromHeight : { 1.4f, 1.7f })
					{
						for (float toHeight : { 1.4f, 1.7f })
						{
							if (Physics::LineTrace(source + glm::vec3(dx, fromHeight, dz), floor + glm::vec3(0.0f, toHeight, 0.0f), BodyType::WorldOpaque).hasHit == false)
								return false;
						}
					}
				}
			}
			return true;
		}

		// A spotter at a place with a wall near it: the player's place 12 m away in its view, and a floor point ShareNear to ShareFar from it that a wall hides from it
		// whatever it moves to. The place is found on the navigation grid, so the map needs no special one. Aborts when the map has none.
		ShareStage ShareWallStage(Ctx& ctx, glm::vec3& wallFloor)
		{
			ShareStage stage;
			const glm::vec3 start = Kit::CleanRoom(ctx);

			std::vector<int> cells;
			NavGrid::CellsInRadius(start, 70.0f, cells, 6.0f);

			glm::vec3 spotter, player;
			bool found = false;
			for (size_t i = 0; i < cells.size() && found == false; i += 3)
			{
				spotter = NavGrid::GetCell(cells[i]).floor;

				glm::vec3 spot;
				bool seen = false;
				for (float yaw = 0.0f; yaw < 360.0f && seen == false; yaw += 90.0f)
				{
					if (ctx.world.FindClearSpot(spotter, 12.0f, yaw, 20.0f, spot, 1.0f)) seen = true;
				}
				if (seen == false) continue;
				player = FloorOf(spot);

				std::vector<int> near;
				NavGrid::CellsInRadius(spotter, ShareFar(), near, 3.0f);
				for (int index : near)
				{
					const glm::vec3 floor = NavGrid::GetCell(index).floor;
					const float away = Kit::Flat(floor, spotter);
					if (away < ShareNear() || away > ShareFar() || WalledFrom(spotter, floor) == false) continue;

					wallFloor = floor;
					found = true;
					break;
				}
			}
			if (found == false)
				ctx.Abort("no place on the map with a wall near a spotter that has a view of the player's place");

			stage.pack.floor = player;
			Place(ctx, stage.pack, { spotter });
			ctx.Wait(3.0f);
			stage.spotter = spotter;
			stage.away = Kit::Yaw(player, spotter);
			return stage;
		}

		// A floor point `distance` (or a little nearer or further) from `from` toward `yaw` with a clear view of `from`.
		bool ShareSpot(Ctx& ctx, const glm::vec3& from, float distance, float yaw, glm::vec3& floorOut)
		{
			for (float step : { 0.0f, -1.0f, 1.0f, -2.0f, 2.0f })
			{
				for (float tolerance : { 15.0f, 35.0f })
				{
					glm::vec3 spot;
					if (ctx.world.FindClearSpot(from, distance + step, yaw, tolerance, spot, 1.5f))
					{
						floorOut = FloorOf(spot);
						return true;
					}
				}
			}
			return false;
		}

		// An NPC of its own on a post at `floor`, standing the way `yaw` says (so it keeps its back to the fight), of this class and, when
		// `faction` says so, of a faction that has no class of its own.
		NpcBase& ShareNpc(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const char* className = "npc_guard", const char* faction = "")
		{
			const std::string post = std::string("post_") + name;
			Kit::SpawnTaskPoint(ctx, post.c_str(), floor, "", 0.0f, yaw);

			std::map<std::string, std::string> keys;
			keys["target"] = post;

			NpcBase* npc = dynamic_cast<NpcBase*>(ctx.world.SpawnNpc(className, name, floor + Kit::CentreOffset, yaw, keys));
			if (npc == nullptr)
				ctx.Abort("could not spawn the npc %s", name);

			if (faction[0] != '\0')
				npc->SetFactionForTests(faction);
			return *npc;
		}

		// A guard of the pack `distance` from the spotter toward `bearing` (the way `away` plus an angle), looking where `facing` says: with a clear view of the spotter.
		NpcBase& ShareMate(Ctx& ctx, ShareStage& stage, const char* name, float distance, float bearing, float facing)
		{
			glm::vec3 floor;
			if (ShareSpot(ctx, stage.spotter, distance, bearing, floor) == false)
				ctx.Abort("no open ground %.0f m from the spotter toward %.0f degrees with a view of it", distance, bearing);

			NpcBase& npc = ShareNpc(ctx, name, floor, facing);
			stage.pack.guards.push_back(&npc);
			stage.pack.floors.push_back(floor);
			return npc;
		}

		// A floor point between minAway and maxAway metres from "around" (a floor point) with a clear view of it, that the player's start cannot see (standing or
		// lowered), at least minFromSpotter from the spotter and 2 m from each of "taken": where an NPC cannot take the fight over by seeing him itself,
		// not even when it turns round. False when the map has none.
		bool ShareHiddenSpot(Ctx& ctx, const ShareStage& stage, const glm::vec3& around, float minAway, float maxAway, float minFromSpotter, const std::vector<glm::vec3>& taken, glm::vec3& floorOut)
		{
			const glm::vec3 playerEye = stage.pack.floor + glm::vec3(0.0f, 1.6f, 0.0f);

			std::vector<int> cells;
			NavGrid::CellsInRadius(around, maxAway + 1.0f, cells, 3.0f);

			float best = 1.0e9f;
			bool found = false;
			for (int index : cells)
			{
				const glm::vec3 floor = NavGrid::GetCell(index).floor;
				const float away = Kit::Flat(floor, around);
				if (away < minAway || away > maxAway || Kit::Flat(floor, stage.spotter) < minFromSpotter) continue;
				if (std::any_of(taken.begin(), taken.end(), [&](const glm::vec3& other) { return Kit::Flat(floor, other) < 2.0f; })) continue;

				const glm::vec3 centre = floor + glm::vec3(0.0f, 1.6f, 0.0f);
				const glm::vec3 low = floor + glm::vec3(0.0f, 0.5f, 0.0f);

				// A line that is clear from everywhere "around" can move to in a fight (1.5 m each way) and at the eye heights the two can have, so it stays
				// clear when they move a little.
				bool clear = true;
				for (float dx : { -1.5f, 0.0f, 1.5f })
				{
					for (float dz : { -1.5f, 0.0f, 1.5f })
					{
						for (float fromHeight : { 1.3f, 1.6f, 1.9f })
						{
							for (float toHeight : { 1.3f, 1.6f })
								clear = clear && Physics::LineTrace(around + glm::vec3(dx, fromHeight, dz), floor + glm::vec3(0.0f, toHeight, 0.0f), BodyType::WorldOpaque).hasHit == false;
						}
					}
				}
				if (clear == false) continue;
				if (Physics::LineTrace(playerEye, centre, BodyType::WorldOpaque).hasHit == false || Physics::LineTrace(playerEye, low, BodyType::WorldOpaque).hasHit == false) continue;

				const float score = std::abs(away - 0.5f * (minAway + maxAway));
				if (score < best)
				{
					best = score;
					floorOut = floor;
					found = true;
				}
			}
			return found;
		}

		// Three guards round the spotter, ShareNear to ShareFar from it, each with a clear view of it and its back to the player, out of the player's sight: they cannot see him.
		void ShareBehind(Ctx& ctx, ShareStage& stage)
		{
			std::vector<glm::vec3> taken{ stage.spotter };
			for (int i = 0; i < 3; ++i)
			{
				glm::vec3 floor;
				if (ShareHiddenSpot(ctx, stage, stage.spotter, ShareNear(), ShareFar(), 0.0f, taken, floor) == false)
					ctx.Abort("no place %.1f to %.1f m from the spotter that it can see and the player's start cannot", ShareNear(), ShareFar());

				taken.push_back(floor);
				const std::string name = "mate_" + std::to_string(i);
				stage.pack.guards.push_back(&ShareNpc(ctx, name.c_str(), floor, stage.away));
				stage.pack.floors.push_back(floor);
			}
		}

		// The Person record an NPC holds of the player, null when it has none.
		const NpcRecord* PlayerRecord(const NpcBase& npc, const std::string& player)
		{
			return npc.GetMind().memory.Find(player, NpcRecordKind::Person);
		}

		// What a shared fight leaves in the receiver and a shout never does: the record as the sender has it (seen, certain), not as it was told (0.8 of it).
		bool HoldsSeenRecord(const NpcBase& npc, const std::string& player)
		{
			const NpcRecord* record = PlayerRecord(npc, player);
			return record != nullptr && record->source == NpcRecordSource::Saw && record->certainty > 0.99f && record->detail == "hostile";
		}

		// An NPC the share must not reach: it counts as a leak when it is in Combat with the player, or holds a seen and certain record of him, before it has
		// seen him itself (what an NPC that turns round and sees him does is its own fight).
		struct Watched
		{
			NpcBase* npc = nullptr;
			bool sawHim = false;
			int leaked = 0;
			double leakedAt = -1.0;
		};

		void StepWatched(Ctx& ctx, const Pack& pack, Watch& watch, std::vector<Watched>& watched, const std::string& player)
		{
			Run(ctx, pack, watch, StepSeconds);

			for (Watched& one : watched)
			{
				if (one.npc->GetMind().Sees(player)) one.sawHim = true;
				if (one.sawHim) continue;

				if (one.npc->GetMind().InCombatWith(player) || HoldsSeenRecord(*one.npc, player))
				{
					++one.leaked;
					if (one.leakedAt < 0.0) one.leakedAt = ctx.Now();
				}
			}
		}

		// How long the share may take from the moment the sender's Combat has lasted `combatAfter`: its interval, the frames it takes to arrive, and a little.
		float ShareBound()
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			return share.combatAfter + share.interval + 0.5f;
		}

		// Steps until the NPC is in Combat with the player; false when it never is within `timeout`.
		bool WaitCombat(Ctx& ctx, const Pack& pack, Watch& watch, const NpcBase& npc, const std::string& player, float timeout)
		{
			return RunUntil(ctx, pack, watch, [&] { return npc.GetMind().InCombatWith(player); }, timeout);
		}

		// What an NPC that took a fight over must hold: his meter full, and the record as the sender had it.
		void CheckTakenOver(Ctx& ctx, const NpcBase& npc, const std::string& player)
		{
			ctx.Check(MeterOf(npc, player) >= NpcPerceptionTuning::Get().meter.identify, "%s has his meter full (%.2f)", npc.Name.c_str(), MeterOf(npc, player));
			ctx.Check(HoldsSeenRecord(npc, player), "%s holds the record of him as it was passed (seen, certain, a hostile), not as it is told", npc.Name.c_str());
		}

		// A group of four in the open and only the spotter faces the player: once it has been in Combat for more than `combatAfter` the three behind it that it
		// has a clear line to are in Combat with the player too, at full detection, holding the record of him that the spotter holds (as it is: seen, certain).
		void ShareGroup(Ctx& ctx)
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			const std::string player = ctx.puppet.Id();

			ShareStage stage = ShareSpotter(ctx);
			ShareBehind(ctx, stage);
			ctx.Wait(3.0f);
			Pack& pack = stage.pack;
			NpcBase& spotter = *pack.guards[0];

			for (size_t i = 1; i < pack.guards.size(); ++i)
			{
				const NpcBase& mate = *pack.guards[i];
				ctx.Check(Kit::Flat(mate.Position, spotter.Position) <= share.radius, "%s stands %.1f m from the spotter (radius %.0f m)", mate.Name.c_str(), Kit::Flat(mate.Position, spotter.Position), share.radius);
				ctx.Check(Physics::LineTrace(spotter.observer->position, mate.observer->position, BodyType::WorldOpaque).hasHit == false, "%s has a clear line to the spotter", mate.Name.c_str());
			}

			Watch watch;
			Appear(ctx, pack);

			const bool fighting = WaitCombat(ctx, pack, watch, spotter, player, 20.0f);
			ctx.Check(fighting, "the spotter is in Combat with him");
			if (fighting == false) return;

			const double began = ctx.Now();
			std::vector<double> joined(pack.guards.size(), -1.0);
			std::vector<bool> sawAtJoin(pack.guards.size(), false);
			std::vector<float> apart(pack.guards.size(), -1.0f);
			std::vector<double> late(pack.guards.size(), 0.0);

			while (ctx.Now() - began < ShareBound())
			{
				Run(ctx, pack, watch, StepSeconds);
				for (size_t i = 1; i < pack.guards.size(); ++i)
				{
					if (joined[i] >= 0.0 || pack.guards[i]->GetMind().InCombatWith(player) == false) continue;

					joined[i] = ctx.Now() - began;
					sawAtJoin[i] = pack.guards[i]->GetMind().Sees(player);

					// The record it holds now is the one the spotter held a frame ago: the place and the time are the spotter's.
					const NpcRecord* theirs = PlayerRecord(spotter, player);
					const NpcRecord* mine = PlayerRecord(*pack.guards[i], player);
					if (theirs != nullptr && mine != nullptr)
					{
						apart[i] = Kit::Flat(mine->position, theirs->position);
						late[i] = theirs->time - mine->time;
					}
				}
			}

			for (size_t i = 1; i < pack.guards.size(); ++i)
			{
				const NpcBase& mate = *pack.guards[i];
				ctx.Metric(mate.Name + "_joined_s", joined[i]);
				ctx.Check(joined[i] >= 0.0, "%s is in Combat with him within %.1f s of the spotter's Combat (%.2f s)", mate.Name.c_str(), ShareBound(), joined[i]);
				ctx.Check(joined[i] > share.combatAfter - 0.2, "and not before the spotter's Combat is %.1f s old (%.2f s)", share.combatAfter, joined[i]);
				ctx.Check(sawAtJoin[i] == false, "%s did not see him when it joined: it was told", mate.Name.c_str());
				CheckTakenOver(ctx, mate, player);
			}

			// The record is the spotter's: where he is, when it was true, how it was got.
			for (size_t i = 1; i < pack.guards.size(); ++i)
				ctx.Check(apart[i] >= 0.0f && apart[i] < 0.5f && late[i] < 0.2, "%s: his place and the time of it are the spotter's (%.2f m apart, %.2f s old)", pack.guards[i]->Name.c_str(), apart[i], late[i]);
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}

		// Nothing is shared before the spotter has been in Combat for `combatAfter`: until then the ones behind it are not in Combat and hold no seen record of him
		// (a shout at the moment he is made out tells them, and that is no share); after it, they are.
		void ShareWaitsForCombatTime(Ctx& ctx)
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			const std::string player = ctx.puppet.Id();

			ShareStage stage = ShareSpotter(ctx);
			ShareBehind(ctx, stage);
			ctx.Wait(3.0f);
			Pack& pack = stage.pack;
			NpcBase& spotter = *pack.guards[0];

			std::vector<Watched> watched;
			for (size_t i = 1; i < pack.guards.size(); ++i)
			{
				Watched one;
				one.npc = pack.guards[i];
				watched.push_back(one);
			}

			Watch watch;
			Appear(ctx, pack);

			const bool fighting = WaitCombat(ctx, pack, watch, spotter, player, 20.0f);
			ctx.Check(fighting, "the spotter is in Combat with him");
			if (fighting == false) return;

			const double began = ctx.Now();
			int steps = 0;
			while (ctx.Now() - began < share.combatAfter - 0.1)
			{
				StepWatched(ctx, pack, watch, watched, player);
				++steps;
			}

			ctx.Metric("steps_before_the_share", steps);
			for (const Watched& one : watched)
				ctx.Check(one.leaked == 0, "%s is not in Combat with him, and holds no seen record of him, in the first %.1f s of the spotter's Combat (%d steps)", one.npc->Name.c_str(), share.combatAfter - 0.1f, one.leaked);

			// Not vacuous: a moment later they have it.
			const bool shared = RunUntil(ctx, pack, watch, [&] { return std::all_of(watched.begin(), watched.end(), [&](const Watched& one) { return one.npc->GetMind().InCombatWith(player); }); }, ShareBound());
			ctx.Check(shared, "and then they all are, within %.1f s of the spotter's Combat (%.2f s)", ShareBound(), ctx.Now() - began);
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}

		// The share is for the ones within `radius` of the spotter with a line to it: one behind a wall, and one beyond the radius, are not reached by a fight that
		// has lasted past `combatAfter`; a guard that steps into the open within the radius during the same fight is (so the same fight shows the difference).
		void ShareNeedsReachAndLine(Ctx& ctx)
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			const std::string player = ctx.puppet.Id();

			glm::vec3 wallFloor;
			ShareStage stage = ShareWallStage(ctx, wallFloor);
			NpcBase& spotter = *stage.pack.guards[0];

			NpcBase& walled = ShareNpc(ctx, "mate_walled", wallFloor, stage.away);
			stage.pack.guards.push_back(&walled);
			stage.pack.floors.push_back(wallFloor);

			// Beyond the radius, far enough that nobody of the fight comes within it of this guard, in view of the spotter.
			glm::vec3 farFloor;
			bool farFound = false;
			for (float distance : { share.radius + 17.0f, share.radius + 13.0f, share.radius + 10.0f })
			{
				farFound = ShareHiddenSpot(ctx, stage, stage.spotter, distance, distance + 6.0f, distance, { stage.spotter }, farFloor) || ShareSpot(ctx, stage.spotter, distance, stage.away + 20.0f, farFloor);
				if (farFound) break;
			}
			if (farFound == false)
				ctx.Abort("no ground %.0f m or more from the spotter with a view of it", share.radius + 10.0f);
			NpcBase& far = ShareNpc(ctx, "mate_far", farFloor, stage.away);
			stage.pack.guards.push_back(&far);
			stage.pack.floors.push_back(farFloor);
			ctx.Wait(3.0f);

			Pack& pack = stage.pack;
			ctx.Check(Physics::LineTrace(spotter.observer->position, walled.observer->position, BodyType::WorldOpaque).hasHit, "the walled guard has no line to the spotter (%.1f m away)", Kit::Flat(walled.Position, spotter.Position));
			ctx.Check(Kit::Flat(walled.Position, spotter.Position) <= share.radius, "and it is within the radius (%.0f m)", share.radius);
			ctx.Check(Kit::Flat(far.Position, spotter.Position) > share.radius + 8.0f, "the far guard is well beyond it (%.1f m, radius %.0f m)", Kit::Flat(far.Position, spotter.Position), share.radius);
			ctx.Check(Physics::LineTrace(spotter.observer->position, far.observer->position, BodyType::WorldOpaque).hasHit == false, "with a clear line to the spotter");

			std::vector<Watched> watched(2);
			watched[0].npc = &walled;
			watched[1].npc = &far;

			Watch watch;
			Appear(ctx, pack);

			const bool fighting = WaitCombat(ctx, pack, watch, spotter, player, 20.0f);
			ctx.Check(fighting, "the spotter is in Combat with him");
			if (fighting == false) return;

			// The fight goes on for well past the time of the share, and then some. The wall guard counts as reached only when the spotter had a line to it within the
			// radius a moment before (the spotter moves in a fight, and the guard stands at the edge of what the wall hides).
			const double began = ctx.Now();
			int steps = 0, stepsWithLine = 0, leakedWithoutLine = 0;
			double lastLine = -1.0e9;
			double firstLine = -1.0, joinedAt = -1.0;
			while (ctx.Now() - began < 2.0f * ShareBound())
			{
				StepWatched(ctx, pack, watch, watched, player);
				++steps;

				const bool line = Kit::Flat(walled.Position, spotter.Position) <= share.radius && Physics::LineTrace(spotter.observer->position, walled.observer->position, BodyType::WorldOpaque).hasHit == false;
				if (line)
				{
					++stepsWithLine;
					lastLine = ctx.Now();
					if (firstLine < 0.0) firstLine = ctx.Now() - began;
				}
				if (walled.GetMind().InCombatWith(player) && joinedAt < 0.0) joinedAt = ctx.Now() - began;
				if ((walled.GetMind().InCombatWith(player) || HoldsSeenRecord(walled, player)) && walled.GetMind().Sees(player) == false && ctx.Now() - lastLine > 0.15)
					++leakedWithoutLine;
			}

			ctx.Metric("wall_guard_steps_with_a_line", stepsWithLine);
			ctx.Metric("wall_guard_first_line_s", firstLine);
			ctx.Metric("wall_guard_joined_s", joinedAt);
			ctx.Check(firstLine > share.combatAfter + 0.2f, "the spotter had no line to the wall guard until %.2f s into its Combat, past the %.1f s the share waits for: only the wall held it back", firstLine, share.combatAfter);
			ctx.Check(joinedAt < 0.0 || joinedAt >= firstLine, "the wall guard took the fight over (%.2f s) only once there was a line (%.2f s)", joinedAt, firstLine);
			ctx.Check(leakedWithoutLine == 0, "the guard behind the wall is not in Combat with him and holds no seen record of him unless it saw him, or the spotter had a line to it a moment before (%d steps)", leakedWithoutLine);
			ctx.Check(watched[1].leaked == 0, "the guard beyond the radius is not in Combat with him and holds no seen record before it sees him (%d steps)", watched[1].leaked);

			// The same fight reaches a guard that comes into the open within the radius.
			glm::vec3 openFloor;
			if (ShareSpot(ctx, stage.spotter, std::min(5.0f, 0.7f * share.radius), stage.away + 90.0f, openFloor) == false)
				ctx.Abort("no open ground %.1f m from the spotter with a view of it", std::min(5.0f, 0.7f * share.radius));
			NpcBase& open = ShareNpc(ctx, "mate_open", openFloor, stage.away);
			stage.pack.guards.push_back(&open);

			const double came = ctx.Now();
			const bool openShared = RunUntil(ctx, pack, watch, [&] { return open.GetMind().InCombatWith(player); }, share.interval + 1.0f);
			ctx.Check(openShared, "a guard that arrives in the open within the radius takes the fight over (%.2f s after it arrived)", ctx.Now() - came);
			ctx.Check(open.GetMind().Sees(player) == false, "without seeing him: it was told");
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}

		// A fight is passed on and on: A fights, B is within A's radius, C is within B's and beyond A's. C takes the fight over once B has been in Combat for
		// `combatAfter`, and not before: until then nothing reached it (a shout of A does not carry so far).
		void ShareChains(Ctx& ctx)
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			const std::string player = ctx.puppet.Id();

			ShareStage stage = ShareSpotter(ctx);
			NpcBase& spotter = *stage.pack.guards[0];

			glm::vec3 secondFloor;
			if (ShareHiddenSpot(ctx, stage, stage.spotter, 0.47f * share.radius, ShareFar(), 0.0f, { stage.spotter }, secondFloor) == false)
				ctx.Abort("no place %.1f to %.1f m from the spotter that it can see and the player's start cannot", 0.47f * share.radius, ShareFar());
			NpcBase& second = ShareNpc(ctx, "link_b", secondFloor, stage.away);
			stage.pack.guards.push_back(&second);
			stage.pack.floors.push_back(secondFloor);

			// The third is out of the player's sight, so nothing but the second's share can make it fight him.
			glm::vec3 lastFloor;
			if (ShareHiddenSpot(ctx, stage, secondFloor, 0.53f * share.radius, 0.87f * share.radius, 1.13f * share.radius, { stage.spotter, secondFloor }, lastFloor) == false)
				ctx.Abort("no place within %.1f m of the second guard, beyond %.1f m of the spotter, that the second can see and the player's start cannot", 0.87f * share.radius, 1.13f * share.radius);

			NpcBase& third = ShareNpc(ctx, "link_c", lastFloor, stage.away);
			stage.pack.guards.push_back(&third);
			stage.pack.floors.push_back(lastFloor);
			ctx.Wait(3.0f);

			Pack& pack = stage.pack;
			ctx.Check(Kit::Flat(second.Position, spotter.Position) <= share.radius, "B is within A's radius (%.1f m)", Kit::Flat(second.Position, spotter.Position));
			ctx.Check(Kit::Flat(third.Position, second.Position) <= share.radius, "C is within B's radius (%.1f m)", Kit::Flat(third.Position, second.Position));
			ctx.Check(Kit::Flat(third.Position, spotter.Position) > share.radius, "and beyond A's (%.1f m)", Kit::Flat(third.Position, spotter.Position));
			ctx.Check(Physics::LineTrace(spotter.observer->position, second.observer->position, BodyType::WorldOpaque).hasHit == false, "B has a clear line to A");
			ctx.Check(Physics::LineTrace(second.observer->position, third.observer->position, BodyType::WorldOpaque).hasHit == false, "and C to B");

			std::vector<Watched> third_watch(1);
			third_watch[0].npc = &third;

			Watch watch;
			Appear(ctx, pack);

			const bool fighting = WaitCombat(ctx, pack, watch, spotter, player, 20.0f);
			ctx.Check(fighting, "A is in Combat with him");
			if (fighting == false) return;

			const double aBegan = ctx.Now();
			double bBegan = -1.0;
			double cBegan = -1.0;

			while (ctx.Now() - aBegan < 2.0 * ShareBound() + share.combatAfter && cBegan < 0.0)
			{
				StepWatched(ctx, pack, watch, third_watch, player);

				if (bBegan < 0.0 && second.GetMind().InCombatWith(player)) bBegan = ctx.Now();
				if (cBegan < 0.0 && third.GetMind().InCombatWith(player)) cBegan = ctx.Now();
			}

			ctx.Metric("b_joined_s", bBegan - aBegan);
			ctx.Metric("c_joined_s", cBegan - bBegan);
			ctx.Check(bBegan >= 0.0, "B takes the fight over from A (%.2f s after A's Combat)", bBegan - aBegan);
			ctx.Check(cBegan >= 0.0, "C takes it over from B (%.2f s after B's Combat)", cBegan - bBegan);
			if (bBegan < 0.0 || cBegan < 0.0) return;

			ctx.Check(cBegan - bBegan > share.combatAfter - 0.2 && cBegan - bBegan <= ShareBound(), "after B had been in Combat for %.1f s: %.2f s later (at most %.1f s)", share.combatAfter, cBegan - bBegan, ShareBound());
			ctx.Check(cBegan - aBegan > 2.0 * share.combatAfter - 0.3, "so not before the second link: %.2f s after A's Combat", cBegan - aBegan);
			ctx.Check(MeterOf(third, player) >= NpcPerceptionTuning::Get().meter.identify, "C has his meter full (%.2f)", MeterOf(third, player));
			ctx.Check(third.GetMind().Sees(player) == false, "without seeing him");
			ctx.Check(third_watch[0].leaked == 0 || third_watch[0].leakedAt >= bBegan + share.combatAfter - 0.2, "and nothing reached C before B's share: no combat or seen record at %.2f s after B's Combat", third_watch[0].leakedAt - bBegan);
			ctx.Check(HoldsSeenRecord(third, player), "C holds the record as it was passed on (seen, certain, a hostile)");
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}

		// A meter that is still rising shares nothing: the spotter has him at about half and not in Combat, and nobody else holds a thing of him, not while it
		// rises and not for longer than `combatAfter` after it stopped.
		void ShareIgnoresRisingMeter(Ctx& ctx)
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;
			const std::string player = ctx.puppet.Id();

			ShareStage stage = ShareSpotter(ctx);
			ShareBehind(ctx, stage);
			ctx.Wait(3.0f);
			Pack& pack = stage.pack;
			NpcBase& spotter = *pack.guards[0];

			std::vector<Watched> watched;
			for (size_t i = 1; i < pack.guards.size(); ++i)
			{
				Watched one;
				one.npc = pack.guards[i];
				watched.push_back(one);
			}

			Watch watch;
			Appear(ctx, pack);

			// While it rises, and then a little longer than the share's time with him gone again.
			int rising = 0;
			int touched = 0;
			const double started = ctx.Now();
			while (MeterOf(spotter, player) < 0.5f && ctx.Now() - started < 20.0)
			{
				StepWatched(ctx, pack, watch, watched, player);
				++rising;
				for (const Watched& one : watched)
					touched += (MeterOf(*one.npc, player) > 0.0f || PlayerRecord(*one.npc, player) != nullptr) ? 1 : 0;
			}

			ctx.Check(MeterOf(spotter, player) >= 0.5f && MeterOf(spotter, player) < meter.identify, "the spotter's meter rose to %.2f, short of full (%.2f)", MeterOf(spotter, player), meter.identify);
			ctx.puppet.Park(pack.floor + Kit::FarAway);

			const double stopped = ctx.Now();
			while (ctx.Now() - stopped < share.combatAfter + share.interval + 1.0)
			{
				StepWatched(ctx, pack, watch, watched, player);
				for (const Watched& one : watched)
					touched += (MeterOf(*one.npc, player) > 0.0f || PlayerRecord(*one.npc, player) != nullptr) ? 1 : 0;
			}

			ctx.Metric("rising_steps", rising);
			ctx.Check(rising >= 10, "the meter took a while to rise (%d steps)", rising);
			ctx.Check(spotter.GetMind().InCombatWith(player) == false && spotter.GetMind().alert != NpcAlert::Combat, "the spotter was never in Combat");
			ctx.Check(touched == 0, "nobody else had a meter or a record of him at any step (%d)", touched);
			for (const Watched& one : watched)
				ctx.Check(one.leaked == 0, "%s was not in Combat and held no seen record (%d steps)", one.npc->Name.c_str(), one.leaked);
		}

		// A civilian (it cannot fight: it has its own panic and its own reporting) and a fighter of a faction that is no friend of the spotter's (neutral to it), both
		// within the radius and in sight of the spotter, are not pulled into the fight, while a guard beside them is. They stand out of the player's sight, so
		// neither can come to the fight by seeing him itself. A fighter of a hostile faction is asked about directly (a bandit in the group would fight the guards and
		// there would be no scene left): the share does not reach it, and does when the two factions are made friends and nothing else changes.
		void ShareLeavesCiviliansAndEnemies(Ctx& ctx)
		{
			const NpcShareTuning& share = NpcSituationTuning::Get().share;
			const std::string player = ctx.puppet.Id();

			ShareStage stage = ShareSpotter(ctx);
			NpcBase& spotter = *stage.pack.guards[0];

			std::vector<glm::vec3> taken{ stage.spotter };
			glm::vec3 spots[4];
			for (int i = 0; i < 4; ++i)
			{
				if (ShareHiddenSpot(ctx, stage, stage.spotter, ShareNear(), ShareFar(), 0.0f, taken, spots[i]) == false)
					ctx.Abort("no place %.1f to %.1f m from the spotter that it can see and the player's start cannot", ShareNear(), ShareFar());
				taken.push_back(spots[i]);
			}

			// The outsiders are a faction of their own; here it is made neutral to the watch both ways (no fight between them).
			CombatCoordinator::Get()->SetRelation("outsider", "watch", NpcRelation::Neutral);
			CombatCoordinator::Get()->SetRelation("watch", "outsider", NpcRelation::Neutral);

			NpcBase& mate = ShareNpc(ctx, "mate_open", spots[0], stage.away);
			stage.pack.guards.push_back(&mate);
			stage.pack.floors.push_back(spots[0]);
			NpcBase& civilian = ShareNpc(ctx, "witness", spots[1], stage.away, "npc_civilian");
			NpcBase& neutral = ShareNpc(ctx, "stranger", spots[2], stage.away, "npc_guard", "outsider");
			ctx.Wait(3.0f);

			Pack& pack = stage.pack;
			ctx.Check(CombatCoordinator::RelationOf(neutral.GetFractionTag(), spotter.GetFractionTag()) == NpcRelation::Neutral, "the stranger's faction is neutral to the spotter's");
			ctx.Check(civilian.GetMind().CanFight() == false && neutral.GetMind().CanFight(), "the civilian cannot fight, the stranger can");
			for (const NpcBase* other : { &civilian, &neutral })
			{
				ctx.Check(Kit::Flat(other->Position, spotter.Position) <= share.radius, "%s is within the radius (%.1f m)", other->Name.c_str(), Kit::Flat(other->Position, spotter.Position));
				ctx.Check(Physics::LineTrace(spotter.observer->position, other->observer->position, BodyType::WorldOpaque).hasHit == false, "%s has a clear line to the spotter", other->Name.c_str());
			}

			std::vector<Watched> watched(2);
			watched[0].npc = &civilian;
			watched[1].npc = &neutral;

			Watch watch;
			Appear(ctx, pack);

			const bool fighting = WaitCombat(ctx, pack, watch, spotter, player, 20.0f);
			ctx.Check(fighting, "the spotter is in Combat with him");
			if (fighting == false) return;

			const double began = ctx.Now();
			const bool mateShared = RunUntil(ctx, pack, watch, [&] { return mate.GetMind().InCombatWith(player); }, ShareBound());
			ctx.Check(mateShared, "the guard beside them takes the fight over within %.1f s (%.2f s)", ShareBound(), ctx.Now() - began);

			while (ctx.Now() - began < ShareBound() + 1.0f)
				StepWatched(ctx, pack, watch, watched, player);

			ctx.Check(watched[0].leaked == 0, "the civilian is not pulled into the fight (%d steps in Combat or holding a seen record)", watched[0].leaked);
			ctx.Check(watched[1].leaked == 0, "nor is the fighter of the neutral faction (%d steps)", watched[1].leaked);
			ctx.Metric("stranger_saw_him", watched[1].sawHim ? 1 : 0);

			// A bandit comes into the group, calm and in sight of the spotter: the share would not reach it. Nothing else decides that but the factions.
			NpcBase& bandit = ShareNpc(ctx, "bandit", spots[3], stage.away, "npc_bandit");
			ctx.Wait(0.2f);

			const NpcRecord* held = PlayerRecord(spotter, player);
			if (held == nullptr)
				ctx.Abort("the spotter holds no record of the player");
			NpcMessage message;
			message.kind = NpcMessageKind::Share;
			message.records.push_back(*held);

			const CombatCoordinator& director = *CombatCoordinator::Get();
			CombatCoordinator::Get()->SetRelation("outsider", "watch", NpcRelation::Friend);
			CombatCoordinator::Get()->SetRelation("watch", "outsider", NpcRelation::Friend);
			ctx.Check(CombatCoordinator::RelationOf(bandit.GetFractionTag(), spotter.GetFractionTag()) == NpcRelation::Hostile, "the bandit's faction is hostile to the spotter's");
			ctx.Check(NpcBase::ShareReaches(message, spotter, bandit) == false, "the share does not reach the bandit, which is within the radius with a clear line (%.1f m)", Kit::Flat(bandit.Position, spotter.Position));

			CombatCoordinator::Get()->SetRelation("bandit", "watch", NpcRelation::Friend);
			CombatCoordinator::Get()->SetRelation("watch", "bandit", NpcRelation::Friend);
			ctx.Check(NpcBase::ShareReaches(message, spotter, bandit), "and it does once the two factions are friends: the factions were all that held it back");
			ctx.puppet.Park(pack.floor + Kit::FarAway);
		}
	}

	void RegisterCombatScenarios()
	{
		Scenario scenario;
		scenario.tier = "combat";
		scenario.timeLimit = 300.0f;
		scenario.watchKnowledge = true;
		scenario.watchHostile = true;

		struct Entry { const char* name; ScenarioFn run; };
		const Entry entries[] = {
			{ "combat_engage", Engage },
			{ "combat_token_holders", TokenHolders },
			{ "combat_offscreen", Offscreen },
			{ "combat_reload", Reload },
			{ "combat_duck_holds", DuckHolds },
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
			{ "combat_pain_rules", PainRules },
			{ "combat_melee_lands_on_clip_event", MeleeLandsOnClipEvent },
			{ "combat_swordsmen_attack", SwordsmenAttack },
			{ "combat_melee_in_reach_swings", MeleeInReachSwings },
			{ "combat_gunmen_shoot_beside_melee", GunmenShootBesideMelee },
			{ "combat_hybrid_draws", HybridDraws },
			{ "combat_blast_from_player", BlastFromPlayer },
			{ "combat_out_of_reach", OutOfReach },
			{ "combat_ally_gunfire", AllyGunfire },
			{ "combat_doorway_squad", DoorwaySquad },
			{ "combat_check_on_blocked_shot", CheckOnBlockedShot },
			{ "combat_blocked_shots_send_the_checker", BlockedShotsSendTheChecker },
			{ "combat_know_window", KnowWindow },
			{ "combat_sound_reconfirms", SoundReconfirms },
			{ "combat_unconfirmed_place_is_checked", UncheckedPlaceIsChecked },
			{ "combat_status_timeline", StatusTimeline },
			{ "combat_hold_resumes_on_sight", HoldResumesOnSight },
			{ "combat_hunt_cheat_is_bounded", HuntCheatIsBounded },
			{ "combat_hunt_sweeps_new_ground", HuntSweepsNewGround },
			{ "combat_hunt_drifts_toward_player", HuntDriftsTowardPlayer },
			{ "combat_hunt_fans_out", HuntFansOut },
			{ "combat_search_presses_on", SearchPressesOn },
			{ "combat_hunt_walks_and_must_see", HuntWalksAndMustSee },
			{ "combat_shared_combat_is_full_detection", SharedCombatIsFullDetection },
			{ "combat_statuses_follow_contact", StatusesFollowContact },
			{ "combat_share_group", AtShareRadius<ShareGroup> },
			{ "combat_share_waits_for_combat_time", AtShareRadius<ShareWaitsForCombatTime> },
			{ "combat_share_needs_reach_and_line", AtShareRadius<ShareNeedsReachAndLine> },
			{ "combat_share_chains", AtShareRadius<ShareChains> },
			{ "combat_share_ignores_rising_meter", AtShareRadius<ShareIgnoresRisingMeter> },
			{ "combat_share_leaves_civilians_and_enemies", AtShareRadius<ShareLeavesCiviliansAndEnemies> },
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
