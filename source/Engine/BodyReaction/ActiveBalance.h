#pragma once

// A body that keeps itself on its feet (BODY_REACTION_DESIGN.md, 5.8). While it runs every body part is simulated. The
// centre of mass moves like an inverted pendulum over the feet: inside them it can be steered back, outside them the
// body tips and a foot has to be put where it is going. It falls when the steps no longer catch up.

#include <array>
#include <unordered_map>
#include <vector>

#include "../SkeletalMesh.hpp"
#include "BodyReactionTypes.h"
#include "ShotReaction.h"

class ActiveBalance
{
public:
	enum class Result : uint8_t { Balancing, Recovered, Falling };

	// The rig and tuning are the owner's and must outlive this.
	ActiveBalance(SkeletalMesh* mesh, const BodyReactionRig& rig, const BodyReactionTuning& tuning) : mesh(mesh), rig(rig), tuning(tuning) {}

	void LoadAssets(const std::unordered_map<hashed_string, glm::mat4>& restModel);   // model space rest pose

	// Every part turns simulated and is thrown with `velocity`. False: a part it cannot stand without is missing.
	bool Begin(std::vector<ReactionPart>& parts, const glm::vec3& velocity);
	void Throw(const std::vector<ReactionPart>& parts, const glm::vec3& velocity);   // m/s, the upper parts more than the hips
	void KickFoot(int foot, const glm::vec3& impulse);                           // a hit on a leg knocks its foot loose
	void HurtLeg(int foot, float amount, float limp);                            // 0..1: it gives way, is weak for a moment, and limps for `limp` s
	float Limps() const { return std::max(LegHurt(0), LegHurt(1)); }             // 0..1, how badly the worse leg is hurt
	bool Steady() const { return calmTime > 0.12f; }                             // caught itself, whatever still hurts

	// `pose`: the animation, taken as the posture to hold; replaced by the simulated body.
	// `walk`: the velocity the owner itself still wants to go with. `strength` 0..1.
	// An arm that holds a wound (`shot`) does not balance.
	Result Update(float dt, std::vector<ReactionPart>& parts, AnimationPose& pose, const glm::vec3& walk, float strength, ShotReaction& shot);

	// The animation stands on its legs: it can be simulated without falling at once. Somebody who sits cannot.
	bool CanStand(const AnimationPose& pose);
	bool crouched = false;                                     // owner, every frame: the hips are meant to be low

	bool Active() const { return active; }
	void End(const std::vector<ReactionPart>& parts);
	// It is off its feet and steps to catch itself: more than being shaken where it stands or walks.
	bool Staggers() const { return staggers; }
	bool pushed = false;                                                         // owner: what it fights is a push, not bullets
	bool holdsOut = false;                                                       // owner: a few bullets, which do not bring it down
	bool Caught() const { return caughtTime > tuning.shotCaught; }               // back over its feet, however it stands

	glm::vec3 Pace() const { return pace; }                    // of its own walk, as far as it has got to it
	glm::vec3 Velocity() const { return velocity; }            // flat, of the body above the legs
	glm::vec3 OwnerVelocity() const { return ownerVelocity; }  // what brings the owner's capsule along under the body
	glm::quat WeaponDisturbance() const { return weaponDisturbance; }
	int TakeSteps();                                           // landed since the last call
	float GroundHeight() const { return groundY; }              // world, under the feet
	bool FootPlanted(int foot) const { return active && feet[foot].planted; }
	glm::vec3 FootPosition(int foot) const { return feet[foot].position; }
	const char* GaveUp() const { return gaveUp; }              // why it fell, for the owner's tools and tests
	bool Recovering() const { return active && blendingOut; }

private:
	struct Foot
	{
		bool planted = true;
		glm::vec3 position = glm::vec3(0.0f);   // world, of the foot bone
		glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 velocity = glm::vec3(0.0f);
		glm::vec3 rolled = glm::vec3(0.0f);     // the same with the heel (or an edge) off the ground: what is drawn and held
		glm::quat rolledRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

		// The step it is in.
		glm::vec3 from = glm::vec3(0.0f), to = glm::vec3(0.0f);
		glm::quat fromRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		float time = 0.0f, duration = 0.0f;
		float lift = 0.0f;
		bool light = false;                     // only puts the foot back in place: it goes on carrying its share
		float standing = 1.0f;                  // s since it came down

		float hurt = 0.0f;                      // 0..1, the leg above it, as the last hit left it
		float sinceHurt = 1000.0f;              // s
		float limp = 0.0f;                      // s it is limped on after that
	};

	struct Ground
	{
		bool found = false;
		float y = 0.0f;
	};

	Ground GroundUnder(const glm::vec3& position) const;
	glm::vec3 StanceSpot(int foot) const;                      // where the animation would have this foot now
	glm::quat FlatFoot(int foot) const;
	float StepLimit() const;
	float LegHurt(int foot) const;                             // 0..1, now: how much it limps
	float LegWeak(int foot) const;                             // 0..1, now: how little it carries, much shorter
	float Carries(int foot) const;
	glm::vec3 LandingSpot(int foot, float timeLeft) const;
	void StartStep(int foot, const glm::vec3& to, float duration, bool light = false);
	void ChooseStep(float strength);
	void MoveFeet(float dt);
	// `leaning`: where it puts its weight. Otherwise everything it could stand on if it had to.
	void SupportPoints(std::vector<glm::vec2>& points, int only = -1, bool leaning = false) const;
	void HoldUp(float dt, const std::vector<ReactionPart>& parts, const glm::vec3& walk, float strength);
	void RollFeet();                                           // a leg that is too short lifts its foot over the edge of the sole
	void HoldFeet(float dt);
	void ReachOut(float dt, AnimationPose& pose, const ShotReaction& shot);
	void HoldInPlace(const std::vector<ReactionPart>& parts, const AnimationPose& pose, ShotReaction& shot);
	void DriveMuscles(const std::vector<ReactionPart>& parts, const AnimationPose& pose, float strength);
	float Tension(const std::vector<ReactionPart>& parts, const hashed_string& bone) const;   // 0..1, its strength after a hit
	void ReadPose(const std::vector<ReactionPart>& parts, AnimationPose& pose);

	SkeletalMesh* mesh;
	const BodyReactionRig& rig;
	const BodyReactionTuning& tuning;

	// Rest pose.
	float restPelvisHeight = 1.0f;
	float legLength = 0.9f;
	float footHeight = 0.1f;                                   // the foot bone over the sole
	glm::quat restFoot[2];                                     // model space, flat on the ground

	bool active = false;
	std::array<Foot, 2> feet;
	int lastStep = -1;
	int landed = 0;
	float sinceLanding = 0.0f;
	float clearance = 0.0f;                                    // the mesh stands this far over the ground

	// This frame.
	Body* pelvis = nullptr;
	Body* chest = nullptr;
	std::unordered_map<hashed_string, glm::mat4> model;        // of the animated pose
	glm::quat meshRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	glm::vec3 forward = glm::vec3(0.0f), right = glm::vec3(0.0f);   // the way the mesh faces
	float upperMass = 0.0f;
	glm::vec3 centre = glm::vec3(0.0f);                        // of the body above the legs
	glm::vec3 velocity = glm::vec3(0.0f);
	glm::vec3 capture = glm::vec3(0.0f);                       // the spot to stand on to come to rest
	glm::vec3 pace = glm::vec3(0.0f);                          // m/s, the walk the owner wants, as fast as the body can change to it
	bool begun = false;                                        // since the last frame
	float going = 0.0f;                                        // 0..1, it moves like that walk and not like something thrown
	float trouble = 0.0f;                                      // m, like `outside`, but a walk as such is none
	bool walksOn = false;                                      // back at the pace the owner wants to walk with
	float outside = 0.0f;                                      // m the capture point lies outside the feet
	float pendulum = 3.2f;                                     // 1/s
	float groundY = 0.0f;
	bool noGround = false;
	bool staggers = false;
	float caughtTime = 0.0f;
	const char* gaveUp = "";

	float alarm = 0.0f;                                        // 0..1, how much the arms fight for balance
	float windmill = 0.0f;                                     // rad
	float calmTime = 0.0f;
	bool blendingOut = false;
	float blend = 1.0f;
	glm::vec3 ownerVelocity = glm::vec3(0.0f);
	glm::quat weaponDisturbance = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	AnimationPose legPose, heldPose;
	std::unordered_map<hashed_string, glm::mat4> legModel, heldModel;   // the posture reached from the body as it is
	std::unordered_map<hashed_string, glm::quat> rotations;
};
