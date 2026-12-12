#pragma once

#include "../../Director/NpcSituation.h"
#include "NpcSkill.h"
#include "SkillRaiseAlarm.h"

// Break and flee (NPC_AI_DESIGN.md §17.10). An NPC whose fear has passed the break level of its profile runs: to a bell when
// there is one in reach (it rings it: the runner is a target worth catching), else to a place out of sight of the hostile and
// far from it. With no such place, or a hostile close by that aims at it, it surrenders instead (SurrenderSkill). The fear
// falling to the rally level steadies it again and the fight is its business once more.
//
// A panic (14.1, 25.22) is a crowd's flight: a civilian runs from the danger it knows of (a hostile, a body, a shot) the way the Panic situation's
// flee field says (away, out of its sight, never past it), and stands where the field ends. It never crouches; the shooter in its sight, or near,
// sends it on again.
class FleeSkill : public NpcSkill
{
public:

	const char* Id() const override { return "flee"; }

	float Want(const NpcContext& context) const override;
	void Start(NpcContext& context) override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override { ring.Reset(); hasPlace = false; stuckAt = -1.0; breakOutUntil = -1.0; }

	json Serialize(double now) const override { return ring.Serialize(now); }
	void Deserialize(const json& data, double now) override { ring.Deserialize(data, now); }
	std::string Describe(double now) const override { return mode; }

private:

	bool hasPlace = false;
	bool atBell = false;
	vec3 place = vec3();
	vec3 bell = vec3();
	double plannedAt = -1.0e9;
	std::string mode = "idle";
	BellRinging ring;

	double stuckAt = -1.0;
	vec3 stuckFrom = vec3();

	// A civilian the danger has seen or is close to, or that cannot get on, runs straight away from it for a moment (14.1); and looks
	// back at the danger now and then
	vec3 breakOutTo = vec3();
	double breakOutUntil = -1.0;
	double nextGlanceAt = 0.0;
	double glanceUntil = -1.0;

	// When this flight began: for `startleTime` after it a civilian with no field yet stands and turns to the danger instead of running blind.
	double flightStartedAt = -1.0;

	// It has stood where the field ended (rest or hiding) in this flight: from then on it is moved on only away from the danger.
	bool rested = false;

	// How far from the danger it was when it first ran from it in this flight (-1 before): it has got away when that was most of `farStart`
	// already, or it is 10 m farther now.
	float startAway = -1.0f;

	// What one frame of the flight works from: the danger, where it was last, and what the crowd's flee field says.
	struct FleeFrame
	{
		FleeFrame(NpcContext& context, const NpcRecord* threat, const vec3& from)
			: context(context), tuning(context.profile.morale), pursuit(context.profile.pursuit),
			  panic(NpcSituationTuning::Get().panic), npc(context.npc), intent(context.intent), now(context.now),
			  threat(threat), from(from)
		{
		}

		NpcContext& context;             // the frame this belongs to, for the calls that take the whole thing

		const NpcMoraleTuning& tuning;
		const NpcPursuitTuning& pursuit;
		const NpcPanicTuning& panic;
		NpcBase& npc;
		BodyIntent& intent;
		double now;

		NpcOrder shared;                 // what the Panic situation told the crowd (and this NPC in it)
		std::string sharedSubject;
		bool member = false;
		FleeStep::State state = FleeStep::State::None;

		const NpcRecord* threat = nullptr; // the danger it runs from, when it knows of one
		vec3 from = vec3();                // where that danger is
		bool sees = false;                 // and it is in view
	};

	bool Plan(NpcContext& context, const vec3& threat);
	void RunFromDanger(NpcContext& context, const NpcRecord* threat, const vec3& from);
	bool BreakOut(NpcContext& context, const vec3& from);

	// The steps of RunFromDanger, in order. Each of the first three says true when it has settled the frame.
	bool RunOnAwayFromTheDanger(FleeFrame& frame);
	bool RestWhereTheFieldEnds(FleeFrame& frame);
	bool FollowTheField(FleeFrame& frame, vec3& way, bool& jog);
	bool RunAwayFromTheDanger(FleeFrame& frame, vec3& way);
	bool HasItGotAway(FleeFrame& frame);
	bool BreakOutWhenStuck(FleeFrame& frame);
	void RunTheWay(FleeFrame& frame, const vec3& way, bool jog);
};

// Hands up, weapon down (17.10): the NPC stands where it is, out of the fight, until the hostile has left it alone for long
// enough (the mind lets it go then: it flees and the player has spared it) or it is knocked out or killed.
class SurrenderSkill : public NpcSkill
{
public:

	const char* Id() const override { return "surrender"; }

	float Want(const NpcContext& context) const override;
	void Update(NpcContext& context) override;

private:

	double lastBark = -1.0e9;
};
