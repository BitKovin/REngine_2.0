#pragma once

#include "NpcSkill.h"

// Speaks to a stranger who is not welcome (NPC_AI_DESIGN.md §15.3): a trespasser, or somebody with a weapon drawn where that is not
// allowed. The NPC that is the investigator of the matter goes to the one it saw, warns it ("Hey! You can't be here"), and stays
// between it and the way out at the profile's distance while it has the time to put things right; a second warning comes when little
// time is left. Leaving (or putting the weapon away) settles it; staying escalates: a guard turns it into a fight, staff report it.
// The meter the player sees over its head runs through its red half for the length of the warning (Progress).
class ConfrontSkill : public NpcSkill
{
public:

	const char* Id() const override { return "confront"; }

	float Want(const NpcContext& context) const override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override { active = false; }
	float MinCommit() const override { return 1.5f; }

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;
	std::string Describe(double now) const override;

	// How far the warning has run, 0..1 (0 before the first warning); for the awareness meter of the HUD.
	float Progress() const { return active ? progress : 0.0f; }
	const std::string& Subject() const { return subject; }

private:

	enum class Phase : int
	{
		React,     // stands and looks, for the reaction time
		Approach,  // walks to where it saw the stranger, to speaking distance
		Warn       // has warned: escorts, counting the time down
	};

	bool active = false;
	std::string subject;
	Phase phase = Phase::React;
	double startedAt = 0.0;
	double phaseAt = 0.0;
	double warnedAt = 0.0;
	double lastSeenAt = 0.0;
	bool finalGiven = false;
	float progress = 0.0f;
	vec3 where = vec3();         // where the matter is (kept when the concern is gone)

	bool Held(const NpcConcern* concern) const;
	void Begin(NpcContext& context, const NpcConcern& concern);
	void Settle(NpcContext& context);

	// The steps of Update, in order: what the skill does in each of its phases.
	void WaitForTheReaction(NpcContext& context);
	void WalkUpToTheStranger(NpcContext& context, const vec3& point, bool sees, bool offending);
	void WarnTheStranger(NpcContext& context, const vec3& point, bool sees);
	vec3 StandOffTheStranger(NpcContext& context, const vec3& point);
};
