#pragma once

#include "../Skills/NpcSkill.h"

#include <memory>
#include <string>

// Why an NPC goes to look at something. A lower value is the more important matter: a new one replaces the one being looked
// into only when it is at least as important (NpcBase::TryStartInvestigation).
enum class InvestigationReason : int
{
	TargetSeen,    // it glimpsed somebody it is not sure of
	NpcInTrouble,  // a friend is down or reeling from a blow
	Noise,         // it heard something worth a look
	LookAt         // somebody else walks there: it looks at the place from where it is
};

inline const char* InvestigationReasonName(InvestigationReason reason)
{
	switch (reason)
	{
	case InvestigationReason::TargetSeen: return "target seen";
	case InvestigationReason::NpcInTrouble: return "npc in trouble";
	case InvestigationReason::Noise: return "noise";
	case InvestigationReason::LookAt: return "look at";
	}
	return "?";
}

// What an NPC does about one thing it is curious about (NPC_AI_DESIGN.md §12), all on its own: it stands and turns to the place for
// a moment, walks there, and looks round toward where the target could have gone from there. Of several NPCs that look into the same
// place one walks: the first to claim the spot with the CombatCoordinator. The others look at it (LookAt): their heads turn to it while
// they carry on, for as long as news of it comes and a little after (NpcBase::SyncInvestigation).
class Investigation
{
public:

	// Seconds a LookAt keeps the head on the place after the last news of it.
	static constexpr double WatchTime = 2.0;

	void Start(InvestigationReason reason, const vec3& target, const std::string& causer, double news, double now);

	// News of the same matter: the place to look at moves, the investigation goes on (a new approach when it moved far).
	void Retarget(const vec3& place, double news);

	// The walker's update: true while it goes on, false once the place is looked into.
	bool Update(NpcContext& context);

	json Serialize(double now) const;
	void Deserialize(const json& data, double now);
	std::string Describe(double now) const;

	InvestigationReason reason = InvestigationReason::TargetSeen;
	vec3 target = vec3();
	std::string causer;    // the subject of the concern it answers
	double news = -1.0e9;  // the time of the newest concern it has taken in

private:

	enum class Phase : int
	{
		Orient,      // stands and turns to the place, for the reaction time
		Approach,    // walks to the place
		LookAround   // the head sweeps
	};

	Phase phase = Phase::Orient;
	bool sweeping = false;   // the look round has begun (it begins only while its detection of the causer is below notice)
	double startedAt = 0.0;
	double phaseStartedAt = 0.0;
	vec3 plannedPoint = vec3();     // the place the approach was planned for
	vec3 lookBase = vec3(0.0f, 0.0f, 1.0f);
	vec3 noticedEye = vec3();       // where its eyes were when it set off: what they could not see from there is where the target may have gone
	bool barked = false;

	void EnterPhase(NpcContext& context, Phase next);
	vec3 LookDirection(NpcContext& context) const;
};
