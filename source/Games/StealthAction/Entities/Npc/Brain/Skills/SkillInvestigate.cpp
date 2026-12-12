#include "SkillInvestigate.h"

#include "../../NpcBase.h"
#include "../../Director/NpcDirector.h"
#include "../../Spatial/PostQuery.h"
#include "../../Spatial/SearchMap.h"

#include <Physics.h>

#include <cmath>
#include <cstdio>

namespace
{
	float FlatDistance(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	bool ClearView(const vec3& from, const vec3& to)
	{
		return Physics::LineTrace(from, to, BodyType::World).hasHit == false;
	}

	// The part of this NPC in the investigate situation of the subject (none when it has none).
	NpcRole RoleFor(const NpcContext& context, const std::string& subject)
	{
		NpcOrder order;
		std::string orderSubject;

		if (NpcDirector::FindOrder(context.npc.Id, SituationKind::Investigate, order, orderSubject) && orderSubject == subject)
			return order.role;
		return NpcRole::None;
	}
}

float InvestigateSkill::Want(const NpcContext& context) const
{
	// An alarm is a search (SearchSkill, ChaseSkill) and a hostile is a fight (FightSkill).
	const NpcConcern* concern = context.mind.TopConcern();
	if (concern == nullptr || concern->type != NpcConcernType::Curious) return 0.0f;

	// Only the ones the situation sent look into it; the rest glanced and carry on.
	const NpcRole role = RoleFor(context, concern->subject);
	return role == NpcRole::Investigator || role == NpcRole::Backup ? 40.0f : 0.0f;
}

void InvestigateSkill::Begin(NpcContext& context, const NpcConcern& concern)
{
	active = true;
	subject = concern.subject;
	role = RoleFor(context, subject);
	point = context.mind.ConcernPosition(concern);
	plannedPoint = point;
	startedAt = context.now;
	hasPost = false;

	context.mind.Bark("investigate_start");

	EnterPhase(context, Phase::React);
}

void InvestigateSkill::EnterPhase(NpcContext& context, Phase next)
{
	phase = next;
	phaseStartedAt = context.now;

	if (next == Phase::LookAround)
		lookBase = LookDirection(context);
}

// Where the head sweeps round: toward the cells near the point that its eyes could not see when it noticed the target (the way the
// target could have gone, round the corner it peeked from, 11.4), else toward the point.
vec3 InvestigateSkill::LookDirection(NpcContext& context) const
{
	const NpcSearchTuning& search = NpcSituationTuning::Get().search;
	const vec3 eye = context.body.EyePosition();

	SearchMap map;
	if (map.SeedRadius(point, context.profile.investigate.lookReach, search))
	{
		// The cell nearest to the point that was out of sight then: the way the target could have gone.
		int nearest = -1;
		for (int cell = 0; cell < map.Count(); ++cell)
		{
			if (ClearView(noticedEye, map.Floor(cell) + vec3(0.0f, search.clearHeight, 0.0f))) continue;

			if (nearest < 0 || FlatDistance(map.Floor(cell), point) < FlatDistance(map.Floor(nearest), point))
				nearest = cell;
		}

		if (nearest >= 0)
		{
			const vec3 toGaze = MathHelper::XZ(map.Floor(nearest) - eye);
			if (glm::length(toGaze) > 0.1f)
				return glm::normalize(toGaze);
		}
	}

	const vec3 toPoint = MathHelper::XZ(point - context.npc.Position);
	return glm::length(toPoint) > 0.1f
		? glm::normalize(toPoint)
		: MathHelper::XZ(MathHelper::GetForwardVector(context.npc.mesh->Rotation));
}

// After the reaction: where to go. The investigator walks to the point itself, whatever it can see from here (what is round the corner
// is not seen from a few metres off); the backup covers it from a post a little farther off, or from where it stands when that has a view.
void InvestigateSkill::PlanApproach(NpcContext& context)
{
	const NpcInvestigateTuning& tuning = context.profile.investigate;

	plannedPoint = point;
	hasPost = false;
	noticedEye = context.body.EyePosition();

	if (role != NpcRole::Backup)
	{
		EnterPhase(context, Phase::Approach);
		return;
	}

	const float extra = tuning.backupExtraDistance;
	if (FlatDistance(context.npc.Position, point) <= tuning.postMax + extra + 0.5f && ClearView(noticedEye, point))
	{
		EnterPhase(context, Phase::Cover);
		return;
	}

	hasPost = PostQuery::FindOpenPost(point, context.npc.Position, tuning.postMin + extra, tuning.postMax + extra, post);
	EnterPhase(context, Phase::Approach);
}

void InvestigateSkill::Finish(NpcContext& context)
{
	// The investigator tells its situation that the matter is settled; the others' concerns are settled with it.
	if (role == NpcRole::Investigator)
		context.mind.Request(NpcRequestType::Progress, SituationKind::Investigate, subject, NpcProgress::Resolved);

	context.mind.Bark("investigate_clear");

	context.mind.Resolve(subject);

	if (context.mind.TopConcern() == nullptr)
		context.mind.FinishSearch(context.now);

	active = false;
}

void InvestigateSkill::Update(NpcContext& context)
{
	const NpcInvestigateTuning& tuning = context.profile.investigate;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	const NpcConcern* top = context.mind.TopConcern();
	if (top == nullptr)
	{
		active = false;
		return;
	}

	if (active == false || top->subject != subject)
	{
		Begin(context, *top);
	}
	else
	{
		point = context.mind.ConcernPosition(*top);

		// The part changed (the backup was sent in, or the situation was won): plan again.
		const NpcRole current = RoleFor(context, subject);
		if (current != role)
		{
			role = current;
			if (phase != Phase::React)
				PlanApproach(context);
		}

		// News of somewhere else: plan the approach again (no new reaction).
		if (phase != Phase::React && FlatDistance(point, plannedPoint) > tuning.retargetDistance)
			PlanApproach(context);
	}

	if (context.now - startedAt > tuning.giveUpAfter)
	{
		Finish(context);
		return;
	}

	intent.hasGaze = true;
	intent.gazePoint = point;
	intent.weapon = NpcWeaponState::Held;

	switch (phase)
	{
	case Phase::React:
		if (context.now - phaseStartedAt >= tuning.reactionTime)
			PlanApproach(context);
		break;

	case Phase::Approach:
	{
		intent.move = true;
		intent.destination = hasPost ? post : point;
		// The path follower measures against the navigation mesh point nearest to the goal and with positions that are a path query old, so
		// it is only asked for a tight acceptance (a goal off the mesh ends the walk at the mesh's edge); "close enough" is this frame's own
		// distance to the place itself.
		intent.acceptRadius = 0.3f;
		intent.speed = tuning.speed;

		const float closeEnough = hasPost ? 0.8f : tuning.arriveRadius;

		if (context.body.Arrived() || FlatDistance(npc.Position, intent.destination) <= closeEnough)
			EnterPhase(context, role == NpcRole::Backup ? Phase::Cover : Phase::LookAround);
		break;
	}

	case Phase::LookAround:
	{
		const float progress = static_cast<float>((context.now - phaseStartedAt) / tuning.lookAroundTime);
		intent.gazePoint = SweepGazePoint(context.body, lookBase, std::sin(progress * glm::two_pi<float>()) * tuning.lookAroundYaw);

		if (progress >= 1.0f)
			Finish(context);
		break;
	}

	case Phase::Cover:
		// Watches the point from here until the investigator is done (then the situation settles the concern).
		break;
	}
}

json InvestigateSkill::Serialize(double now) const
{
	json data;
	data["active"] = active;
	data["subject"] = subject;
	data["role"] = role;
	data["point"] = point;
	data["plannedPoint"] = plannedPoint;
	data["phase"] = static_cast<int>(phase);
	data["startedAge"] = now - startedAt;
	data["phaseAge"] = now - phaseStartedAt;
	data["hasPost"] = hasPost;
	data["post"] = post;
	data["lookBase"] = lookBase;
	data["noticedEye"] = noticedEye;
	return data;
}

void InvestigateSkill::Deserialize(const json& data, double now)
{
	active = data.value("active", false);
	subject = data.value("subject", std::string());
	role = data.value("role", NpcRole::None);
	point = data.value("point", vec3());
	plannedPoint = data.value("plannedPoint", vec3());
	phase = static_cast<Phase>(data.value("phase", 0));
	startedAt = now - data.value("startedAge", 0.0);
	phaseStartedAt = now - data.value("phaseAge", 0.0);
	hasPost = data.value("hasPost", false);
	post = data.value("post", vec3());
	lookBase = data.value("lookBase", vec3(0.0f, 0.0f, 1.0f));
	noticedEye = data.value("noticedEye", vec3());
}

std::string InvestigateSkill::Describe(double now) const
{
	if (active == false) return "idle";

	const char* phaseName = phase == Phase::React ? "react" : (phase == Phase::Approach ? "approach" : (phase == Phase::LookAround ? "look around" : "cover"));
	char text[160];
	snprintf(text, sizeof(text), "%s of %s (%s), %.1fs%s", phaseName, subject.c_str(), NpcRoleName(role), now - startedAt, hasPost ? ", from a post" : "");
	return text;
}
