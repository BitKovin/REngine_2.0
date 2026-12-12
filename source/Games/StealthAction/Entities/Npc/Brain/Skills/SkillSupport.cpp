#include "SkillSupport.h"

#include "../../NpcBase.h"
#include "../../Spatial/PostQuery.h"

#include <cstdio>

namespace
{
	// How long after the last shot heard the NPC still goes to the friend's help: the release time of the combat situation.
	double Window()
	{
		return NpcSituationTuning::Get().combat.releaseAfter;
	}
}

float SupportSkill::Want(const NpcContext& context) const
{
	// In sight of a hostile the NPC fights (FightSkill); once the shots have stopped the place is searched.
	if (context.mind.SeesHostile()) return 0.0f;

	return context.mind.AllyFight(context.now, Window()) != nullptr ? 45.0f : 0.0f;
}

void SupportSkill::Update(NpcContext& context)
{
	const NpcRecord* fight = context.mind.AllyFight(context.now, Window());
	if (fight == nullptr) return;

	const NpcSupportTuning& tuning = context.profile.support;
	const NpcPursuitTuning& pursuit = context.profile.pursuit;
	BodyIntent& intent = context.intent;

	// Shots from somewhere else: another post.
	if (hasPost == false || glm::length(MathHelper::XZ(fight->position - place)) > tuning.retargetDistance)
	{
		place = fight->position;
		hasPost = PostQuery::FindOpenPost(place, context.npc.Position, tuning.postMin, tuning.postMax, post);
	}

	intent.weapon = NpcWeaponState::Ready;
	intent.hasGaze = true;
	intent.gazePoint = place;

	const vec3 destination = hasPost ? post : place;

	if (glm::length(MathHelper::XZ(context.npc.Position - destination)) > tuning.arriveRadius + 0.3f)
	{
		intent.move = true;
		intent.destination = destination;
		intent.acceptRadius = tuning.arriveRadius;
		intent.gait = NpcGait::Run;
		intent.speed = pursuit.chaseSpeed;
	}
}

json SupportSkill::Serialize(double now) const
{
	json data;
	data["place"] = place;
	data["hasPost"] = hasPost;
	data["post"] = post;
	return data;
}

void SupportSkill::Deserialize(const json& data, double now)
{
	place = data.value("place", vec3());
	hasPost = data.value("hasPost", false);
	post = data.value("post", vec3());
}

std::string SupportSkill::Describe(double now) const
{
	char text[96];
	snprintf(text, sizeof(text), "to the help of a friend at %.0f %.0f%s", place.x, place.z, hasPost ? ", from a post" : "");
	return text;
}
