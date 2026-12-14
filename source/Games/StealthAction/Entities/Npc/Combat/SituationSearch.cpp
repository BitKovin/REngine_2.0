// The search situation (NPC_AI_DESIGN.md §11.3 to §11.5, §12): a hostile that is not in sight any more (one in sight is the
// Combat situation).

#include "NpcSituation.h"

#include "CombatCoordinator.h"
#include "../AlarmPoint.h"
#include "../NpcBase.h"
#include "../Spatial/PostQuery.h"

#include <Level.hpp>
#include <MathHelper.hpp>
#include <Physics.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
	const glm::vec3 Up(0.0f, 1.0f, 0.0f);

	float Flat(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	int CountRole(const std::vector<SituationMember>& members, NpcRole role)
	{
		return static_cast<int>(std::count_if(members.begin(), members.end(), [&](const SituationMember& m) { return m.order.role == role; }));
	}

	// How far the search map of a body is spread: wide for a fresh kill (the killer is near), narrower the older it is.
	float BodyRadius(const NpcRecord& body, double now)
	{
		const NpcBodySearchTuning& tuning = NpcSituationTuning::Get().bodySearch;

		const float age = static_cast<float>(now - body.time);
		if (age <= tuning.freshAge) return tuning.radiusFresh;
		if (age >= tuning.oldAge) return tuning.radiusOld;

		return glm::mix(tuning.radiusFresh, tuning.radiusOld, (age - tuning.freshAge) / (tuning.oldAge - tuning.freshAge));
	}
}

// ── Phases ──────────────────────────────────────────────────────────────────────────────────────────────────────

void SearchSituation::Open(CombatCoordinator& director, double now)
{
	const NpcRecord* news = director.Freshest(*this);
	if (news == nullptr)
	{
		finished = true;
		return;
	}

	const NpcRecord latest = *news;

	// A body is not seen again and does not run: its search starts at once, round the place it lies.
	bodySubject = latest.kind == NpcRecordKind::Body;
	if (bodySubject)
	{
		EnterSearch(director, latest, false, now);
		return;
	}

	// It was lost a moment ago, or the fight against it was on until now (the place it was last seen is where it was lost).
	if (now - latest.lastSeen <= NpcSituationTuning::Get().chase.chaseWindow || director.FindSituation(SituationKind::Combat, subject, statusId) != nullptr)
	{
		EnterChase(latest, now);
	}
	else
	{
		EnterSearch(director, latest, false, now);
	}
}

void SearchSituation::EnterChase(const NpcRecord& news, double now)
{
	phase = Phase::Chase;
	phaseSince = now;
	nextClaims = now;
	chaseArrived = false;
	floodRuns = 0;
	StartFlood(news, now);
}

// The flood and the map both begin where the news says it was last known; they know no more than that.
void SearchSituation::StartFlood(const NpcRecord& news, double now)
{
	flood.Start(news.position, news.velocity, NpcSituationTuning::Get().chase);
	floodTime = news.time;
	++floodRuns;

	looked.clear();
	huntCenter = news.position;
	huntNewsTime = news.time;

	map.Seed(news.position, news.certainty, static_cast<float>(now - news.time), NpcSituationTuning::Get().search);
}

void SearchSituation::EnterSearch(CombatCoordinator& director, const NpcRecord& news, bool fromChase, double now)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;
	const bool seeded = map.Seeded() || (bodySubject ? map.SeedRadius(news.position, BodyRadius(news, now), search) : map.Seed(news.position, news.certainty, static_cast<float>(now - news.time), search));
	if (seeded == false)
	{
		finished = true; // nowhere on the grid to look
		return;
	}

	phase = Phase::Search;
	phaseSince = now;
	searchSince = now;
	nextClaims = now;
	clearCursor = 0;

	if (fromChase == false && looked.empty())
	{
		huntCenter = news.position;
		huntNewsTime = news.time;
	}

	// The chasers have looked at the place it was lost; an alarm has not been looked at yet.
	checked = fromChase;
	checkPoint = news.position;

	for (SituationMember& member : members)
	{
		member.claim = -1;
		member.arrivedAt = -1.0;
		member.order = NpcOrder();
	}

	AssignSearchRoles(director, now);
}

void SearchSituation::Step(CombatCoordinator& director, double now, float dt)
{
	const NpcRecord* freshest = director.Freshest(*this);
	if (freshest == nullptr)
	{
		finished = true;
		return;
	}

	const NpcRecord news = *freshest;

	switch (phase)
	{
	case Phase::Chase:
		StepChase(director, news, now);
		if (phase == Phase::Chase)
		{
			map.Spread(dt, now);
			ClearSeen(director, now);
		}
		break;

	case Phase::Search:
		StepSearch(director, now, dt);
		break;
	}
}

void SearchSituation::StepChase(CombatCoordinator& director, const NpcRecord& news, double now)
{
	const NpcChaseTuning& chase = NpcSituationTuning::Get().chase;

	// After a load the flood is made again; new news makes it again (a few times).
	if (floodRuns == 0)
		StartFlood(news, now);
	else if (news.time > floodTime + 0.5 && floodRuns <= chase.maxReruns && Flat(news.position, flood.Origin()) > chase.rerunDistance)
		StartFlood(news, now);

	if (flood.Done() == false)
		flood.Advance(chase.stepsPerFrame);

	if (chaseArrived || now - phaseSince > chase.maxTime)
	{
		EnterSearch(director, news, true, now);
		return;
	}

	// A few hold the chokes round the place it was lost; the rest run to where the flood points.
	if (now >= nextClaims)
	{
		nextClaims = now + NpcSituationTuning::Get().search.claimInterval;
		UpdateWatchers(director, now, NpcRole::Chaser);
	}

	for (SituationMember& member : members)
	{
		if (member.order.role == NpcRole::Watcher) continue;

		member.order = NpcOrder();
		member.order.role = NpcRole::Chaser;
		member.order.hasDestination = true;
		member.order.destination = flood.Destination();
	}
}

void SearchSituation::StepSearch(CombatCoordinator& director, double now, float dt)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	map.Spread(dt, now, hunting ? &looked : nullptr);
	ClearSeen(director, now);
	UpdateHunt(director, now);
	if (finished) return;

	AssignSearchRoles(director, now);

	if (now >= nextClaims)
	{
		nextClaims = now + search.claimInterval;
		UpdateClaims(director, now);
	}

	UpdateLooks(director, now);
}

// The end of a search. Without a status it is the map cleared or the clock (as it always was); under one it is the status: the search goes
// on over a wider map when this one is done, and ends when the hunt is over (Rest). While the hunt is on, the claims lean toward the player.
void SearchSituation::UpdateHunt(CombatCoordinator& director, double now)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	const TargetStatus* status = nullptr;
	for (const SituationMember& member : members)
	{
		status = director.StatusFor(member.npcId, subject);
		if (status != nullptr) break;
	}

	const bool wasHunting = hunting;
	hunting = false;
	pressing = false;

	if (status != nullptr)
		hadStatus = true;

	exhausted |= map.RemainingFraction() < search.endMass || now - searchSince > search.timeout;

	if (hadStatus == false)
	{
		finished = exhausted;
		return;
	}

	if (status == nullptr)
	{
		finished = true;
		return;
	}

	// The bounded cheat (4.1): where the player really is, for the lean of the claims and for keeping the searchers off him; never
	// remembered, never looked at. The fight's search leans on it hard (it presses on), the hunt gently.
	const Entity* target = Level::Current != nullptr ? Level::Current->FindEntityWithId(subject) : nullptr;
	if (target != nullptr)
		huntTruth = target->Position;

	pressing = status->phase == TargetPhase::Combat && target != nullptr;
	for (SituationMember& member : members)
		member.order.press = pressing;

	if (status->phase == TargetPhase::Combat) return;

	hunting = target != nullptr;

	// The hunt begins: a sweep of its own, the claims of the fight's search are made again with the hunt's spacing.
	if (hunting && wasHunting == false)
	{
		nextClaims = now;
		for (SituationMember& member : members)
		{
			member.claim = -1;
			member.arrivedAt = -1.0;
		}
	}

	if (exhausted && status->phase == TargetPhase::Hunting)
		WidenSearch(director, now);
}

// The map has been looked over and the player is still out there: what he could have walked to since the last news, wider, all unsearched.
void SearchSituation::WidenSearch(CombatCoordinator& director, double now)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;
	const NpcRecord* news = director.Freshest(*this);
	if (news == nullptr) return;

	const NpcStatusTuning& status = NpcSituationTuning::Get().status;

	// News about him that the record does not belong to starts the hunt over (as today); a loaded hunt takes the news it has.
	if (huntNewsTime < -1.0e17)
	{
		huntNewsTime = news->time;
		huntCenter = news->position;
	}
	else if (news->time > huntNewsTime + 0.5)
	{
		looked.clear();
		huntCenter = news->position;
		huntNewsTime = news->time;
	}

	// Where the sweep is centred: from where he was last known toward where he really is, `huntDrift` metres at most per map, never closer
	// than `huntNoCloserThan` to him. The centre is a cell of the map that ran out (so it is on the grid and walkable); he is never remembered.
	if (hunting)
	{
		const glm::vec3 toward = MathHelper::XZ(huntTruth - huntCenter);
		const float distance = glm::length(toward);
		const float step = std::min(status.huntDrift, distance - status.huntNoCloserThan);

		if (step > 0.1f)
		{
			const int cell = map.Nearest(huntCenter + toward / distance * step);
			if (cell >= 0 && Flat(map.Floor(cell), huntTruth) >= status.huntNoCloserThan)
				huntCenter = map.Floor(cell);
		}
	}

	const float walked = search.spreadSpeed * static_cast<float>(now - news->time);
	const float radius = std::clamp(walked, search.uncertaintyRadius, status.huntRadius);

	// A hunter on its way keeps its claim through a wider map (it is spent when it is reached or looked at). The map numbers its cells anew, so the
	// claim is carried over by its NavGrid cell; everybody else (and a search without the hunt) starts over.
	std::vector<int> keep(members.size(), -1);
	if (hunting)
	{
		for (size_t i = 0; i < members.size(); ++i)
		{
			if (members[i].order.role == NpcRole::Searcher && members[i].claim >= 0 && members[i].claim < map.Count())
				keep[i] = map.GridIndex(members[i].claim);
		}
	}

	if (map.SeedRadius(huntCenter, radius, search, &looked, now) == false) return;

	exhausted = false;
	searchSince = now;
	clearCursor = 0;
	nextClaims = now;

	for (size_t i = 0; i < members.size(); ++i)
	{
		members[i].claim = keep[i] >= 0 ? map.FindGrid(keep[i]) : -1;
		if (members[i].claim < 0)
			members[i].arrivedAt = -1.0;
	}
}

void SearchSituation::OnProgress(CombatCoordinator& director, const std::string& npcId, NpcProgress progress, double now)
{
	const SituationMember* member = FindMember(npcId);
	if (member == nullptr) return;

	if (progress == NpcProgress::ChaseArrived && phase == Phase::Chase)
		chaseArrived = true;

	if (progress == NpcProgress::Checked && member->order.role == NpcRole::Checker)
		checked = true;
}

// ── The map and the searchers ───────────────────────────────────────────────────────────────────────────────────

// What the members' eyes reach clears the map: a cell inside a vision zone with a clear ray is seen (§11.4).
void SearchSituation::ClearSeen(CombatCoordinator& director, double now)
{
	if (map.Seeded() == false) return;

	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	std::vector<const Observer*> eyes;
	for (const SituationMember& member : members)
	{
		const NpcBase* npc = director.FindActing(member.npcId);
		if (npc != nullptr && npc->observer != nullptr)
			eyes.push_back(npc->observer.get());
	}

	if (eyes.empty()) return;

	const int count = map.Count();
	int rays = 0;

	for (int tested = 0; tested < count && rays < search.raysPerFrame; ++tested)
	{
		const int cell = clearCursor;
		clearCursor = (clearCursor + 1) % count;

		const glm::vec3 point = map.Floor(cell) + Up * search.clearHeight;

		for (const Observer* eye : eyes)
		{
			if (eye->ZoneAt(point) == VisionZone::None) continue;

			++rays;
			if (Physics::LineTrace(eye->position, point, BodyType::WorldOpaque).hasHit == false)
			{
				Look(cell, now);
				break;
			}
		}
	}
}

// The jobs of a search (§10): one checks the original spot, watchers hold doorways when there are enough of them, the rest
// search. Only vacancies are filled, so nobody is moved about for nothing.
void SearchSituation::AssignSearchRoles(CombatCoordinator& director, double now)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	std::vector<SituationMember*> acting;
	for (SituationMember& member : members)
	{
		if (director.FindActing(member.npcId) != nullptr)
			acting.push_back(&member);
	}

	if (acting.empty()) return;

	SituationMember* checker = nullptr;
	for (SituationMember* member : acting)
	{
		if (member->order.role == NpcRole::Checker)
			checker = member;
	}

	if (checked && checker != nullptr)
	{
		checker->order = NpcOrder();
		checker->order.role = NpcRole::Searcher;
		checker = nullptr;
	}
	else if (checked == false && checker == nullptr)
	{
		float best = 1.0e9f;
		for (SituationMember* member : acting)
		{
			const float distance = glm::distance(director.FindActing(member->npcId)->Position, checkPoint);
			if (distance < best)
			{
				best = distance;
				checker = member;
			}
		}

		checker->order = NpcOrder();
		checker->order.role = NpcRole::Checker;
		checker->claim = -1;

		if (bodySubject)
		{
			// The one who looks after a body goes to it (the tending skill reads the body from its memory).
			checker->order.hasDestination = true;
			checker->order.destination = checkPoint;
			checker->order.hasLook = true;
			checker->order.look = checkPoint;
		}
		else
		{
			PlanCheck(director, *checker);
		}
	}

	// One searcher at least, so the watchers are the ones beyond the second member.
	const int others = static_cast<int>(acting.size()) - (checker ? 1 : 0);
	const int allowedWatchers = std::clamp(others - 1, 0, search.maxWatchers);

	int watchers = CountRole(members, NpcRole::Watcher);
	for (auto it = acting.rbegin(); it != acting.rend() && watchers > allowedWatchers; ++it)
	{
		if ((*it)->order.role == NpcRole::Watcher)
		{
			(*it)->order = NpcOrder();
			(*it)->order.role = NpcRole::Searcher;
			(*it)->claim = -1;
			--watchers;
		}
	}

	for (SituationMember* member : acting)
	{
		if (member->order.role == NpcRole::None || member->order.role == NpcRole::Chaser)
		{
			member->order = NpcOrder();
			member->order.role = NpcRole::Searcher;
			member->claim = -1;
		}
	}
}

// Where the checker looks at the original spot from: a post with a view of it, like an investigator's.
void SearchSituation::PlanCheck(CombatCoordinator& director, SituationMember& member) const
{
	const NpcBase* npc = director.FindActing(member.npcId);
	const NpcInvestigateTuning& tuning = npc->GetProfile().investigate;

	member.order.hasLook = true;
	member.order.look = checkPoint;
	member.order.hasDestination = true;
	member.order.destination = checkPoint;

	glm::vec3 post;
	const std::vector<int> cells = PostQuery::CellsAround(checkPoint, tuning.postMax);
	if (PostQuery::Find(cells, PostQuery::OpenPost(checkPoint, npc->Position, tuning.postMin, tuning.postMax, {}), post))
		member.order.destination = post;
}

void SearchSituation::Look(int cell, double now)
{
	map.MarkSeen(cell, now);
	looked[map.GridIndex(cell)] = now;
}

// The claim of a hunting searcher (25.21): the unlooked ground with the most probability round it, leaning toward where he really is, a long
// walk counting little. Only when nothing unlooked is in reach is it the cell that was looked at longest ago.
int SearchSituation::ChooseHuntClaim(const glm::vec3& from, const std::vector<glm::vec3>& taken, double now) const
{
	const NpcStatusTuning& status = NpcSituationTuning::Get().status;
	const std::vector<float> masses = map.AreaMasses(status.huntClaimSpacing);

	int best = -1;
	float bestScore = 0.0f;
	int oldest = -1;
	double oldestAt = 1.0e18;
	float oldestWalk = 0.0f;

	for (int i = 0; i < map.Count(); ++i)
	{
		if (map.IsSeen(i, now)) continue;

		const glm::vec3& floor = map.Floor(i);
		const float away = Flat(floor, huntTruth) - status.huntNoCloserThan;
		if (away < 0.0f) continue;

		bool crowded = false;
		for (const glm::vec3& other : taken)
			crowded |= Flat(floor, other) < status.huntClaimSpacing;
		if (crowded) continue;

		const float walk = glm::distance(from, floor);
		const auto found = looked.find(map.GridIndex(i));

		if (found == looked.end())
		{
			if (map.Nearby(i) <= 1.0e-6f) continue;

			const float lean = 1.0f + status.huntBias * std::clamp(1.0f - away / status.huntBiasRange, 0.0f, 1.0f);
			const float score = lean * masses[i] / (1.0f + walk / status.huntWalkScale);
			if (score > bestScore)
			{
				bestScore = score;
				best = i;
			}
		}
		else if (found->second < oldestAt - 1.0 || (found->second < oldestAt + 1.0 && walk < oldestWalk))
		{
			oldestAt = found->second;
			oldestWalk = walk;
			oldest = i;
		}
	}

	return best >= 0 ? best : oldest;
}

int SearchSituation::ChooseClaim(const glm::vec3& from, const std::vector<glm::vec3>& taken, double now) const
{
	if (hunting)
		return ChooseHuntClaim(from, taken, now);

	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	int best = -1;
	float bestScore = 0.0f;

	for (int i = 0; i < map.Count(); ++i)
	{
		if (map.IsSeen(i, now)) continue;

		const float nearby = map.Nearby(i);
		if (nearby <= 1.0e-6f) continue;

		const glm::vec3& floor = map.Floor(i);

		bool crowded = false;
		for (const glm::vec3& other : taken)
			crowded |= Flat(floor, other) < search.claimSpacing;
		if (crowded) continue;

		// The fight's search goes on to somewhere new (not a step from where the searcher stands), leans toward where he really is, and
		// never onto him.
		float lean = 1.0f;
		if (pressing)
		{
			if (Flat(floor, from) < search.claimSpacing) continue;

			const NpcStatusTuning& status = NpcSituationTuning::Get().status;
			const float away = Flat(floor, huntTruth) - status.pressNoCloserThan;
			if (away < 0.0f) continue;
			lean += status.pressBias * std::clamp(1.0f - away / status.pressBiasRange, 0.0f, 1.0f);
		}

		// The most probability for the shortest walk.
		const float score = lean * nearby / (1.0f + glm::distance(from, floor) / 10.0f);
		if (score > bestScore)
		{
			bestScore = score;
			best = i;
		}
	}

	return best;
}

// Chokes (doorways) and what a watcher there would guard: the probability within reach of each (§11.5).
std::unordered_map<int, float> SearchSituation::ChokeMasses() const
{
	const float radius = NpcSituationTuning::Get().search.watchRadius;

	std::unordered_map<int, float> masses;

	for (int i = 0; i < map.Count(); ++i)
	{
		if (map.IsChoke(i) == false) continue;

		float total = 0.0f;
		for (int j = 0; j < map.Count(); ++j)
		{
			if (map.Probability(j) > 0.0f && Flat(map.Floor(i), map.Floor(j)) <= radius)
				total += map.Probability(j);
		}

		if (total > 1.0e-3f)
			masses[map.GridIndex(i)] = total;
	}

	return masses;
}

// The best choke to hold: the one with the most probability behind it, not near another watcher's, near the candidate.
// The watcher stands on the side of it that holds less probability and looks at it.
bool SearchSituation::FindWatchPost(const glm::vec3& from, const std::vector<glm::vec3>& taken, const std::unordered_map<int, float>& masses,
	int& choke, glm::vec3& post, glm::vec3& look) const
{
	std::vector<int> cells;
	cells.reserve(masses.size());
	for (const auto& entry : masses)
		cells.push_back(entry.first);

	// A fixed order, so equal scores always give the same choke.
	std::sort(cells.begin(), cells.end());

	PostSelector selector;
	selector.push_back({ [&masses](const PostCandidate& candidate)
	{
		const auto found = masses.find(candidate.cell);
		return found == masses.end() ? 0.0f : 1.0f - std::exp(-found->second / 0.05f);
	}, false });
	selector.push_back(PostQuery::NotClaimed(taken, NpcSituationTuning::Get().search.watchSpacing));
	selector.push_back(PostQuery::Near(from, 20.0f));

	glm::vec3 chokeFloor;
	if (PostQuery::Find(cells, selector, chokeFloor) == false) return false;

	choke = map.Nearest(chokeFloor);

	int side = choke;
	float least = map.Nearby(choke);
	for (const int neighbour : map.Links(choke))
	{
		if (neighbour >= 0 && map.Nearby(neighbour) < least)
		{
			least = map.Nearby(neighbour);
			side = neighbour;
		}
	}

	post = map.Floor(side);
	look = chokeFloor + Up * 1.4f;
	return true;
}

void SearchSituation::UpdateClaims(CombatCoordinator& director, double now)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	// Searchers: a claim is spent once its cell is seen, empty, or the searcher has stood there long enough to have looked.
	std::vector<SituationMember*> needClaim;
	std::vector<glm::vec3> taken;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Searcher) continue;

		const NpcBase* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		bool valid = member.claim >= 0 && member.claim < map.Count() && map.IsSeen(member.claim, now) == false && (hunting || map.Nearby(member.claim) > 1.0e-6f);

		// A hunter keeps its claim until it has been there or somebody has looked at the cell: a nearer cell turning up is no reason to turn round.
		if (valid && hunting)
		{
			const auto found = looked.find(map.GridIndex(member.claim));
			valid = found == looked.end() || found->second < member.claimedAt;
		}

		if (valid)
		{
			if (Flat(npc->Position, map.Floor(member.claim)) <= npc->GetProfile().pursuit.arriveRadius)
			{
				if (member.arrivedAt < 0.0) member.arrivedAt = now;

				if (now - member.arrivedAt >= (pressing ? NpcSituationTuning::Get().status.pressDwell : search.claimDwell))
				{
					Look(member.claim, now);
					valid = false;
				}
			}
			else
			{
				member.arrivedAt = -1.0;

				// A claim a hunter cannot get to (the path ends short of it, or the cell is shut in) is given up, not waited for: it is looked on as done.
				if (hunting)
				{
					const NpcStatusTuning& status = NpcSituationTuning::Get().status;
					const float distance = Flat(npc->Position, map.Floor(member.claim));

					if (member.progressAt < 0.0 || member.progressAt < member.claimedAt || distance < member.progressDistance - 0.5f)
					{
						member.progressAt = now;
						member.progressDistance = distance;
					}
					else if (now - member.progressAt >= status.huntStuckTime)
					{
						Look(member.claim, now);
						valid = false;
					}
				}
			}
		}

		if (valid)
			taken.push_back(map.Floor(member.claim));
		else
			needClaim.push_back(&member);
	}

	for (SituationMember* member : needClaim)
	{
		const NpcBase* npc = director.FindActing(member->npcId);

		member->claim = ChooseClaim(npc->Position, taken, now);
		member->claimedAt = now;
		member->arrivedAt = -1.0;
		member->progressAt = -1.0;

		if (member->claim >= 0)
			taken.push_back(map.Floor(member->claim));
	}

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Searcher) continue;

		member.order.hasDestination = member.claim >= 0;
		if (member.claim >= 0)
			member.order.destination = map.Floor(member.claim);
	}

	UpdateWatchers(director, now, NpcRole::Searcher);
}

// Watchers (§11.5): a watcher keeps its doorway while probability is left behind it and gives the post up when there is none.
// Vacancies are filled from the members that have the role `from` (the searchers; in a chase the chasers), at most
// `maxWatchers` and never so many that nobody is left to search or chase.
void SearchSituation::UpdateWatchers(CombatCoordinator& director, double now, NpcRole from)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	const int others = static_cast<int>(members.size()) - CountRole(members, NpcRole::Checker);
	const int allowed = std::clamp(others - 1, 0, search.maxWatchers);

	const std::unordered_map<int, float> masses = (allowed > 0 || CountRole(members, NpcRole::Watcher) > 0) ? ChokeMasses() : std::unordered_map<int, float>();

	std::vector<glm::vec3> posts;
	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Watcher) continue;

		const bool held = member.claim >= 0 && member.claim < map.Count() && masses.count(map.GridIndex(member.claim)) > 0;
		if (held)
		{
			posts.push_back(map.Floor(member.claim));
			continue;
		}

		member.order = NpcOrder();
		member.order.role = from;
		member.claim = -1;
	}

	int watchers = CountRole(members, NpcRole::Watcher);
	for (SituationMember& member : members)
	{
		if (watchers >= allowed) break;
		if (member.order.role != from) continue;

		const NpcBase* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		int choke = -1;
		glm::vec3 post, look;
		if (FindWatchPost(npc->Position, posts, masses, choke, post, look) == false) break;

		member.order = NpcOrder();
		member.order.role = NpcRole::Watcher;
		member.order.hasDestination = true;
		member.order.destination = post;
		member.order.hasLook = true;
		member.order.look = look;
		member.claim = choke;
		posts.push_back(map.Floor(choke));
		++watchers;
	}
}

// Where each searcher looks: the edge of what is seen next to the most probability (§11.4), not the bend of its path.
void SearchSituation::UpdateLooks(CombatCoordinator& director, double now)
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;

	for (SituationMember& member : members)
	{
		if (member.order.role != NpcRole::Searcher) continue;
		if (now - member.lookChosenAt < search.frontierInterval) continue;

		const NpcBase* npc = director.FindActing(member.npcId);
		if (npc == nullptr) continue;

		member.lookChosenAt = now;
		member.order.hasLook = map.FrontierGaze(npc->Position, search.gazeRange, now, member.order.look);
	}
}

// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────

json SearchSituation::Serialize(double now) const
{
	json data = NpcSituation::Serialize(now);

	data["phase"] = static_cast<int>(phase);
	data["bodySubject"] = bodySubject;
	data["phaseAge"] = now - phaseSince;
	data["checked"] = checked;
	data["checkPoint"] = checkPoint;
	data["searchAge"] = now - searchSince;

	if (phase == Phase::Search)
		data["map"] = map.Serialize(NpcSituationTuning::Get().search.saveRelative);

	// What the hunt has looked at, as how long ago, and the news it belongs to.
	if (looked.empty() == false)
	{
		// In cell order, so that a save of a load is the same file.
		std::vector<std::pair<int, double>> entries(looked.begin(), looked.end());
		std::sort(entries.begin(), entries.end());

		json list = json::array();
		for (const auto& entry : entries)
			list.push_back(json::array({ entry.first, now - entry.second }));
		data["looked"] = std::move(list);
	}
	if (huntNewsTime > -1.0e17)
	{
		data["huntCenter"] = huntCenter;
		data["huntNewsAge"] = now - huntNewsTime;
	}

	return data;
}

// The chase flood is not saved: it is made again from the memories (floodRuns 0 asks for that).
void SearchSituation::Deserialize(const json& data, double now)
{
	NpcSituation::Deserialize(data, now);

	phase = static_cast<Phase>(data.value("phase", static_cast<int>(Phase::Search)));
	bodySubject = data.value("bodySubject", false);
	phaseSince = now - data.value("phaseAge", 0.0);
	checked = data.value("checked", false);
	checkPoint = data.value("checkPoint", glm::vec3(0.0f));
	searchSince = now - data.value("searchAge", 0.0);
	nextClaims = now;
	floodRuns = 0;
	chaseArrived = false;

	looked.clear();
	for (const json& item : data.value("looked", json::array()))
		looked[item[0].get<int>()] = now - item[1].get<double>();

	if (data.contains("huntNewsAge"))
	{
		huntCenter = data.value("huntCenter", glm::vec3(0.0f));
		huntNewsTime = now - data["huntNewsAge"].get<double>();
	}

	if (phase == Phase::Search && (data.contains("map") == false || map.Deserialize(data["map"], NpcSituationTuning::Get().search) == false))
		finished = true;
}

std::string SearchSituation::Describe(double now) const
{
	const char* name = phase == Phase::Chase ? "chase" : "search";

	char text[160];
	if (phase == Phase::Search)
		snprintf(text, sizeof(text), "%s %.0fs, %.0f%% of the map left, %d members", name, now - searchSince, map.RemainingFraction() * 100.0f, static_cast<int>(members.size()));
	else
		snprintf(text, sizeof(text), "%s %.0fs, %d members", name, now - phaseSince, static_cast<int>(members.size()));
	return text;
}
