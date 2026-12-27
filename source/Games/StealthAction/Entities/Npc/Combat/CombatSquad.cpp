#include "CombatSquad.h"
#include "CombatPlaces.h"

#include "../../Player/Player.hpp"

#include <Level.hpp>
#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Time.hpp>

#include <algorithm>

static float GetFlatDistance(const vec3& a, const vec3& b)
{
	return distance(MathHelper::XZ(a), MathHelper::XZ(b));
}

// Where somebody stands around the target, in degrees.
static float GetAngleAround(const vec3& target, const vec3& position)
{
	return MathHelper::FindLookAtRotation(target, position).y;
}

static bool HasGun(const CombatMember& member)
{
	return member.report.usesSword == false;
}

// Nothing special to do.
static bool IsFree(const CombatMember& member)
{
	return member.order.role == CombatRole::Attack;
}

CombatOrder CombatSquad::Report(const CombatReport& report)
{
	auto member = std::find_if(members.begin(), members.end(), [&](const CombatMember& member) { return member.report.npcId == report.npcId; });

	if (member == members.end())
		member = members.insert(members.end(), CombatMember());

	member->report = report;
	member->missedReports = 0;

	return member->order;
}

void CombatSquad::Update(float deltaTime)
{
	RemoveMissingMembers();

	if (members.empty()) return;

	UpdateMembers(deltaTime);
	UpdateTarget(deltaTime);
	UpdateReach(deltaTime);

	UpdateCheck();
	UpdateKeepSight();
	UpdateWalkUp();
	UpdateFlank();
	UpdatePush();
	UpdateSearch(deltaTime);

	ChooseWhoAimsToHit();
	ChooseWhoSwings();

	UpdatePlaces();
}

// Dead, stunned, gave up or does something else.
void CombatSquad::RemoveMissingMembers()
{
	for (CombatMember& member : members)
		member.missedReports++;

	members.erase(std::remove_if(members.begin(), members.end(), [](const CombatMember& member) { return member.missedReports > 2; }), members.end());
}

void CombatSquad::UpdateMembers(float deltaTime)
{
	for (CombatMember& member : members)
	{
		member.roleTime += deltaTime;
		member.placeTime += deltaTime;

		const bool isAtPlace = member.order.hasPlace && GetFlatDistance(member.report.position, member.order.place) < 2.0f;
		const bool isOpen = isAtPlace && member.report.seesTarget && member.order.isBehindCover == false;
		const bool isBlind = isAtPlace && member.report.seesTarget == false && member.report.isBusy == false;

		member.openTime = isOpen ? member.openTime + deltaTime : 0.0f;
		member.blindTime = isBlind ? member.blindTime + deltaTime : 0.0f;

		if (member.report.needsNewPlace)
			member.needsNewPlace = true;

		// he took his sword: the other roles are for guns
		const bool isForGuns = IsFree(member) == false && member.order.role != CombatRole::Check && member.order.role != CombatRole::Search;

		if (member.report.usesSword && isForGuns)
			SetRole(member, CombatRole::Attack);
	}
}

// ── The target ───────────────────────────────────────────────────────────────

void CombatSquad::UpdateTarget(float deltaTime)
{
	bool isSeen = false;
	lastSeenTime = -1.0;

	for (const CombatMember& member : members)
	{
		const CombatReport& report = member.report;

		if (report.lastSeenTime > lastSeenTime)
		{
			lastSeenTime = report.lastSeenTime;
			targetPosition = report.targetPosition;
		}

		// whoever ducks right after he saw the target has not lost it
		if (report.seesTarget || (report.isBusy && Time::GameTime - report.lastSeenTime < 2.0))
			isSeen = true;
	}

	fightTime += deltaTime;
	hiddenTime = isSeen ? 0.0f : hiddenTime + deltaTime;

	const CombatMember* nearest = FindNearestToTarget([](const CombatMember& member) { return true; });
	const bool isSomebodyClose = GetFlatDistance(nearest->report.position, targetPosition) < 5.0f;

	standoffTime = IsTargetHidden() || isSomebodyClose ? 0.0f : standoffTime + deltaTime;
}

// Can they walk to the target?
void CombatSquad::UpdateReach(float deltaTime)
{
	if (reachDelay.Wait()) return;
	reachDelay.AddDelay(1.0f);

	const vec3 nearest = FindNearestToTarget([](const CombatMember& member) { return true; })->report.position;
	const int cell = NavGrid::FindCell(targetPosition, 2.5f);

	const bool isThere = distance(nearest, targetPosition) < 3.0f;
	const bool isReachable = isThere || (cell >= 0 && GetWalkDistance(nearest, NavGrid::GetCell(cell).floor) >= 0.0f);

	unreachableTime = isReachable ? 0.0f : unreachableTime + 1.0f;
}

// Everybody goes by what he knows himself: somebody far away from the others may not have heard where the target is now.
bool CombatSquad::KnowsWhereTargetIs(const CombatMember& member) const
{
	if (member.report.seesTarget) return true;

	const double memberSeenTime = member.report.lastSeenTime;

	const bool nobodyThere = nobodyThereTime > memberSeenTime;
	const bool heardNothing = Time::GameTime - memberSeenTime > 5.0 && HasRole(CombatRole::Check) == false && member.order.role != CombatRole::Flank;

	return nobodyThere == false && heardNothing == false;
}

float CombatSquad::GetTimeLeft() const
{
	float lostTime = searchDuration;

	for (const CombatMember& member : members)
		lostTime = std::min(lostTime, member.lostTime);

	return 1.0f - lostTime / searchDuration;
}

bool CombatSquad::IsWatchedByTarget(const CombatMember& member, float angle) const
{
	const Player* player = dynamic_cast<Player*>(Level::Current->FindEntityWithId(targetId));

	if (player == nullptr) return true; // that only matters for the player

	const vec3 forward = MathHelper::GetForwardVector(vec3(0, player->cameraRotation.y, 0));
	const vec3 toMember = MathHelper::Normalized(MathHelper::XZ(member.report.position - player->Position));

	return dot(forward, toMember) > cos(glm::radians(angle));
}

// ── Roles ────────────────────────────────────────────────────────────────────

void CombatSquad::SetRole(CombatMember& member, CombatRole role)
{
	member.order = CombatOrder();
	member.order.role = role;

	if (role == CombatRole::Check)
	{
		member.order.hasPlace = true;
		member.order.place = targetPosition; // not where he saw it himself, somebody else may have seen it later
	}

	member.roleTime = 0.0f;
	member.needsNewPlace = true;
}

void CombatSquad::EndRole(CombatRole role)
{
	for (CombatMember& member : members)
	{
		if (member.order.role == role)
			SetRole(member, CombatRole::Attack);
	}
}

bool CombatSquad::HasRole(CombatRole role) const
{
	return std::any_of(members.begin(), members.end(), [&](const CombatMember& member) { return member.order.role == role; });
}

CombatMember* CombatSquad::FindNearestToTarget(const Condition& condition)
{
	CombatMember* nearest = nullptr;
	float nearestDistance = 0.0f;

	for (CombatMember& member : members)
	{
		if (condition(member) == false) continue;

		const float targetDistance = GetFlatDistance(member.report.position, targetPosition);

		if (nearest == nullptr || targetDistance < nearestDistance)
		{
			nearest = &member;
			nearestDistance = targetDistance;
		}
	}

	return nearest;
}

// The target hid: the nearest one goes to where it was seen last. A moment later all of them run there, nobody stands and waits.
// When it is not there they have lost it.
void CombatSquad::UpdateCheck()
{
	for (CombatMember& member : members)
	{
		if (member.order.role != CombatRole::Check) continue;

		const bool takesTooLong = member.roleTime > 20.0f; // he can't get there

		if (member.report.foundNobody || takesTooLong)
			nobodyThereTime = Time::GameTime;

		if (member.report.foundNobody || takesTooLong || IsTargetHidden() == false)
			SetRole(member, CombatRole::Attack);
	}

	if (IsTargetHidden() == false || nobodyThereTime > lastSeenTime) return;

	if (HasTargetRunAway())
	{
		for (CombatMember& member : members)
		{
			if (IsFree(member))
				SetRole(member, CombatRole::Check);
		}
	}

	if (HasRole(CombatRole::Check)) return;

	CombatMember* nearest = FindNearestToTarget([](const CombatMember& member) { return IsFree(member) || member.order.role == CombatRole::KeepSight; });

	if (nearest)
		SetRole(*nearest, CombatRole::Check);
}

// The target hid: another one goes to where he can see that place, so that it does not get away unseen.
void CombatSquad::UpdateKeepSight()
{
	if (IsTargetHidden() == false || members.size() < 4)
	{
		EndRole(CombatRole::KeepSight);
		return;
	}

	if (HasRole(CombatRole::KeepSight)) return;

	if (CombatMember* nearest = FindNearestToTarget([](const CombatMember& member) { return IsFree(member) && HasGun(member); }))
		SetRole(*nearest, CombatRole::KeepSight);
}

// The shots of somebody are blocked from a second place too, or the shooting goes on for too long: he goes up to the target.
void CombatSquad::UpdateWalkUp()
{
	for (CombatMember& member : members)
	{
		const bool isDone = member.openTime > 3.0f || member.roleTime > 12.0f; // he has been there for a while, or can't get there

		if (member.order.role == CombatRole::WalkUp && (isDone || IsTargetHidden()))
			SetRole(member, CombatRole::Attack);

		if (member.report.isShotBlocked == false || IsFree(member) == false) continue;

		if (member.blockedDelay.Wait() && HasRole(CombatRole::WalkUp) == false)
		{
			SetRole(member, CombatRole::WalkUp);
		}
		else
		{
			member.needsNewPlace = true;
			member.blockedDelay.AddDelay(12.0f);
		}
	}

	if (standoffTime < 20.0f || HasRole(CombatRole::WalkUp)) return;

	if (CombatMember* nearest = FindNearestToTarget([](const CombatMember& member) { return IsFree(member) && HasGun(member); }))
	{
		SetRole(*nearest, CombatRole::WalkUp);
		standoffTime = 0.0f;
	}
}

// One goes to the last hidden spot of another way to the target, and comes in there.
void CombatSquad::UpdateFlank()
{
	for (CombatMember& member : members)
	{
		if (member.order.role != CombatRole::Flank) continue;

		const bool hasArrived = GetFlatDistance(member.report.position, member.order.place) < 1.5f;

		if ((hasArrived && member.hasPassedCorner) || member.roleTime > 25.0f || IsTargetReachable() == false)
		{
			SetRole(member, CombatRole::Attack);
			flankDelay.AddDelay(12.0f);
		}
		else if (hasArrived)
		{
			member.hasPassedCorner = true;
			member.order.place = member.flankEntry;
		}
	}

	const bool canFlank = members.size() >= 3 && IsTargetReachable() && (fightTime > 2.0f || IsTargetHidden());

	if (canFlank && HasRole(CombatRole::Flank) == false && flankDelay.Wait() == false)
		StartFlank();
}

// Who has the shortest walk to a way the squad does not use.
void CombatSquad::StartFlank()
{
	flankDelay.AddDelay(1.0f); // when nobody can go

	approachMap.Update(targetPosition);

	vec3 squadCenter = vec3();

	for (const CombatMember& member : members)
		squadCenter += member.report.position / (float)members.size();

	const std::vector<WayIn>& ways = approachMap.GetWays();
	const int squadWay = approachMap.GetWayOf(squadCenter);

	CombatMember* best = nullptr;
	const WayIn* bestWay = nullptr;
	float bestDistance = 0.0f;

	for (CombatMember& member : members)
	{
		if (IsFree(member) == false || HasGun(member) == false || member.order.aimsToHit) continue;

		for (int i = 0; i < (int)ways.size(); i++)
		{
			if (approachMap.GetAngleBetween(i, squadWay) < 50.0f) continue; // the same side

			const float walkDistance = GetWalkDistance(member.report.position, ways[i].corner);

			if (walkDistance < 0.0f) continue;

			if (best == nullptr || walkDistance < bestDistance)
			{
				best = &member;
				bestWay = &ways[i];
				bestDistance = walkDistance;
			}
		}
	}

	if (best == nullptr) return;

	SetRole(*best, CombatRole::Flank);

	best->order.hasPlace = true;
	best->order.place = bestWay->corner;
	best->flankEntry = bestWay->entry;
	best->hasPassedCorner = false;
}

// There are enough of them: one comes closer.
void CombatSquad::UpdatePush()
{
	const bool canPush = members.size() >= 4 && fightTime > 5.0f && IsTargetReachable() && IsTargetHidden() == false;

	if (canPush == false)
	{
		EndRole(CombatRole::Push);
		return;
	}

	if (HasRole(CombatRole::Push)) return;

	if (CombatMember* nearest = FindNearestToTarget([](const CombatMember& member) { return IsFree(member) && HasGun(member) && member.order.aimsToHit == false; }))
		SetRole(*nearest, CombatRole::Push);
}

// The target is gone, but it can't be far: they run through the places around. When they don't find it they give up the fight.
void CombatSquad::UpdateSearch(float deltaTime)
{
	std::vector<Searcher*> searchers;
	const CombatMember* newest = nullptr; // who of them saw it last

	for (CombatMember& member : members)
	{
		if (KnowsWhereTargetIs(member))
		{
			member.lostTime = 0.0f;

			if (member.order.role == CombatRole::Search)
				SetRole(member, CombatRole::Attack);

			continue;
		}

		if (member.order.role != CombatRole::Search)
		{
			SetRole(member, CombatRole::Search);
			member.searcher = Searcher();
		}

		member.lostTime += deltaTime;
		member.order.isTargetLost = member.lostTime > searchDuration;

		member.searcher.report = member.report.search;
		searchers.push_back(&member.searcher);

		if (newest == nullptr || member.report.lastSeenTime > newest->report.lastSeenTime)
			newest = &member;
	}

	if (newest == nullptr) return;

	if (searchMap.GetLostTime() < newest->report.lastSeenTime)
	{
		searchMap.Start(newest->report.targetPosition, newest->report.targetVelocity, newest->report.lastSeenTime, newest->report.position);

		if (nobodyThereTime > newest->report.lastSeenTime)
			searchMap.LookAt(searchMap.GetStart()); // that was Check
	}

	SearchStyle style;
	style.targetId = targetId;
	style.pull = 8.0f; // they guess better where it went than later in the hunt
	style.minTargetDistance = 3.0f;
	style.spacing = 5.0f;

	GiveSearchOrders(searchMap, searchers, style, deltaTime);

	for (CombatMember& member : members)
	{
		if (member.order.role == CombatRole::Search)
			member.order.search = member.searcher.order;
	}
}

// Two at a time can hit the player, and only the ones he can see. So he can survive a fight with many of them.
void CombatSquad::ChooseWhoAimsToHit()
{
	const bool isPlayer = dynamic_cast<Player*>(Level::Current->FindEntityWithId(targetId)) != nullptr;

	std::vector<std::pair<float, CombatMember*>> shooters; // the lowest score is the best

	for (CombatMember& member : members)
	{
		const bool seesTarget = member.report.seesTarget || member.report.isBusy;
		const bool canShoot = HasGun(member) && IsFree(member) && seesTarget && IsWatchedByTarget(member, 60.0f);

		if (canShoot)
		{
			const float targetDistance = GetFlatDistance(member.report.position, targetPosition);
			const float keepsIt = member.order.aimsToHit ? 5.0f : 0.0f; // it does not change all the time

			shooters.push_back({ std::abs(targetDistance - 14.0f) - keepsIt, &member });
		}

		member.order.aimsToHit = false;
	}

	std::sort(shooters.begin(), shooters.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

	for (size_t i = 0; i < shooters.size(); i++)
		shooters[i].second->order.aimsToHit = i < 2 || isPlayer == false;
}

// One at a time: whoever can reach the target, then whoever the player can see, then the nearest.
void CombatSquad::ChooseWhoSwings()
{
	CombatMember* best = nullptr;
	float bestScore = 0.0f;
	bool isSomebodySwinging = false;

	for (CombatMember& member : members)
	{
		if (HasGun(member) || IsFree(member) == false)
		{
			member.order.maySwing = false;
			continue;
		}

		const float targetDistance = GetFlatDistance(member.report.position, targetPosition);

		float score = targetDistance;
		if (targetDistance > 2.0f) score += 200.0f;
		if (IsWatchedByTarget(member, 70.0f) == false) score += 100.0f;
		if (member.report.seesTarget == false) score += 50.0f;
		if (member.order.maySwing) score -= 1.0f; // it does not change all the time

		if (member.report.isSwinging) // he finishes it first
		{
			score -= 1000.0f;
			isSomebodySwinging = true;
		}

		if (best == nullptr || score < bestScore)
		{
			best = &member;
			bestScore = score;
		}
	}

	if (isSomebodySwinging)
		swingDelay.AddDelay(1.2f);
	else if (swingDelay.Wait())
		return; // the player gets a break before it's the turn of somebody else

	for (CombatMember& member : members)
	{
		const bool maySwing = &member == best && IsTargetReachable();

		if (maySwing != member.order.maySwing)
			member.needsNewPlace = true;

		member.order.maySwing = maySwing;
	}
}

// ── Places ───────────────────────────────────────────────────────────────────

// How far from the target he should be.
static vec2 GetPlaceDistance(const CombatMember& member)
{
	switch (member.order.role)
	{
	case CombatRole::KeepSight: return vec2(3.0f, 12.0f);
	case CombatRole::WalkUp:    return vec2(0.8f, 1.6f);
	case CombatRole::Push:      return vec2(5.0f, 9.0f);
	default:                    return vec2(8.0f, 20.0f);
	}
}

// Everybody else has his place from his role or goes to the target.
static bool NeedsPlace(const CombatMember& member)
{
	if (member.order.maySwing) return false;

	return member.order.role != CombatRole::Check && member.order.role != CombatRole::Flank && member.order.role != CombatRole::Search;
}

void CombatSquad::UpdatePlaces()
{
	int searches = 0;

	for (CombatMember& member : members)
	{
		if (NeedsPlace(member) == false) continue;
		if (member.needsNewPlace == false && (member.placeTime < 1.0f || IsPlaceGood(member))) continue;

		FindPlace(member);
		searches++;

		if (searches == 2) return; // the others in the next frame, it's expensive
	}
}

bool CombatSquad::IsPlaceGood(const CombatMember& member) const
{
	if (member.order.hasPlace == false) return false;

	const vec3 place = member.order.place;
	const vec3 target = member.report.targetPosition;

	if (HasGun(member) == false)
	{
		const bool isTaken = std::any_of(members.begin(), members.end(), [&](const CombatMember& other) { return &other != &member && GetFlatDistance(other.report.position, place) < 0.8f; });

		return isTaken == false && GetFlatDistance(member.placeTarget, target) < 1.5f;
	}

	const vec2 placeDistance = GetPlaceDistance(member);
	const float targetDistance = GetFlatDistance(place, target);

	if (targetDistance < placeDistance.x * 0.6f || targetDistance > placeDistance.y * 1.3f) return false;

	if (member.order.role == CombatRole::KeepSight || member.order.role == CombatRole::WalkUp) return true;

	if (member.order.isBehindCover)
	{
		// the target went around his cover
		const vec3 oldDirection = MathHelper::Normalized(MathHelper::XZ(member.placeTarget - place));
		const vec3 newDirection = MathHelper::Normalized(MathHelper::XZ(target - place));

		if (dot(oldDirection, newDirection) < cos(glm::radians(70.0f))) return false;
	}

	return member.openTime < 4.0f && member.blindTime < 3.0f;
}

void CombatSquad::FindPlace(CombatMember& member)
{
	member.needsNewPlace = false;
	member.placeTime = 0.0f;

	if (HasGun(member) == false)
	{
		member.placeTarget = member.report.targetPosition;
		member.order.hasPlace = FindPlaceAround(member, member.order.place);
		return;
	}

	const vec2 placeDistance = GetPlaceDistance(member);

	CombatPlaceSearch search;
	search.position = member.report.position;
	search.target = member.report.targetPosition;
	search.minDistance = placeDistance.x;
	search.maxDistance = placeDistance.y;

	if (member.order.role == CombatRole::Attack)
		search.scoreWithoutCover = 0.45f; // the others take the risk

	for (const CombatMember& other : members)
	{
		if (&other == &member)
		{
			if (member.order.hasPlace && member.order.role != CombatRole::WalkUp)
				search.takenPlaces.push_back(member.order.place); // it was not good, he does not take it again
			continue;
		}

		if (other.order.hasPlace && NeedsPlace(other))
			search.takenPlaces.push_back(other.order.place);

		search.friends.push_back(other.report.position);
	}

	vec3 place;
	bool found = FindCombatPlace(search, place);

	if (found == false && search.needsClearShot && member.order.role != CombatRole::WalkUp)
	{
		search.needsClearShot = false;
		found = FindCombatPlace(search, place);
	}

	if (found == false) return; // he keeps the old one

	member.placeTarget = search.target;

	member.order.hasPlace = true;
	member.order.place = place;
	member.order.isBehindCover = member.order.role != CombatRole::WalkUp && HasLowCover(place, search.target);
}

// He waits for his turn with the sword: they stand all around the target, as far from each other as possible.
bool CombatSquad::FindPlaceAround(const CombatMember& member, vec3& place) const
{
	const vec3 target = member.report.targetPosition;
	const float ownAngle = GetAngleAround(target, member.report.position);

	bool found = false;
	float bestScore = 0.0f;

	for (float step = 0.0f; step < 360.0f; step += 30.0f)
	{
		const float angle = ownAngle + step;
		const int cell = NavGrid::FindCell(target + MathHelper::GetForwardVector(vec3(0, angle, 0)) * 3.0f, 1.0f);

		if (cell < 0) continue;

		const vec3 candidate = NavGrid::GetCell(cell).floor;

		if (GetFlatDistance(candidate, target) < 2.0f || IsShotBlocked(candidate + vec3(0, 1.2f, 0), target)) continue; // there is a wall

		float room = 180.0f; // to the next one of them

		for (const CombatMember& other : members)
		{
			if (&other == &member || HasGun(other)) continue;

			const vec3 otherPlace = other.order.hasPlace && other.order.maySwing == false ? other.order.place : other.report.position;
			room = std::min(room, std::abs(std::remainder(angle - GetAngleAround(target, otherPlace), 360.0f)));
		}

		const float score = room - std::abs(std::remainder(step, 360.0f)) * 0.1f; // he does not run around it for nothing

		if (found == false || score > bestScore)
		{
			found = true;
			bestScore = score;
			place = candidate;
		}
	}

	return found;
}
