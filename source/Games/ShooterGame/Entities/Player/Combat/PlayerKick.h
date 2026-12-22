#pragma once

#include <glm/glm.hpp>

#include <Delay.hpp>
#include <EntityHandle.h>

class Entity;
class Player;
class SkeletalMesh;
class NpcHumanBase;

// The kick (COMBAT_REDESIGN_PLAN.md, sections 11 and 13). Owned by Player.
//
// A finisher: F only does something with a finishable enemy in reach (NpcHumanBase::IsFinishable, near death and staggering).
// The enemy is thrown as a ragdoll into the next one and always dies of it.
// - Tap: thrown where the player looks, with aim help. The player keeps moving; a small magnet only closes the last bit of
//   distance, so the foot reaches it.
// - Hold: time slows and the player moves around the enemy's chest with the mouse (first person, crouched, the place is
//   recomputed every frame from the live look, the enemy where it is and the live eye height). The enemy the body will hit
//   glows. Releasing F throws, at full strength at once.
// - A held kick aimed into a wall or down into the floor slams the enemy there and launches the PLAYER the opposite way.
// - Every throw rewards the player (Player::OnFinisherThrow).
//
// The kick is a camera-attached viewmodel like a weapon's, made of two models like a weapon and its arms: kick.glb
// (kickMesh, never drawn) only drives the animation, its pose is pasted into the player body model (kickModel, drawn). The
// held weapons are hidden while it shows and come back up after it, like a draw.
class PlayerKick
{
public:

	explicit PlayerKick(Player* owner) : owner(owner) {}

	// Player constructor: the kick viewmodel, hidden.
	void CreateMesh();
	// Player::LoadAssets.
	void LoadAssets();

	// Before the Launched update: Jump, Dash and Crouch end a launch's float.
	void UpdateBeforeMovement();
	// After the movement and the dash, so the magnet has the last word on the velocity.
	void Update();
	// Player::LateUpdate, after the late mouse turn: the player's place while aiming (PlaceOnTarget) and the camera built
	// from it, then the viewmodel on the camera.
	void UpdateCamera();

	// Stops a kick at once: game speed and camera back to normal, viewmodel hidden (death, mantle, ladder, load,
	// level end, weapon suppression). The Launched state is not touched here.
	void Cancel();

	// A held kick places the player itself: nothing else may move it.
	bool OwnsMovement() const { return phase == Phase::Pause; }

	bool IsKicking() const { return phase != Phase::Idle; }
	// The held weapons (and the bare arms) are hidden while the kick viewmodel is up (the whole kick, the pause too).
	bool HidesWeapons() const { return phase != Phase::Idle; }
	// 0..1 eased: how far the held weapons are lowered. 1 while hidden, then back to 0 over KickWeaponRaiseTime.
	float WeaponLower() const;

	// The off-hand sawed-off's rule of "one pushes the other": a push of `npc` along `direction` is blocked when it is a
	// heavy that resists launching, or world geometry is within KickBlockedDistance behind it. `pusher` (the player) and the
	// npc are ignored by the check.
	static bool IsPushBlocked(const NpcHumanBase* npc, const glm::vec3& direction, const Entity* pusher);
	// Where those pushes are aimed and checked from: the chest of an enemy that stands or flies.
	static glm::vec3 ChestOf(const NpcHumanBase* npc);

private:

	enum class Phase
	{
		Idle,
		WindUp,    // kick_in draws back; ends as a tap or a hold
		Strike,    // tap: kick_out plays, the throw fires on its strike frame
		Pause,     // hold: slow motion, the player orbits the enemy, the direction is chosen
		Recover,   // kick_out plays out; the enemy is thrown
	};

	bool CanKick() const;
	// The finishable enemy nearest the crosshair within `range`.
	NpcHumanBase* FindTarget(float range) const;
	// The enemy being kicked, null once it can no longer be finished.
	NpcHumanBase* ResolveTarget();
	// The enemy `npc` would be thrown at: the one nearest `direction` within `degrees`, with nothing in between.
	NpcHumanBase* FindThrowTarget(const NpcHumanBase* npc, const glm::vec3& direction, float degrees);
	// The point of the body nearest the aim from `eye` along `forward`.
	static glm::vec3 NearestBodyPoint(const NpcHumanBase* npc, const glm::vec3& eye, const glm::vec3& forward);
	// The chest, or the same height above the middle of an enemy that lies on the ground.
	static glm::vec3 Chest(const NpcHumanBase* npc);
	// Where a look throws it: level instead of downward, except for a held kick aimed steeply down.
	glm::vec3 ThrowDirection(const NpcHumanBase* npc, const glm::vec3& look, bool aimed) const;
	// World geometry within KickBlockedDistance behind it along `direction`.
	bool IsWayBlocked(const NpcHumanBase* npc, const glm::vec3& direction) const;

	void Start(NpcHumanBase* npc);
	void UpdateWindUp(float dt);
	// The magnet of a tap: adds just the speed toward the enemy that is missing to reach it. EndPull takes it away again.
	void PullToTarget(NpcHumanBase* npc, float dt);
	void EndPull();
	void UpdateStrike(float dt);
	void EnterPause(NpcHumanBase* npc);
	void UpdatePause();
	// kick_in at 0..1 of its length (scrubbed, so slow motion, hit-stop and frame rate never change the pose).
	void SetWindUp(float progress);
	// Every frame of the pause, in UpdateCamera (after the late mouse turn): the player's eye goes from where it started
	// (kept relative to the enemy's chest) to the live orbit point over KickApproachTime, then stays on it; the body is put
	// under it and the camera is rebuilt from that placement in the same frame.
	void PlaceOnTarget(NpcHumanBase* npc);
	// The live orbit point (the eye) for this look: KickOrbitDistance from the chest against the look, never under the
	// enemy's center.
	glm::vec3 OrbitEye(const NpcHumanBase* npc, const glm::vec3& direction) const;
	// The controller center for an eye there: the feet never under the enemy's feet nor in the floor.
	glm::vec3 CenterForEye(const NpcHumanBase* npc, const glm::vec3& eye);
	// The center raised, if needed, so the feet are not inside the floor under it (searched from the eye height down).
	glm::vec3 KeepAboveFloor(glm::vec3 center, float eyeHeight) const;
	// Eye relative to the controller center: the formula of Player::UpdateBody, the one place it is written for the orbit.
	glm::vec3 EyeOffset();
	// Marks the enemy the throw will hit (it glows).
	void ShowAim(NpcHumanBase* npc, const glm::vec3& look);
	// aimed: a held kick.
	void Fire(NpcHumanBase* npc, const glm::vec3& look, bool aimed);
	// Hit-stop and camera thump.
	void ImpactFeedback();
	void Miss();
	void UpdateRecover(float dt);
	void Finish();
	// The pause lets the player pass through the enemies; this gives the collision back.
	void EndMagnet();
	// The pause plants the player crouched: ForceCrouch starts it (remembering if the player already was), KeepCrouched holds
	// it every frame, RestoreCrouch stands the player up again unless they were crouched before.
	void ForceCrouch();
	void KeepCrouched();
	void RestoreCrouch();
	// Crouch() rebuilds the body, which drops the pass-through-characters state: this keeps it.
	void CrouchKeepingMagnet();

	void HoldPlayer();
	void SuppressGravity();
	void ReleaseGravity();
	void EndPauseTime(bool blendOut);

	Player* owner = nullptr;
	SkeletalMesh* kickMesh = nullptr;    // kick.glb: only its animation is used, it is never drawn
	SkeletalMesh* kickModel = nullptr;   // the player body model (same mesh and textures as the body), shown as the viewmodel

	Phase phase = Phase::Idle;
	float phaseTime = 0.0f;

	EntityHandle target;            // the enemy may die or be removed during the kick

	// The magnet of a tap.
	bool pulled = false;            // it added speed
	glm::vec3 pullDirection = glm::vec3(0.0f);
	float speedBeforePull = 0.0f;   // toward the enemy, before the magnet

	// The approach onto the orbit point (PlaceOnTarget).
	glm::vec3 approachOffset = glm::vec3(0.0f);   // where the player's eye was, minus the enemy's chest
	float approach = 0.0f;          // 0..1 over KickApproachTime (real time), eased; 1 = on the orbit point

	bool crouchForced = false;      // this kick crouched the player
	bool wasCrouchedBefore = false; // ...who was already crouched when it started
	bool gravitySuppressed = false; // this kick turned the controller's gravity off

	// The pause. Its clock runs in real time: the game itself is slowed.
	float pauseElapsed = 0.0f;
	float speedBeforePause = 0.0f;  // flat; the player goes on this fast after the throw
	bool pauseTimeActive = false;   // the "kick_pause" time scale effect is ours and running
	glm::vec3 lastOrbitRotation = glm::vec3(0.0f);   // the look after the orbit's mouse speed, last frame

	float weaponLower = 0.0f;

	Delay cooldown;
	Delay pressBuffer;              // a press waiting for an enemy
};
