#include "SkillSearch.h"

#include "../NpcBase.h"
#include "../Combat/CombatCoordinator.h"
#include "../Combat/NpcSituation.h"

#include <cmath>
#include <cstdio>

namespace
{
	bool IsSearchRole(NpcRole role)
	{
		return role == NpcRole::Checker || role == NpcRole::Searcher || role == NpcRole::Watcher;
	}

	// A watcher holds its post to the metre; the others count as arrived within this much past the radius, and it walks while it is
	// farther off than that.
	constexpr float WatcherAccept = 0.6f;
	constexpr float ArrivedSlack = 0.3f;
}

void SearchSkill::Reset()
{
	role = NpcRole::None;
	standingSince = -1.0;
	reported = false;
	look.Reset();
}

float SearchSkill::Want(const NpcContext& context) const
{
	NpcOrder order;
	std::string subject;

	if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false || IsSearchRole(order.role) == false)
		return 0.0f;

	// The one who checks the place of a body looks after the body (TendBodySkill).
	if (order.role == NpcRole::Checker)
	{
		const CombatCoordinator* director = CombatCoordinator::Get();
		const SearchSituation* search = director ? dynamic_cast<const SearchSituation*>(director->FindSituationOf(context.npc.Id, SituationKind::Search, subject)) : nullptr;
		if (search != nullptr && search->BodySubject())
			return 0.0f;
	}

	// In sight of it the NPC fights instead of searching.
	return context.mind.SeesHostile() ? 0.0f : 50.0f;
}

void SearchSkill::Update(NpcContext& context)
{
	NpcOrder order;
	std::string subject;
	if (CombatCoordinator::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false) return;

	SearchFrame frame(context, order, subject);

	OnRoleChanged(frame);

	frame.intent.weapon = NpcWeaponState::Ready;

	if (FaceWhoItIsMakingOut(frame)) return;

	// The look-around and the glances turn the head calmly (`pursuit.searchHeadSpeed`).
	frame.intent.headSpeed = frame.pursuit.searchHeadSpeed;

	WalkToItsCell(frame);
	NoteTheStop(frame);

	if (frame.order.hasLook)
	{
		frame.intent.hasGaze = true;
		frame.intent.gazePoint = frame.order.look;
	}

	if (frame.order.role == NpcRole::Watcher) return;

	if (frame.standing == false)
	{
		GlanceToWhatOpens(frame);
		return;
	}

	LookRoundWhereItStands(frame);
	TurnTheBodyToTheLook(frame);
	ReportTheCheck(frame);
}

// The situation gave another role: how long it has stood and whether it has reported start again.
void SearchSkill::OnRoleChanged(SearchFrame& frame)
{
	if (frame.order.role == role) return;

	role = frame.order.role;
	standingSince = -1.0;
	reported = false;
	look.Reset();
}

// Somebody in sight it is not sure of yet (the meter rising): it stops and faces him until it is sure or he is gone, instead of walking
// on to its cell with its back to him (25.21). True when it is doing so.
bool SearchSkill::FaceWhoItIsMakingOut(SearchFrame& frame)
{
	if (frame.order.role == NpcRole::Watcher) return false;

	vec3 makingOutAt;
	std::string makingOut;
	if (frame.context.mind.MakingOut(makingOutAt, &makingOut) == false) return false;

	frame.intent.FaceEntity(makingOut);
	frame.intent.hasGaze = true;
	frame.intent.gazePoint = makingOutAt;
	return true;
}

// To the cell the situation sent it, when it is not there yet.
void SearchSkill::WalkToItsCell(SearchFrame& frame)
{
	if (frame.order.hasDestination == false) return;

	const float distance = glm::length(MathHelper::XZ(frame.npc.Position - frame.order.destination));
	const float accept = frame.order.role == NpcRole::Watcher ? WatcherAccept : frame.pursuit.arriveRadius;

	frame.standing = distance <= accept + ArrivedSlack;

	if (frame.standing == false)
	{
		frame.intent.move = true;
		frame.intent.destination = frame.order.destination;
		frame.intent.acceptRadius = accept;
		// The fight's search runs to its places; a hunt walks (4.6).
		frame.intent.gait = frame.order.press ? NpcGait::Run : NpcGait::Walk;
		frame.intent.speed = frame.order.press ? frame.pursuit.chaseSpeed : frame.context.profile.walkSpeed;
	}
}

// When it came to a stop here; the look-around starts again once it moves off.
void SearchSkill::NoteTheStop(SearchFrame& frame)
{
	if (frame.standing)
	{
		if (standingSince < 0.0)
			standingSince = frame.now;
	}
	else
	{
		standingSince = -1.0;
		look.Reset();
	}
}

// On the move: a glance to a side that opens (a doorway, an entrance), not at the wall.
void SearchSkill::GlanceToWhatOpens(SearchFrame& frame)
{
	vec3 glance;
	if (frame.order.hasDestination && look.SideGlance(frame.context, MathHelper::XZ(frame.order.destination - frame.npc.Position), glance))
	{
		frame.intent.hasGaze = true;
		frame.intent.gazePoint = glance;
	}
}

// At a stop: the head goes through the open directions that are not searched yet (never a wall), so the NPC is not a statue. The
// search map says which are not searched yet, when there is one being searched.
void SearchSkill::LookRoundWhereItStands(SearchFrame& frame)
{
	if (look.Started() == false)
	{
		const CombatCoordinator* director = CombatCoordinator::Get();
		const SearchSituation* search = director ? dynamic_cast<const SearchSituation*>(director->FindSituationOf(frame.npc.Id, SituationKind::Search, frame.subject)) : nullptr;
		const SearchMap* map = search != nullptr && search->GetPhase() == SearchSituation::Phase::Search ? &search->GetMap() : nullptr;

		look.Begin(frame.context, map, frame.order.role == NpcRole::Checker ? frame.context.profile.investigate.lookAroundTime : frame.pursuit.searchLookPeriod);
	}

	frame.intent.hasGaze = true;
	frame.intent.gazePoint = look.Gaze(frame.context);
}

// A look the head cannot reach (beyond `body.headYawLimit` from where the body faces) turns the body to it; one the head reaches leaves
// the body as it is (facing a place only where it is needed, 9.2).
void SearchSkill::TurnTheBodyToTheLook(SearchFrame& frame)
{
	const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(frame.npc.mesh->Rotation));
	const vec3 toLook = MathHelper::XZ(frame.intent.gazePoint - frame.npc.Position);
	if (glm::length(forward) > 0.01f && glm::length(toLook) > 0.01f)
	{
		const float cosine = glm::dot(glm::normalize(forward), glm::normalize(toLook));
		if (cosine < std::cos(glm::radians(frame.context.profile.body.headYawLimit)))
		{
			frame.intent.FacePosition(frame.intent.gazePoint);
			frame.intent.turnRate = frame.pursuit.searchTurnRate;
		}
	}
}

// The checker has looked once the sweep has been round.
void SearchSkill::ReportTheCheck(SearchFrame& frame)
{
	if (frame.order.role != NpcRole::Checker || look.Done(frame.now) || reported) return;

	reported = true;
	frame.context.mind.Request(NpcRequestType::Progress, SituationKind::Search, frame.subject, NpcProgress::Checked);
}

json SearchSkill::Serialize(double now) const
{
	json data;
	data["role"] = role;
	data["standingAge"] = standingSince < 0.0 ? -1.0 : now - standingSince;
	data["reported"] = reported;
	return data;
}

void SearchSkill::Deserialize(const json& data, double now)
{
	role = data.value("role", NpcRole::None);
	const double age = data.value("standingAge", -1.0);
	standingSince = age < 0.0 ? -1.0 : now - age;
	reported = data.value("reported", false);
}

std::string SearchSkill::Describe(double now) const
{
	char text[96];
	snprintf(text, sizeof(text), "%s%s", NpcRoleName(role), standingSince >= 0.0 ? " (standing)" : " (walking)");
	return text;
}
