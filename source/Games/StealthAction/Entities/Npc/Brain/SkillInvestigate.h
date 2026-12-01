#pragma once

#include "NpcSkill.h"

// Checks out whatever the Mind is curious about (NPC_AI_DESIGN.md §12): a glance first, then a walk to the point itself, a
// look round toward where the target could have gone from there, and the concern is settled. It works as the investigator or
// the backup of an investigate situation: the investigator goes to the point, the backup covers from a post 2-4 m (and a
// little more) from it and watches until the investigator is done.
class InvestigateSkill : public NpcSkill
{
public:

	const char* Id() const override { return "investigate"; }

	float Want(const NpcContext& context) const override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override { active = false; }
	float MinCommit() const override { return 1.5f; }

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;
	std::string Describe(double now) const override;

private:

	enum class Phase : int
	{
		React,      // stands and looks, for the reaction time
		Approach,   // the investigator walks to the point, the backup to its post
		LookAround, // the head sweeps
		Cover       // the backup holds its post and watches the point
	};

	bool active = false;            // a concern is being worked on
	std::string subject;
	NpcRole role = NpcRole::None;   // its part in the investigate situation
	vec3 point = vec3();            // the newest information about where
	vec3 plannedPoint = vec3();     // the point the approach was planned for
	Phase phase = Phase::React;
	double startedAt = 0.0;
	double phaseStartedAt = 0.0;
	bool hasPost = false;
	vec3 post = vec3();
	vec3 lookBase = vec3(0.0f, 0.0f, 1.0f);
	vec3 noticedEye = vec3();       // where its eyes were when it made the approach: what they could not see from there is where the target may have gone

	void Begin(NpcContext& context, const NpcConcern& concern);
	void PlanApproach(NpcContext& context);
	void EnterPhase(NpcContext& context, Phase next);
	vec3 LookDirection(NpcContext& context) const;
	void Finish(NpcContext& context);
};
