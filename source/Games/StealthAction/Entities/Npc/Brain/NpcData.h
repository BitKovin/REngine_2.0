#pragma once

// Data the NPC brain plays by (NPC_AI_DESIGN.md §19): perception and awareness tuning
// (GameData/ai/perception.json) and one profile per role (GameData/ai/roles/<role>.json).
// Every number has a default here, so a missing file or a missing key changes nothing but the data.

#include <Helpers/JsonHelper.hpp>
#include <Helpers/StringHelper.h> // the global `json` alias

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <vector>

class Observer;

namespace NpcData
{
	// Reads every tuning file and every role profile once (level load), so no file is read lazily during play.
	void LoadAll();
}

// How loud a kind of sound is and what it means to a listener. Names are the keys of "sounds" in perception.json.
struct NpcSoundTuning
{
	float radius = 10.0f;            // metres at which it is just heard (EmitSound loudness)
	std::string concern = "curious"; // "curious": adds awareness, may be investigated; "alarm": something is wrong, go there
	float suspicion = 0.5f;          // how much awareness it adds per unit of loudness (design 6.2: loudness x 0.5 x this)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcSoundTuning, radius, concern, suspicion)
};

struct NpcVisionTuning
{
	float focusRange = 25.0f;
	float focusHalfAngle = 30.0f;
	float focusWideRange = 5.0f;
	float focusWideHalfAngle = 60.0f;
	float peripheralRange = 8.0f;
	float peripheralHalfAngle = 100.0f;
	float peripheralFactor = 0.35f;
	float nearRange = 1.5f;
	float nearFactor = 0.6f;
	float hysteresis = 0.1f;
	float closeDistance = 6.0f;
	float farFactor = 0.2f;
	float darkFactor = 0.6f;
	float litLevel = 0.5f;

	// How far off the uniform of an authority is made out (15.1): the notice multiplier of an NPC whose faction is an authority is at least
	// this (a person in plain clothes is noticed at its own, smaller, multiplier).
	float uniformMultiplier = 1.0f;

	// An NPC with a weapon out is made out from at least this much of the sight range (an armed man is not in plain clothes).
	float armedMultiplier = 1.0f;

	// An NPC in a panic (running, screaming) is made out from at least this much of the sight range: the others catch it from far off (25.15).
	float panicMultiplier = 1.0f;

	// Range multiplier per alert level (Calm, Wary, Alarmed, Combat): the focus range is 25 m calm and 40 m in combat.
	std::array<float, 4> rangeScale = { 1.0f, 1.0f, 1.2f, 1.6f };

	// Gives an observer these eyes (the vision profile of every NPC class) and turns the profile on.
	// The owner sets VisionProfile::rangeScale from its state each frame.
	void ApplyTo(Observer& observer) const;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcVisionTuning, focusRange, focusHalfAngle, focusWideRange, focusWideHalfAngle,
		peripheralRange, peripheralHalfAngle, peripheralFactor, nearRange, nearFactor, hysteresis, closeDistance, farFactor,
		darkFactor, litLevel, uniformMultiplier, armedMultiplier, panicMultiplier, rangeScale)
};

struct NpcMeterTuning
{
	float fillRate = 0.48f;    // per second at strength 1, motion 1, state 1, acuity 1, suspicion 1
	float notice = 0.3f;       // glance, "Hm?"
	float suspect = 0.5f;      // yellow full ("I saw something"): investigate; red is what is above it, up to identify
	float identify = 1.0f;     // red full: it saw the target, react to what it is
	float hold = 1.5f;         // seconds a meter stays after the last stimulus
	float decay = 0.2f;        // per second afterwards
	float decayAlerted = 0.1f; // per second while Alarmed or in Combat
	float soundFill = 0.5f;    // a sound adds loudness x this x the sound's suspicion

	// Per kind of motion of the subject.
	float motionStill = 0.7f;
	float motionWalk = 1.0f;
	float motionRun = 1.6f;
	float motionCrouchWalk = 0.6f;
	float motionCrouchStill = 0.4f;

	// Per alert level (Calm, Wary, Alarmed, Combat).
	std::array<float, 4> stateMul = { 1.0f, 1.5f, 2.0f, 6.0f };

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMeterTuning, fillRate, notice, suspect, identify, hold, decay, decayAlerted, soundFill,
		motionStill, motionWalk, motionRun, motionCrouchWalk, motionCrouchStill, stateMul)
};

// The awareness markers of the HUD (NPC_AI_DESIGN.md 18.1).
struct NpcHudTuning
{
	float fadeTime = 0.6f; // seconds a marker takes to fade out once its meter stops rising

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcHudTuning, fadeTime)
};

struct NpcAlertTuning
{
	float combatToAlarmed = 8.0f; // seconds without a fresh sighting of a hostile
	float wearyToCalm = 60.0f;    // Wary -> Calm after this long without a new concern
	float eventLifetime = 60.0f;  // an event record (a noise) is forgotten after this long
	float leadMaxAge = 90.0f;     // a lead older than this is not followed
	float targetLostAfter = 0.5f; // a hostile that is not sensed for this long is lost (the chase starts)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcAlertTuning, combatToAlarmed, wearyToCalm, eventLifetime, leadMaxAge, targetLostAfter)
};

struct NpcFearTuning
{
	float heavyDamage = 0.2f;   // damage of at least heavyDamageThreshold
	float heavyDamageThreshold = 20.0f;
	float safetyDecay = 0.05f;  // per second
	float safeAfter = 6.0f;     // fear fades once no hostile has been in sight for this long

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFearTuning, heavyDamage, heavyDamageThreshold, safetyDecay, safeAfter)
};

// What frightens one role and by how much (6.5, 14.1): the profile's `fear` block. The defaults are the guard's; the civilian's
// numbers are the fixed fear rules. Fear is one meter 0..1; where it stands is the morale (NpcMoraleTuning).
struct NpcFearRules
{
	float alarmSound = 0.1f;        // an alarm sound (gunfire, a blast, a scream) heard within `alarmRange`
	float alarmRange = 20.0f;       // metres
	float body = 0.15f;             // a body found
	float bodyDrained = 0.3f;       // ... one that was fed upon
	float weaponDrawn = 0.0f;       // a stranger with a weapon drawn comes into view: this once...
	float weaponDrawnRate = 0.0f;   // ...and this much per second while it stays in view
	float aimed = 0.0f;             // a gun aimed at it: its fear is at least this at once
	float aimedDistance = 10.0f;    // metres, and the cone of the player's aim in degrees
	float aimedCone = 15.0f;
	float violence = 0.0f;          // violence seen: its fear is at least this, and the culprit is known
	float scream = 0.0f;            // a scream within earshot: this much beside the screamer, less with every metre
	float trespass = 0.0f;          // a stranger where strangers do not belong (a guest's unease; staff speak to them instead)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFearRules, alarmSound, alarmRange, body, bodyDrained, weaponDrawn, weaponDrawnRate,
		aimed, aimedDistance, aimedCone, violence, scream, trespass)
};

// Bodies as things to be found (13.1).
struct NpcBodiesTuning
{
	float noticeMultiplier = 1.0f;   // how easy a body is to notice (the target of a living NPC counts as 3.3 times as far)
	float fillMotion = 1.0f;         // stands in for the motion factor of the meter: a body does not move
	float suspicion = 1.0f;          // a body is what it is at once (6.3)
	float darkLevel = 0.25f;         // light at the body below this is dark...
	float darkSeenDistance = 4.0f;   // ...and a body in the dark is seen from this close only
	float wakeTime = 45.0f;          // an unconscious NPC stands up on its own after this long

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcBodiesTuning, noticeMultiplier, fillMotion, suspicion, darkLevel, darkSeenDistance, wakeTime)
};

// Doors and items that change while nobody is looking (13.3).
struct NpcObjectsTuning
{
	float settleTime = 6.0f;         // a new state counts once it has held this long (a door an NPC just walked through does not)
	float changedLifetime = 30.0f;   // the event of a changed object stays this long

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcObjectsTuning, settleTime, changedLifetime)
};

// A squadmate that was around and is not any more (13.3, after Splinter Cell Blacklist).
struct NpcMissingTuning
{
	float earshot = 15.0f;           // a squadmate this near counts as in earshot
	float companyTime = 10.0f;       // seconds in earshot before its silence means anything
	float silentTime = 5.0f;         // seconds without a sign of it
	float areaRadius = 12.0f;        // the NPC must still be this near to where it last sensed the squadmate
	float cooldown = 60.0f;          // per squadmate
	float vipSilentTime = 10.0f;     // a VIP its bodyguard has lost sight of for this long is missing (14.3)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMissingTuning, earshot, companyTime, silentTime, areaRadius, cooldown, vipSilentTime)
};

// What makes a legitimate identity look odd, and how fast an observer who knows the person (or has heard of vampires) notices (16.3).
// The signals add up to `cap`.
struct NpcIdentityTuning
{
	float run = 0.2f;                // running where nothing is wrong
	float crouch = 0.3f;
	float climb = 0.4f;
	float weapon = 0.5f;             // a weapon drawn where that is not in character
	float unanswered = 0.3f;         // walking past an acquaintance's greeting without stopping
	float cap = 0.8f;
	float acquaintance = 2.0f;       // odd behaviour is noticed this many times as fast by somebody who knows the person...
	float rumoured = 1.5f;           // ...and this many times as fast by a faction that has heard rumours of vampires
	float greetRadius = 5.0f;        // an acquaintance greets from this near
	float greetTime = 2.5f;          // and waits this long for the person to stop
	float greetPause = 30.0f;        // it greets the same person at most this often
	float copyMemory = 120.0f;       // a face the player was seen wearing is remembered this long: the real person seen meanwhile gives it away

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcIdentityTuning, run, crouch, climb, weapon, unanswered, cap, acquaintance, rumoured,
		greetRadius, greetTime, greetPause, copyMemory)
};

// What the player's powers do to those who see them (16.5, 16.6).
struct NpcPowerTuning
{
	float fearIgnorant = 0.2f;       // a power witnessed: fear of somebody who does not know what it was...
	float fearLore = 0.05f;          // ...and of somebody who does
	int rumourAfter = 2;             // powers that reached a faction before it has heard the rumours
	float mesmerize = 10.0f;         // a mesmerized NPC stands staring this long, unless it is hurt
	float convulse = 0.5f;           // a host convulses this long when the player enters it
	float disoriented = 4.0f;        // and stands there this long after the player leaves it
	float scentLife = 20.0f;         // what a body leaves on the ground can be followed by a nose for this long (5.3)...
	float scentStep = 0.5f;          // ...laid this often

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcPowerTuning, fearIgnorant, fearLore, rumourAfter, mesmerize, convulse, disoriented, scentLife, scentStep)
};

// GameData/ai/perception.json
struct NpcPerceptionTuning
{
	NpcVisionTuning vision;
	NpcMeterTuning meter;
	NpcHudTuning hud;
	NpcAlertTuning alert;
	NpcFearTuning fear;
	NpcBodiesTuning bodies;
	NpcObjectsTuning objects;
	NpcMissingTuning missing;
	NpcIdentityTuning identity;
	NpcPowerTuning powers;
	std::map<std::string, NpcSoundTuning> sounds;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcPerceptionTuning, vision, meter, hud, alert, fear, bodies, objects, missing, identity, powers, sounds)

	// Loads the file once (later calls do nothing); defaults when it is missing.
	static void Load();
	static const NpcPerceptionTuning& Get();

	const NpcSoundTuning& SoundFor(const std::string& name) const;
};

struct NpcInvestigateTuning
{
	float reactionTime = 0.3f;   // seconds from the glance to the first step
	float postMin = 2.0f;        // the spot to look from is this far from the point...
	float postMax = 4.0f;        // ...to this far, with a view of it
	float lookAroundTime = 3.0f;
	float lookAroundYaw = 70.0f; // degrees each side of the point the head sweeps
	float giveUpAfter = 30.0f;   // seconds before a lead is dropped
	float arriveRadius = 1.2f;
	float speed = 2.2f;          // pace of a curious investigation
	float retargetDistance = 2.5f; // news of the same subject this far from the point being checked re-plans the approach
	float backupExtraDistance = 3.0f; // the backup covers from this much farther than the investigator looks from
	float lookReach = 5.0f;      // on arrival the investigator looks round for where the target could have gone, within this reach of the point

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcInvestigateTuning, reactionTime, postMin, postMax, lookAroundTime, lookAroundYaw,
		giveUpAfter, arriveRadius, speed, retargetDistance, backupExtraDistance, lookReach)
};

// How one NPC moves and looks while it chases and searches (NPC_AI_DESIGN.md 11.3 to 11.5, 12).
struct NpcPursuitTuning
{
	float chaseSpeed = 4.5f;     // running to where the chase flood points
	float chaseLookTime = 2.0f;  // the look-around on arrival without contact
	float searchSpeed = 3.4f;    // the brisk gait of a search: between the walk and the run, to a claimed cell, a post or the original spot
	float searchLookPeriod = 4.5f; // the look-around at a stop of the search (split between `lookDirections`)
	float arriveRadius = 1.5f;

	// The look-around at a stop (12): the head goes through `lookDirections` directions that are open and not searched yet, never a wall.
	int lookDirections = 3;
	float lookMinOpen = 3.0f;    // a direction with less clear ground than this is a wall: never looked at
	float lookRange = 15.0f;     // the unsearched cells of the search map count within this reach
	std::array<float, 2> glanceInterval = { 3.0f, 6.0f };  // a searcher on the move glances to a side that is open this often...
	float glanceOpen = 4.0f;     // ...when it has this much clear ground beside it (a doorway, a room entrance)
	float glanceTime = 1.5f;

	// How calmly a searcher looks: the head turns at `searchHeadSpeed` (degrees per second) for the look-around and the side glances, and a
	// look past the head's reach at a stop turns the body at `searchTurnRate` (degrees per second). A person it is making out is faced at the
	// body's own rates.
	float searchHeadSpeed = 90.0f;
	float searchTurnRate = 90.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcPursuitTuning, chaseSpeed, chaseLookTime, searchSpeed, searchLookPeriod, arriveRadius,
		lookDirections, lookMinOpen, lookRange, glanceInterval, glanceOpen, glanceTime, searchHeadSpeed, searchTurnRate)
};

// Going to the help of a friend whose gunfire was heard (17.7): the post it takes is near the shots, with a view of the place.
struct NpcSupportTuning
{
	float postMin = 4.0f;            // the post is this far from where the shots came from...
	float postMax = 9.0f;            // ...to this far
	float retargetDistance = 3.0f;   // shots from this much farther than the place the post was chosen for plan another post
	float arriveRadius = 0.8f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcSupportTuning, postMin, postMax, retargetDistance, arriveRadius)
};

// GameData/ai/situations.json: how NPCs tell each other and how a group plans around one subject (NPC_AI_DESIGN.md 7, 10, 11).

// One kind of message: how far it carries and how long it takes to get there.
struct NpcMessageKindTuning
{
	float radius = 15.0f;  // metres (shout: walls count like they do for sounds; report and radio: straight distance)
	float delay = 0.0f;    // seconds from speaking to being heard: the sender must still be able to act when it ends

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMessageKindTuning, radius, delay)
};

struct NpcMessageTuning
{
	NpcMessageKindTuning shout{ 15.0f, 0.4f };
	NpcMessageKindTuning report{ 2.5f, 2.0f };
	NpcMessageKindTuning radio{ 100.0f, 1.0f };
	float toldCertainty = 0.8f;   // a record told on keeps this part of the teller's certainty
	float shoutCooldown = 6.0f;   // an NPC shouts about the same subject at most this often
	float reportCooldown = 20.0f; // an NPC tells the same squadmate what it knows at most this often
	NpcMessageKindTuning alarm{ 60.0f, 0.0f }; // the area of an alarm point without a radius of its own; the bell is heard at once

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMessageTuning, shout, report, radio, toldCertainty, shoutCooldown, reportCooldown, alarm)
};

struct NpcInvestigateRolesTuning
{
	int investigators = 1;
	int backupsWhenWary = 1; // extra NPCs that cover the investigator when somebody in the situation is Wary or worse

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcInvestigateRolesTuning, investigators, backupsWhenWary)
};

// The chase flood (11.3).
struct NpcChaseTuning
{
	float heat = 20.0f;             // heat at the last known cell
	float heatFalloff = 0.97f;      // heat kept per step away from it
	int maxHeatedPerStep = 25;      // more cells than this heating in one step: an open room, the flood stops
	int maxSteps = 30;
	int stepsPerFrame = 10;         // the flood runs over three frames
	float barrierDot = -0.3f;       // neighbours whose direction to the last velocity is below this are behind it
	float minVelocity = 0.5f;       // m/s: below this there is no behind
	float chaseWindow = 4.0f;       // a hostile last seen longer ago than this is searched for, not chased
	int maxReruns = 3;              // new evidence re-runs the flood this many times in one chase
	float rerunDistance = 3.0f;     // ... when it is this far from where the flood started
	float maxTime = 40.0f;          // a chase that has not ended after this long turns into the search

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcChaseTuning, heat, heatFalloff, maxHeatedPerStep, maxSteps, stepsPerFrame, barrierDot,
		minVelocity, chaseWindow, maxReruns, rerunDistance, maxTime)
};

// The search map (11.4) and what the searchers do with it.
struct NpcSearchTuning
{
	int maxCells = 3000;
	float spreadSpeed = 1.9f;        // m/s the probability moves outward: the walk speed of the hidden one
	float spreadInterval = 0.25f;    // seconds between spreading steps
	float uncertaintyRadius = 6.0f;  // metres the first probability is spread over when the certainty is 0
	int raysPerFrame = 64;
	float clearHeight = 1.0f;        // metres above the floor a cell is looked at
	float visibleHold = 2.0f;        // a cell stays seen this long after the last ray reached it
	float endMass = 0.05f;           // the search is over below this part of the probability it began with
	float timeout = 90.0f;           // ... or after this long
	float claimInterval = 1.0f;      // seconds between claims being checked
	float claimSpacing = 5.0f;       // searchers claim cells at least this far apart
	float claimDwell = 2.4f;         // a searcher that has stood at its claim this long has looked there (the time of its look-around)
	int maxWatchers = 2;
	int chokeWidth = 3;              // a doorway or a narrow passage is a way through that is no more than this many cells across
	float watchRadius = 8.0f;        // a choke is worth watching for the probability within this reach of it
	float watchSpacing = 6.0f;
	float frontierInterval = 0.5f;   // seconds between gaze points being chosen
	float gazeRange = 25.0f;
	float saveRelative = 0.01f;      // a saved search map keeps the cells above this part of its peak

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcSearchTuning, maxCells, spreadSpeed, spreadInterval, uncertaintyRadius, raysPerFrame,
		clearHeight, visibleHold, endMass, timeout, claimInterval, claimSpacing, claimDwell, maxWatchers, chokeWidth, watchRadius, watchSpacing, frontierInterval,
		gazeRange, saveRelative)
};

// A search round a body (13.1): the killer is more likely close to a fresh kill.
struct NpcBodySearchTuning
{
	float freshAge = 20.0f;        // a kill younger than this is fresh: the map is spread over the whole `radiusFresh`
	float oldAge = 120.0f;         // one older than this gets `radiusOld`; in between the radius shrinks evenly
	float radiusFresh = 12.0f;
	float radiusOld = 5.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcBodySearchTuning, freshAge, oldAge, radiusFresh, radiusOld)
};

// What an event leaves in the area it happened in (6.4): the lowest alert level its NPCs go back to. `level` holds for
// `duration` seconds (negative: for the rest of the level), then `then` does.
struct NpcFloorRule
{
	std::string level = "calm";
	float duration = -1.0f;
	std::string then = "calm";

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFloorRule, level, duration, then)
};

struct NpcFloorsTuning
{
	float radius = 30.0f;          // the circle round the event, when no named zone gives the area (an area_zone with a name)
	NpcFloorRule noise;            // minor scares leave nothing: noise, curiosity, a trespass warning
	NpcFloorRule bodyFound{ "wary", -1.0f, "wary" };
	NpcFloorRule fight{ "wary", -1.0f, "wary" };
	NpcFloorRule power{ "wary", -1.0f, "wary" };
	NpcFloorRule alarm{ "alarmed", 180.0f, "wary" };

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFloorsTuning, radius, noise, bodyFound, fight, power, alarm)
};

// Alarm points (17.11): who runs, how long ringing takes, how well the area is told where the intruder is.
struct NpcAlarmTuning
{
	float ringTime = 2.0f;         // seconds at the alarm point before it rings
	float arriveRadius = 1.2f;     // how near to the point the runner has to be
	float maxRunDistance = 60.0f;  // a guard farther from the point than this does not run for it
	float roughRadius = 10.0f;     // the area is told a position this far off at most...
	float roughMinFraction = 0.5f; // ...and at least this part of that
	float roughCertainty = 0.4f;   // what the area makes of it (the search is spread wider the lower it is)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcAlarmTuning, ringTime, arriveRadius, maxRunDistance, roughRadius, roughMinFraction, roughCertainty)
};

// How the ground round a place is reached (the ways into its sight): the lanes a flank goes through (17.7). Built from the
// navmesh round a position the squad believes the target is at.
struct ApproachTuning
{
	float radius = 35.0f;             // metres of navmesh round the place
	float maxVisibleCost = 30.0f;     // nodes further by path are not traced
	float bodyHeight = 1.4f;          // above the navmesh: what the target would see of an NPC
	float laneAngleDegrees = 25.0f;   // crossings this close in direction are one lane
	float laneMergeDistance = 3.0f;   // ... or this close to each other
	int minHiddenNodes = 3;           // a sliver of shadow behind a crate is not a way in
	float stackBehind = 2.0f;         // metres behind the entry the stack spot sits at most
	double rebuildInterval = 1.5;
	float rebuildMoveDistance = 3.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ApproachTuning, radius, maxVisibleCost, bodyHeight, laneAngleDegrees, laneMergeDistance,
		minHiddenNodes, stackBehind, rebuildInterval, rebuildMoveDistance)
};

// The Combat situation (17.4 to 17.7): the roles of a fight against one target and how they are given out. Counts are per
// target (each player is fought separately); the faction traits and the difficulty decide who gets the optional ones.
struct NpcCombatTuning
{
	int accurateShooters = 2;           // AccurateShot tokens: only these aim to hit, the rest shoot near misses
	float tokenStealAfter = 1.0f;       // a holder that has had no view of the target (and is not busy) this long loses its token
	float joinWindow = 3.0f;            // a hostile seen (or told of as seen) this long ago is fought, not searched for
	float hiddenAfter = 1.5f;           // nobody saw the target for this long: it is hiding (a duck in cover is not that)
	float releaseAfter = 3.0f;          // nobody saw it for this long: whoever has no job in the fight goes to the chase
	float liveTime = 14.0f;             // ... and after this the fight is over for good, the search goes on
	float damagePerSecond = 12.0f;      // the most all the shooters together may do to one player in a second
	float postInterval = 1.0f;          // seconds before a post is looked at again
	int postsPerFrame = 2;              // posts planned a frame (the rays are spread out)
	float postSpacing = 2.5f;           // posts of two NPCs are at least this far apart

	int flankers = 1;
	int flankMinMembers = 3;            // a flank needs this many in the fight
	float flankOrganisation = 0.4f;    // and a faction that is at least this organised
	float flankMinAngle = 50.0f;        // a flank lane is at least this far (degrees round the target) from the one the squad fights through
	float flankAfter = 2.0f;            // seconds of fighting before somebody is sent round (a target in plain view is not flanked at once)
	float flankCooldown = 12.0f;
	float flankMaxTime = 25.0f;
	float flankArrive = 1.5f;

	int approachers = 1;
	int approachMinMembers = 4;
	float approachAggression = 0.4f;    // factions at least this aggressive push one of theirs forward
	float approachAfter = 5.0f;
	std::array<float, 2> approachBand = { 5.0f, 9.0f };

	int meleeAttackers = 1;             // MeleeAttack tokens (17.8); the difficulty adds more
	float attackGap = 1.2f;             // seconds between attack starts across the squad
	float officerDownTime = 10.0f;      // after the officer dies the squad fights as individuals this long (17.10)
	float unreachableHeight = 2.5f;     // a target this far above the floor grid, or with no path to it, cannot be reached
	float unreachableAfter = 2.0f;      // ...for this long: it is on a roof, not jumping
	float reachInterval = 1.0f;         // seconds between looks at whether it can be reached
	float throwMaxTime = 15.0f;         // a throw that has not happened by now is given up

	// Losing sight of the target (17.7): the NPC that saw it keeps its place for `knowWindow` seconds, then it is the last known place,
	// unconfirmed for `unconfirmedTime` (a sight or a sound of it confirms it again); then it is lost.
	float knowWindow = 1.5f;
	float unconfirmedTime = 5.0f;
	int regainers = 1;                  // members that move to a post with a view of the last known place
	std::array<float, 2> regainBand = { 3.0f, 12.0f };
	std::array<float, 2> checkBand = { 0.8f, 1.3f };         // the band from the place that the post of a checker after a line to a target in view is in
	float checkAfter = 1.5f;            // the place was not confirmed for this long: a member goes to it itself
	float checkMoveDistance = 5.0f;     // a sound or a message puts it this much from where it was seen: it moved, a member goes at once
	float checkLook = 1.0f;             // the checker looks at the place this long before it says it is empty
	float checkMaxTime = 20.0f;         // a check that has not ended by now is given up
	float checkBlockedWindow = 12.0f;   // a second blocked shot within this long (after another post) sends the shooter round the cover to a post with a line
	float checkStandoffAfter = 20.0f;   // a target in view for this long that has not gone down (the shots do not land): the nearest shooter goes round to a post with a line to it
	float npcFightMinTime = 15.0f;      // a fight against an NPC target (no status) lets its members go only once it is this old, so a duel that loses sight on the way in stays a duel

	float pairOrganisation = 0.5f;      // factions at least this organised cover each other's backs (17.6)
	float pairRadius = 6.0f;

	// What an open post is worth to an NPC that has to have cover (0) and one that does not (1): by aggression.
	std::array<float, 2> openPost = { 0.0f, 0.9f };

	ApproachTuning approach;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcCombatTuning, accurateShooters, tokenStealAfter, joinWindow, hiddenAfter, releaseAfter,
		liveTime, damagePerSecond, postInterval, postsPerFrame, postSpacing, flankers, flankMinMembers, flankOrganisation, flankMinAngle,
		flankAfter, flankCooldown, flankMaxTime, flankArrive, approachers, approachMinMembers, approachAggression, approachAfter,
		approachBand, meleeAttackers, attackGap, officerDownTime, unreachableHeight, unreachableAfter, reachInterval, throwMaxTime, knowWindow, unconfirmedTime,
		regainers, regainBand, checkBand, checkAfter, checkMoveDistance, checkLook, checkMaxTime, checkBlockedWindow, checkStandoffAfter, npcFightMinTime, pairOrganisation, pairRadius, openPost, approach)
};

// The Escort situation (14.3): a VIP's bodyguards and what they do when there is a threat.
struct NpcEscortTuning
{
	float slotMin = 1.5f;              // a bodyguard stands this far from the VIP... (alternating inner and outer slots)
	float slotMax = 3.0f;              // ...to this far
	float slotSpread = 70.0f;          // degrees between neighbouring slots, behind the VIP
	float slotKeep = 1.5f;             // a slot is planned again when the VIP has moved this far from where it was planned
	float closeUp = 5.0f;              // a bodyguard farther than this from its slot runs
	float sweepYaw = 35.0f;            // degrees each side of the outward direction that the gaze sweeps
	float sweepPeriod = 4.0f;          // seconds for one sweep
	float checkPeriod = 3.0f;          // a bodyguard looks round at its VIP this often...
	float checkTime = 0.7f;            // ...for this long (so it notices a VIP that is not there, or lies dead)
	float vipMemory = 120.0f;          // a VIP seen this long ago is still the one to cover
	float threatAge = 10.0f;           // a danger known for longer than this is no threat any more...
	float threatDistance = 30.0f;      // ...and one that is farther from the VIP than this is not near
	float avoidRadius = 4.0f;          // the way to the safe room passes the threat no nearer than this
	float clearAfter = 30.0f;          // seconds without a threat before the evacuation is over
	float arriveRadius = 1.5f;
	float rearDistance = 2.5f;         // the rear stands this far from the VIP, toward the threat

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcEscortTuning, slotMin, slotMax, slotSpread, slotKeep, closeUp, sweepYaw, sweepPeriod, checkPeriod, checkTime,
		vipMemory, threatAge, threatDistance, avoidRadius, clearAfter, arriveRadius, rearDistance)
};

// The Panic situation (14.1, 25.22): the flight of the civilians of one danger is shared, so they do not all run to the same place.
struct NpcPanicTuning
{
	// One flee field per Panic situation: a safety map over the NavGrid that every fleeing civilian of it follows downhill. Every cell starts at
	// -`fleeWeight` x its walking distance from the danger (counted up to `farEnough`, which starts at `farStart` and grows by `farPerShot` with every
	// shot of the danger), plus `exposedPenalty` in its line of sight and up to `nearPenalty` near it; a step then costs at most 0.9 x `fleeWeight`.
	float rebuildDistance = 4.0f;      // the field is built again when the danger has moved this far from where it was built against
	float maxRadius = 90.0f;           // the field covers the cells within this path distance of the danger (and "far enough" never goes beyond it)
	float blockRadius = 3.5f;          // no way leads through the cells this near the danger
	float nearRadius = 12.0f;          // within this of the danger every cell is worse, the nearer the more (up to `nearPenalty`)
	float fleeWeight = 2.0f;           // what a metre of distance from the danger is worth (up to `farEnough`)
	float exposedPenalty = 25.0f;      // a cell in the danger's line of sight is this much worse
	float exposedStep = 1.5f;          // and a step onto one costs this many times the walk (held below `fleeWeight`)
	float exposedRouteCost = 6.0f;     // the route field (14.1.2): a metre in the danger's sight costs this many times a hidden one (no clamp)
	float nearRouteCost = 3.0f;        // and within `nearRadius` of the danger up to this much more a metre, the nearer the more
	float nearPenalty = 30.0f;
	float farStart = 35.0f;            // metres of walking from the danger that are far enough, at the first shot...
	float farPerShot = 10.0f;          // ...and this many more with every shot of the danger that is heard after
	float trappedBelow = 20.0f;        // arrived this near to the danger: it could not get away (it keeps out of sight and still)
	int chokeLinks = 3;                // a cell with this many links or fewer is a doorway or a narrow passage...
	float congestion = 1.2f;           // ...and each civilian on the way to one makes it cost this many times more (a crowd takes another way)
	float congestionLookAhead = 8.0f;  // cells of its way ahead that count as taken by a civilian
	float loadKeep = 0.5f;             // the load of the last solve that stays in the next (the crowd does not swing between two ways)
	float resolveInterval = 0.5f;      // seconds between solves with the crowd's load
	int raysPerFrame = 300;            // line-of-sight rays a frame, in all
	int cellsPerFrame = 2500;          // cells of the flood a frame, in all
	float separationRadius = 1.1f;     // fleeing civilians closer than this push each other apart
	float separationWeight = 1.0f;
	float stuckTime = 1.5f;            // a civilian that has made less than `stuckSpeed` for this long breaks out where it stands
	float stuckSpeed = 0.4f;
	float breakOutStep = 8.0f;         // a civilian that stands in the danger's sight (or with it near) runs this far straight away from it...
	float breakOutTime = 3.0f;         // ...for at most this long, then follows the field again
	float startleTime = 0.8f;          // with no field yet it stands and turns to the danger for this long before it runs

	// The glance back at the danger while it runs (the head only): a person in a hurry looks back briefly, now and then.
	float glanceTime = 0.7f;                    // how long the head stays on the danger
	std::array<float, 2> glanceInterval = { 3.0f, 6.0f };  // ...and how often it looks back

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcPanicTuning, rebuildDistance, maxRadius, blockRadius, nearRadius, fleeWeight, exposedPenalty,
		exposedStep, exposedRouteCost, nearRouteCost, nearPenalty, farStart, farPerShot, trappedBelow, chokeLinks, congestion, congestionLookAhead, loadKeep, resolveInterval, raysPerFrame,
		cellsPerFrame, separationRadius, separationWeight, stuckTime, stuckSpeed, breakOutStep, breakOutTime, startleTime, glanceTime, glanceInterval)
};

// The status a player has with the NPCs that fight him (4.1, 10): Combat (held for `combatHold` after the target is lost), then Hunting,
// then Rest. The numbers are seconds unless said otherwise.
struct NpcStatusTuning
{
	float combatHold = 15.0f;         // Combat: the fight stays Combat this long after the target is lost, then Hunting (a sign of him ends the count)
	float huntTime = 60.0f;           // Hunting: this long without a sign of the target, then Rest
	float huntBias = 4.0f;            // the search leans toward the target by at most this (a part of a cell's worth, 0 = no lean)...
	float huntBiasRange = 20.0f;      // ...fading to nothing this far (metres) beyond `huntNoCloserThan`...
	float huntNoCloserThan = 8.0f;    // ...and nobody is sent to a cell this near (metres) to where the target really is
	float huntRadius = 30.0f;         // a hunt looks over what the target could have walked to, at most this far (metres) from the last news
	float huntDrift = 20.0f;          // each time the hunt looks over a wider map its centre moves toward where the target really is by at most this (metres)
	float huntWalkScale = 40.0f;      // a hunting searcher weighs a walk of this length (metres) as halving the worth of a place
	float huntClaimSpacing = 10.0f;   // hunting searchers claim places at least this far (metres) apart
	float huntStuckTime = 2.5f;       // a hunting searcher that has come no nearer its claim for this long gives the claim up (it cannot get there)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcStatusTuning, combatHold, huntTime, huntBias, huntBiasRange, huntNoCloserThan, huntRadius, huntDrift, huntWalkScale, huntClaimSpacing, huntStuckTime)
};

// What a fight tells the ones round it (7, 10.1, 25.20): an NPC that has been in Combat with a target for more than `combatAfter` seconds
// passes the target to the friendly fighters within `radius` of it that it has a line of sight to, `interval` seconds apart.
struct NpcShareTuning
{
	float radius = 15.0f;       // metres between the two NPCs (eye to eye)
	float combatAfter = 1.0f;   // seconds in Combat with the target before it is shared (a meter that is still rising shares nothing)
	float interval = 0.5f;      // seconds between two shares of one NPC

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcShareTuning, radius, combatAfter, interval)
};

struct NpcSituationTuning
{
	NpcMessageTuning messages;
	NpcInvestigateRolesTuning investigate;
	NpcChaseTuning chase;
	NpcSearchTuning search;
	NpcBodySearchTuning bodySearch;
	NpcFloorsTuning floors;
	NpcAlarmTuning alarm;
	NpcCombatTuning combat;
	NpcEscortTuning escort;
	NpcPanicTuning panic;
	NpcStatusTuning status;
	NpcShareTuning share;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcSituationTuning, messages, investigate, chase, search, bodySearch, floors, alarm, combat, escort, panic, status, share)

	// Loads the file once (later calls do nothing); defaults when it is missing.
	static void Load();
	static const NpcSituationTuning& Get();

#ifndef DISTRIBUTION
	// The AI tests only: the loaded values to change for one scenario that is laid out against fixed numbers (it puts them back after).
	static NpcSituationTuning& ForTests();
#endif
};

// What a task point does when something else wants the NPC's body (GameData/ai/tasks.json, NPC_AI_DESIGN.md 25.12). A skill that takes
// over lets the task finish what it must first (a seated NPC stands up), unless it is urgent: then the task is cut at once.
struct NpcTaskTuning
{
	std::vector<std::string> urgentSkills = { "avoid_hazard", "flee", "surrender", "afraid" };  // always cut at once
	std::vector<std::string> closeSkills = { "fight", "melee" };                               // cut at once when the threat is close
	float closeDistance = 8.0f;      // metres: a threat this close to the NPC is combat at close range
	float underFireWindow = 4.0f;    // seconds after a hit or a near miss in which every takeover is urgent
	float queueDistance = 2.0f;      // an NPC that waits for its turn at an exclusive point stands this far from it, facing it
	float queueRadius = 0.6f;
	float queueTimeout = 20.0f;      // seconds of waiting before it gives the point up and goes on to the point's `target`
	float partnerLookTime = 1.5f;    // a chat partner whose partner is gone looks toward where it stood for this long, then moves on

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcTaskTuning, urgentSkills, closeSkills, closeDistance, underFireWindow, queueDistance, queueRadius,
		queueTimeout, partnerLookTime)

	// Loads the file once (later calls do nothing); defaults when it is missing.
	static void Load();
	static const NpcTaskTuning& Get();
};

// How a guard looks after a body (13.1).
struct NpcTendTuning
{
	float deadTime = 2.0f;         // crouched at a dead or drained body, reading what killed it
	float unconsciousTime = 3.0f;  // crouched at an unconscious one, waking it
	float speed = 2.4f;            // pace of the walk to it
	float arriveRadius = 1.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcTendTuning, deadTime, unconsciousTime, speed, arriveRadius)
};

// How the body turns (§9.2).
struct NpcBodyTuning
{
	float headYawLimit = 70.0f;    // degrees the head turns from the body; beyond that the body turns
	float headPitchLimit = 45.0f;
	float headSpeed = 420.0f;      // degrees per second
	float turnRateStand = 240.0f;  // body turn, standing
	float turnRateWalk = 120.0f;   // body turn, walking
	float turnRateRun = 240.0f;    // body turn, running (it must keep up with the way it runs)
	float runPace = 3.0f;          // m/s: from this pace on the legs run, and the body faces where it goes (§9.2)
	float slideOutTime = 0.5f;     // seconds after a dodge or a blow that its momentum runs out (nothing is asked of the facing then)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcBodyTuning, headYawLimit, headPitchLimit, headSpeed, turnRateStand, turnRateWalk, turnRateRun, runPace, slideOutTime)
};

// What a bullet and a magazine are like (shared by every shooter).
struct NpcGunTuning
{
	int magazineSize = 8;
	float reloadTime = 1.5f;           // seconds with the weapon lowered
	float idleRefillDelay = 4.0f;      // seconds out of a fight before the magazine refills silently
	float missMin = 0.4f;              // metres a missed shot lands off the aim point
	float missMax = 1.2f;
	float hitSpread = 0.1f;            // metres of scatter on a hitting shot
	float bulletDamage = 5.0f;
	float bulletSpeed = 50.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcGunTuning, magazineSize, reloadTime, idleRefillDelay, missMin, missMax, hitSpread,
		bulletDamage, bulletSpeed)
};

// A grenade thrower (17.7): the NPC lobs the game's dynamite at a spot the target hides on or cannot be reached on. The lit
// fuse and the bark are the tell; the blast is the projectile's own (DynamiteProjectile).
struct NpcThrowTuning
{
	bool enabled = false;
	float minRange = 8.0f;             // it throws from this far to...
	float maxRange = 20.0f;            // ...this far
	float speed = 14.0f;               // launch speed of the lob
	float windup = 1.0f;               // seconds between the bark (fuse lit) and the throw
	float fuse = 3.0f;                 // seconds the stick burns once it leaves the hand
	float handHeight = 0.5f;           // above the body centre
	float lobRadius = 0.1f;            // the stick's size: a lob must clear the world by this much
	int stock = 2;                     // sticks it carries
	float allyMargin = 2.0f;           // no throw when an ally would be this close to the blast
	float selfMargin = 3.0f;           // nor when the blast reaches this close to the thrower (on top of the blast radius)
	float blastRadius = 4.0f;          // what the thrower assumes of the blast (the dynamite's own radius)
	float campAfter = 4.0f;            // a target that has been hiding this long is flushed out
	float cooldown = 12.0f;            // one throw per this long for the squad (17.4)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcThrowTuning, enabled, minRange, maxRange, speed, windup, fuse, handHeight, lobRadius, stock, allyMargin,
		selfMargin, blastRadius, campAfter, cooldown)
};

// A sidestep out of the player's aim (17.9). Only a faction trained at least `minTraining` dodges.
struct NpcDodgeTuning
{
	bool enabled = true;
	float minTraining = 0.5f;
	float aimTime = 0.4f;              // the player has aimed at it this long
	float aimCone = 6.0f;              // degrees between the player's aim and the NPC
	float range = 15.0f;
	float cooldown = 4.0f;
	float tell = 0.25f;                // the crouch dip before the step
	float distance = 2.2f;             // metres sideways
	float speed = 7.0f;                // m/s of the step

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcDodgeTuning, enabled, minTraining, aimTime, aimCone, range, cooldown, tell, distance, speed)
};

// How a gunman fights (17.5, 17.7). Values written as two numbers run from a faction trait of 0 to one of 1 (the faction table:
// `training` for the aim, `aggression` for how long it stays out and how long its bursts are).
struct NpcFightTuning
{
	bool shoots = false;               // shoots when there is a fight (the guard does, the civilian does not)

	float minRange = 8.0f;             // the band it likes to shoot from
	float maxRange = 20.0f;
	float reactTime = 0.3f;            // from seeing the hostile to bringing the gun up
	float backOffDistance = 4.0f;      // the hostile closes in under this: the gunman gives ground
	float shoveDistance = 1.5f;        // ... and under this it kicks
	float backOffStep = 3.0f;          // metres of ground it makes at a time
	float backOffSpeed = 2.2f;
	float sprintDistance = 5.0f;       // a post farther than this is sprinted to, gun at the chest
	float postSpeed = 2.8f;            // pace nearer than that (below `maxFireSpeed`: it shoots on the way)
	float maxFireSpeed = 3.3f;         // faster than this it does not shoot
	float fireFacingAngle = 20.0f;     // degrees the body may face away from the aim point when a bullet or a throw leaves: it waits for the turn
	float arriveRadius = 0.8f;

	std::array<float, 2> exposedLimit = { 2.5f, 6.0f };   // seconds in the open at one post before it moves (by aggression)
	float flankedAngle = 70.0f;        // degrees the target may move round a cover before it is no cover
	float blindLimit = 3.0f;           // seconds without a view of a target the others see: it moves
	float reacquireAfter = 2.5f;       // out of its sight this long, the hostile is a new sighting: the aim-up tell comes again

	std::array<float, 2> aimUp = { 0.9f, 0.5f };          // the aim-up tell before the first shot (by training)
	float peekAimUp = 0.3f;            // coming up from cover again
	float shotInterval = 0.28f;
	std::array<int, 2> burstShots = { 2, 5 };             // shots in a burst (by aggression)
	std::array<float, 2> burstPause = { 1.6f, 0.7f };     // seconds between bursts (by aggression)
	std::array<float, 2> duckTime = { 3.0f, 5.0f };       // a crouch behind cover is held this long, a random time in the range (17.7): no shots from it
	std::array<float, 2> accuracy = { 0.4f, 0.85f };      // the chance of a hit for a token holder, standing target (by training)
	float walkingFactor = 0.8f;        // of the target: walking
	float runningFactor = 0.45f;       // sprinting or sliding
	float falloffNear = 10.0f;         // full accuracy up to here
	float falloffFar = 25.0f;
	float falloffMin = 0.6f;           // at `falloffFar` and beyond
	float offscreenAngle = 60.0f;      // outside this angle of the player's view a shot misses on purpose (17.5)
	float suppressInterval = 0.45f;    // a near miss at where the target was, while it hides
	float suppressMaxBlock = 2.5f;     // ... held back when the world stops it this far short of the place
	float blockedAfter = 1.5f;         // a gun with no line to the target (a wall at the muzzle, the eyes see over it) tells the fight so after this long: another post, then a walk up on it
	float lineRadius = 0.15f;          // the width of a gun line: a wall that a bullet of this width would catch is in the way
	float lineTolerance = 0.25f;       // ... unless it stops it this close to the target or less (cover at its feet)
	std::array<float, 2> glanceInterval = { 2.0f, 4.0f };  // a back-covering NPC looks behind its partner this often (17.6)
	float glanceTime = 0.9f;

	float shakenAccuracy = 0.7f;       // a shaken shooter (fear above the morale's shaken level) aims worse

	NpcGunTuning gun;
	NpcThrowTuning throwing;
	NpcDodgeTuning dodge;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFightTuning, shoots, minRange, maxRange, reactTime, backOffDistance, shoveDistance,
		backOffStep, backOffSpeed, sprintDistance, postSpeed, maxFireSpeed, fireFacingAngle, arriveRadius, exposedLimit, flankedAngle, blindLimit,
		reacquireAfter, aimUp, peekAimUp, shotInterval, burstShots, burstPause, duckTime, accuracy, walkingFactor, runningFactor,
		falloffNear, falloffFar, falloffMin, offscreenAngle, suppressInterval, suppressMaxBlock, blockedAfter, lineRadius, lineTolerance, glanceInterval, glanceTime,
		shakenAccuracy, gun, throwing, dodge)
};

// How a faction regards another, and how it regards a stranger (15.1).
enum class NpcRelation : int
{
	Friend,
	Neutral,
	Hostile
};

// What a faction is like (17.2, Division 2) and how it treats others (15.1): GameData/ai/factions.json.
struct NpcFactionTraits
{
	float aggression = 0.5f;     // closes distance, long bursts, stays in the open  <->  holds range, short bursts, relocates rarely
	float organisation = 0.5f;   // callouts, flanks, covering each other's backs  <->  ignores its allies
	float training = 0.5f;       // fast aim-up, good aim  <->  slow and poor
	float tech = 0.5f;           // rifles, explosives, gear (later)

	bool authority = false;      // its members wear its uniform and enforce its law: witnesses of friendly factions report to them (14.2)
	std::string strangers = "neutral"; // what a stranger is to it where no zone says (15.2): "hostile" or "neutral"
	bool knowsVampires = false;  // hunters and the church: a power witnessed is a vampire at once (16.6); the others have to hear rumours
	std::map<std::string, std::string> relations; // by faction id: "friend", "neutral", "hostile" (a faction is friend to itself)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFactionTraits, aggression, organisation, training, tech, authority, strangers, knowsVampires, relations)
};

// A player's standing with a faction (15.2): at or under `hostileAt` it is hostile to him on sight, at or over `friendlyAt` it is friendly;
// in between a stranger is what the faction's `strangers` says.
struct NpcStandingTuning
{
	float hostileAt = -50.0f;
	float friendlyAt = 50.0f;
	float limit = 100.0f;        // standing is kept within +-this

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcStandingTuning, hostileAt, friendlyAt, limit)
};

// How suspicious a stranger looks to an observer (6.3), by what the observer makes of it.
struct NpcSuspicionTuning
{
	float hostile = 1.0f;        // a known hostile, a stranger in a hostile zone, where strangers are hostile
	float restricted = 0.8f;     // a stranger in a restricted zone
	float brandish = 0.6f;       // a weapon drawn where that is not allowed

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcSuspicionTuning, hostile, restricted, brandish)
};

// What a crime costs a culprit with the faction that learns of it (15.4).
struct NpcCrimeTuning
{
	float reputation = 0.0f;     // the change of standing
	float cooldown = 30.0f;      // the same crime by the same culprit counts once in this many seconds for one faction

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcCrimeTuning, reputation, cooldown)
};

struct NpcFactionTable
{
	NpcFactionTraits fallback;
	NpcStandingTuning standing;
	NpcSuspicionTuning suspicion;
	std::map<std::string, NpcCrimeTuning> crimes;
	std::map<std::string, NpcFactionTraits> factions;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcFactionTable, fallback, standing, suspicion, crimes, factions)

	static void Load();
	static const NpcFactionTable& Get();

	// The traits of a faction (the fallback ones for a faction the file does not know).
	static const NpcFactionTraits& TraitsOf(const std::string& faction);

	// How `from` regards `to` by the table alone (the director's runtime changes are on top: NpcDirector::RelationOf).
	static NpcRelation RelationOf(const std::string& from, const std::string& to);

	// The crime of this name, or null for one the file does not know.
	static const NpcCrimeTuning* CrimeOf(const std::string& crime);
};

// How hard the level is (GameData/ai/difficulty.json): multipliers the brains apply where they have a number to scale.
struct NpcDifficultyLevel
{
	float aggression = 1.0f;     // bursts and pauses: the pause between bursts is divided by this
	float lethality = 1.0f;      // hit chances and the damage cap per second are multiplied by this
	int extraShooters = 0;       // accurate shooters on top of the situation's count
	int extraAttackers = 0;      // melee attackers on top of the situation's count

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcDifficultyLevel, aggression, lethality, extraShooters, extraAttackers)
};

struct NpcDifficulty
{
	std::string current = "normal";
	std::map<std::string, NpcDifficultyLevel> levels;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcDifficulty, current, levels)

	static void Load();

	// The level the game is set to.
	static const NpcDifficultyLevel& Get();
};

// One melee attack (17.8). Clip times are seconds of the clip: it plays at `windupScale` up to `commit` (a slow, readable
// wind-up), then at full speed. From `commit` the NPC no longer turns; the blade is live from `hit` - `activeHalf` to
// `hit` + `activeHalf`, sweeping an arc in front of it each frame.
struct NpcMeleeAttack
{
	std::string clip = "sword_attack_main";
	float windupScale = 0.5f;
	float commit = 0.45f;
	float hit = 0.634f;
	float activeHalf = 0.08f;
	float reach = 1.7f;                // metres from the NPC to the tip of the blade
	float arc = 100.0f;                // degrees the blade sweeps across the active window
	float radius = 0.35f;              // of the swept sphere
	float damage = 15.0f;
	float recovery = 0.75f;            // seconds after the blow, open to punishment
	float cooldown = 0.0f;             // seconds before the same NPC may use it again
	float knockback = 0.0f;            // m/s given to a player it hits (a kick)
	float lift = 0.0f;
	bool parryable = true;             // the kick can only be dodged
	bool breaksBlock = false;          // goes through a block (heavy, kick)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMeleeAttack, clip, windupScale, commit, hit, activeHalf, reach, arc, radius, damage,
		recovery, cooldown, knockback, lift, parryable, breaksBlock)
};

// How a blade fighter fights (17.8). Values written as two numbers run from a faction training of 0 to one of 1.
struct NpcMeleeTuning
{
	std::map<std::string, NpcMeleeAttack> attacks;   // "slash", "heavy", "kick"
	float drawSwordUnder = 0.0f;       // a gunman that draws a blade when the hostile is this close (0: never; the watchman 4 m)
	float sheatheOver = 6.0f;          // and puts it away again beyond this
	float ringMin = 2.5f;              // waiting attackers circle between these distances
	float ringMax = 3.5f;
	float attackRange = 1.6f;          // the token holder closes to this before it swings
	float startAngle = 25.0f;          // and starts when it faces the target within this many degrees
	float approachSpeed = 3.2f;
	float ringSpeed = 1.8f;
	float windupTurnRate = 180.0f;     // degrees per second while winding up; none after the commit
	float viewAngle = 70.0f;           // an attack never starts outside this angle of the player's view
	float blockAngle = 60.0f;          // a guarded NPC stops blows from within this angle of its front
	std::array<float, 2> guardTime = { 0.8f, 1.6f };      // seconds of standing guarded (by training)
	std::array<float, 2> guardPause = { 4.0f, 2.0f };     // seconds between guards
	int blocksToBreak = 3;             // a guard breaks after this many blocked hits...
	float heavyDamage = 25.0f;         // ...or one hit of this much damage
	float turtleTime = 1.5f;           // a target that has blocked this long is kicked
	std::array<float, 2> feintInterval = { 6.0f, 2.5f };  // trained NPCs step in and back now and then
	float feintStep = 0.9f;
	float feintTime = 0.6f;
	float feintMinTraining = 0.5f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMeleeTuning, attacks, drawSwordUnder, sheatheOver, ringMin, ringMax, attackRange,
		startAngle, approachSpeed, ringSpeed, windupTurnRate, viewAngle, blockAngle, guardTime, guardPause, blocksToBreak, heavyDamage,
		turtleTime, feintInterval, feintStep, feintTime, feintMinTraining)
};

// Pain (17.8): a hit does a reaction by its damage, and poise that runs out staggers. Poise comes back after a pause.
struct NpcPainTuning
{
	float flinchDamage = 3.0f;         // a hit of at least this much: a flinch (never cancels a committed swing)
	float falterDamage = 20.0f;        // cancels the current action
	float staggerDamage = 40.0f;       // stagger (feedable)
	float knockdownDamage = 60.0f;     // ragdoll
	float flinchTime = 0.25f;
	float falterTime = 0.6f;
	float staggerTime = 1.8f;
	float poise = 60.0f;               // damage it takes in a row before it staggers
	float regenDelay = 2.0f;           // seconds without a hit before poise comes back (all of it)

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcPainTuning, flinchDamage, falterDamage, staggerDamage, knockdownDamage, flinchTime,
		falterTime, staggerTime, poise, regenDelay)
};

// Morale (6.5, 17.10): at the break level it runs or surrenders; a fear that has fallen to the rally level steadies it again.
struct NpcMoraleTuning
{
	bool fearless = false;             // hunters, fanatics and supernatural enemies never break
	bool panics = false;               // a break is a panic (14.1): one scream, the flight shared with the others; it never crouches
	float uneasyAt = 0.3f;             // uneasy: it glances, steps away, mutters
	float shakenAt = 0.6f;
	float breakAt = 0.85f;
	float rallyAt = 0.5f;
	float officerRadius = 12.0f;       // an officer this near steadies it
	float officerCalm = 0.1f;          // fear per second taken off by that
	float outnumbered = 0.1f;          // fear per second added while more hostiles than friends are in view
	float officerKilled = 0.25f;       // when it finds its officer dead
	float fleeSearch = 25.0f;          // how far it looks for a place to run to (metres round it)
	float fleeMinDistance = 14.0f;     // a place to run to is at least this far from the hostile
	float aimedDistance = 4.0f;        // a hostile this close that aims at it makes it surrender
	float aimedCone = 15.0f;           // degrees of the player's aim
	float spareAfter = 5.0f;           // a surrendered NPC the hostile has left for this long flees
	float fleeSpeed = 5.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcMoraleTuning, fearless, panics, uneasyAt, shakenAt, breakAt, rallyAt, officerRadius, officerCalm,
		outnumbered, officerKilled, fleeSearch, fleeMinDistance, aimedDistance, aimedCone, spareAfter, fleeSpeed)
};

// Something that is about to blow up (a lit stick of dynamite): where to be when it does.
struct NpcHazardTuning
{
	float margin = 2.0f;               // it wants to be this far beyond the blast radius
	float reactTime = 0.2f;            // from seeing it to the first step
	float speed = 5.5f;
	float maxSearch = 16.0f;           // how far it looks for a place that is clear

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcHazardTuning, margin, reactTime, speed, maxSearch)
};

// How a witness (or a spared NPC) goes to tell a guard what it knows (14.2).
struct NpcWitnessTuning
{
	float guardMemory = 120.0f;        // a guard seen this long ago is still known of
	float arriveRadius = 1.8f;         // it stops this near the guard to talk (within the report's reach)

	// It never moves toward the danger to report (14.2): it goes to a guard once it is safe (this far from the danger, and out of its sight for
	// `safeSightTime`), when a guard stands within `guardComes` of it, or when a guard is within `routeReach` on the way it is running anyway
	// (not nearer the danger than it is, and the straight way to it keeps `routeAvoid` clear of the danger).
	float safeDistance = 12.0f;
	float safeSightTime = 3.0f;
	float guardComes = 6.0f;
	float routeReach = 15.0f;
	float routeAvoid = 6.0f;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcWitnessTuning, guardMemory, arriveRadius, safeDistance, safeSightTime, guardComes, routeReach, routeAvoid)
};

// How long a reaction takes and what it makes of what happened (14.1): the profile's `react` block. A reaction to an event (a shot, a blast, violence
// seen, a scream) comes `delayBase + delayPerMetre x distance + random(delaySpread)` seconds after it, and the NPC turns to the event first, so a room
// reacts as a wave. Then it is classified by the threat to this NPC (what it sees, how far it is). The defaults are for a role with no delay
// (a guard); the civilian's numbers are in roles/civilian.json.
struct NpcReactTuning
{
	float delayBase = 0.0f;
	float delayPerMetre = 0.0f;
	float delaySpread = 0.0f;
	float seenWindow = 2.0f;           // the source counts as seen when it was in view this recently
	float nearGunfire = 0.0f;          // a shot it only heard from this near is panic, not unease (0 = never)
	float blastReach = 0.0f;           // a blast this near, times the margin, is a flight; farther it only looks, scared (0 = never a flight)
	float blastMargin = 1.0f;
	float explosionRange = 60.0f;      // a blast heard from within this frightens
	float freezeTime = 0.0f;           // after a shot it did not see or a far blast: down on one knee, looking at it, this long
	float contagion = 0.0f;            // fear per second for each panicking person in view...
	float contagionMax = 0.0f;         // ...up to this (0 = it does not catch it)
	float herdMemory = 2.0f;           // a panicking person is followed for this long after it was last in view

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcReactTuning, delayBase, delayPerMetre, delaySpread, seenWindow, nearGunfire, blastReach, blastMargin,
		explosionRange, freezeTime, contagion, contagionMax, herdMemory)
};

// How an uneasy or scared NPC gives ground: it backs away from what it fears, facing it (14.1).
struct NpcAfraidTuning
{
	float step = 2.5f;                 // metres of ground it makes at a time
	float speed = 1.8f;
	float uneasyDistance = 6.0f;       // it stops backing away this far from what it fears when it is uneasy...
	float scaredDistance = 10.0f;      // ...and this far when it is scared

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcAfraidTuning, step, speed, uneasyDistance, scaredDistance)
};

// Speaking to a stranger who is not welcome (15.3): a trespasser, or somebody with a weapon drawn where that is not allowed. A guard
// warns, escorts and fights those who do not listen; staff (14.2) say it more mildly and report those who ignore them.
struct NpcConfrontTuning
{
	bool enabled = false;
	bool escalates = true;           // a guard fights the one who stays; staff report it
	float reactionTime = 0.4f;       // from the glance to the first step
	float speakDistance = 6.0f;      // it warns from this near, with a view
	float leaveTime = 5.0f;          // seconds the warned one has to put it right
	float finalWarnAt = 2.0f;        // the second warning comes with this much of that time left
	float followDistance = 3.0f;     // it stays this near the one it escorts (between him and the way out)
	float speed = 2.2f;
	float returnWindow = 30.0f;      // coming back within this long of a warning is a fight at once
	float giveUpAfter = 20.0f;       // it lost the one it was to warn and finds no trace of him

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcConfrontTuning, enabled, escalates, reactionTime, speakDistance, leaveTime, finalWarnAt,
		followDistance, speed, returnWindow, giveUpAfter)
};

// A scared civilian that has stopped being afraid goes back to its routine after a while, and keeps away from the trouble (14.2).
struct NpcCalmTuning
{
	float calmBelow = 0.2f;          // fear under this is calm
	float calmTime = 0.0f;           // seconds of calm before the routine goes on (0: it does not wait)
	float avoidRadius = 12.0f;       // the routine does not take it within this reach of where the trouble was...
	float avoidTime = 120.0f;        // ...for this long after it was afraid

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcCalmTuning, calmBelow, calmTime, avoidRadius, avoidTime)
};

// The value a pair of numbers gives at a trait of `t` (0 gives the first, 1 the second).
template <typename T>
inline T NpcByTrait(const std::array<T, 2>& range, float t)
{
	return static_cast<T>(static_cast<float>(range[0]) + (static_cast<float>(range[1]) - static_cast<float>(range[0])) * std::clamp(t, 0.0f, 1.0f));
}

// GameData/ai/roles/<id>.json
struct NpcProfile
{
	std::string id = "guard";
	std::string model = "GameData/models/npc/guard.glb";
	std::string faction = "citizen";                   // its faction (GameData/ai/factions.json); a map key `faction` overrides it
	std::string voice = "Guard1";                      // FMOD voice folder
	std::vector<std::string> skills = { "investigate", "routine" };

	float acuity = 1.0f;             // multiplies how fast awareness fills
	float walkSpeed = 1.9f;          // routine walking pace
	float runSpeed = 5.0f;
	float glanceTime = 1.0f;         // seconds the head stays on something that was noticed
	float eyeHeight = 0.7f;          // above the body centre
	float noticeMultiplier = 0.3f;   // how far off others notice this NPC (their sight range times this): a VIP is seen from afar
	bool armed = true;               // carries a gun: held when the NPC is wary or worse

	bool radio = false;              // can call its squad by radio (officers, hunters, organised factions: NPC_AI_DESIGN.md 7)
	bool reports = true;             // tells a squadmate it meets what it knows (NPC_AI_DESIGN.md 7)
	bool alarmRunner = false;        // runs to an alarm point when it has seen an intruder (NPC_AI_DESIGN.md 17.11)
	bool officer = false;            // its squad takes heart from it and loses it when it dies (6.5, 17.10)
	bool staff = false;              // works where it stands: speaks to trespassers, reports those who ignore it (14.2); a guest only fears and reports
	bool witness = false;            // what it saw of a crime or a body it tells an authority in person (14.2)
	bool vip = false;                // has bodyguards and a safe room (14.3)
	bool bodyguard = false;          // keeps the VIP of its squad covered (14.3)

	// The body: a capsule of this size, the animator of this kind ("human" or "dog"), and the senses beyond the eyes (5.3): the range in metres of
	// its smell (a dog's: it goes through disguises) and of its aura (a hunter's: it reveals what a vampire is under any disguise), 0 for none.
	float height = 1.8f;
	float radius = 0.45f;
	std::string animator = "human";
	float smell = 0.0f;
	float aura = 0.0f;

	// Hunter gear (16.6): the radius of the ward it carries (no possession, feeding or mesmerize inside it), and holy water on it (feeding or
	// possessing it fails).
	float ward = 0.0f;
	bool holyWater = false;

	// What is in character for this role (16.3): "weapon", "run", "crouch", "climb". A person doing something else looks odd; the map's
	// `inCharacter` of one NPC replaces this list.
	std::vector<std::string> character;

	NpcBodyTuning body;
	NpcInvestigateTuning investigate;
	NpcPursuitTuning pursuit;
	NpcSupportTuning support;
	NpcTendTuning tend;
	NpcFightTuning fight;
	NpcMeleeTuning melee;
	NpcPainTuning pain;
	NpcFearRules fear;
	NpcReactTuning react;
	NpcMoraleTuning morale;
	NpcHazardTuning hazard;
	NpcWitnessTuning report;
	NpcAfraidTuning afraid;
	NpcConfrontTuning confront;
	NpcCalmTuning calm;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcProfile, id, model, faction, voice, skills, acuity, walkSpeed,
		runSpeed, glanceTime, eyeHeight, noticeMultiplier, armed, radio, reports, alarmRunner, officer, staff, witness, vip, bodyguard, height, radius, animator,
		smell, aura, ward, holyWater, character, body, investigate,
		pursuit, support, tend, fight, melee, pain, fear, react, morale, hazard, report, afraid, confront, calm)

	// The profile of a role id, loaded on first use (a default profile when the file is missing).
	static const NpcProfile& Get(const std::string& id);
};

// GameData/ai/barks.json: what NPCs say and how the voices are kept from talking over each other (18.2).
struct NpcBarkTuning
{
	struct Bark
	{
		float priority = 10.0f;      // the most important of the barks asked for in a frame is the one that is said

		NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Bark, priority)
	};

	float situationSpacing = 2.0f;   // one bark per situation per this long
	float npcSpacing = 1.5f;         // and one per speaker
	float overlapRadius = 10.0f;     // nobody else starts talking this near to a voice...
	float overlapTime = 2.0f;        // ...that began less than this long ago
	int globalCap = 3;               // barks that may start within `globalWindow`
	float globalWindow = 1.0f;
	std::array<int, 2> tierUses = { 2, 6 }; // uses of a bark in a level: up to the first number the specific line (_t1), up to the second the generic (_t2), then _t3
	std::map<std::string, Bark> barks;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(NpcBarkTuning, situationSpacing, npcSpacing, overlapRadius, overlapTime, globalCap,
		globalWindow, tierUses, barks)

	static void Load();
	static const NpcBarkTuning& Get();

	// The FMOD event of a bark said by a voice: event:/Character/<Voice>/<bark>_t<tier>.
	static std::string EventFor(const std::string& voice, const std::string& bark, int tier);

	// 1..3 for the use-th time (counting from 0) a bark is said in a level.
	int TierForUse(int use) const;

	float PriorityOf(const std::string& bark) const;
};
