#include "SkillSearch.h"

#include "../../NpcBase.h"
#include "../../Director/NpcDirector.h"
#include "../../Director/NpcSituation.h"

#include <cmath>
#include <cstdio>

namespace
{
	bool IsSearchRole(NpcRole role)
	{
		return role == NpcRole::Checker || role == NpcRole::Searcher || role == NpcRole::Watcher;
	}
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

	if (NpcDirector::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false || IsSearchRole(order.role) == false)
		return 0.0f;

	// The one who checks the place of a body looks after the body (TendBodySkill).
	if (order.role == NpcRole::Checker)
	{
		const NpcDirector* director = NpcDirector::Get();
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
	if (NpcDirector::FindOrder(context.npc.Id, SituationKind::Search, order, subject) == false) return;

	const NpcPursuitTuning& pursuit = context.profile.pursuit;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	if (order.role != role)
	{
		role = order.role;
		standingSince = -1.0;
		reported = false;
		look.Reset();
	}

	intent.weapon = NpcWeaponState::Ready;

	// Somebody in sight it is not sure of yet (the meter rising): it stops and faces him until it is sure or he is gone, instead of walking
	// on to its cell with its back to him (25.21).
	vec3 makingOutAt;
	std::string makingOut;
	if (order.role != NpcRole::Watcher && context.mind.MakingOut(makingOutAt, &makingOut))
	{
		intent.FaceEntity(makingOut);
		intent.hasGaze = true;
		intent.gazePoint = makingOutAt;
		return;
	}

	// The look-around and the glances turn the head calmly (`pursuit.searchHeadSpeed`).
	intent.headSpeed = pursuit.searchHeadSpeed;

	bool standing = true;

	if (order.hasDestination)
	{
		const float distance = glm::length(MathHelper::XZ(npc.Position - order.destination));
		const float accept = order.role == NpcRole::Watcher ? 0.6f : pursuit.arriveRadius;

		standing = distance <= accept + 0.3f;

		if (standing == false)
		{
			intent.move = true;
			intent.destination = order.destination;
			intent.acceptRadius = accept;
			intent.gait = NpcGait::Walk;
			intent.speed = pursuit.searchSpeed;
		}
	}

	if (standing)
	{
		if (standingSince < 0.0)
			standingSince = context.now;
	}
	else
	{
		standingSince = -1.0;
		look.Reset();
	}

	if (order.hasLook)
	{
		intent.hasGaze = true;
		intent.gazePoint = order.look;
	}

	if (order.role == NpcRole::Watcher) return;

	// On the move: a glance to a side that opens (a doorway, an entrance), not at the wall.
	if (standing == false)
	{
		vec3 glance;
		if (order.hasDestination && look.SideGlance(context, MathHelper::XZ(order.destination - npc.Position), glance))
		{
			intent.hasGaze = true;
			intent.gazePoint = glance;
		}
		return;
	}

	// At a stop: the head goes through the open directions that are not searched yet (never a wall), so the NPC is not a statue.
	if (look.Started() == false)
	{
		const NpcDirector* director = NpcDirector::Get();
		const SearchSituation* search = director ? dynamic_cast<const SearchSituation*>(director->FindSituationOf(context.npc.Id, SituationKind::Search, subject)) : nullptr;
		const SearchMap* map = search != nullptr && search->GetPhase() == SearchSituation::Phase::Search ? &search->GetMap() : nullptr;

		look.Begin(context, map, order.role == NpcRole::Checker ? context.profile.investigate.lookAroundTime : pursuit.searchLookPeriod);
	}

	intent.hasGaze = true;
	intent.gazePoint = look.Gaze(context);

	// A look the head cannot reach (beyond `body.headYawLimit` from where the body faces) turns the body to it; one the head reaches leaves
	// the body as it is (facing a place only where it is needed, 9.2).
	const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(npc.mesh->Rotation));
	const vec3 toLook = MathHelper::XZ(intent.gazePoint - npc.Position);
	if (glm::length(forward) > 0.01f && glm::length(toLook) > 0.01f)
	{
		const float cosine = glm::dot(glm::normalize(forward), glm::normalize(toLook));
		if (cosine < std::cos(glm::radians(context.profile.body.headYawLimit)))
		{
			intent.FacePosition(intent.gazePoint);
			intent.turnRate = pursuit.searchTurnRate;
		}
	}

	// The checker has looked once the sweep has been round.
	if (order.role == NpcRole::Checker && look.Done(context.now) && reported == false)
	{
		reported = true;
		context.mind.Request(NpcRequestType::Progress, SituationKind::Search, subject, NpcProgress::Checked);
	}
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
