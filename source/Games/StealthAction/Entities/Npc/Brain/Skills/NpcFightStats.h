#pragma once

// What the fight skill of one NPC is doing and has done (NPC_AI_DESIGN.md §17). The flags are what the Combat situation reads
// between updates (a ducked or reloading shooter is still in the fight); the counters are what the automated tests check the
// fairness rules by. Written by the NPC's own thread, read on the main thread while it is not running.

struct NpcFightStats
{
	// A shooter that is ducked behind cover, reloading or bringing its gun up is holding the fight: it has not lost the target.
	bool ducked = false;
	bool reloading = false;
	bool aimingUp = false;
	bool Busy() const { return ducked || reloading || aimingUp || throwing; }

	bool backingOff = false;
	bool sprinting = false;

	// Counters (the tests)
	int shots = 0;                    // bullets fired
	int hitRolls = 0;                 // shots aimed to hit: only for a token holder, never against its own rules
	int hitRollsWithoutToken = 0;     // must stay 0
	int hitRollsOffscreen = 0;        // must stay 0 (never accurate from off-screen)
	int offscreenShots = 0;           // shots taken from outside the view of the target (all of them misses)
	int hitRollsFirstShot = 0;        // must stay 0 (the first shot after acquiring misses)
	int shotsWithoutSight = 0;        // shots at a target that is not in view and not a near miss at where it was: must stay 0
	int shotsWhileReloading = 0;      // must stay 0
	int suppressShots = 0;
	int reloads = 0;
	int shoves = 0;
	int backOffs = 0;
	int blockedReports = 0;           // shots reported blocked (no line of fire from the post)
	int repositions = 0;              // posts changed on the NPC own request (hit)
	int glances = 0;                  // looks behind a partner
	int dodges = 0;
	int throws = 0;                   // sticks of dynamite thrown
	int throwStock = -1;              // sticks left (-1: not set yet)
	double lastThrowTime = -1.0e9;
	bool throwing = false;            // in the wind-up of a throw

	int shotsHeldForTurn = 0;         // frames a shot, a suppress shot or a throw waited for the body to turn to the aim point
	float worstShotFacing = 0.0f;     // the most degrees the body faced away from the aim point when a bullet or a throw left
	float worstShotGaze = 0.0f;       // the most degrees the head looked away from the aim point when a bullet or a throw left

	double lastShotTime = -1.0e9;
	double acquiredAt = -1.0e9;       // when it last began to see the target after losing it
	double firstShotAfterAcquire = -1.0;  // seconds from acquiring to the first shot at the last acquisition
	double reloadStartedAt = -1.0e9;
	double reloadEndedAt = -1.0e9;
	float lastHitChance = 0.0f;       // the chance of the last hit roll, and the target motion it was for
	int lastHitMotion = 0;
};
