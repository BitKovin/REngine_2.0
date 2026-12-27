#pragma once

// The types of the body reaction layer (BODY_REACTION_DESIGN.md in this folder): the rig it works on, its tuning, and what
// it takes and reports.

#include <cstdint>
#include <string>

#include "../glm.h"
#include "../utility/hashed_string.hpp"

namespace BodyReaction
{
	// Debug lines of every reaction: the capture distance, the probes and the obstacle tops.
	inline bool DebugDraw = false;

	// How strong a reaction looks, for trying it out in game: the push of a bullet and how far the pain bends the body. How much
	// a body takes before it falls does not change with it.
	inline float Strength = 1.0f;
}

// The bones this module works with. Defaults are the UE4-style names of the StealthAction humans.
struct BodyReactionRig
{
	hashed_string root = "root";            // skeleton root
	hashed_string pelvis = "pelvis";
	hashed_string spineLower = "spine_01";
	hashed_string spineUpper = "spine_02";  // the chest body
	hashed_string neck = "neck_01";
	hashed_string head = "head";
	hashed_string upperArmL = "upperarm_l", lowerArmL = "lowerarm_l", handL = "hand_l";
	hashed_string upperArmR = "upperarm_r", lowerArmR = "lowerarm_r", handR = "hand_r";
	hashed_string thighL = "thigh_l", calfL = "calf_l", footL = "foot_l";
	hashed_string thighR = "thigh_r", calfR = "calf_r", footR = "foot_r";
	hashed_string weaponHand = "hand_r";    // the aim disturbance is read from this bone
	float bodyMass = 75.0f;                 // kg, used to turn impulses into disturbance
};

enum class BodyRegion : uint8_t { Pelvis, Spine, Head, ArmL, ArmR, LegL, LegR };

// Unknown bones count as the spine.
inline BodyRegion RegionOf(const BodyReactionRig& rig, const hashed_string& bone)
{
	if (bone == rig.pelvis) return BodyRegion::Pelvis;
	if (bone == rig.neck || bone == rig.head) return BodyRegion::Head;
	if (bone == rig.upperArmL || bone == rig.lowerArmL || bone == rig.handL) return BodyRegion::ArmL;
	if (bone == rig.upperArmR || bone == rig.lowerArmR || bone == rig.handR) return BodyRegion::ArmR;
	if (bone == rig.thighL || bone == rig.calfL || bone == rig.footL) return BodyRegion::LegL;
	if (bone == rig.thighR || bone == rig.calfR || bone == rig.footR) return BodyRegion::LegR;
	return BodyRegion::Spine;
}

struct BodyReactionTuning
{
	// --- A bullet: the whole body is simulated, and what it hits is thrown and goes loose ---
	float hitPartSpeed = 2.5f;           // m/s one bullet throws a part with at most; the rest pulls on what the part hangs on
	float hitStrengthMin = 0.3f;         // strength of the hit body right after the hit
	float hitStrengthNear = 0.5f;        // strength of its parents right after the hit
	float hitStrengthArch = 0.6f;        // strength of a trunk that is hit from behind: it tightens and arches
	float strengthHoldTime = 0.1f;       // s at the low strength
	float strengthRecoverTime = 0.45f;   // s from the low strength back to 1
	int poweredAncestorDepth = 2;        // hitbox parents of the hit body that go loose too
	float hitLooseDamping = 1.5f;        // 1/s, how fast a part without strength stops turning by itself
	float hitKneeGive = 0.06f;           // share of the hip height lost while a leg has no strength
	float hitMoveFraction = 0.85f;       // how much of the AI's own walk is kept while it only takes a bullet
	float handsHold = 0.75f;             // how well the hands stay where they are while the trunk is thrown about
	float headHold = 0.7f;               // and how well the head keeps the way it looks
	// Max motor torque in N*m at strength 1, per child bone of the joint (the hitbox bone).
	float torqueSpineLower = 400.0f, torqueSpineUpper = 350.0f, torqueNeck = 80.0f, torqueHead = 50.0f;
	float torqueUpperArm = 120.0f, torqueLowerArm = 70.0f, torqueHand = 20.0f;
	float torqueThigh = 400.0f, torqueCalf = 250.0f, torqueFoot = 80.0f;

	// --- Pain (ShotReaction) ---
	float painReferenceImpulse = 13.0f;  // N*s: a hit this strong hurts in full
	float painLeast = 0.45f;             // share of the posture the lightest hit asks for
	float painReachDelay = 0.2f;         // s until the free hand goes for the wound
	float painReachTime = 2.6f;          // s it stays there

	// --- What the push of a bullet does to a body that is not simulated: the trunk, an arm, somebody who sits (ShotReaction) ---
	float joltInertia = 2.5f, joltInertiaTwist = 1.0f; // kg*m2 of the trunk about the hips, bending and twisting: more moves less
	float joltSettle = 11.0f;            // 1/s: how quickly it is caught, it never swings over
	float joltMostTurning = 5.0f;        // rad/s, however many bullets
	float joltMostShifting = 0.5f;       // m/s of the hips
	float joltArmTurning = 4.0f;         // rad/s the arm that is hit drops with

	// --- Balance ---
	float hitDisturbanceScale = 1.0f;    // disturbance += horizontal(impulse) / bodyMass * this
	float swayThreshold = 0.12f;         // m of capture distance the body absorbs without a step
	float hitMostCapture = 0.07f;        // m a bullet on a body that stands counts for a push that follows; its own push is simulated
	float swayDamping = 6.0f;            // 1/s, how fast a small disturbance dies out
	float perStepStabilityCost = 0.06f;  // the legs tire with every step it needs
	int maxSteps = 7;
	float maxCapture = 1.8f;             // m: more than this and it falls at once
	float minStabilityToStand = 0.05f;
	float stabilityRegenDelay = 0.6f;    // s after the last hit
	float stabilityRegenRate = 0.5f;     // per s
	float hitStabilityCostLegs = 0.38f, hitStabilityCostPelvis = 0.25f, hitStabilityCostSpine = 0.15f;
	float hitStabilityCostHead = 0.15f, hitStabilityCostArms = 0.05f;
	float hitLeastStability = 0.55f;     // hits anywhere but the legs do not take the stability below this
	float shotAbsorbed = 0.6f;           // share of a bullet's push the trunk stands up to; an arm, a leg or the head is thrown in full
	float shotLoadFrom = 36.0f, shotLoadMost = 60.0f;   // N*s of bullets at once: from here on they shake the whole body, here it stands up to none
	float shotStagger = 0.14f;           // m the capture point has to leave the feet before a bullet makes it stagger; less is only a step
	float shotStaggerMost = 1.0f;        // s after the last bullet: longer it does not stagger from it
	float shotCaught = 0.15f;            // s over its feet again and that is over, whatever still hurts
	float shotLoadTime = 0.7f;           // s in which that is forgotten
	float hitStabilityReferenceImpulse = 14.5f; // N*s: a hit this strong costs the full amount, weaker ones less
	float keepMoveFraction = 0.3f;       // how much of the AI's own walk is kept while stumbling
	float walkShareRate = 2.0f;          // 1/s, how fast that share changes: a body on the move does not stop dead

	// --- Probes (while stumbling) ---
	float probeHeights[3] = { 0.25f, 0.6f, 1.0f }; // m above the feet
	float probeRadius = 0.12f;
	float arrivalFade = 3.0f;            // 1/s, how fast the speed it ran into something with is forgotten
	float contactDistance = 0.25f;       // m between the body and the obstacle's face: it has run into it
	float stepHeight = 0.35f;            // m: lower obstacles are ignored (the capsule climbs them)
	float tripMaxHeight = -1.0f;         // m; < 0: height of the calf bone (knee) in the bind pose
	float overMaxHeight = -1.0f;         // m; < 0: height of spineUpper in the bind pose (the middle of the spine)
	float tripMinSpeed = 0.7f, overMinSpeed = 0.6f; // m/s of disturbance needed
	float dropMinDepth = 0.5f;           // m: the floor behind the obstacle is at least this much lower = a drop
	float dropProbeDistance = 0.4f;      // m behind the obstacle's face where the drop is measured
	float wallBounce = 0.2f;             // share of the disturbance into a wall that bounces back
	float wallStabilityCost = 0.15f;

	// --- Fall kicks (set after the switch to ragdoll) ---
	float fallSpin = 1.5f;               // rad/s, top of the body tips along the fall direction

	// --- Going over an obstacle: the body turns about the edge it ran into ---
	float obstacleAhead = 1.2f;          // m: a body that falls with an obstacle this near goes over it when it gets there
	float toppleContact = 0.6f;          // m from the edge the trunk is when it starts to turn about it
	float toppleTurnPerSpeed = 1.6f, toppleTurnMin = 4.5f, toppleTurnMax = 6.5f; // rad/s about the edge, by the speed it arrives with
	float toppleSlideMin = 0.8f, toppleSlideMax = 2.0f; // m/s across the top
	float toppleGrip = 16.0f;            // 1/s, how quickly the near side of the body is brought onto the arc
	float toppleTime = 1.3f;             // s the help lasts at most
	float toppleMaxDepth = 1.0f;         // m: on anything deeper it ends up lying on top
	float toppleFriction = 0.05f;        // friction of the NPC's bodies meanwhile (restored after)

	// --- Aim ---
	float aimDisturbanceScale = 1.0f;
	float aimSteadiness = 0.85f;         // how well it keeps the gun on its target while it staggers

	float balancingCapture = 0.08f;      // m of capture distance from which the NPC counts as balancing
	bool crouchedFallsWhenBalancing = true; // a crouched NPC that starts balancing falls

	// --- Staying on its feet (ActiveBalance) ---
	// Steps.
	float stepTimeMin = 0.17f, stepTimeMax = 0.27f;   // s a foot is in the air, a short and a long step
	float stepStretch = 1.04f;           // of the leg's length: a foot left further behind than that steps at once
	float stepStretchBack = 1.12f;       // the same going backwards; sooner, the body sits down over the other foot
	float stepLift = 0.06f;              // m a foot is raised at least
	float strideMax = 0.7f;              // share of the leg length a foot is put away from the hips at the most
	float stepCatch = 0.8f;              // 1: a step stops the body dead, less: it needs the next ones
	float stepMargin = 0.03f;            // m the capture point may lie outside the feet before a foot moves
	float feetApart = 0.24f;             // m, sideways
	float stanceError = 0.1f;            // m off its place in the animation a foot may stand when all is over
	// Balance.
	float steer = 0.9f;                  // how eagerly the body is brought back over its feet
	float stayUpright = 2.0f;            // 1/s, help that slows the body down while a foot is on the ground
	float paceChange = 3.5f;             // m/s^2, how fast it starts, stops or turns round
	float runFrom = 2.4f;                // m/s, faster than this both feet leave the ground
	float keepPace = 2.5f;               // 1/s, how well a body that walks holds on to its pace
	float hipShare = 0.3f;               // share of the push from the ground that acts on the hips alone
	float pushOnHips = 0.55f;            // what a push gives the hips, the chest gets the rest
	// Legs and trunk.
	float legStiffness = 13.0f;          // 1/s, how fast the hips come back to their height
	float legForce = 2.4f;               // body weights the legs can carry
	float lowestHips = 0.8f;             // share of the standing hip height they go down to for a wide step
	float kneeBend = 0.05f, weakKneeBend = 0.11f;    // share of the hip height lost while fighting for balance, and with no strength
	float uprightStiffness = 13.0f;      // 1/s, how fast the hips straighten up
	float uprightTurn = 170.0f;          // rad/s^2 at the most
	float weakUpright = 0.4f;            // share of that left with no strength
	float bendPerSpeed = 0.14f;          // rad per m/s the trunk bends
	// A leg that is hurt. Short: it gives way and is weak (legGiveTime, legWeakTime). Long: it is limped on (legLimp...).
	float legHurtPerHit = 0.6f;          // 0..1, a shin or foot hit in full; hits add up
	float legHurtThigh = 0.75f;          // share of that
	float legHurtHip = 0.35f;            // share of that for a hit on the hip above it
	float legLimpThigh = 0.8f, legLimpCalf = 1.5f, legLimpFoot = 4.5f;   // s it is limped on, by where it was hit
	float legHurtFade = 1.0f;            // s in which the limp passes
	float legWeakTime = 0.5f;            // s until it carries again, after it gave way
	float legGiveTime = 0.22f;           // s right after the hit in which it carries nothing
	float legHurtCarry = 0.3f;           // share of the weight a leg that is badly hurt still carries
	float legHoldOut = 0.75f;            // share of the weight a leg finds the strength for all the same, until hits have added up
	float legHurtWalk = 0.4f;            // share of its pace somebody with a badly hurt leg still walks with
	float legHurtHeel = 0.55f;           // rad the heel of the hurt leg stays off the ground
	float legHurtSink = 0.045f;          // share of the hip height lost each time the hurt leg has to carry
	// Arms and muscles.
	float muscleTension = 0.5f;          // of the torques above, while it staggers
	float armReach = 0.85f, weaponArmReach = 0.35f;  // how far the arms leave the animation to balance
	// Giving up.
	float giveUpHeight = 0.62f;          // share of the standing hip height
	float crouchedStagger = 0.2f;        // m the capture point may lie outside the feet of a crouched body before it tips over
	float giveUpCrouched = 0.75f;        // the same for a crouched body, of the hip height it crouches with
	float giveUpTilt = 62.0f;            // degrees of the trunk
	float giveUpReach = 0.85f;           // hip heights the body may be away from the nearest foot
	float recoverBlend = 0.45f;          // s from the simulated body back to the animation

	// --- Getting up (GetUp): the body follows the animation with this much strength ---
	float getUpHoldTrunk = 14.0f, getUpHoldLimbs = 9.0f, getUpHoldEnds = 26.0f; // 1/s, how tightly the trunk, the limbs, hands and feet follow
	float getUpWeakHold = 0.25f;         // of that without any strength
	float getUpForce = 4.0f, getUpForceEnds = 12.0f; // times its own weight a part is moved with at most
	float getUpTurn = 120.0f;            // rad/s2 the trunk, hands and feet turn with at most
	float getUpTension = 0.6f;           // of the torques above, in the joints
	float getUpSoftness = 9.0f;          // Hz of their springs
	float getUpFirstStrength = 0.4f;     // it starts with that much strength
	float getUpGatherTime = 0.6f;        // s until it has all of it
	float getUpBehindFrom = 0.08f, getUpBehindMost = 0.3f; // m the trunk is off the animation: from here on that waits for it, here it stops
	float getUpStuckTime = 1.2f;         // s it hangs on something before the animation takes it over
	float getUpShockTime = 0.55f;        // s in which a hit is forgotten
	float getUpShockStrength = 0.15f;    // of its strength, right before a hit too many
	float getUpShockPace = 0.1f;         // of its pace then
	float getUpGivesOut = 34.0f;         // N*s of hits at once: it goes down again
	float getUpShockLegs = 1.4f;         // a hit in a leg or the hips counts as much more
	float getUpPushCounts = 0.2f;        // share of a push on the whole body that counts as a hit
	float getUpHandOver = 0.4f;          // s before the end the animation takes the body over again
	float getUpStartWithin = 0.6f;       // m between the body and the animation it can start from

	// --- Bracing for the ground (FallBrace) ---
	float braceHold = 0.35f;             // of the torques above, what is left of the posture when it starts to fall
	float braceGiveOutTime = 0.45f;      // s until that is gone
	float braceEffort = 0.6f;            // of the torques above, arms and head
	float braceReachTime = 0.12f;        // s until the arms reach out in full
	float braceHeadAngle = 0.7f;         // rad the head is turned away from the ground
	float braceLandHeight = 0.32f;       // m from the chest to the ground: it has landed
	float braceRelaxTime = 0.5f;         // s from there until everything is loose
};

// One hitbox of the mesh and how it is powered.
struct ReactionPart
{
	hashed_string bone;
	int parent = -1;              // the part of the parent hitbox
	float torque = 0.0f;          // N*m at strength 1
	float softness = 10.0f;       // Hz of its joint's spring while the body staggers
	bool leg = false;
	bool powered = false;
	float lowStrength = 1.0f;     // what it dropped to on the last hit
	float sinceHit = 1000.0f;     // s

	// A hit part goes loose and gets its strength back.
	float Strength(const BodyReactionTuning& tuning) const
	{
		const float t = glm::clamp((sinceHit - tuning.strengthHoldTime) / tuning.strengthRecoverTime, 0.0f, 1.0f);
		return lowStrength + (1.0f - lowStrength) * t * t * (3.0f - 2.0f * t);
	}
};

enum class BodyReactionState : uint8_t { Upright, Reacting, Stumbling, FallPending, Fallen };
enum class FallKind : uint8_t { BalanceLost, Trip, Over, Forced };

struct ReactionHit
{
	std::string bone;
	glm::vec3 point = glm::vec3(0.0f);     // world
	glm::vec3 impulse = glm::vec3(0.0f);   // world, N*s
};

struct FallRequest
{
	FallKind kind = FallKind::BalanceLost;
	glm::vec3 direction = glm::vec3(0.0f);     // horizontal, normalised
	float speed = 0.0f;                        // m/s (the disturbance)
	glm::vec3 obstaclePoint = glm::vec3(0.0f); // Over / Trip: on the face it runs into
	float obstacleTopY = 0.0f;                 // Over / Trip: world height of the obstacle's top
	float obstacleDepth = 0.0f;                // Over / Trip: m the top reaches across
	bool hasDrop = false;                      // Over: a drop behind the obstacle
	bool alreadyFalling = false;               // the simulated body is on its way down: it needs no kick
};

enum class BodyReactionEventType : uint8_t { StumbleStarted, StumbleEnded, FallRequested, WallImpact };

struct BodyReactionEvent
{
	BodyReactionEventType type = BodyReactionEventType::StumbleStarted;
	FallRequest fall;
};
