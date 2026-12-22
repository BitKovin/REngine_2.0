#pragma once

// Every number of the launch combat lives here (COMBAT_REDESIGN_PLAN.md, section 2). The owner tunes them in game.
//
// Feel first, not physics, but it must READ as a thrown body. Every launch is an arc: the push winds its speed in over a
// few frames (no one-frame jump), the body keeps nearly all of its horizontal speed in the air (only a light drag), gravity
// is lowered, a little softer over the top and stronger on the way down (weight), and a landing ends in a short skid. No
// burst-and-stop, no hang at the top. The same launch gives the same arc every time. Walls, ceilings and other bodies are
// left to the physics (the velocity is read back every frame, so a wall simply takes its part away).
struct LaunchTuning
{
	// Share of a launch speed that goes up; the rest goes along the flat direction. About 10% up, 90% direction.
	static constexpr float UpShare = 0.10f;

	// ── Enemy flight (kick, test command; LaunchState::ApplyFlight) ─────────
	// A launch speed maps to a distance and a height (the same ranges as before, so the kick tuning still holds):
	// travel = flat speed * EnemyTravelPerSpeed (air plus the skid after it), rise = up speed * EnemyRisePerSpeed (at
	// least EnemyMinRise). The launch speeds that give exactly these (on level ground) are worked out from the numbers
	// below; changing them changes the shape of the arc, not how far and how high it goes.
	static constexpr float EnemyTravelPerSpeed = 0.233f; // s: horizontal travel per m/s of flat launch speed
	static constexpr float EnemyRisePerSpeed = 0.35f;  // s: rise per m/s of upward launch speed
	static constexpr float EnemyMinRise = 0.8f;   // m: every launch with lift rises at least this, so it reads as a flight
	static constexpr float EnemyLaunchRampTime = 0.06f;  // s: the push winds the launch speed in over this (smoothly, gravity and drag wait), instead of in one frame
	static constexpr float EnemyFlightGravity = 10.0f;  // m/s^2 on the way up: about 40% of normal gravity
	static constexpr float EnemyFallGravityScale = 1.3f;   // gravity on the way down, of EnemyFlightGravity: it rises slower than it falls, so it reads as heavy
	static constexpr float EnemyFlightDrag = 0.4f;   // 1/s: light horizontal taper in the air (0 = it keeps its speed until it lands)
	// Over the top of the arc gravity eases down to EnemyApexGravityScale of itself while the vertical speed is under
	// EnemyApexBand: the top is rounded a little more than a plain parabola, without lingering.
	static constexpr float EnemyApexBand = 1.5f;   // m/s
	static constexpr float EnemyApexGravityScale = 0.6f;
	static constexpr float EnemyMaxFallSpeed = 12.0f;  // m/s: the fall is capped softly here (gravity only fades close to it)
	static constexpr float EnemyMaxSpikeSpeed = 14.0f;  // m/s: a push aimed downward (with room below) drives it down this fast at most
	static constexpr float EnemyLandingFriction = 12.0f;  // 1/s: after landing, horizontal speed fades quickly for a short skid before settling
	static constexpr float EnemySlideDecel = 7.0f;   // m/s^2: a push with no lift slides it along the ground and stops it at this deceleration
	static constexpr float EnemySettleSpeed = 0.6f;   // m/s: on the ground and slower than this, the launch ends and the AI takes over
	// A point hit on a flying enemy shoves it a very little: along the hit direction, and slightly up (the flight's drag
	// and gravity take it away again).
	static constexpr float EnemyImpactSpeed = 0.8f;   // m/s per hit, along the flat hit direction
	static constexpr float EnemyImpactUpSpeed = 0.5f;   // m/s per hit, up
	static constexpr float EnemyImpactMaxSpeed = 2.5f;   // m/s: many hits in one frame (a shotgun) never add up to more than this
	static constexpr float EnemyHitPopHeight = 0.3f;   // m: a player hit on a falling enemy lifts it back up about this much (under the hit float gravity)
	static constexpr float EnemyHitHangTime = 0.4f;   // s: after every player hit it floats with EnemyHitHangGravityScale at least this long
	static constexpr float EnemyHitHangGravityScale = 0.3f;  // of the flight gravity while a hit keeps it floating (the juggle; the arc's own apex is firmer)
	static constexpr float EnemyJuggleCeiling = 3.0f;   // m: pops and relaunches never lift it higher than this above where it first left the ground
	static constexpr float EnemyMinAirTime = 0.15f;  // s: landing is ignored before this
	static constexpr float EnemyMaxAirTime = 10.0f;  // s: safety, a juggle ends after this
	static constexpr float EnemyDamageBonus = 1.5f;   // main-hand shots on a Launched enemy (Phase 6)

	// ── Player launch (physical, steerable, LaunchState::ApplyBallistic) ────
	static constexpr float PlayerGravityScale = 0.6f;   // of the controller's gravity while Launched
	// A big launch tapers instead of flying at full speed until the landing: the speed above
	// PlayerLaunchDragFloor fades at PlayerLaunchDrag (normal air strafing speeds are never touched).
	static constexpr float PlayerLaunchDrag = 1.2f;   // 1/s
	static constexpr float PlayerLaunchDragFloor = 6.0f;   // m/s
	// On the ground (a level recoil, or after the landing) the launch skids out instead of stopping dead: the walking
	// friction is scaled down until the speed is under PlayerSkidEndSpeed (or after PlayerSkidMaxTime).
	static constexpr float PlayerSkidFrictionScale = 0.35f;  // of the walking friction (40 m/s^2): 14 m/s^2, matched to PlayerGravityScale (15 m/s^2)
	static constexpr float PlayerSkidEndSpeed = 1.5f;   // m/s
	static constexpr float PlayerSkidMaxTime = 1.5f;   // s: safety (walking on keeps the speed up)
	static constexpr float PlayerMinAirTime = 0.15f;  // s: landing is ignored before this
	static constexpr float PlayerMaxAirTime = 8.0f;   // s: safety

	// ── Post-kick float (player, after the kick recoil arc) ──────────────────
	// A short, gentle moment to aim at the top of the arc, not a hover: gravity eases from PlayerGravityScale down to
	// FloatGravityScale while the vertical speed is near zero (under FloatApexBand) and comes back as the fall speeds up.
	// Its weight also eases in and out over FloatTime, so nothing snaps; nothing damps the motion itself.
	static constexpr float FloatTime = 0.6f;   // s, ease in and out included; Jump, Dash or Crouch end it at once
	static constexpr float FloatEaseInTime = 0.12f;  // s
	static constexpr float FloatEaseOutTime = 0.25f;  // s
	static constexpr float FloatApexBand = 3.0f;   // m/s: the float starts once the rise is slower than this, and is strongest at the very top
	static constexpr float FloatGravityScale = 0.2f;   // of the controller's gravity, at full weight (the very top of the arc)

	static constexpr float LaunchedDrawTimeScale = 0.5f;   // a weapon drawn while the player is launched is ready in this fraction of its usual time (and the old one never holds the swap up)

	// ── Blasts (LaunchBlast: bowling, slam, grenade) ─────────────────────────
	static constexpr float BlastGravityScale = 0.35f;  // of the controller's gravity, for an enemy thrown by a blast

	// ── Bowling: a launched enemy flies into another one (NpcHumanBase::UpdateBowling) ──────────
	// It goes off like a small bomb: the enemy it hit and everyone near are damaged and launched on along its way, it is
	// thrown up itself. Enemies launched by a blast do not set off another one.
	static constexpr float BowlingMinSpeed = 4.0f;   // m/s: slower than this it only bumps into them
	static constexpr float BowlingContactDistance = 1.3f;   // m between the centers, flat (two enemies touch at 1 m)
	static constexpr float BowlingRadius = 3.5f;   // m
	static constexpr float BowlingDamage = 20.0f;  // to the thrown enemy and to everyone it knocks away
	static constexpr float BowlingSpeed = 8.0f;   // m/s: how fast the others are knocked away
	static constexpr float BowlingUpSpeed = 4.5f;   // m/s: ...and up
	static constexpr float BowlingSelfBackSpeed = 2.0f;   // m/s: the thrown enemy bounces back this fast
	static constexpr float BowlingSelfUpSpeed = 4.5f;   // m/s: ...and up
	static constexpr float BowlingHitStopTime = 0.07f;  // s (real time)

	// ── Slam (PlayerSlam): crouch pressed twice in the air ───────────────────
	// Straight down, and a shockwave on the ground launches the enemies near. While the player is launched it is the Meteor
	// Slam: a wider and harder wave, and flying enemies near the player are driven down with it.
	static constexpr float SlamDoublePressTime = 0.25f;  // s between the two presses at most
	static constexpr float SlamSpeed = 26.0f;  // m/s down
	static constexpr float SlamMaxTime = 3.0f;   // s: safety
	static constexpr float SlamRadius = 3.5f;   // m
	static constexpr float SlamDamage = 8.0f;
	static constexpr float MeteorRadius = 6.0f;   // m
	static constexpr float MeteorDamage = 20.0f;
	static constexpr float MeteorSpikeRadius = 2.5f;   // m: flying enemies this close go down with the player
	static constexpr float SlamWaveHeight = 2.0f;   // m: the wave only reaches enemies whose feet are this close to its height
	static constexpr float SlamWaveSpeed = 4.0f;   // m/s away from the player
	static constexpr float SlamWaveUpSpeed = 6.5f;   // m/s up
	static constexpr float SlamShakeDegrees = 5.0f;   // camera thump (pitch)

	// ── Finisher: an enemy near death can be kicked (NpcHumanBase) ───────────
	static constexpr float FinishHealthShare = 0.4f;   // of its max health: below this it staggers, once in its life
	static constexpr float FinishTime = 3.0f;   // s it staggers, then it fights on
	static constexpr float FinishProtectTime = 0.1f;   // s: the rest of the shot that staggered it (shotgun pellets) cannot kill it...
	static constexpr float FinishProtectHealthShare = 0.1f;   // ...and leaves it this much of its max health
	// The stagger is the stun clip, played once: from StaggerSlowAt of its length it slows down and it waits at StaggerHoldAt,
	// bent over (must be before the clip's stun_end event); the rest plays when the time is up.
	static constexpr float StaggerSlowAt = 0.35f;   // 0..1 of the clip
	static constexpr float StaggerHoldAt = 0.55f;   // 0..1 of the clip
	static constexpr float StaggerCreepSpeed = 0.1f;   // play speed it slows down to on the way there
	static constexpr float StunDamageMultiplier = 1.5f;   // damage to an enemy stunned by a parry or a broken poise

	// The throw: the kicked enemy dies and flies as a ragdoll through the others.
	static constexpr float ThrowSpeed = 30.0f;  // m/s
	static constexpr float ThrowUpSpeed = 2.25f;   // m/s: a little lift when it is not thrown at anyone
	static constexpr float ThrowLyingUpSpeed = 4.5f;   // m/s: ...and for one that lies on the ground
	static constexpr float ThrowGravityScale = 0.5f;   // of the world's gravity (9.81 m/s^2 for ragdolls) while it flies
	static constexpr float ThrowSpin = 2.0f;   // rad/s it tumbles
	static constexpr float ThrowAngularDamping = 0.5f;   // 1/s while it flies (a ragdoll has 10, which keeps it stiff)
	static constexpr float ThrowLimbDrag = 1.5f;   // 1/s: how hard head, arms and legs are dragged behind the torso
	// Every push of a ragdoll goes into the torso.
	static constexpr float RagdollLimbLag = 0.15f;   // 0..1: this much slower than the whole body head, arms and legs start
	static constexpr float RagdollLimbSpin = 6.0f;   // rad/s at most, per axis, random for each of them
	static constexpr float ThrowDamageShare = 0.2f;   // of the thrown enemy's max health, to each enemy it hits (which is always stunned too)
	static constexpr float ThrowHitRadius = 0.9f;   // m, flat, from the body to the enemy's center
	static constexpr float ThrowHitHalfHeight = 1.3f;   // m above and below the enemy's center
	static constexpr float ThrowMinSpeed = 5.0f;   // m/s: slower than this it hurts nobody
	static constexpr float ThrowMaxTime = 2.0f;   // s
	static constexpr float ThrowAfterHitSpeedScale = 0.8f;   // what is left of its speed after each enemy it hits: it goes on to the next
	static constexpr float ThrowVictimSpeed = 8.0f;   // m/s: how fast the enemy it hits is knocked back
	static constexpr float ThrowVictimUpSpeed = 3.0f;   // m/s: ...and up
	static constexpr float ThrowHitStopTime = 0.06f;  // s (real time)
	// Aim help: it is thrown exactly at the enemy nearest the aim within this angle.
	static constexpr float ThrowAssistDegrees = 14.0f;  // tap
	static constexpr float ThrowAimedAssistDegrees = 7.0f;   // hold: the player aims
	static constexpr float ThrowAssistRange = 20.0f;  // m

	// What a throw gives the player, with one dash and the double jump.
	static constexpr float FinishPlayerHealth = 15.0f;

	// ── Kick (PlayerKick): the finisher ──────────────────────────────────────
	// F only does something with a finishable enemy in reach. Tap: thrown where the player looks, the player keeps moving.
	// Hold: the pause below, to aim.
	static constexpr float KickRange = 3.0f;   // m: camera to the target's body
	static constexpr float KickConeDegrees = 35.0f;  // half angle around the crosshair
	static constexpr float KickDistanceWeight = 0.35f;  // target choice: 0 = only the angle counts, higher prefers near targets
	static constexpr float KickPressBuffer = 0.2f;   // s: a press this early (no target yet, or still recovering) still counts
	static constexpr float KickMinWindUp = 0.06f;  // s from the press to kick_out at least
	static constexpr float KickHoldTime = 0.15f;  // s: F still down after this = hold
	// The magnet of a tap: only a pull toward an enemy that is further away than this, so the foot reaches it.
	static constexpr float KickMagnetDistance = 1.8f;   // m, flat, center to center
	static constexpr float KickMagnetMaxSpeed = 10.0f;  // m/s
	static constexpr float KickTapWindUp = 0.5f;   // 0..1: how far kick_in is drawn back for a tap; holding draws it on to 1
	static constexpr float KickAimWindUpTime = 0.25f;  // s (real time) of the hold until it is drawn back fully (only looks, a hold does not charge)
	static constexpr float KickOutBlend = 0.06f;  // s: kick_out blends in from whatever pose kick_in was in
	static constexpr float KickOutSpeed = 2.0f;   // play speed of kick_out
	static constexpr float KickStrikeTime = 0.15f;  // s of clip time into kick_out where the foot is fully out (read from kick.glb); the tap throw fires there
	// Where kick.glb sits on the camera, in camera space: x = left, y = up, z = forward (the engine's right is -x).
	// The file's origin is the eye point, so 0 is "as authored". Lifted 0.2 m: as authored, the drawn-back foot of the
	// held kick_in pose is 37 degrees below the view center, outside the 60 degree viewmodel view; lifted it is 24.
	static constexpr float KickViewmodelOffsetX = -0.05f;
	static constexpr float KickViewmodelOffsetY = 0.0f;
	static constexpr float KickViewmodelOffsetZ = 0.0f;
	static constexpr float KickWeaponRaiseTime = 0.25f;  // s: the held weapons (hidden during the kick) come back up after it, like a draw
	static constexpr float KickWeaponLowerDrop = 0.25f;  // m the weapon sinks while lowered
	static constexpr float KickWeaponLowerPitch = 40.0f;  // degrees it tips down while lowered
	static constexpr float KickCooldown = 0.2f;   // s after a throw
	// "One pushes the other", only for a held kick: the world this close behind the enemy along the aim throws the player the
	// opposite way (the enemy is slammed into it). An aim less steep than KickSlamMinDown throws level instead of into the floor.
	static constexpr float KickBlockedDistance = 2.0f;   // m behind the enemy's chest along the aim
	static constexpr float KickBlockedTraceRadius = 0.25f;  // m: radius of that check
	static constexpr float KickSlamMinDown = 0.75f;  // 0..1, the downward part of the aim (0.75 = 49 degrees down)
	static constexpr float KickSelfSpeed = 16.8f;  // m/s
	static constexpr float KickHitStopTime = 0.08f;  // s (real time) of hit-stop on impact
	static constexpr float KickHitStopScale = 0.05f;  // time scale during the hit-stop
	static constexpr float KickHitStopBlendOut = 0.03f;  // s (real time) back to full speed
	static constexpr float KickShakeDegrees = 3.5f;   // camera thump on impact (pitch)
	static constexpr float KickShakeTime = 0.3f;   // s

	// ── Off-hand Sawed-Off (RMB, weapon_sawed_offhand): one pushes the other, in every direction ──────────
	// A shot launches the enemies in the blast cone along the aim. A push that is blocked (the kick's rule) throws the
	// player the other way instead. A shot into a surface with no enemy throws the player off it, but only in the air.
	static constexpr float SawedRange = 7.0f;   // m: enemies in the cone this close are pushed
	static constexpr float SawedConeDegrees = 18.0f;  // half angle around the crosshair
	static constexpr int   SawedMaxTargets = 2;
	// The enemy gets a real launch velocity (no distance mapping, wound in over EnemyLaunchRampTime) and lowered gravity;
	// light drag tapers it, the top is rounded a little, the fall is heavier (EnemyFallGravityScale), and it skids to a
	// stop where it lands (EnemyLandingFriction).
	static constexpr float SawedEnemySpeed = 12.0f;  // m/s along the aim
	static constexpr float SawedEnemyMinUpSpeed = 3.0f;   // m/s: at least this much up, so a level shot still leaves the floor
	static constexpr float SawedAirborneUpSpeed = 6.0f;   // m/s: ...and at least this much for an enemy that is already flying: it is bumped higher
	static constexpr float SawedEnemyGravityScale = 0.35f;  // of the controller's gravity while it flies
	static constexpr float SawedEnemyDrag = 0.35f;  // 1/s: horizontal speed taper (light: the travel stays about the same as without)
	static constexpr float SawedEnemyApexGravityScale = 0.6f; // gravity at the very top of its arc, of SawedEnemyGravityScale (1 = no float)
	static constexpr float SawedEnemyHitPopSpeed = 2.5f;   // m/s: a player hit on a flying enemy lifts it to at least this vertical speed (vy = max(vy, pop))
	static constexpr float SawedSelfSpeed = 16.0f;  // m/s: a blocked push or a surface shot throws the player opposite to the aim
	static constexpr float SawedSelfMinUpSpeed = 3.0f;   // m/s: at least this much up, so pushing off a wall still lifts
	static constexpr float SawedSurfaceRange = 3.5f;   // m: a surface this close in front counts for the airborne self launch
	static constexpr float SawedDamage = 3.0f;   // to each enemy in the blast, as plain damage: no stagger, no gore (the shot is for the launch)
	static constexpr float SawedCooldown = 0.6f;   // s between shots

	// ── Hold Kick: aiming the throw (COMBAT_REDESIGN_PLAN.md §11 and §13) ────
	// Time slows and the player orbits the enemy's chest in first person: the mouse turns the view, the throw goes along the
	// look (camera -> chest). Releasing F throws, at full strength at once; it throws by itself after KickPauseMaxTime.
	static constexpr float KickPauseTimeScale = 0.3f;   // game speed during the pause
	static constexpr float KickPauseMaxTime = 1.0f;   // s (real time) a hold lasts at most
	static constexpr float KickPauseBlendIn = 0.05f;  // s (real time) into the slow motion
	static constexpr float KickPauseBlendOut = 0.1f;   // s (real time) back to full speed after the throw
	static constexpr float KickApproachTime = 0.12f;  // s (real time) from where the player stands to the orbit point
	static constexpr float KickOrbitPivotHeight = 0.3f;   // m above the enemy's center: its chest
	// The look is not limited in the orbit (the normal look limits apply). The player never goes below the enemy's center:
	// looking up past that only turns the view.
	static constexpr float KickOrbitMinEyeHeight = 0.0f;   // m: the lowest the player's eye gets, above the enemy's center
	static constexpr float KickOrbitSensitivity = 1.0f;   // mouse speed in the orbit, 1 = the normal look speed
	// The orbit point is recomputed every frame from the live look, the enemy where it is and the live (crouching) eye
	// height, and the player is put exactly on it (no lag), eased in from the start.
	static constexpr float KickOrbitDistance = 1.4f;   // m: the player's eye stays this far from the enemy's chest; close, like the kick itself
	static constexpr float KickPreviewLength = 4.0f;   // m: length of the throw direction line in the orbit (debug builds)

	// ── Grenade Launcher off-hand (Phase 5) ──────────────────────────────────
	// RMB fires a grenade that goes off on the first thing it touches and launches everyone near, the player too (without
	// hurting them). A direct hit on an enemy that is already flying is the Super-Launch.
	static constexpr float GrenadeSpeed = 28.0f;
	static constexpr float GrenadeGravity = 4.0f;   // m/s^2: a flat arc
	static constexpr float GrenadeHitRadius = 0.35f;  // m: how generous a direct hit on an enemy is (the grenade itself is smaller against the world)
	static constexpr float GrenadeSplashRadius = 4.0f;
	static constexpr float GrenadeSplashSpeed = 8.0f;   // m/s away from the blast
	static constexpr float GrenadeSplashUpSpeed = 5.0f;   // m/s: ...and up
	static constexpr float GrenadeSuperLaunchMul = 1.75f;  // doc: 1.5-2x: the flying enemy's speed is multiplied by this, up to GrenadeSplashSpeed times it
	static constexpr float GrenadeSuperMinUpSpeed = 8.0f;   // m/s: a super-launch goes up at least this fast
	static constexpr float GrenadeSuperHangMul = 1.6f;   // longer hang after a super-launch: BlastGravityScale is divided by this
	static constexpr float GrenadeSuperHitStopTime = 0.09f;  // s (real time)
	static constexpr float GrenadePlayerSplashRadius = 3.0f;
	static constexpr float GrenadePlayerSpeed = 9.0f;   // away from the blast
	static constexpr float GrenadeDamage = 5.0f;
	static constexpr float GrenadeCooldown = 1.0f;

	// ── Test commands (combat.launch_self / combat.launch_target) ────────────
	static constexpr float TestLaunchSpeed = 10.0f;  // along the flat look direction
};