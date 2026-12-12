#include "SkillAvoidHazard.h"

#include "../../NpcBase.h"
#include "../../Spatial/PostQuery.h"

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	// The hazard that threatens this NPC the most: still burning as far as it knows, and whose blast (plus the margin) reaches it.
	const NpcRecord* Threatening(const NpcContext& context)
	{
		const float margin = context.profile.hazard.margin;
		const NpcRecord* worst = nullptr;
		float worstDepth = 0.0f;

		for (const NpcRecord& record : context.mind.memory.Records())
		{
			if (record.kind != NpcRecordKind::Hazard || context.now - record.time > record.lifetime) continue;

			const float depth = record.radius + margin - Flat(context.npc.Position, record.position);
			if (depth > worstDepth)
			{
				worstDepth = depth;
				worst = &record;
			}
		}

		return worst;
	}
}

float AvoidHazardSkill::Want(const NpcContext& context) const
{
	return Threatening(context) != nullptr ? 92.0f : 0.0f;
}

void AvoidHazardSkill::Start(NpcContext& context)
{
	startedAt = context.now;
	hasPlace = false;
}

// A floor point beyond the blast and its margin, near the NPC, that is not past the hazard, with something between if possible.
bool AvoidHazardSkill::Plan(NpcContext& context, const NpcRecord& hazard)
{
	const NpcHazardTuning& tuning = context.profile.hazard;

	const std::vector<int> cells = PostQuery::CellsAround(context.npc.Position, hazard.radius + tuning.margin + tuning.maxSearch, 2.5f);

	PostSelector selector;
	selector.push_back(PostQuery::DistanceBand(hazard.position, hazard.radius + tuning.margin, 1.0e4f));
	selector.push_back(PostQuery::AvoidsPoint(context.npc.Position, hazard.position, 1.0f));
	selector.push_back(PostQuery::Near(context.npc.Position, 6.0f));
	selector.push_back(PostQuery::CoverFrom(hazard.position + vec3(0.0f, 0.5f, 0.0f), 0.4f));

	plannedFor = hazard.position;
	return PostQuery::Find(cells, selector, place);
}

void AvoidHazardSkill::Update(NpcContext& context)
{
	const NpcHazardTuning& tuning = context.profile.hazard;
	BodyIntent& intent = context.intent;

	const NpcRecord* hazard = Threatening(context);
	if (hazard == nullptr) return;

	intent.weapon = NpcWeaponState::Held;
	intent.glanceAllowed = false;
	intent.hasGaze = true;
	intent.gazePoint = hazard->position;

	// A moment of surprise, then the run.
	if (context.now - startedAt < tuning.reactTime)
	{
		mode = "react";
		return;
	}

	// The stick rolls: a place planned for where it was is planned again when it has moved on.
	if (hasPlace == false || Flat(plannedFor, hazard->position) > 1.5f)
		hasPlace = Plan(context, *hazard);

	if (hasPlace == false)
	{
		mode = "nowhere to go";
		return;
	}

	intent.move = true;
	intent.destination = place;
	intent.acceptRadius = 0.5f;
	intent.gait = NpcGait::Run;
	intent.speed = tuning.speed;
	mode = "run clear";
}
