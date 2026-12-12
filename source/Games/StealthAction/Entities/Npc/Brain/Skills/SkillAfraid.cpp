#include "SkillAfraid.h"

#include "../../NpcBase.h"
#include "../../Spatial/PostQuery.h"

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}
}

float AfraidSkill::Want(const NpcContext& context) const
{
	// A gunman that is shaken keeps fighting (FightSkill prefers cover and aims worse): this is for the ones who do not shoot.
	if (context.profile.fight.shoots) return 0.0f;

	// It has heard something and has not made up its mind yet, or froze at a shot it did not see.
	vec3 at;
	if (context.mind.Morale() != NpcMorale::Broken && (context.mind.Startled(context.now, at) || context.mind.Frozen(context.now, at))) return 55.0f;

	const NpcMorale morale = context.mind.Morale();
	if ((morale == NpcMorale::Uneasy || morale == NpcMorale::Shaken) && context.mind.Danger(context.now) != nullptr) return 50.0f;

	// The fear is gone but not forgotten: it watches the place until it has been calm for a while.
	return context.mind.CalmingDown(context.now) ? 45.0f : 0.0f;
}

void AfraidSkill::Start(NpcContext& context)
{
	context.mind.Bark(context.mind.Morale() == NpcMorale::Shaken ? "scared" : "uneasy");
}

void AfraidSkill::Update(NpcContext& context)
{
	// Startled (a reaction that is not due yet): it stops where it is and turns to the place. Frozen (a shot or a blast it only heard): down on
	// one knee, looking at the place, for a moment; then it goes on with what the fear makes of it.
	vec3 at;
	const bool startled = context.mind.Startled(context.now, at);
	if (startled || context.mind.Frozen(context.now, at))
	{
		context.intent.FacePosition(at);
		context.intent.hasGaze = true;
		context.intent.gazePoint = at;
		context.intent.crouch = startled == false && context.profile.morale.panics == false; // a panicking kind stands (14.1)
		mode = startled ? "startled" : "freeze";
		return;
	}

	const NpcRecord* danger = context.mind.Danger(context.now);
	const NpcMorale morale = context.mind.Morale();

	if (danger == nullptr || (morale != NpcMorale::Uneasy && morale != NpcMorale::Shaken))
	{
		context.intent.hasGaze = context.mind.HasAvoidPlace();
		context.intent.gazePoint = context.mind.AvoidPlace();
		mode = "calm down";
		return;
	}

	const NpcAfraidTuning& tuning = context.profile.afraid;
	const bool scared = context.mind.Morale() == NpcMorale::Shaken;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	const vec3 from = danger->position;

	intent.hasGaze = true;
	intent.gazePoint = from;
	intent.scared = scared && context.mind.AimedAt();

	// Backing away, facing it, until it is far enough; then it just watches.
	vec3 ground;
	if (Flat(npc.Position, from) < (scared ? tuning.scaredDistance : tuning.uneasyDistance) && PostQuery::GroundAway(npc.Position, from, tuning.step, ground))
	{
		intent.move = true;
		intent.destination = ground;
		intent.acceptRadius = 0.6f;
		intent.gait = NpcGait::Walk;
		intent.speed = tuning.speed;
		if (context.mind.Sees(danger->subject))
		{
			intent.FaceEntity(danger->subject);
			intent.facingHolds = true; // it steps back with its face on what it steps back from (14.1)
		}
		mode = scared ? "back away" : "step away";
		return;
	}

	if (scared && context.mind.Sees(danger->subject))
		intent.FaceEntity(danger->subject);
	mode = "watch";
}
