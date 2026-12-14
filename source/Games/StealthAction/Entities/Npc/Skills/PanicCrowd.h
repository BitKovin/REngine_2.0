#pragma once

// The civilians that run from one danger (NPC_AI_DESIGN.md §14.1, §25.22): the crowd keeps ONE flee field for all of them (a safety map over
// the NavGrid: far from the danger and out of its sight is good) and tells each runner which way is downhill, with the push of its neighbours.
// It holds no roles.
// The danger is what the runners know of it: the shooter before a body, by kind and then by freshness; the field is built again only when it has
// moved far, and the building is time-sliced. "Far enough" grows with every shot of the danger that a runner hears. The runners' skills run that
// way (FleeSkill) and stand where it ends; nobody crouches.
//
// The crowd is no situation and is not saved: it is gathered every frame from the NPCs that panic (StepAll), on the main thread only, between
// the NPCs' updates, so the runners read the steps freely while they run (StepFor).

#include "../Spatial/FleeField.h"

#include <glm.h>

#include <map>
#include <string>
#include <vector>

class CombatCoordinator;
struct NpcPanicTuning;
struct NpcRecord;

class PanicCrowd
{
public:

	// ── The registry (main thread only) ─────────────────────────────────────────────────────────────────────────────

	// Once a frame, after the messages: every NPC that can act, is panicking and knows of a danger is a runner of the crowd of that danger's
	// subject; the runners a crowd no longer has are out of it, a crowd with no runners is gone, and every crowd steps.
	static void StepAll(double now, float dt);

	// What the crowd's flee field says of this NPC (null when it runs in no crowd): the runners read it between the updates.
	static const FleeStep* StepFor(const std::string& npcId);

	// The crowd this NPC runs in, null when it runs in none.
	static const PanicCrowd* CrowdOf(const std::string& npcId);

	// The crowd of this danger, null when nobody runs from it.
	static const PanicCrowd* Find(const std::string& dangerSubject);

	static const std::map<std::string, PanicCrowd>& Crowds() { return crowds; }

	// No crowd survives a level change or a load: the crowds are not saved.
	static void Clear();

	// ── One crowd ───────────────────────────────────────────────────────────────────────────────────────────────────

	void Step(CombatCoordinator& director, double now, float dt);

	std::string Describe(double now) const;

	const std::string& DangerSubject() const { return dangerSubject; }

	int Runners() const { return static_cast<int>(steps.size()); }

	const FleeField& Field() const { return field; }

	// What the last Step cost in milliseconds (the field work and the runners): the debug line and the budget test.
	double LastStepMs() const { return stepMs; }

private:

	FleeField field;
	bool begun = false;
	double resolvedAt = -1.0e9;
	double stepMs = 0.0;

	// How far is far enough: it starts at the tuning's `farStart` and grows with every shot of the danger heard after the field was begun (it never
	// shrinks in a panic); `shotHandled` is the time of the last shot counted.
	float farEnough = 0.0f;
	double shotHandled = -1.0e9;
	std::string dangerSubject;

	// The runners: the NPC and the flee step the field gave it this frame.
	std::map<std::string, FleeStep> steps;

	// One of the crowd that is running: the step the field gave it, and where it is now.
	struct Runner
	{
		std::string npcId;
		FleeStep* step;
		glm::vec3 position;
	};

	static std::map<std::string, PanicCrowd> crowds;

	// The steps of Step, in order.
	void GatherTheRunners(CombatCoordinator& director, double now, std::vector<Runner>& runners, const NpcRecord*& freshest);
	glm::vec3 WhereTheDangerIs(CombatCoordinator& director, const NpcRecord* freshest, const std::string& subject, const std::vector<Runner>& runners);
	void PushTheDangerFartherOut(CombatCoordinator& director, const std::string& subject, bool first, const std::vector<Runner>& runners);
	void ResolveTheCrowdLoad(double now, const std::vector<Runner>& runners);
	void PushTheRunnersApart(const NpcPanicTuning& tuning, const NpcRecord* freshest, const std::vector<Runner>& runners);
};
