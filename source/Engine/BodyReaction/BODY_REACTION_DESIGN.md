# Body Reaction: physical hit, stumble, fall and ragdoll correction

A simplified "Euphoria-like" layer on top of the normal NPC animation, written 2026-12-13. It is an engine module
(`source/Engine/BodyReaction/`) plus a few engine changes (`SkeletalMesh`, `Physics`, `AnimationPose`) and the integration in
StealthAction, the first game that uses it.

This document is the contract. It is written so that it can be implemented step by step by someone who does not know the
code base. Follow it literally. When something here does not match the code, or a step cannot be done as written, stop and
ask (write the question down and return it); never guess a design decision.

---

## 0. Rules for whoever implements this

1. Work phase by phase, in the order of section 6. A phase is done only when all its acceptance checks pass. Do not start the
   next phase before that.
2. Change only what a phase lists. No refactors, renames, reformatting or "cleanups" of code you pass by. No new features
   that are not in this document.
3. Before writing any helper (math, pose, physics, string), search the engine for one: `source/Engine/MathHelper.hpp`,
   `AnimationPose::` in `source/Engine/SkeletalMesh.hpp`, `RandomHelper`, `Physics.h`, `Time.hpp`. Use what exists.
4. Use the engine's own framework (Entity, SkeletalMesh, CharacterController, Animation, Physics). Do not add wrapper
   layers (no "Actor", "Component", "Delegate", "Subsystem" classes).
5. **No speed limits on ragdolls** (no max linear or angular velocity, no velocity clamps). The user wants absurd ragdolls
   sometimes. Do not change `mMaxLinearVelocity`, do not clamp velocities anywhere.
6. No new JSON files. Tuning lives in C++ structs with default values (section 5).
7. Default behaviour of every other game must not change, except where a step says so explicitly (A1). Every new engine
   feature is off until the game turns it on.
8. Code style: tabs, the existing brace style, comments as plain sentences that say what and why (look at
   `SkeletalMesh.cpp` and `NpcBase.cpp`). `glm` vectors are not zero-initialised: always write `vec3(0.0f)`.
9. New `.cpp` files: add them to the Visual Studio project too. Engine files: `source/Engine/Engine.vcxproj` (and
   `Engine.vcxproj.filters` if it exists). StealthAction files: `source/Games/StealthAction/StealthAction.vcxproj` (and its
   `.filters`). CMake finds them by glob, but only after it is configured again (`Build\ui_cfg_stealth.cmd`).
10. Never commit, push or stash. Never mention AI, Claude or any assistant in code, comments or files.
11. Threads: the NPC update that uses all of this (`NpcBase::AsyncUpdate`) runs on worker threads, several NPCs at the same
    time. Physics steps only at the start of the frame (`EngineMain::GameUpdate` -> `Physics::Simulate`), so between steps
    it is safe to read and write *your own* bodies and to run traces. Never touch another NPC's bodies. Anything shared
    between NPCs (the budget, the clip cache) needs a mutex.

### Build and test commands

* Configure (only after adding new `.cpp` files): `Build\ui_cfg_stealth.cmd`
* Build: `Build\ui_ninja.cmd ui_stealth` (Visual Studio is on D:, the script calls vcvars itself).
  The executable is `Build/StealthAction/windows/bin/StealthAction.exe`.
* Do not build while the user's own `StealthAction.exe` runs (check `tasklist`); the link fails.
* Automated tests: `powershell -File source/Games/StealthAction/Debug/AiTests/run_ai_tests.ps1 -Filter reaction -Runs 3`
  Results: `source/Games/StealthAction/SaveData/ai_tests/summary.log` (plus `result.json`, `trace_<scenario>.csv`).
  Exit code 1 = a scenario failed, 2 = the game crashed or did not finish (the dump is moved to `%TEMP%`).
* Regression smoke test after every engine phase: `run_ai_tests.ps1 -Filter combat,bodies -Runs 1`. Compare with the
  same run before your change (run it once before you start and keep `summary.log`). New failures = your change broke
  something.
* Never run the game without `-headless` for checks: it shows a window on the user's desktop.

---

## 1. What the user decided (do not change these)

1. **Animation first, physics on top.** While an NPC stands, its capsule (CharacterController) and its AI move it, and
   the animator gives the pose. Physics only takes over the parts of the body that react. A full ragdoll happens only when
   the NPC falls.
2. **Hit parts keep collision.** A reacting body part is a real Jolt body driven by a joint motor towards the animated
   pose, so it hits walls. A slightly robotic look (like GTA IV) is fine as long as the reaction is lively.
3. **Bullets** cause physical reactions that do not change what the NPC is doing (it keeps walking and shooting) until it
   loses balance. **Parry and melee stay animations** (unchanged).
4. **Disturbances stack.** Shot and then pushed: it falls. Only pushed: it catches itself with a few steps.
5. **Falling over obstacles:** obstacles up to a configurable height (default: the middle of the spine) can be fallen
   over. The system **helps** the body over a railing, to sell it and for fun.
6. **Budget:** at most 4 NPCs react physically at the same time. Others still stumble and fall, just without the
   physical upper-body reaction.
7. **Ragdoll rig:** feet, hands and head bodies are added to the existing hitboxes (one set of bodies for damage, gore and
   physics).
8. **Physics can escalate gameplay:** the pain ladder still picks the reaction, and physics may turn it into a fall. The
   AI is told. A hit arm makes the aim stray until it has recovered.
9. **Stumble legs:** a few directional stumble clips plus foot IK. **IK is added to the `AnimationPose::` API**, nothing
   else in the code uses it for now.
10. **Get-up:** keep the current two clips (front, back) and only fix the blend.
11. **Ragdoll correction:** an optional `SkeletalMesh` setting that moves bodies after the physics step so that a ragdoll
    never stays stretched at its joints and never stays half through a wall after strong impulses. No speed limits.
12. **Extras planned for later, not now:** catch fall / protect head, teeter at edges. The design leaves room for them
    (section 9). Not wanted: writhing on the ground, grabbing for support.
13. **Testing:** automated tests first (`-ai_test`), then the user tests the feel in the game.
14. **Other games:** none now, but the bone names come from a rig struct so another skeleton can be used later.

## 2. Answered questions (the user, 2026-12-14)

| # | Question | Answer |
|---|----------|--------|
| Q1 | Fixing the hitbox-mass bug (A1) changes ragdoll weight in **every** game that has masses in its `.skmm`. Global fix or opt-in? | **Global fix.** |
| Q2 | With a separate `head` body, which hitboxes count as headshots? | **`neck_01` keeps x5 and the new `head` gets x5 too.** |
| Q3 | Where do the stumble clips come from? | **The user generates them** from the prompts in phase H. Until then the existing walk and run clips of `base.glb` stand in for them (section 5.8). |
| Q4 | Bullet hits and the pain ladder (section 8.3). | Mapping as in 8.3, plus the balancing rules (decision 15 below). |

15. **Balancing rules** (Q4): while the NPC is balancing (`IsBalancing()`, section 5.5), it cannot crouch or run (its
    AI's crouch and run requests become standing and walking). An NPC that is crouched when it starts balancing falls.
    A fall stops every action: the AI does nothing until the get-up has finished.

## 2a. The NPC code is being rewritten first (read before phase 0)

Before this work starts, the StealthAction NPC code is rewritten back to its older shape (a few C++ archetype classes;
plan: `C:\Users\bogda_\.claude\plans\binary-squishing-dolphin-of-6331ace1-1f2f-4ad4-b040-2406bf0322e7.md`). Everything
in this document that names StealthAction NPC code (section 4.3, phase 0 and the test scenarios, phases F and G, section
8) describes that code as it was on 2026-12-13. So:

1. The engine phases (A1, A2, B, C, D, E) do not depend on the NPC code, except that their tests spawn a guard.
2. Before phase 0, F and G: check every NPC symbol the phase names (`NpcBase`, `Npc`, `NpcBody`, `NpcPain`,
   `StartPain`, `hitPain`, `lastDamageCause`, `CauseOf`, `isStunned`, `Kit::SpawnGuard`, ...) against the current code.
3. Where the rewrite renamed or moved something, find the place that now does the same job (for example "where the
   NPC applies its gait and crouch each frame", "where a hit picks its pain level") and write the mapping into section 11
   of this document **before** coding (old name -> new name, file:line).
4. Where no place does the same job any more, stop and ask. Do not rebuild removed NPC code to make this document fit.
5. The engine module (`source/Engine/BodyReaction/`) must never include StealthAction headers.

---

## 3. Terms

* **Hitbox body**: one Jolt box per bone listed in the model's `.skmm` (`metaData.hitboxes`). Used for bullet traces,
  gore and the ragdoll. Each non-root one has a swing-twist constraint to its *hitbox parent* (`parentBone`).
* **Hitbox parent**: the `parentBone` of a hitbox entry. Not always the skeleton parent: `upperarm_l`'s hitbox parent is
  `spine_02`, while its skeleton parent is `clavicle_l`.
* **Mode** of a hitbox body (new): **Kinematic** (follows the animation, like today), **Powered** (dynamic, its joint
  motor pulls it towards the animated pose), **Limp** (dynamic, motor off). "Simulated" = Powered or Limp.
* **Strength** (0..1): scales the joint motor's maximum torque of a powered body.
* **Disturbance**: horizontal velocity (m/s, world space) the body has been thrown with, on top of what the AI wants.
* **Stability** (0..1): how well the NPC can still catch itself. Hits cost stability, it comes back after a pause.
* **Capture distance**: `|disturbance| * sqrt(comHeight / 9.81)` (inverted-pendulum shortcut, ~0.32 s for a 1 m high
  centre of mass). How far the NPC must step to stop the fall.
* **Stumble**: the NPC takes steps because of a disturbance. **Trip**: a low obstacle catches the legs. **Go over**: the
  NPC falls over an obstacle (railing, table) between knee and mid-spine height. **Fall**: balance lost, full ragdoll.

## 4. Facts about the existing code you need

All paths are relative to the repository root.

### 4.1 SkeletalMesh (`source/Engine/SkeletalMesh.hpp/.cpp`)

* `struct AnimationPose` (top of `SkeletalMesh.hpp`): `boneTransforms` is a map of **local** bone matrices (relative to
  the skeleton parent). Helpers: `Lerp`, `LerpInPlace`, `LayeredLerp(InPlace)`, `MakeAdditive`, `ApplyAdditiveInPlace`,
  `ApplyFABRIK`, `GetModelSpaceTransform`, `DecomposeBone`, `ComposeBone`. They are implemented in
  `source/Engine/SkeletalMesh_AnimationPoseManip.cpp`, which also holds `SkeletonTopology` and the file-local
  `GetOrBuildTopology(rootNode)` (bones in parent-first order, `parentIndex`, `subtreeEnd`). New `AnimationPose` functions
  go into that file so they can use it.
* `HitboxData` (fields: `boneName, size, rotation, position, damageMultiplier, parentBone, twistParameters, constraintRotation, mass`).
  `twistParameters` = (twist min, twist max, swing half cone) in degrees. `constraintRotation` = Euler degrees; the twist
  axis is `constraintRotation * (0,1,0)` in the child's space.
* `CreateHitboxes(owner)` (`SkeletalMesh.cpp` line ~773): puts the mesh in its rest pose
  (`animator.ApplyBonePoseArray(std::unordered_map<hashed_string, mat4>{})`), creates one body per hitbox (`CreateHitbox`
  -> `Physics::CreateHitBoxBody`), then one constraint per hitbox with a parent (`Physics::CreateRagdollConstraint(parentBody,
  childBody, ...)`, so **body 1 = parent, body 2 = child**), configures its motor (`ConfigureSwingTwistMotor`), disables
  it, and adds ignore pairs (child-parent and siblings). The `rotation` and `constraintRotation` of a hitbox are Euler
  **degrees** (`MathHelper::GetRotationQuaternion`).
* `GetBoneMatrix(bone)` is the bone's mesh-space matrix and **contains the model's scale** (the NPC models are authored
  in centimetres; the scale is stored per bone in `defaultBoneScale`). Before using a bone matrix as a rigid transform,
  decompose it (`MathHelper::DecomposeMatrix` -> `Transform { Position, RotationQuaternion, Scale }`) and drop the scale.
  `GetBoneMatrixWorld(bone)` = mesh world matrix x `GetBoneMatrix(bone)`.
* Clip playback on a `SkeletalMesh` / `Animation`: `PlayAnimation(name, loop, blendIn)`, `Update(timeScale)` advances by
  `Time::DeltaTimeF * timeScale` and evaluates the pose (`Update(0.0f)` evaluates without advancing),
  `SetAnimationTime(seconds)`, `GetAnimationTime()`, `GetAnimationDuration()`, `IsAnimationPlaying()`,
  `GetAnimationPose()`. A clip that is not looping stops at its end (`IsAnimationPlaying()` false, further `Update`
  calls do nothing) until `PlayAnimation` is called again.
* **Bug:** `CreateHitbox` calls `Physics::CreateHitBoxBody(owner, this, data.boneName, data.position, rotation, data.size)`
  without `data.mass`, so every body has the default mass of 10 kg. The masses in the `.skmm` files are never used.
* Body transform = bone world transform (the box offset is baked into the shape). So **a body's rotation is its bone's
  world rotation**, and its position is the bone's world position (the joint).
* `HitboxBinding` (private struct): per body: `body, boneId, inverseOffset, constraint (the one where this bone is the
  child), linearVelocity, angularVelocity (kinematic velocities measured each frame), active, constraintInWorld`.
  Rebuilt by `RefreshHitboxBindings()`.
* `UpdateHitboxes()`:
  * `InRagdoll == true`: sets every joint motor target from the current mesh pose (`inverse(parentBone) * childBone`)
    with `RagdollPoseFollowStrength`, then reads every body's world position and rotation and writes them into the mesh
    with `ApplyWorldSpaceBoneTransforms` (positions included, which is why ragdolls look stretched when the joints come
    apart).
  * `InRagdoll == false`: teleports each kinematic body to its bone (`SetBodyPositionAndRotationNoActivation`) and stores
    the measured velocity in the binding.
* `StartRagdoll()`: every active body -> layer `MOVING`, `Dynamic`, mask `(GroupCollisionTest | HitBox) & ~CharacterCapsule`,
  constraint on, velocity set to the binding's kinematic velocity (unless `SimulatingGameTicks`).
  `StopRagdoll()`: back to `Kinematic`, mask `None`, layer `TRACE_ONLY`, constraints off.
* `SetHitboxesActive(bones, active)`: gore takes bodies out of the world (severed parts). Inactive bodies and constraints
  to them must be skipped by everything new.
* `GetAnimationState / SetAnimationState`: save and load, including ragdoll body positions.
* `PasteAnimationPose(pose)` / `PasteAnimationPoseWithCloth(pose, dt)`: set the mesh pose from local transforms.

### 4.2 Physics (`source/Engine/Physics.h/.cpp`)

* One physics step per frame with the frame's `Time::DeltaTime` and 1 collision step; 5 velocity and 2 position solver
  iterations (`Physics.cpp` around line 534).
* `CreateHitBoxBody`: box shape, `LinearCast` motion quality (continuous collision), friction 0.9, angular damping 10,
  object layer `TRACE_ONLY`, `Kinematic`.
* `UpdateSwingTwistMotor(constraint, targetRelative, strength)`: target = child bone rotation relative to the parent
  bone (`R2 = R1 * target`), max torque = `60 * strength`, motors off when strength <= 0.
* Traces: `Physics::LineTrace(start, end, mask, ignoreBodies, ignoreEntities)`, `SphereTrace(start, end, radius, mask, ...)`
  return `HitResult { hasHit, position, normal, hitbody, fraction, entity, hitboxName }`. Use mask `BodyType::World`
  for static level geometry.
* Body helpers: `SetBodyPositionAndRotation(body, pos, quat)` (activates), `SetLinearVelocity`, `SetAngularVelocity`,
  `SetMotionType`, `SetObjectLayer`, `SetCollisionMask`, `AddImpulse`, `AddImpulseAtLocation`, `MoveKinematic(body, pos,
  vec3 eulerRot)`, `GetBodyData(body)` (`BodyData` has `OwnerEntity`, `hitboxName`, `OwnerSkeletalMesh`).
* `Physics::CreateBoxBody(owner, position, size, mass, Static, group, mask)`: test scenarios use it for walls and
  railings: `Physics::CreateBoxBody(nullptr, centre, size, 0.0f, true, BodyType::WorldOpaque, BodyType::GroupCollisionTest)`.
  Remove them at the end with `Physics::DestroyBody(body)`.
* Jolt API you will need: `SwingTwistConstraint::GetLocalSpacePosition1() / 2()` (joint point in body 1 / body 2
  centre-of-mass space), `Constraint::SetNumVelocityStepsOverride(n)`, `SetNumPositionStepsOverride(n)`,
  `Body::GetMotionProperties()->SetNumVelocityStepsOverride(n)` (and position), `BodyInterface::SetFriction(id, f)`,
  `Body::GetCenterOfMassTransform()`, `Body::GetPointVelocity(point)`, `SwingTwistConstraint::ResetWarmStart()`.

### 4.3 StealthAction NPC (`source/Games/StealthAction/Entities/Npc/`)

* `Npc` (new AI class) derives from `NpcBase`. Hit path: `Npc::OnPointDamage` -> `NpcBase::OnPointDamage` (damage
  multiplier) -> `NpcBase::ApplyPointDamage` -> `Entity::OnPointDamage` (calls `Npc::OnDamage`, which runs the pain ladder
  `pain.Hit(...)` into `hitPain` and queues a `PendingHit`) -> gore -> `if (KnocksDown(...)) StartStunnedRagdoll()`.
* `CauseOf(weapon)` in `Npc.cpp`: `"bullet"` -> Gun, `"explosion"` -> Explosion, `"weapon_*"` -> Blade, `"molotov*"` -> Fire.
* Pain ladder: `Brain/Body/NpcPain.h` (Flinch, Falter, Stagger, Knockdown), tuning `NpcPainTuning` in `Brain/NpcData.h`,
  `Npc::StartPain`.
* `NpcBase::AsyncUpdate` order: `TickTheController`, `UpdateBrain`, (dead: `UpdateWhileDead`), `PutTheVoiceOnTheHead`,
  `StunInPlace` or `MoveThisFrame` (-> `ApplyVelocity` sets the controller velocity), `UpdateAnimations` (animator pose ->
  `PasteAnimationPoseWithCloth`), `PlaceTheMesh` (mesh at the capsule's feet, yaw from `movingDirection`),
  `UpdateReturnFromRagdoll`, `RefreshHitboxes` (`UpdateHitboxes` only when rendered or fighting), `UpdateWeaponMesh`,
  `TickTheHitboxDelay`.
* Knockdown and get-up: `StartStunnedRagdoll` (follow strength 0.5, `StartRagdoll`), `UpdateStunnedReturn` (capsule
  follows the pelvis; once grounded or still: `StartReturnFromRagdoll`), `StartReturnFromRagdoll` and
  `UpdateReturnFromRagdoll` (clip `front` or `back` from `GameData/animations/npc/standUp.glb`).
* `NpcBase::FireShot(aimPoint, ...)`: the bullet starts at `weaponMesh->Position` and flies along `aimPoint - Position`
  (the hand's direction is ignored). `UpdateWeaponMesh` places the gun at the `weapon` bone (a child of `hand_r`), read
  from the pasted pose, so the gun follows a physical hand with no extra code.
* `NpcBase::OnDamage` halves the controller velocity and `speed` on every hit. This lasts one frame (`ApplyVelocity` sets
  the velocity every frame and `NpcBody` sets `speed` every frame it moves). Leave it as it is.
* `Npc::OnDamage` sets `lastDamageCause = CauseOf(Weapon)` first, then `hitPain = pain.Hit(...)`, then fills a
  `PendingHit` from `hitPain`. `TakeHits` (the NPC's own update) tells the mind about every hit (`mind.OnDamaged`) and
  calls `StartPain` only when the level is not None. So a hit with pain None is still noticed by the AI.
* Access: `NpcBase::controller` is protected; `mesh`, `StartStunnedRagdoll()` and `Npc::KnockOut()` are public.
  `KnockOut` keeps the NPC down until it wakes (long); `StartStunnedRagdoll` gets up after about 2 s.
* `pelvisBlendTimer` and `animationStateSaveData` are written to save files (`NpcBase::Serialize` / `Deserialize`).
* Weapons push hitbox bodies directly: `Bullet.cpp` (`AddImpulseAtLocation(hit.hitbody, forward * (Damage + 3) * 10, ...)`
  right after `OnPointDamage`), `weapon_cane.cpp`, `weapon_crucifix.cpp`, `weapon_twinsword.cpp`. On a standing NPC this
  does nothing today (kinematic bodies ignore impulses); on a ragdoll it throws it (keep that, it is the fun part).
* Explosions call `OnRadialDamage(damage, origin, causer, explosion)` (`Entities/Explosion.cpp`).
* Human NPC models: `GameData/models/npc/base.glb`, `guard.glb`, `mobster.glb`, each with a `.skmm` (12 hitboxes:
  pelvis, spine_01, spine_02, neck_01, upperarm_l/r, lowerarm_l/r, thigh_l/r, calf_l/r) and a `.gore`.
  Axis convention in these `.skmm` files: bones run along their local X axis. Arms: right side has negative X offsets
  (`upperarm_r` position x = -0.2), left side positive. Legs: right side positive (`thigh_r` +0.24), left side negative.
  `neck_01`'s box (0.25 m cube, 0.17 m along the bone) covers the head and has `damageMultiplier` 5.
* The skeleton (same 21 joints in all three models): `root` -> `pelvis` -> (`spine_01` -> `spine_02` -> `spine_03` ->
  (`neck_01` -> `head`, `clavicle_l` -> `upperarm_l` -> `lowerarm_l` -> `hand_l`, `clavicle_r` -> `upperarm_r` ->
  `lowerarm_r` -> `hand_r` -> `weapon`), `thigh_l` -> `calf_l` -> `foot_l`, `thigh_r` -> `calf_r` -> `foot_r`).
  **There are no finger, toe (ball) or twist bones.** The file also has two mesh nodes under `root`, one of them named
  `head` like the bone (see pitfall 11).
* Existing clips in `base.glb`: idle, walk/run (+ _l/_r/_b), crouch_*, pistol_*, sword_*, stun, scared, sit_*, slide,
  smoking, stand_up. **No stagger or stumble clips exist.**

### 4.4 AI test harness (`source/Games/StealthAction/Debug/AiTests/`)

* `AiTest.h`: `Ctx` (`Step`, `Wait(seconds)`, `WaitUntil(cond, timeout)`, `HoldsFor(cond, duration)`, `Check(ok, fmt, ...)`,
  `Info`, `Metric(name, value)`, `Abort`), `World` (`SpawnNpc`, `SpawnEntity`, `SnapToFloor`, `FindClearSpot`, ...),
  `Puppet` (the player). `Scenario { name, tier, map = "GameData/maps/aitest.bsp", run, watchKnowledge, timeLimit }`,
  `Register(scenario)`. Fixed step 1/30 s.
* `Scenarios/ScenarioKit.h`: `Kit::CleanRoom(ctx)` (removes NPCs, parks the puppet, returns a floor point),
  `Kit::SpawnGuard(ctx, name, floor, yaw, task, profile)`, `Kit::SpawnTaskPoint(...)`, `Kit::CentreOffset`.
* Each tier has a file in `Scenarios/` with a `RegisterXxxScenarios()` function, called from `ScenarioList.cpp`
  (`RegisterAllScenarios`). Look at `Scenarios/Bodies.cpp` for the pattern.

---

## 5. The design

### 5.1 Files

Engine module, new folder `source/Engine/BodyReaction/`:

| File | Contents |
|------|----------|
| `BodyReactionTypes.h` | `BodyReactionRig`, `BodyReactionTuning`, `BodyRegion`, `ReactionHit`, `FallKind`, `FallRequest`, `BodyReactionState`, `BodyReactionEvent` |
| `BalanceModel.h/.cpp` | disturbance, stability, steps, fall decision |
| `StumbleClips.h/.cpp` | the clip set, foot plant detection (shared cache) |
| `ReactionBudget.h/.cpp` | the 4 slots |
| `ReactiveBody.h/.cpp` | the per-character runtime and the actions |
| `BODY_REACTION_DESIGN.md` | this document |

Engine changes: `SkeletalMesh.hpp/.cpp` (mass, solver overrides, hitbox modes, ragdoll correction),
`SkeletalMesh_AnimationPoseManip.cpp` (new `AnimationPose` functions), `Physics.h/.cpp` (two helpers).

Game changes (StealthAction): `NpcBase.h/.cpp`, `Npc.h/.cpp`, `Bullet.cpp`, `weapon_cane.cpp`, `weapon_crucifix.cpp`,
`weapon_twinsword.cpp`, the three `.skmm` files, a new test tier `Debug/AiTests/Scenarios/Reaction.cpp`.

### 5.2 Per-frame flow (StealthAction NPC with a reaction)

```
NpcBase::AsyncUpdate (worker thread)
  TickTheController, UpdateBrain, PutTheVoiceOnTheHead
  StunInPlace() or MoveThisFrame()      ApplyVelocity: while stumbling, velocity = reaction stumble velocity (+ a bit of the AI's move)
  UpdateAnimations(force while reacting) animator pose -> kept in `animatedPose` (NPCs with a reaction: not pasted here)
  PlaceTheMesh()                         mesh transform of this frame
  UpdateBodyReaction()     NEW           reaction->Update(animatedPose, dt, finalPose):
                                           1. take queued hits and pushes
                                           2. balance model: sway / stumble step / fall
                                           3. stumble: clip legs + foot IK, probes for trip / go over
                                           4. motor targets of powered bodies from the (stumble-layered) pose
                                           5. physics -> pose (rotations only) -> finalPose
                                         paste finalPose (or animatedPose); handle events (fall -> StartStunnedRagdoll + ApplyFallKick)
  UpdateReturnFromRagdoll()              get-up (blend fixed in phase G)
  RefreshHitboxes()                      every frame while the reaction is active
  UpdateWeaponMesh()                     the gun follows the final (physical) hand
```

Physics steps at the start of the next frame: kinematic parents move to this frame's pose (`MoveKinematic`), powered
bodies follow with their motors, and the ragdoll correction (when on) runs inside the next `UpdateHitboxes`.

### 5.3 Rig and tuning structs (`BodyReactionTypes.h`)

```cpp
// The bones this module works with. Defaults are the UE4-style names of the StealthAction humans.
struct BodyReactionRig
{
	hashed_string root = "root";            // skeleton root (its travel is removed from stumble clips)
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
```

`RegionOf(rig, bone)`: pelvis -> Pelvis; spineLower, spineUpper -> Spine; neck, head -> Head; the three arm bones of a side
-> ArmL / ArmR; thigh, calf, foot of a side -> LegL / LegR. Unknown bone -> Spine.

All tuning in one struct with defaults (units in the comments). These defaults are the starting point; the user tunes
them by feel later.

```cpp
struct BodyReactionTuning
{
	// --- Hit reaction (powered bodies) ---
	float hitStrengthMin = 0.25f;        // strength of the hit body right after the hit
	float hitStrengthNear = 0.6f;        // strength of the other bodies of the powered set right after the hit
	float strengthHoldTime = 0.08f;      // s at the low strength
	float strengthRecoverTime = 0.45f;   // s from the low strength back to 1
	int poweredAncestorDepth = 1;        // hitbox parents of the hit body that are powered too (never the pelvis)
	float settleAngle = 6.0f;            // degrees: a body closer than this to its target counts as settled
	float settleAngularSpeed = 1.5f;     // rad/s
	float settleTime = 0.15f;            // s every powered body must stay settled before the region turns kinematic
	float blendOutTime = 0.15f;          // s from physics back to animation
	// Max motor torque in N*m at strength 1, per child bone of the joint (the hitbox bone).
	float torqueSpineLower = 400.0f, torqueSpineUpper = 350.0f, torqueNeck = 80.0f, torqueHead = 50.0f;
	float torqueUpperArm = 120.0f, torqueLowerArm = 70.0f, torqueHand = 20.0f;
	float torqueThigh = 400.0f, torqueCalf = 250.0f, torqueFoot = 80.0f;

	// --- Balance ---
	float hitDisturbanceScale = 1.0f;    // disturbance += horizontal(impulse) / bodyMass * this
	float swayThreshold = 0.12f;         // m of capture distance the body absorbs without a step
	float swayDamping = 6.0f;            // 1/s, how fast a small disturbance dies out
	float stepReach = 0.5f;              // m one step catches at stability 1
	float perStepStabilityCost = 0.12f;
	int maxSteps = 4;
	float maxCapture = 1.3f;             // m: more than this and it falls at once
	float minStabilityToStand = 0.05f;
	float stabilityRegenDelay = 0.6f;    // s after the last hit
	float stabilityRegenRate = 0.5f;     // per s
	float hitStabilityCostLegs = 0.35f, hitStabilityCostPelvis = 0.25f, hitStabilityCostSpine = 0.15f;
	float hitStabilityCostHead = 0.15f, hitStabilityCostArms = 0.05f;
	float hitStabilityReferenceImpulse = 30.0f; // N*s: a hit this strong costs the full amount, weaker ones less
	float stumbleStepTime = 0.32f;       // s per step when there are no stumble clips
	float keepMoveFraction = 0.3f;       // how much of the AI's own walk is kept while stumbling

	// --- Probes (while stumbling) ---
	float probeHeights[3] = { 0.25f, 0.6f, 1.0f }; // m above the feet
	float probeRadius = 0.12f;
	float lookaheadTime = 0.35f;         // s of travel looked ahead (at least 0.3 m) beyond the capsule radius
	float stepHeight = 0.35f;            // m: lower obstacles are ignored (the capsule climbs them)
	float tripMaxHeight = -1.0f;         // m; < 0: height of the calf bone (knee) in the bind pose
	float overMaxHeight = -1.0f;         // m; < 0: height of spineUpper in the bind pose (the middle of the spine)
	float tripMinSpeed = 1.0f, overMinSpeed = 1.0f; // m/s of disturbance needed
	float dropMinDepth = 0.5f;           // m: the floor behind the obstacle is at least this much lower = a drop
	float dropProbeDistance = 0.4f;      // m behind the obstacle's face where the drop is measured
	float wallBounce = 0.2f;             // share of the disturbance into a wall that bounces back
	float wallStabilityCost = 0.15f;

	// --- Fall kicks (set after the switch to ragdoll) ---
	float fallSpin = 1.5f, tripSpin = 3.0f, overSpin = 4.0f; // rad/s, top of the body tips along the fall direction
	float tripLegSlow = 0.3f;            // leg bodies keep this much of their velocity on a trip
	float overForwardSpeed = 2.0f;       // m/s at least, along the fall direction
	float overClearMargin = 0.15f;       // m above the obstacle top the pelvis is helped to
	float overAssistTime = 0.6f;         // s the help lasts at most
	float overAssistAccel = 8.0f;        // m/s^2 upward help while the pelvis is still below the top
	float overFriction = 0.05f;          // friction of the NPC's bodies while going over (restored after)
	bool assistWithoutDrop = true;       // help over a table too (no drop behind it)

	// --- Aim ---
	float aimDisturbanceScale = 1.0f;

	// --- Stumble clips ---
	float balancingCapture = 0.08f;      // m of capture distance from which the NPC counts as balancing (section 5.5)
	bool crouchedFallsWhenBalancing = true; // a crouched NPC that starts balancing falls

	const char* stumbleClipFile = "GameData/animations/npc/stumble.glb";
	// Stand-ins until the stumble clips exist (section 5.8): clips of this file, in the order f, b, l, r.
	const char* fallbackClipFile = "GameData/models/npc/base.glb";
	const char* fallbackSmallClips[4] = { "walk", "walk_b", "walk_l", "walk_r" };
	const char* fallbackBigClips[4] = { "run", "run_b", "run_l", "run_r" };
	float bigStumbleCapture = 0.45f;     // m: from here on the big clip of a direction is used
	float plantHeight = 0.04f;           // m above the lowest foot height of a clip = foot planted
	float footIkBlendTime = 0.05f;
	float ikReleaseStretch = 0.98f;      // planted foot let go when the leg would need more than this share of its length
	float stumbleUpperBodyWeight = 0.4f; // how much of the clip's spine the upper body takes (the rest stays the aim pose)
	float clipBlendIn = 0.1f, clipBlendOut = 0.2f;
};
```

### 5.4 Events and state

```cpp
enum class BodyReactionState : uint8_t { Upright, Reacting, Stumbling, FallPending, Fallen };
enum class FallKind : uint8_t { BalanceLost, Trip, Over, Forced };

struct ReactionHit { std::string bone; vec3 point = vec3(0.0f); vec3 impulse = vec3(0.0f); }; // world, N*s

struct FallRequest
{
	FallKind kind = FallKind::BalanceLost;
	vec3 direction = vec3(0.0f);   // horizontal, normalised
	float speed = 0.0f;            // m/s (the disturbance)
	vec3 obstaclePoint = vec3(0.0f); // Over / Trip: where the probe hit
	float obstacleTopY = 0.0f;     // Over: world height of the obstacle's top
	bool hasDrop = false;          // Over: a drop behind the obstacle
};

enum class BodyReactionEventType : uint8_t { StumbleStarted, StumbleEnded, FallRequested, WallImpact };
struct BodyReactionEvent { BodyReactionEventType type; FallRequest fall; };
```

* **Upright**: nothing simulated. **Reacting**: some bodies powered, no steps. **Stumbling**: steps (with or without
  powered bodies). **FallPending**: a fall was requested this frame; the owner must switch to ragdoll and call
  `ApplyFallKick`. **Fallen**: the mesh is a ragdoll (knockdown); the reaction only runs the fall assist, then waits for
  `OnStoodUp()`.

### 5.5 The balance model (`BalanceModel`)

State: `vec3 disturbance` (horizontal, y always 0), `float stability = 1`, `int stepsTaken`, `float regenDelayLeft`,
`float stepTimer`.

* `AddHit(region, impulse)`: `disturbance += XZ(impulse) / rig.bodyMass * hitDisturbanceScale`;
  `stability -= cost(region) * min(1, length(impulse) / hitStabilityReferenceImpulse)`; `regenDelayLeft = stabilityRegenDelay`.
* `AddPush(velocity)`: `disturbance += XZ(velocity)`; `regenDelayLeft = stabilityRegenDelay`.
* `Capture() = length(disturbance) * sqrt(comHeight / 9.81f)`, `comHeight` = bind-pose height of the pelvis bone (model
  space y; measure once in the `ReactiveBody` constructor with `AnimationPose::GetModelSpaceTransforms` on the rest pose).
* `Update(dt)` returns one of `None, StartStumble, Fall`:
  1. Regeneration: if `regenDelayLeft > 0` count it down, else if not stumbling `stability = min(1, stability + stabilityRegenRate * dt)`.
  2. Not stumbling: if `Capture() > maxCapture` -> Fall. Else if `Capture() > swayThreshold` -> StartStumble
     (`stepsTaken = 0`, `stepTimer = 0`). Else `disturbance *= exp(-swayDamping * dt)`.
  3. Stumbling: nothing here; the stumble calls `ConsumeStep()` at each step.
* `ConsumeStep()` returns `Recovered`, `Continue` or `Fall`:
  `reach = stepReach * stability`; `newCapture = max(0, Capture() - reach)`; scale `disturbance` to the length that gives
  `newCapture` (same direction); `stability -= perStepStabilityCost`; `++stepsTaken`.
  If `newCapture <= swayThreshold` -> Recovered. Else if `stability <= minStabilityToStand` or `stepsTaken >= maxSteps`
  -> Fall. Else Continue.
* `AddWallImpact(normal)`: the part of `disturbance` going into the wall (`dot(d, normal) < 0`) is replaced by
  `-wallBounce` times itself; `stability -= wallStabilityCost`.
* `Reset()`: everything back to the start values.

Worked example (defaults, comHeight 1.0 m): a push at 2 m/s = capture 0.64 m. Healthy: steps catch 0.5 m, then
0.44 m -> recovered after 2 steps. After two 30 N*s chest hits (stability 0.7): 0.35, 0.29 -> recovered after 2 steps
(barely). After two leg hits (stability 0.3): 0.15, 0.09, 0.03 -> stability 0 on the third step -> falls. Stacking needs no
special case.

### 5.6 The hit reaction (powered bodies)

When a hit is taken (in `ReactiveBody::Update`, from the queue):

1. Balance: `balance.AddHit(RegionOf(bone), impulse)`.
2. If the hit bone is a leg bone (LegL / LegR): no powered bodies for the legs (they stay animated, the balance model and
   the stumble do the rest). Instead the powered set is `{spineLower}` and its hitbox subtree (spine_02, neck, head,
   arms), all at `hitStrengthNear`, and the impulse is applied to `spineLower` at 30 % of its size. This is the upper
   body flinching from a leg hit.
3. Otherwise ask the budget for a slot (`ReactionBudget::TryAcquire(this)`, section 5.10). No slot: stop here (balance
   only).
4. Powered set = the hit body + its hitbox subtree + up to `poweredAncestorDepth` hitbox ancestors, never the pelvis and
   never leg bones. Examples with depth 1: hit `upperarm_l` -> upperarm_l, lowerarm_l, hand_l, spine_02. Hit `spine_02`
   -> spine_02, neck_01, head, both arms, spine_01. Hit `head` -> head, neck_01. Hit `pelvis` -> spine_01 and its subtree
   (pelvis itself stays kinematic).
5. Bodies of the set that are kinematic: `mesh->SetHitboxMode(bone, HitboxMode::Powered)` (phase D; this also gives
   them their current animation velocity). Then `Physics::AddImpulseAtLocation(hitBody, impulse, point)`.
6. Strength envelope per powered body, restarted by every hit: the hit body starts at `hitStrengthMin`, the others at
   `hitStrengthNear` (a body that is already weaker keeps the weaker value). Strength stays for `strengthHoldTime`, then
   rises to 1 over `strengthRecoverTime` (smoothstep).
7. Every frame, for each powered body: motor target = its animated rotation relative to its hitbox parent's animated
   rotation (model space of the pose after stumble layering): `rel = inverse(parentModelRot) * childModelRot`;
   `mesh->SetHitboxMotor(bone, rel, torqueFor(bone) * strength)`.
8. Settling: a powered body is settled when its strength is 1, the angle between its body rotation and its animated world
   rotation is under `settleAngle` and its angular speed is under `settleAngularSpeed`. When every powered body has been
   settled for `settleTime`, the region blends out: the physics weight goes 1 -> 0 over `blendOutTime`, then all of them
   go back to `HitboxMode::Kinematic`. A new hit during the blend-out sets the weight back to 1.
9. When nothing is powered and the NPC is not stumbling: `ReactionBudget::Release(this)`.

Physics to pose (every frame while anything is simulated): for each simulated body
`modelRot = inverse(meshWorldRotation) * bodyRotation`, weight = the region's physics weight. Then
`AnimationPose::SetModelRotationsInPlace(rootNode, pose, rotations, weights, "", mat4(1))` (phase C). Only rotations are
taken from physics; bone lengths stay the skeleton's, so nothing stretches. Bones without a body (`root`, the clavicles,
`spine_03`, `weapon`) keep their animated local transform and simply follow.

**Aim disturbance:** `AimDisturbance()` = `bodyRotation(weaponHand) * inverse(animatedWorldRotation(weaponHand))`,
slerped from identity by `aimDisturbanceScale`; identity when the weapon hand is not simulated.

**Not affected by hits:** the bullet's own `AddImpulseAtLocation` in `Bullet.cpp` (and the melee weapons) must not push
a standing NPC's powered bodies a second time: phase F guards those calls with `mesh->InRagdoll`.

### 5.7 The stumble

Starts when the balance model says StartStumble. State `Stumbling`, event `StumbleStarted`.

**Movement:** the capsule moves with `StumbleVelocity() = disturbance`; the owner adds `keepMoveFraction` of the AI's
own walk velocity (section 8.2). The NPC keeps facing and aiming as its AI says.

**Crouched:** the owner tells the module every frame before `Update` whether the NPC is crouched (`SetCrouched(bool)`).
If it is crouched and `crouchedFallsWhenBalancing`, then in the frame it starts balancing (`IsBalancing()` turns true)
it falls instead: fall request of kind BalanceLost, direction = the disturbance's direction (the mesh's backward
direction if the disturbance is zero), speed = the disturbance's length.

**Steps without any clips (last resort, only when neither the stumble file nor the stand-in clips could be loaded):**
the locomotion animator already plays walk or strafe clips from the capsule velocity, so the legs walk along. Every
`stumbleStepTime` seconds call `balance.ConsumeStep()`.

**Steps with clips** (the stumble clips, or their stand-ins from section 5.8; the steps below are the same for both):
1. Direction label from the disturbance relative to the mesh facing: `f = dot(dir, MathHelper::GetForwardVector(mesh->Rotation))`,
   `r = dot(dir, MathHelper::GetRightVector(mesh->Rotation))`; the largest of `f, -f, r, -r` picks `f / b / r / l` (the
   way the body travels). Size: `small` when `Capture() < bigStumbleCapture`, else `big`. Clip name:
   `stumble_<dir>_<size>`.
2. Playback rate: `clamp(length(disturbance) / clip.averageSpeed, 0.7, 1.5)` (how fast the clip plays; this is not a
   limit on any body's speed).
3. Each frame: sample the clip pose at its time (section 5.8). Remove its horizontal travel: compute the clip's pelvis
   model transform at time t and at time 0, replace the pelvis model x and z with the time-0 values (the capsule does the
   travel), convert back to the pelvis local transform. Also set the `root` bone's local x and z translation to 0 first.
4. Layer it over the animated pose with weight w (blends in over `clipBlendIn`, out over `clipBlendOut` at the end):
   pelvis local, and the `thighL` and `thighR` subtrees fully (`AnimationPose::LayeredLerpInPlace(thigh, ..., 0, w)`),
   the `spineLower` subtree with `w * stumbleUpperBodyWeight` (so the torso leans with the stumble while the arms keep
   aiming).
5. Foot lock: the clip's plant intervals (section 5.8). When a foot's plant starts: store its world target = mesh world
   matrix x the foot's model position in the layered pose, and put its height on the ground: line trace down from
   target + (0, 0.5, 0) to target - (0, 0.5, 0) against `BodyType::World`; on a hit, `target.y = hit.y + footModelY`
   where `footModelY` is the foot's model-space height (the mesh origin is at the feet). During the plant, IK the leg to
   the target: `AnimationPose::ApplyTwoBoneIKInPlace(root, pose, thigh, calf, foot, targetModel, weight)` with the
   target converted to model space each frame. The weight blends in and out over `footIkBlendTime`. Let go early when
   the distance thigh -> target is more than `ikReleaseStretch` x (thigh length + calf length).
6. Each plant start (either foot, after the first 0.05 s of the clip) is one step: `balance.ConsumeStep()`.
7. Recovered: let the clip finish blending out, then state Upright (or Reacting if bodies are still powered), event
   `StumbleEnded`, `stepsTaken` reset. Continue but the clip ended: start the `small` clip of the current direction.
   Fall: request a fall of kind BalanceLost.

**Probes (every frame while stumbling, with or without clips):**
* `dir = normalize(disturbance)`, `speed = length(disturbance)`, `feetY = Position.y - controller->height / 2`,
  `reach = controller radius + max(0.3, speed * lookaheadTime)`. Use the controller's radius from `CharacterController`
  (look up the member name there).
* For each height h in `probeHeights`: `Physics::SphereTrace(start, start + dir * reach, probeRadius, BodyType::World)`
  with `start = (Position.x, feetY + h, Position.z)`. Take the first height that hits.
* Obstacle top: line trace down from `hit.position + dir * 0.05 + (0, overMaxHeight + 0.1, 0)` (feet-relative, i.e. y =
  `feetY + overMaxHeight + 0.1`) to `y = feetY`. `top = hitY - feetY`. No hit (nothing under the start point, or the
  start point is inside geometry) means the obstacle is taller than `overMaxHeight`: a **wall**.
* Classify:
  * `top <= stepHeight`: ignore.
  * `top <= tripMaxHeight` and `speed >= tripMinSpeed`: **Trip** -> fall request (kind Trip).
  * `top <= overMaxHeight` and `speed >= overMinSpeed`: **Over**. Drop check: line trace down from
    `hit.position + dir * dropProbeDistance` at height `feetY + top + 0.1` to `feetY - 3`; `hasDrop` = no hit or the hit is
    more than `dropMinDepth` below `feetY`. Fall request (kind Over, `obstacleTopY = feetY + top`).
  * Otherwise (a wall, or too slow): `balance.AddWallImpact(hit.normal)`, event `WallImpact` (at most once per 0.3 s).
* Tall NPC or short NPC: the derived heights (`tripMaxHeight`, `overMaxHeight` < 0) come from the model's bind pose, so they
  scale with the skeleton.

### 5.8 Stumble clips (`StumbleClips`)

* One file, `tuning.stumbleClipFile`, eight clips: `stumble_f_small`, `stumble_f_big`, `stumble_b_small`, `stumble_b_big`,
  `stumble_l_small`, `stumble_l_big`, `stumble_r_small`, `stumble_r_big`. `f` = the body travels forward (pushed from
  behind), `b` = travels backward (pushed from the front), `l` / `r` = travels to its left / right.
* **Stand-ins until the user's clips exist (Q3):** if `stumbleClipFile` does not exist or lacks any of the eight
  clips, load `fallbackClipFile` instead and use `fallbackSmallClips[dir]` / `fallbackBigClips[dir]` (dir order f, b, l,
  r) in place of `stumble_<dir>_small` / `_big`. They are played once, not looping, through exactly the same steps
  (travel removal, layering, plant detection, foot lock, step counting). Log once which file is used. When the user drops
  `stumble.glb` in, it is picked up with no code change.
* Check the stand-ins once (log of the analysis): each clip's pelvis travel should point the way its label says
  (`walk_l`: to the character's left, and so on). If the travel is zero (clips made in place), the label cannot be
  checked: say so in the report. If it points the other way, swap the two names in the table and say so.
* If neither file gives a clip for a direction: that direction uses the last resort of section 5.7. Never crash, log once.
* Each `ReactiveBody` owns one `Animation` object (engine class, a `SkeletalMesh` that is never drawn), created and loaded
  in `ReactiveBody::LoadAssets` the same way as `getFromRagdollAnimation` in `NpcBase::LoadAssets`
  (`new Animation(owner)`, `LoadFromFile(path)`; delete it in the destructor). Playback during a stumble, exactly like the
  get-up does it: `PlayAnimation(name, false, 0)` when the clip starts, then each frame `Update(rate)` (rate = the
  playback rate of section 5.7) and `GetAnimationPose()`; the clip time is `GetAnimationTime()`; the clip has ended when
  `IsAnimationPlaying()` is false.
* Analysis, once per file (static cache keyed by the path, guarded by a mutex, filled in `LoadAssets` on the main
  thread): for each clip, `PlayAnimation(name, false, 0)`, then sample at 60 Hz with `SetAnimationTime(t)`,
  `Update(0.0f)`, `GetAnimationPose()` (t from 0 to the duration; the sample at the duration is the last one, the clip
  stops there). For each sample get the model-space positions of `footL`, `footR`, `pelvis`
  (`AnimationPose::GetModelSpaceTransforms`). Store: duration, `minFootY` (lowest foot height of the clip), per foot the
  intervals where `footY < minFootY + plantHeight` (planted), and `averageSpeed` = horizontal pelvis distance between the
  first and last sample / duration (if that is under 0.2 m/s use 1.0 m/s; then the clip has no travel in it and the
  rate is fitted to 1 m/s).

### 5.9 Falls

A fall is requested by the balance model (BalanceLost), the probes (Trip, Over), or from outside (`ForceFall`, the pain
ladder's knockdown: kind Forced). `Update` then sets state `FallPending`, emits `FallRequested` and returns without
pasting a pose. The owner, in the same frame:

1. calls its own knockdown (StealthAction: `StartStunnedRagdoll()`, which calls `mesh->StartRagdoll()`),
2. calls `reaction->ApplyFallKick(request)`.

`ApplyFallKick` (state becomes `Fallen`), on every active body of the mesh:
* Horizontal velocity along `direction`: if the body's speed along `direction` is lower than `request.speed`, raise it
  to `request.speed` (keep the other components).
* Spin: add angular velocity `cross(up, direction) * spin` to pelvis, spine_01 and spine_02, where `up = (0,1,0)` and
  spin = `fallSpin` (BalanceLost, Forced), `tripSpin` (Trip), `overSpin` (Over). (`cross(up, dir)` turns the top of the
  body towards `dir`.)
* Trip: also multiply the velocity of thigh, calf and foot bodies by `tripLegSlow`.
* Over (and `hasDrop` or `assistWithoutDrop`):
  * along `direction`, at least `overForwardSpeed`;
  * upward: `vUp = sqrt(2 * 9.81 * max(0, obstacleTopY + overClearMargin - pelvisY))`; pelvis, spine_01, spine_02 get
    `velocity.y = max(velocity.y, vUp)`;
  * friction of every body of the NPC to `overFriction` (`BodyInterface::SetFriction`, through a new `Physics::SetFriction`
    helper); remember to restore 0.9 when the assist ends;
  * start the assist timer.
* Assist (in the following `Update` calls while `Fallen`, at most `overAssistTime`): while the pelvis has not passed the
  obstacle (`dot(pelvis - obstaclePoint, direction) < 0.1`) and is below `obstacleTopY + overClearMargin`, add
  `overAssistAccel * dt` to the pelvis's upward velocity. When it has passed, or the time is up: restore the friction,
  stop.
* `OnStoodUp()` (the owner calls it when the get-up has finished): `balance.Reset()`, state Upright.

No velocity is ever capped or clamped (rule 5).

### 5.10 Budget (`ReactionBudget`)

Static, mutex-guarded list of at most `maxActive = 4` holders (`ReactiveBody*`). `TryAcquire(body)`: true if the body
already holds a slot or a slot is free (then it takes it). `Release(body)`. `ReactiveBody`'s destructor and `Reset()`
release. A body holds its slot while anything is powered. Stumbling and falling do not need a slot.

### 5.11 `ReactiveBody` API

```cpp
class ReactiveBody
{
public:
	ReactiveBody(Entity* owner, SkeletalMesh* mesh, CharacterController* controller,
		const BodyReactionRig& rig, const BodyReactionTuning& tuning);
	~ReactiveBody();

	void LoadAssets();   // main thread, after mesh->CreateHitboxes(): stumble clips, bind-pose heights

	// Any thread; queued (mutex) and taken by the next Update.
	void Hit(const ReactionHit& hit);
	void Push(const vec3& velocity);          // m/s, horizontal part used
	void ForceFall(const vec3& direction, float speed);

	// Owner's update, after the animator pose and this frame's mesh transform are known.
	// True: `outPose` must be pasted. False: paste `animatedPose` as usual.
	bool Update(const AnimationPose& animatedPose, float dt, AnimationPose& outPose);

	BodyReactionState State() const;
	bool IsActive() const;                    // anything but Upright
	// Stumbling, or the capture distance is at least tuning.balancingCapture (decision 15). The owner then blocks
	// crouching and running.
	bool IsBalancing() const;
	void SetCrouched(bool crouched);          // owner, every frame before Update
	vec3 StumbleVelocity() const;             // zero unless Stumbling
	quat AimDisturbance() const;
	std::vector<BodyReactionEvent> TakeEvents();

	void ApplyFallKick(const FallRequest& request); // owner switched to ragdoll
	void EnterFallen();                       // owner went to ragdoll on its own (pain knockdown, death)
	void OnStoodUp();                         // get-up finished
	void Reset();                             // teleport, load, death: everything off, bodies kinematic, slot released
};
```

`Update` must do nothing (return false, clear the queues, `Reset()`) while `EngineMain::MainInstance->SimulatingGameTicks`
is true (fast-forwarded ticks at 5 to 20 Hz would explode the physics).

---

## 6. Phases

### Phase 0: test tier scaffold

1. New file `source/Games/StealthAction/Debug/AiTests/Scenarios/Reaction.cpp` with `RegisterReactionScenarios()` (tier
   `"reaction"`), same `#ifndef DISTRIBUTION` guard and includes as `Bodies.cpp`. Declare and call it in
   `ScenarioList.cpp`. Add `"reaction"` to the tier list in the comment of `AiTest.h`.
2. Helpers in an anonymous namespace in `Reaction.cpp`:
   * `Body* SpawnStaticBox(const glm::vec3& centre, const glm::vec3& size)` (via `Physics::CreateBoxBody`, section 4.2)
     and a list of spawned boxes destroyed at the end of each scenario.
   * `float MaxJointGap(SkeletalMesh& mesh, const std::vector<std::string>& bones)`: for each listed hitbox bone that has
     a constraint (`mesh.GetConstraintByHitboxName(bone)` not null), cast it to `JPH::SwingTwistConstraint*` after
     checking `GetSubType() == JPH::EConstraintSubType::SwingTwist`; joint point on the parent =
     `constraint->GetBody1()->GetCenterOfMassTransform() * constraint->GetLocalSpacePosition1()`, on the child =
     `constraint->GetBody2()->GetCenterOfMassTransform() * constraint->GetLocalSpacePosition2()`; return the largest
     distance. Skip constraints that are not enabled. Keep the list of the 12 (later 17) hitbox names in one constant.
   * `bool AllFinite(SkeletalMesh& mesh)`: every hitbox body position and velocity is finite.
3. One placeholder scenario `reaction_smoke` that spawns a guard (`Kit::CleanRoom`, `Kit::SpawnGuard`), waits 2 s and
   checks `AllFinite`.

**Acceptance:** configure, build, `run_ai_tests.ps1 -Filter reaction` passes. Record the regression baseline
(`-Filter combat,bodies`).

### Phase A: masses, new hitboxes, solver iterations

**A1. Use the hitbox mass.** `SkeletalMesh::CreateHitbox`: pass `data.mass` as the `Mass` argument of
`Physics::CreateHitBoxBody`. (Q1: this changes every game whose `.skmm` has masses.)

**A2. Solver iterations for ragdolls only.** New public fields on `SkeletalMesh` (next to `RagdollPoseFollowStrength`):
```cpp
int RagdollVelocitySteps = 0;   // 0: the physics default. Set before CreateHitboxes.
int RagdollPositionSteps = 0;
```
In `CreateHitboxes`, if a value is > 0: for every created constraint call `SetNumVelocityStepsOverride` /
`SetNumPositionStepsOverride`, and for every hitbox body `body->GetMotionProperties()->SetNumVelocityStepsOverride(...)` /
`SetNumPositionStepsOverride(...)`. With 0 nothing changes (other games untouched). StealthAction's `NpcBase::LoadAssets`
sets 10 and 4 before `mesh->CreateHitboxes(this)` (done in phase F, or here already, both fine).

**A3. New hitboxes** in `GameData/models/npc/base.glb.skmm`, `guard.glb.skmm`, `mobster.glb.skmm` (StealthAction).
Add five entries and change the masses of all entries:

| boneName | parentBone | mass (kg) | twistParameters (min, max, cone) | constraintRotation | damageMultiplier |
|----------|------------|-----------|----------------------------------|--------------------|------------------|
| pelvis | (none) | 11 | unchanged | unchanged | unchanged |
| spine_01 | pelvis | 10 | unchanged | unchanged | unchanged |
| spine_02 | spine_01 | 14 | unchanged | unchanged | unchanged |
| neck_01 | spine_02 | 2 | unchanged | unchanged | 5 (unchanged) |
| **head** | neck_01 | 4.5 | (-50, 50, 40) | (0, 0, -90) | 5 |
| upperarm_l / _r | spine_02 | 2.2 | unchanged | unchanged | unchanged |
| lowerarm_l / _r | upperarm | 1.4 | unchanged | unchanged | unchanged |
| **hand_l / hand_r** | lowerarm_l / _r | 0.5 | (-30, 30, 45) | (0, 0, -90) | 1 |
| thigh_l / _r | pelvis | 8 | unchanged | unchanged | unchanged |
| calf_l / _r | thigh | 3.5 | unchanged | unchanged | unchanged |
| **foot_l / foot_r** | calf_l / _r | 1.0 | (-15, 15, 30) | (0, 0, -90) | 1 |

Sizes and positions of the new boxes come from the bind pose; measure them, do not guess. The skeleton has no finger
or toe bones (section 4.3), so the end of each new box is built from the bones that exist:
1. Temporary log (remove it after this step): in `SkeletalMesh::CreateHitboxes`, right after the
   `animator.ApplyBonePoseArray(...)` line, log for the bones `lowerarm_l`, `hand_l`, `lowerarm_r`, `hand_r`, `calf_l`,
   `foot_l`, `calf_r`, `foot_r`, `thigh_l`, `thigh_r`, `neck_01`, `head`: the decomposed `GetBoneMatrix(bone)`
   (`Position`, `RotationQuaternion`, `Scale`). Run the game headless once with a level that has a guard (for example
   `run_ai_tests.ps1 -Filter reaction_smoke -Runs 1`) and copy the numbers from the log. Check them: `head` must be about
   0.1 to 0.2 m above `neck_01` and both at about 1.5 to 1.8 m (if `head` is somewhere else, the name points at the mesh
   node of the same name: stop and ask); the feet at about 0.05 to 0.15 m.
2. Directions in mesh space (all from the logged positions, scale ignored):
   * right `R = normalize(XZ(thigh_r - thigh_l))`, up `U = (0, 1, 0)`, forward `F = normalize(cross(U, R))`.
   * Hand of a side: start `B = hand`, end `E = hand + normalize(hand - lowerarm) * 0.17`.
   * Foot of a side: start `B = foot` (the ankle), end `E = (foot.x, 0.02, foot.z) + F * 0.16` (toes on the floor in
     front of the ankle).
   * Head: start `B = head`, end `E = head + normalize(head - neck_01) * 0.22`.
3. For each new box: `mid = (B + E) / 2`. With `P`, `Q` = the decomposed position and rotation of the box's own bone:
   `localCentre = inverse(Q) * (mid - P)` -> the entry's `position`. `localAxis = inverse(Q) * normalize(E - B)`; the
   component of `localAxis` with the largest absolute value is the box's long axis: its size = `|E - B|`; the other two
   sizes: hand 0.09 (across the palm) x 0.05, foot 0.10 x 0.09, head 0.20 x 0.22 (front to back). If `localAxis` is more
   than 20 degrees away from that axis, the box needs a `rotation`: stop and ask, with the numbers.
4. Shrink `neck_01` so it no longer covers the head: its long axis is the local axis its current `position` offset lies
   on (x). New size along it = `|head - neck_01|`, new position along it = half that, with the sign of the current
   offset; the other two sizes and the rest of the entry unchanged.
5. The three `.skmm` files share the skeleton; measure on `base`, then check that `guard` and `mobster` give the same
   numbers within 1 cm (they are the same rig). If they do not, measure each.
6. Check (scenario `reaction_rig_bodies`, below), with the guard standing in its idle pose, world positions of the
   bodies' centres of mass (`body->GetCenterOfMassPosition()`) against the bones (`GetBoneMatrixWorld`):
   * hand body: 3 to 15 cm from the `hand` bone, and `dot(COM - hand, hand - lowerarm) > 0` (past the wrist);
   * foot body: lower than the `foot` bone, less than 0.12 m above the floor, and in front of the ankle
     (`dot(COM - foot, GetForwardVector(mesh->Rotation)) > 0`);
   * head body: higher than the `neck_01` bone and within 0.2 m of the `head` bone.

Gore: the `.gore` files name bones by their skeleton names (`"head": "head"`), and the bullet trace now reports `head`,
`hand_*`, `foot_*` as the hit bone. Run the gore look test once for a head hit and a hand hit (see the gore memory /
`GORE_IMPLEMENTATION.md`) and report what it shows; do not change gore code in this phase.

**Acceptance:** build; `-Filter reaction,combat,bodies` with no new failures; a new scenario `reaction_rig_bodies`
that spawns a guard and checks that `FindHitboxByName` finds all 17 bodies and that each new box passes the check of A3.6;
a scenario `reaction_ragdoll_rest` that knocks a guard down (`npc.KnockOut()`) on flat floor and checks after 3 s:
`AllFinite`, `MaxJointGap < 0.05`.

### Phase B: ragdoll correction (`SkeletalMesh`)

New public struct and field:
```cpp
struct RagdollCorrectionSettings
{
	bool enabled = false;
	float jointGapTolerance = 0.02f;   // m of joint separation that is left alone
	float wallMargin = 0.03f;          // m kept between a corrected body and the wall
	bool fixTunnelling = true;         // a chain root went through a wall since its last good position
	bool fixLimbsThroughWalls = true;  // a body is on the other side of a wall from its joint
	bool fixStretch = true;            // a joint came apart
	bool renderWithoutStretch = true;  // the drawn ragdoll takes rotations from the bodies, lengths from the skeleton
};
RagdollCorrectionSettings RagdollCorrection;
```

Additions to `HitboxBinding`: `int parent = -1` (index of the hitbox parent's binding), `vec3 lastGoodPosition`,
`bool hasLastGood = false`, `quat restRelative` (child rotation relative to the parent in the rest pose, stored in
`CreateHitboxes` after the bodies are placed: `inverse(parentRot) * childRot`), `float halfThickness` (smallest half
size of the box). `RefreshHitboxBindings` fills `parent` from `metaData.hitboxes` and keeps a parent-first order
(`std::vector<int> bindingOrder`: roots first, then children of already listed ones).

New private function `void CorrectRagdollBodies()`, called at the very start of the `InRagdoll` branch of
`UpdateHitboxes` (and, from phase D on, also in the non-ragdoll branch when bodies are simulated), only if
`RagdollCorrection.enabled` and `Time::DeltaTimeF > 0` and not `SimulatingGameTicks`.

Skip bindings that are inactive, kinematic, or whose constraint is not in the world. Skip everything if no simulated
body is awake (`body->IsActive()`). Walk `bindingOrder`:

* **Chain roots** (no parent, or the parent is kinematic):
  * Tunnelling (`fixTunnelling`, only for a body with no parent at all, i.e. the pelvis in a full ragdoll): if
    `hasLastGood`, `hit = Physics::LineTrace(lastGoodPosition, currentCOM, BodyType::World)`. If it hits: the body went
    through a wall. `safe = hit.position + hit.normal * (wallMargin + halfThickness)`, `delta = safe - currentCOM`. Move
    this body and **all its descendants** by `delta` (positions only), and for each moved body remove the velocity part
    going into the wall: `if (dot(v, n) < 0) v -= dot(v, n) * n`. Otherwise `lastGoodPosition = currentCOM`,
    `hasLastGood = true`.
* **Every body with a simulated parent or a kinematic parent** (i.e. every simulated non-root and every chain root that
  has a parent):
  * `pivotP = parent.GetCenterOfMassTransform() * constraint->GetLocalSpacePosition1()` (world joint point on the parent).
  * Limb through a wall (`fixLimbsThroughWalls`): `hit = LineTrace(pivotP, childCOM, BodyType::World)`. If it hits:
    `d = childCOM - pivotP`, `n = hit.normal`; if `dot(d, n) < 0`: `d2 = d - 2 * dot(d, n) * n` (mirror to the pivot's
    side), `R = rotation from d to d2` (use the existing helper if there is one in `MathHelper`; else the
    `rotationBetweenVectors` lambda of `ApplyFABRIK` as a model). Rotate the child **and its descendants** about `pivotP`:
    `pos = pivotP + R * (pos - pivotP)`, `rot = R * rot`, `v = R * v` then remove the into-wall part as above,
    `w = R * w`. Trace again from `pivotP` to the new COM; if it still hits (a corner), fold: target rotation
    `parentRot * restRelative`, `R = target * inverse(childRot)`, rotate the subtree about `pivotP` with it.
  * Stretch (`fixStretch`): `pivotC = child.GetCenterOfMassTransform() * constraint->GetLocalSpacePosition2()`,
    `gap = pivotC - pivotP`. If `length(gap) > jointGapTolerance`: `corr = -gap * (1 - jointGapTolerance / length(gap))`.
    If `LineTrace(childCOM, childCOM + corr, BodyType::World)` hits, skip (the next frame's wall check folds it).
    Otherwise move the child and its descendants by `corr`. Velocity: `gapDir = normalize(gap)`,
    `vParent = parent.GetPointVelocity(pivotP)`; for the child and its descendants:
    `rel = dot(v - vParent, gapDir); if (rel > 0) v -= rel * gapDir`.
  * After any change to a joint: `constraint->ResetWarmStart()`.
* Write positions and rotations with `Physics::SetBodyPositionAndRotation(body, pos, quat)` (it activates the body);
  remember that a body's *position* is its origin (the joint), not its COM: convert with the body's own COM offset
  (`origin = newCOM - rot * localCOMOffset`, where `localCOMOffset = inverse(rot) * (COM - origin)` measured before the
  move) or rotate/translate the origin directly with the same formulas (rigid moves keep the offset).

**Render without stretch** (`renderWithoutStretch`): in the `InRagdoll` branch of `UpdateHitboxes`, instead of building
world matrices for every body and calling `ApplyWorldSpaceBoneTransforms`, build:
`modelRotations[bone] = rotation of (inverse(GetWorldMatrix()) * bodyWorldMatrix)` for every active body except the root
body, and the root body's full model matrix (with its `defaultBoneScale`). Then take a copy of the current local pose
(`GetAnimationPoseRef()`), call `AnimationPose::SetModelRotationsInPlace(GetRootNode(), pose, modelRotations, {},
rootBone, rootModelMatrix)` (phase C; implement phase C's function first if you do B after C, or do C before B) and
`PasteAnimationPose(pose)`. With the setting off, the old code runs unchanged.

StealthAction turns it on in `NpcBase::LoadAssets` (`mesh->RagdollCorrection.enabled = true;`).

**Acceptance (scenarios in `Reaction.cpp`):**
* `reaction_ragdoll_wall_stretch`: guard on flat floor, a static wall box 3 m wide, 3 m high, 0.1 m thick, 0.4 m in
  front of it. Knock it down (`npc.KnockOut()`), wait 0.2 s, then apply an impulse of 300 N*s towards the wall to
  `lowerarm_r` and 150 N*s to `hand_r` (`Physics::AddImpulse`). Wait 2 s. Checks: `AllFinite`; `MaxJointGap < 0.05`; no
  hitbox COM is on the far side of the wall (`dot(COM - wallFrontFace, wallNormal) > -0.05` for every body).
  `Metric("max_gap", ...)`.
* The same with `RagdollCorrection.enabled = false` as `reaction_ragdoll_wall_stretch_off`: no checks except
  `AllFinite`, only `Metric`s (to show the difference).
* `reaction_ragdoll_impulse_storm`: knocked down guard in the open, 10 impulses of 400 N*s on random bodies in random
  directions over 1 s. After 3 s: `AllFinite`, `MaxJointGap < 0.05`.
* Regression smoke: no new failures.

### Phase C: `AnimationPose` additions (`SkeletalMesh.hpp` + `SkeletalMesh_AnimationPoseManip.cpp`)

**C1. Model-space transforms of all bones, one pass:**
```cpp
// Model-space matrix of every bone of the pose (bones the pose lacks use the identity, like GetModelSpaceTransform).
static void GetModelSpaceTransforms(roj::BoneNode* rootNode, const AnimationPose& pose,
	std::unordered_map<hashed_string, glm::mat4>& out);
```
Walk `topo->traversal` parent-first: `model[i] = parent == -1 ? local[i] : model[parent] * local[i]`.

**C2. Two-bone IK in place:**
```cpp
// Turns upper (e.g. thigh) and middle (calf) so that end (foot) reaches targetPosition (model space), bending in the plane
// the input pose bends in. End keeps its model-space rotation (a planted foot keeps its angle) unless endModelRotation is
// given. weight 0..1. Does nothing when middle is not the skeleton child of upper or end not the child of middle.
static void ApplyTwoBoneIKInPlace(roj::BoneNode* rootNode, AnimationPose& pose,
	const hashed_string& upper, const hashed_string& middle, const hashed_string& end,
	const glm::vec3& targetPosition, float weight, const glm::quat* endModelRotation = nullptr);
```
Algorithm (model space, positions `A` upper, `B` middle, `C` end, target `T`):
1. `a = |B - A|`, `b = |C - B|`, `c = clamp(|T - A|, |a - b| + 0.001, a + b - 0.001)`, `t = normalize(T - A)`.
2. Bend direction `u` = the part of `B - A` perpendicular to `t`, normalised; if it is shorter than 1e-4, use
   `normalize(cross(cross(t, C - A), t))`, and if that fails too, return unchanged.
3. `cosA = (a*a + c*c - b*b) / (2*a*c)` (clamped to -1..1), `B2 = A + a * (cosA * t + sqrt(1 - cosA*cosA) * u)`,
   `C2 = A + c * t`.
4. `qUpper = rotation from (B - A) to (B2 - A)`; new upper model rotation = `qUpper * upperRot`.
   Middle: its new model position is `B2`; its rotation = `rotation from (qUpper * (C - B)) to (C2 - B2)` times
   `qUpper * middleRot`.
5. End: model rotation = `endModelRotation` if given, else the original end model rotation.
6. Apply `weight` by slerping each new model rotation from the old one; the positions follow.
7. Write back local transforms: `local = inverse(parentModel) * newModel` for upper, middle and end (translations stay
   the local ones; only rotations change).

**C3. Set model rotations without stretching:**
```cpp
// Sets the model-space rotation of the listed bones (slerped from the current one by weights[bone], 1 when missing),
// keeping every bone's local translation and scale, so no bone gets longer. When rootBone is not empty, that bone gets
// rootModelTransform as its whole model transform instead. Bones not listed keep their local transform and follow.
static void SetModelRotationsInPlace(roj::BoneNode* rootNode, AnimationPose& pose,
	const std::unordered_map<hashed_string, glm::quat>& modelRotations,
	const std::unordered_map<hashed_string, float>& weights,
	const hashed_string& rootBone, const glm::mat4& rootModelTransform);
```
Walk parent-first, keep a running `model[i]`: compute `model[i] = model[parent] * local[i]`; if the bone is `rootBone`,
`model[i] = rootModelTransform`; else if it is listed, decompose `model[i]` (`DecomposeBone`), slerp its rotation to the
listed one by the weight, compose again. For changed bones write `local[i] = inverse(model[parent]) * model[i]` (root:
`local = model`).

**Acceptance:** a unit-style check run from a new scenario `reaction_pose_math` (no physics needed): on the guard's rest
pose, (1) `GetModelSpaceTransforms` equals `GetModelSpaceTransform` for 5 bones within 1e-4; (2) IK of the left leg to a
target 10 cm up and 10 cm forward of the foot puts the foot within 5 mm of the target, the thigh and calf lengths
unchanged within 1 mm, the knee on the same side as before (dot of the bend direction with the original > 0), the foot's
model rotation unchanged; (3) `SetModelRotationsInPlace` with a 30 degree turn on `upperarm_l` changes its model
rotation by 30 degrees and leaves every bone's distance to its parent unchanged within 1 mm.

### Phase D: hitbox modes and motors (`SkeletalMesh`, `Physics`)

1. `Physics`: add `MoveKinematic(Body*, vec3 pos, quat rot)` (quaternion overload of the existing one) and
   `SetFriction(Body*, float)`; and an overload `UpdateSwingTwistMotor(constraint, targetRelative, float maxTorque, bool
   on)` that sets the torque limits to `±maxTorque` and the motor states to Position when `on`, Off otherwise. Do not
   change the existing overload.
2. `SkeletalMesh`:
```cpp
enum class HitboxMode : uint8_t { Kinematic, Powered, Limp };
void SetHitboxMode(const hashed_string& bone, HitboxMode mode);   // ignored while InRagdoll
HitboxMode GetHitboxMode(const hashed_string& bone) const;
bool HasSimulatedHitboxes() const;
// Motor of the joint where `bone` is the child: target = rotation relative to its hitbox parent's bone, max torque in N*m.
void SetHitboxMotor(const hashed_string& bone, const quat& targetRelative, float maxTorque);
```
   `HitboxBinding` gets `HitboxMode mode = HitboxMode::Kinematic`.
   * To Powered / Limp (from Kinematic): layer `MOVING`, `Dynamic`, mask `(GroupCollisionTest | HitBox) & ~CharacterCapsule`
     (same as `StartRagdoll`), linear and angular velocity = the binding's measured kinematic velocities, constraint
     enabled if it is in the world. Limp: motor off. Powered: motor on with the last `SetHitboxMotor` values (0 torque
     until set).
   * To Kinematic: `Kinematic`, mask `None`, layer `TRACE_ONLY`, constraint disabled.
   * All under `hitboxMutex`.
3. `UpdateHitboxes`, non-ragdoll branch: simulated bodies are not teleported (skip them; do not touch their velocity).
   Kinematic bodies: if `HasSimulatedHitboxes()` use `Physics::MoveKinematic(body, pos, rot)` (so their joints see real
   velocity), otherwise the old teleport, unchanged. Call `CorrectRagdollBodies()` first when correction is on and bodies
   are simulated.
4. `StartRagdoll`: for bodies that are already simulated, keep their current velocities (do not overwrite them with the
   binding's kinematic velocity).
5. `StopRagdoll`: every binding's mode back to Kinematic.
6. Hitbox mode changes and motor targets are not saved (`GetAnimationState` unchanged): after a load everything is
   kinematic.

**Acceptance:**
* `reaction_powered_arm`: guard standing still, `SetHitboxMode` Powered on `upperarm_l`, `lowerarm_l`, `hand_l`; each
  frame set motors from the animated pose with full torque. After 1 s: the arm bodies are within 10 degrees of their
  animated rotation. Then apply 20 N*s backwards to `lowerarm_l`: within 0.3 s the angle exceeds 15 degrees, within 1.5 s
  it is back under 10 degrees. `AllFinite`, `MaxJointGap < 0.05`. Then Kinematic again: no NaN, guard still standing.
* `reaction_powered_arm_walking`: the same while the guard walks between two task points at walk speed: arm within
  15 degrees of the animation after the hit settles.
* Regression smoke.

### Phase E: the engine module (`source/Engine/BodyReaction/`)

Implement sections 5.3 to 5.11 exactly. Order inside the phase: types and tuning -> `BalanceModel` -> `ReactionBudget`
-> `ReactiveBody` (hits, powered bodies, physics-to-pose, aim) -> stumble without clips + probes -> falls and kicks ->
`StumbleClips` (code only; the clips come in phase H; with the file missing everything uses the fallback).

Notes:
* `ReactiveBody` takes the bind-pose heights in `LoadAssets`: paste a rest pose into a temporary `AnimationPose` (empty
  `boneTransforms` = rest pose, as `CreateHitboxes` does) and read pelvis (comHeight), calf (knee, for `tripMaxHeight`),
  spineUpper (for `overMaxHeight`) model y. Thigh and calf lengths for the IK release too.
* Mesh world rotation: decompose `mesh->GetWorldMatrix()` with `MathHelper::DecomposeMatrix`.
* Torque per bone: from the tuning by the rig's bone names (spineLower -> torqueSpineLower, ... foot -> torqueFoot).
* Keep all per-frame containers as members (no allocation per frame once warmed up).
* Debug draw (only when the static flag `BodyReaction::DebugDraw` is true; set it from a `-reaction_debug` command line
  argument in StealthAction): capture point (a line from the feet along the disturbance, length = capture distance),
  probe casts (green no hit, red hit), obstacle top, state text if the engine has a text debug draw. Use the engine's
  `DebugDraw::Line`.

**Acceptance:** builds; the module compiles without any game code; phase F's tests cover the behaviour.

### Phase F: StealthAction integration

**F1. `NpcBase`:**
* Members: `std::unique_ptr<ReactiveBody> reaction;` `AnimationPose animatedPose;` `AnimationPose reactionPose;`
  A virtual `virtual bool UsesBodyReaction() const { return false; }` and the tuning/rig: `virtual BodyReactionTuning
  ReactionTuning() const { return {}; }`, `virtual BodyReactionRig ReactionRig() const { return {}; }`.
* `LoadAssets`: before `mesh->CreateHitboxes(this)`: `mesh->RagdollVelocitySteps = 10; mesh->RagdollPositionSteps = 4;
  mesh->RagdollCorrection.enabled = true;`. After it: if `UsesBodyReaction()`, create `reaction` and call its
  `LoadAssets()`.
* `UpdateAnimations`: when `reaction && reaction->IsActive()`, behave as if `forceFullUpdate` is true. When `reaction`
  exists, do not paste there: copy the animator's result into `animatedPose` and set a new member
  `bool animatedPoseFresh = true;`. Without `reaction`, paste exactly as today.
* New `UpdateBodyReaction()` called in `AsyncUpdate` right after `PlaceTheMesh()` (the dead path returns earlier, so it
  never runs for the dead). It is the one place that pastes when `reaction` exists, at most once per frame:
  ```cpp
  void NpcBase::UpdateBodyReaction()
  {
  	if (!reaction) return;

  	if (reaction->Update(animatedPose, Time::DeltaTimeF, reactionPose))
  		mesh->PasteAnimationPoseWithCloth(reactionPose, Time::DeltaTime);
  	else if (animatedPoseFresh)
  		mesh->PasteAnimationPoseWithCloth(animatedPose, Time::DeltaTime);

  	animatedPoseFresh = false;

  	for (const BodyReactionEvent& e : reaction->TakeEvents())
  	{
  		if (e.type != BodyReactionEventType::FallRequested) continue;
  		StartStunnedRagdoll();
  		reaction->ApplyFallKick(e.fall);
  		OnBalanceLost(e.fall);
  	}
  }
  ```
  The animator pose must still be pasted while the NPC is a ragdoll (`Fallen`; `Update` returns false then): the
  ragdoll's joint motors follow it and `UpdateReturnFromRagdoll` reads it with `mesh->GetAnimationPose()`. That is why
  the paste happens before `UpdateReturnFromRagdoll`, as today.
* `ApplyVelocity`: when `reaction && reaction->State() == BodyReactionState::Stumbling`:
  `move = reaction->StumbleVelocity() + desiredDirection * tuning.keepMoveFraction` (y = gravity as now).
* `RefreshHitboxes`: `UpdateHitboxes()` every frame while `reaction && reaction->IsActive()`.
* `StartStunnedRagdoll`: at its start `if (reaction) reaction->EnterFallen();` (harmless when it came from a fall request;
  `ApplyFallKick` is called after it and sets the kick).
* When the get-up ends (`UpdateReturnFromRagdoll`, where `returningFromRagdoll` becomes false): `reaction->OnStoodUp()`.
* `Death()`: `if (reaction) reaction->Reset();` before `StartRagdoll`.
* `Deserialize`: at its end, `if (reaction) reaction->Reset();` (a loaded NPC starts with nothing simulated; a saved
  ragdoll is restored by the existing `SetAnimationState` code). `NpcBase` has no teleport function; nothing else to do.
* `FireShot`: when `reaction`, rotate the direction: `dir = reaction->AimDisturbance() * (aimPoint - Position)`, and use
  `FindLookAtRotation(vec3(0), dir)`.
* Public `void PushBody(const vec3& velocity) { if (reaction && !dead) reaction->Push(velocity); }`.
* New virtual `virtual void OnReactionHit(const std::string& bone, vec3 point, vec3 direction, float damage, Entity* weapon) {}`
  called in `ApplyPointDamage` right after `Entity::OnPointDamage(...)` and before the `KnocksDown` check.
  New virtual `virtual void OnBalanceLost(const FallRequest& fall) {}`.

**F2. `Npc`:**
* `UsesBodyReaction()` returns true.
* Tuning: two extra numbers in `Npc` (C++ constants with comments): `reactionImpulseBase = 8.0f` and
  `reactionImpulsePerDamage = 0.6f` (N*s), `staggerPushSpeed = 2.0f` (m/s), `explosionPushPerDamage = 0.06f` (m/s per
  damage), `explosionPushMax = 6.0f`.
* `OnReactionHit`: skip when dead. By `CauseOf(weapon)`:
  * Gun: `reaction->Hit({ bone, point, normalize(direction) * (reactionImpulseBase + damage * reactionImpulsePerDamage) })`;
    if `hitPain == NpcPainLevel::Stagger`: `reaction->Push(normalize(XZ(direction)) * staggerPushSpeed)`.
  * Explosion: `reaction->Hit(...)` the same way, plus `reaction->Push(normalize(XZ(direction)) * min(explosionPushMax,
    damage * explosionPushPerDamage))`.
  * Blade, Fire, Unknown: nothing (melee is unchanged).
* `OnDamage`: right after the line `hitPain = pain.Hit(profile->pain, Damage, Time::GameTime);` and before the
  `PendingHit` is filled: if `lastDamageCause == NpcBodyCause::Gun` and `hitPain` is Flinch or Falter, set
  `hitPain = NpcPainLevel::None` (the bullet does not interrupt what the NPC does; the physics shows it). The mind still
  hears about the hit (`TakeHits` calls `mind.OnDamaged` for every queued hit).
* `OnBalanceLost(fall)`: `StartPain(NpcPainLevel::Knockdown, Time::GameTime)` (the AI treats it as a knockdown;
  `painStats.knockdowns` counts it). Do it under the same thread rules as `TakeHits` (it runs in the NPC's own update).
* **Balancing rules (decision 15).** Names as of 2026-12-13; map them first (section 2a).
  * Every frame before `reaction->Update`: `reaction->SetCrouched(controller->isCrouched)` (in `UpdateBodyReaction`).
  * Where the NPC turns its AI's wish into gait and stance each frame (2026-12-13: `NpcBody::Apply`, which sets
    `npc.crouchRequested = intent.crouch` and `npc.speed = PaceFor(intent)`): while `reaction && reaction->IsBalancing()`,
    use a copy of the wish with run turned into walk (`NpcGait::Run` -> `NpcGait::Walk`, and an explicit speed above the
    profile's walk speed lowered to the walk speed) and crouch turned off. The AI's own wish is not changed, so it
    crouches or runs again once the balancing is over.
  * Falls: already no action. A fall goes through `StartStunnedRagdoll`; while the NPC is a ragdoll or getting up
    (2026-12-13: `isStunned()`), no skill runs (`Npc` update: `LetASkillRun` only when `isStunned() == false`), and
    `OnBalanceLost` starts a knockdown pain on top. After the rewrite, check that this is still true; if a skill can act
    while the NPC is down, stop and ask.
* Tests for these rules (add to the phase F scenarios): `reaction_no_run_while_balancing` (a guard told to run is
  pushed 1.5 m/s: while `IsBalancing()`, its own speed is at most the walk speed and it does not crouch when told to);
  `reaction_crouched_falls` (a crouched guard pushed 1 m/s falls; kind BalanceLost).

**F3. Raw weapon impulses.** Today an impulse on a standing NPC's hitbox does nothing (the body is kinematic). With
powered bodies it would push them a second time, on top of the reaction's own impulse. So these calls apply their
impulse only when the body does not belong to a skeletal mesh or that mesh is a ragdoll. Ragdolls keep being thrown
exactly as now (absurd is fine). The call sites (all in `source/Games/StealthAction/Entities/`):

| File | Line (2026-12-13) | Body |
|------|-------------------|------|
| `Player/Weapons/Projectiles/Bullet.cpp` | ~234 `AddImpulseAtLocation(hit.hitbody, ...)` | `hit.hitbody` |
| `Explosion.cpp` | ~340 `AddImpulse(hit.hitbody, ...)` | `hit.hitbody` |
| `Player/Weapons/Projectiles/CaneProjectile.cpp` | ~36 `AddImpulse(bodyToPush, ...)` | `bodyToPush` |
| `Player/Weapons/weapon_cane.cpp` | ~291 (`grabTargetBody`), ~356 (`hit.hitbody`) | as named |
| `Player/Weapons/weapon_crucifix.cpp` | ~294 (`grabTargetBody`), ~359 (`hit.hitbody`) | as named |
| `Player/Weapons/weapon_twinsword.cpp` | ~382 `AddImpulseAtLocation(hit.hitbody, ...)` | `hit.hitbody` |

The condition, written once as a `static` function in each file that needs it (or in a small shared StealthAction
header if you prefer one place; do not put it in the engine):
```cpp
// A hitbox of a body that stands is moved by its own reaction (BodyReaction), not by raw impulses.
static bool TakesRawImpulse(const Body* body)
{
	if (body == nullptr) return false;
	const BodyData* data = Physics::GetBodyData(body);
	return data == nullptr || data->OwnerSkeletalMesh == nullptr || data->OwnerSkeletalMesh->InRagdoll;
}
```
The explosion and the bullet call `OnRadialDamage` / `OnPointDamage` first; a knockdown from that hit starts the ragdoll
inside that call, so the impulse right after it still throws the new ragdoll, as today. Leave the impulses of the old
enemy classes (`Entities/Enemy/Enemies/NpcHumanAxe.cpp`, `NpcKnight.cpp`, `NpcZombie.cpp`) alone.

**F4. Cane / crucifix push.** The cane's projectile stores `impulseToApply = forward * Damage * 12` (the cane sets
`Damage = 60`: 720 N*s), and the weapon applies it 0.07 s later in the block `if (bodyToPush != nullptr)`
(`weapon_cane.cpp` ~446-462, the same in `weapon_crucifix.cpp` ~449-465). Change only the branch `if (hitMesh)`:
```cpp
NpcBase* npc = dynamic_cast<NpcBase*>(Physics::GetBodyData(bodyToPush)->OwnerEntity);
if (npc != nullptr && hitMesh->InRagdoll == false)
{
	npc->PushBody(MathHelper::XZ(impulseToApply) * pushSpeedPerImpulse);
}
else
{
	hitMesh->ApplyImpulseToAllHitboxes(impulseToApply * 0.01f, true);   // unchanged
	Physics::AddImpulse(bodyToPush, impulseToApply * 0.25f);           // unchanged
}
```
with a named constant next to `grabClearPushForce`: `const float pushSpeedPerImpulse = 0.005f; // m/s of stumble per
N*s of push (the cane's 720 N*s: 3.6 m/s)`. The user tunes it. The cane's damage itself has no hit reaction
(`CauseOf` of the cane projectile is Unknown: melee stays as it is).

**Acceptance (scenarios, 3 runs each).** A "bullet hit" in these tests: a plain `Entity` made in the scenario (on the
stack or with `new`, deleted at the end) with `ClassName = "bullet"`, passed as the weapon:
`npc.OnPointDamage(damage, point, direction, bone, nullptr, &bulletStandIn)` (`CauseOf` reads only the class name). The
point: the hit body's centre of mass; the direction: from the shooter's side, horizontal. If the hit path crashes or
misbehaves with the stand-in, stop and ask (do not spawn a real flying bullet).
* `reaction_light_hit_keeps_walking`: guard walks between two task points 8 m apart (`Kit::SpawnTaskPoint`). Hit it with
  a bullet hit of 10 damage on `spine_02` from the side. Checks: within 0.2 s some body is Powered; the guard's horizontal speed never drops under 50 % of its walk
  speed for more than 0.3 s; it reaches the second task point no more than 1 s later than without the hit (measure a
  run without the hit first); no `Fallen`; after 2 s nothing is simulated.
* `reaction_push_alone_recovers`: standing guard, `PushBody` 2 m/s sideways. Checks: state goes Stumbling, steps <= 3,
  back to Upright within 3 s, never Fallen.
* `reaction_shot_then_push_falls`: two 30-damage bullet hits on `thigh_l`, then 0.2 s later the same push. Checks: Fallen
  within 2 s.
* `reaction_push_into_railing_over`: a platform: guard on a floor; a railing box (top at 1.0 m, 0.1 m thick, 4 m wide)
  0.6 m in front of it; behind the railing a drop (spawn the guard on a 3 m high static platform box and put the railing
  at its edge). Push 3 m/s towards the railing. Checks: a fall of kind Over; within 3 s the pelvis is past the railing
  (`dot(pelvis - railing, dir) > 0.3`) and below the platform top.
* `reaction_railing_too_high`: the same with the railing top at 1.6 m (above mid-spine): no Over fall (a wall impact or a
  BalanceLost fall in front of it is fine); the pelvis stays on the near side.
* `reaction_trip`: a box 0.4 m high, 0.3 m deep, 2 m wide 0.6 m in front; push 2.5 m/s: a fall of kind Trip.
* `reaction_budget`: 5 guards in a row hit at the same moment: at most 4 have simulated bodies, the fifth still gets
  balance (its stability dropped).
* `reaction_aim_disturbed`: guard aiming at the puppet (use the combat setup of `Combat.cpp` as the model); a hit on
  `upperarm_r`: `AimDisturbance` angle > 5 degrees within 0.2 s and < 2 degrees after 1.5 s.
* Regression smoke (`combat` especially: guards still fight, shots still hit).

### Phase G: get-up blend (`NpcBase::StartReturnFromRagdoll`, `UpdateReturnFromRagdoll`)

Today (`NpcBase.cpp` ~212-325): the capsule is put 1 m above the pelvis, the mesh yaw comes from pelvis -> `spine_03`,
the ragdoll pose's pelvis local position is overwritten with `vec3(0, 3.0f, 0)` (a hack), the clip blends in over 1 s
in local space, and for the first second the whole mesh slides from the ragdoll pelvis to the clip pelvis
(`pelvisBlendTimer`). The result pops and slides. Replace the blend; keep the clip choice (`front` / `back`), the
`onFront` test, the blend-out at the end (0.7 s, as now) and everything else.

1. In `StartReturnFromRagdoll`, before anything moves: read the ragdoll pelvis bone world matrix
   `oldPelvisWorld = mesh->GetBoneMatrixWorld("pelvis")` (after `mesh->UpdateHitboxes()`, as now) and the `neck_01`
   bone world position. Facing: `onFront` ? yaw of `pelvis -> neck_01` : yaw of `neck_01 -> pelvis` (`neck_01` instead
   of `spine_03`: it is further from the pelvis, so the yaw is steadier).
2. Play the clip (`PlayAnimation(..., false, 0)`, as now), `Update(0.0f)`, and read its first-frame pose and the pelvis
   model transform in it, `PM0` (`AnimationPose::GetModelSpaceTransforms`, phase C).
3. Place the mesh once, no sliding: `meshYaw` from step 1. Ground: line trace from the pelvis position down 2 m against
   `BodyType::World`; `groundY` = the hit's y (no hit: pelvis y - 0.15). `meshPos.y = groundY`;
   `meshPos.xz = pelvisPos.xz - (rotationY(meshYaw) * PM0.position).xz`. Then `Position = meshPos + (0, controller->height
   / 2, 0)`, `controller->SetPosition(Position)`, `mesh->Position = meshPos`, `mesh->Rotation = (0, meshYaw, 0)`.
   `PlaceTheMesh` computes the same values in the next frames (it derives them from `Position` and `movingDirection`,
   which the existing code sets to the new facing), so the mesh stays where it was put.
4. Store the ragdoll pelvis in the new mesh space: `ragdollPelvisModel = inverse(newMeshWorldMatrix) * oldPelvisWorld`
   (the mesh world matrix built from the new `mesh->Position` / `Rotation`, the same way `GetWorldMatrix` builds it).
   Keep `ragdollPose` (the ragdoll's local pose) as now, and delete the `pelvisTransform.Position = vec3(0, 3.0f, 0)`
   lines (the pelvis is now handled in step 5).
5. `UpdateReturnFromRagdoll`: keep the structure (`meshPose`, `Update(1.0f)`, the clip pose, the blend-out from the
   end). Replace the blend-in: `s = smoothstep(0, 1, clipTime / 0.35)`; `pose = Lerp(ragdollPose, clipPose, s)` (all
   bones, local); then the pelvis: its model transform = position `mix(ragdollPelvisModel.pos, clipPelvisModel.pos, s)`,
   rotation `slerp(ragdollPelvisModel.rot, clipPelvisModel.rot, s)`, scale of the clip's, written into `pose` with
   `AnimationPose::SetModelRotationsInPlace(rootNode, pose, {}, {}, "pelvis", thatMatrix)`. Then the blend-out to
   `meshPose` as now.
6. Delete the `if (pelvisBlendTimer < 1.0f) { ... mesh->Position += ... }` block. Keep the `pelvisBlendTimer` member and
   its `SERIALIZE_FIELD` / `DESERIALIZE_FIELD` lines (old save files contain it); it is just no longer read.

**Acceptance:** `reaction_getup_no_slide`: knock a guard down with `npc.StartStunnedRagdoll()` (it gets up after about
2 s; `KnockOut` would keep it down), let it get up. Checks: from the frame the get-up starts
to its end, the mesh position moves less than 2 cm (no slide); the pelvis bone's world position in the first get-up
frame is within 15 cm of the ragdoll pelvis body position in the last ragdoll frame; no frame where the pelvis is more
than 0.3 m above the ground in the first 0.2 s (no pop up). The user then looks at it in the game.

### Phase H: stumble clips (content)

The user makes the clips (Q3); until then the stand-ins of section 5.8 are used, so nothing waits for this phase.
Specification for the clips:
* Skeleton: the StealthAction NPC skeleton (UE4-style, as `GameData/models/npc/base.glb`).
* Eight clips (names in section 5.8), 30 fps. `small`: 1 to 2 steps, 0.6 to 0.9 s, about 0.5 m of travel. `big`: 3 to 4
  steps, 1.2 to 1.6 s, about 1.5 m, arms flailing for balance.
* Start and end in a neutral standing pose (same as the idle's first frame) so they blend.
* Travel stays in the clip (root or pelvis), facing does not turn. Clear foot plants (feet flat on the ground between
  steps).
* `l` and `r` may be made as one clip and mirrored.
* Packed into `source/Games/StealthAction/GameData/animations/npc/stumble.glb`, clip names exactly as in section 5.8.

Prompts (text-to-motion generator such as GaiA / Kimodo). For every clip: key the first and last frame to the idle pose
(the first frame of `base.glb`'s `idle`), give a straight path of the stated length in the stated direction, and keep
the character facing the same way the whole time (it does not turn towards where it goes).

| Clip | Length, path | Prompt |
|------|--------------|--------|
| `stumble_b_small` | 0.7 s, 0.5 m backward | "A man standing upright is shoved in the chest. He takes one quick step backward, his torso tilting back and his arms lifting slightly away from his body, then plants his feet and stands still again." |
| `stumble_b_big` | 1.4 s, 1.5 m backward | "A man is shoved hard in the chest. He stumbles three steps backward, leaning back off balance, arms flailing out to the sides to keep from falling, then catches himself and stands still, facing forward the whole time." |
| `stumble_f_small` | 0.7 s, 0.5 m forward | "A man standing upright is pushed in the back. He takes one quick step forward, his upper body pitching forward and his arms swinging out in front, then catches himself and stands still." |
| `stumble_f_big` | 1.4 s, 1.5 m forward | "A man is shoved hard from behind. He stumbles three steps forward, bent over and off balance, arms reaching forward and flailing, nearly falling, then regains his balance and stands upright, still facing forward." |
| `stumble_l_small` | 0.7 s, 0.5 m to his left | "A man standing upright is pushed on his right shoulder. He takes one sidestep to his left, his torso tilting left and his right arm lifting out for balance, then stands still, facing forward." |
| `stumble_l_big` | 1.4 s, 1.5 m to his left | "A man is shoved hard on his right side. He staggers three crossing sidesteps to his left, leaning left off balance, both arms flung out to the sides, then catches himself and stands still, facing forward the whole time." |
| `stumble_r_small` | 0.7 s, 0.5 m to his right | Mirror of `stumble_l_small` ("pushed on his left shoulder ... sidestep to his right"). |
| `stumble_r_big` | 1.4 s, 1.5 m to his right | Mirror of `stumble_l_big` ("shoved hard on his left side ... sidesteps to his right"). |

If a generator turns the character towards the path, add "without turning his body, he keeps facing straight ahead".
If the feet slide, add "each foot is planted flat on the ground between steps".

Then: check `StumbleClips` analysis output (log each clip's duration, plant intervals, average speed once) and run the
phase F tests again (with clips). Add `reaction_stumble_feet_planted`: during a stumble with clips, a planted foot's
world position moves less than 3 cm while it is locked.

### Phase I: hand-over for feel testing

1. All `-Filter reaction` scenarios pass 3 runs; regression smoke clean.
2. Write a short report: what was built, the tuning defaults, the metrics of the stretch test with correction on and off,
   which checks were run, what was not checked.
3. The user tests the feel in the game. Tuning changes come from the user.

---

## 7. Notes per topic

### 7.1 Why rotations only

Taking positions from bodies is what makes ragdolls look stretched: a joint that comes apart by 10 cm stretches the
skin by 10 cm. Taking only rotations and using the skeleton's bone lengths keeps the mesh intact even when the bodies are
apart for a frame. The ragdoll correction then keeps the bodies themselves together and out of walls.

### 7.2 Kinematic parents must use `MoveKinematic`

A kinematic body that is teleported has zero velocity in Jolt. A powered child jointed to it then sees its parent jump
every frame and lags or jitters. `MoveKinematic` makes Jolt move the body to the target over the step with the matching
velocity. Only needed while some body is simulated; otherwise keep the old teleport (cheaper, unchanged behaviour).

### 7.3 Self collision

Kinematic hitboxes are on layer `TRACE_ONLY` with mask `None`, so powered bodies never collide with the NPC's own
kinematic bodies (good: arms held close to the torso do not fight it). Powered bodies collide with each other except
parent-child and siblings (existing ignore pairs). If two powered bodies of one NPC jitter against each other in normal
poses (for example forearm and chest while aiming), add an ignore pair for them in `CreateHitboxes`, and say so in the
report.

### 7.4 Without clips

Until the user's clips exist, the stumble plays the walk and run clips of `base.glb` as stand-ins (section 5.8), with
the same layering, foot lock and step counting as the real clips. Every behaviour and test of phase F works with them;
the real clips only make it look like a stumble. If even the stand-ins are missing, the locomotion animator plays and a
step is counted every `stumbleStepTime`.

### 7.5 Saving

Reaction state is not saved. A save during an upright reaction loads as a normal standing NPC. A fallen NPC is saved as a
ragdoll by the existing code.

---

## 8. StealthAction behaviour summary

### 8.1 What the AI notices

Nothing for a hit that is absorbed or a stumble that recovers: the NPC keeps its skill, keeps walking (slowed to
`keepMoveFraction` of its own walk while stepping) and keeps shooting (with the aim disturbance). A fall is a knockdown
for the AI (`OnBalanceLost` -> `StartPain(Knockdown)`), with the usual get-up.

### 8.2 Movement while stumbling

`velocity = StumbleVelocity() + aiMove * keepMoveFraction`. The capsule collides as usual; the probes look ahead so the
fall over a railing starts before the capsule hits it.

### 8.3 Pain ladder mapping

| Cause | Pain ladder result | What happens |
|-------|--------------------|--------------|
| Gun | none, flinch, falter | AI: nothing (`hitPain` = None). Body: physical hit reaction + balance. |
| Gun | stagger | AI: stagger as now (helpless for `staggerTime`). Body: hit reaction + a push of `staggerPushSpeed`, so it stumbles. |
| Gun | knockdown | As now (`StartStunnedRagdoll`); the reaction goes Fallen. |
| Explosion | any | Hit reaction + push by damage; the pain ladder as now (usually knockdown). |
| Blade, Fire, Unknown | any | Unchanged (animations, parry, clips). |
| Physics | balance lost, trip, over | Knockdown for the AI. |

---

## 9. Later (not in this work)

* **Catch fall / protect head:** during the first second of a `Fallen` state, set motor targets of the arms to a
  "hands forward" pose (catch) or "hands over the head" pose (protect) instead of the follow pose. Hook: a new action in
  `ReactiveBody` that runs while Fallen, using `SetHitboxMotor` on arm joints (in ragdoll the existing follow-pose motors
  must then skip those joints).
* **Teeter at edges:** navigation grid boundaries next to a drop as edge lines; when an NPC stumbles towards one, lean
  back (additive pose) and windmill the arms (powered arms with an animated windmill target), and fall over only if the
  capture distance still crosses the edge.
* Other games: give them a `BodyReactionRig` with their bone names and call the same `ReactiveBody` API.

## 10. Pitfalls (read before starting)

1. **Variable time step, one physics step per frame.** At low frame rates powered chains get soft. The solver overrides
   (A2) help; test at a forced low frame rate once (the harness steps at 1/30 s, which is the realistic worst case).
2. **Turning a body on inside a wall** (an arm the animation already pushed into the wall) makes Jolt push it out hard.
   The ragdoll correction handles the "through the wall" case; if bodies still explode out of walls, report it with the
   scenario, do not add velocity limits.
3. **Hitbox boxes overlap in normal poses.** See 7.3.
4. **The kinematic pelvis can jump** (stairs, controller smoothing): a powered chain attached to it gets yanked. If a
   test shows it, report it; the fix (moving powered bodies along on jumps over 0.3 m) needs the user's go.
5. **Probe false alarms** on stairs and door frames: the step-height filter and the minimum speeds handle most; report
   any that the tests show.
6. **Foot lock** fails when the planted foot is no longer reachable: let go (`ikReleaseStretch`), never stretch the leg.
7. **Shared engine code:** `SkeletalMesh` is used by every game. With `RagdollCorrection.enabled = false`, no simulated
   hitboxes and `RagdollVelocitySteps = 0`, the old code paths must run exactly as before.
8. **Gore** removes bodies (`SetHitboxesActive`): skip inactive bodies and their constraints everywhere.
9. **Fast-forwarded ticks** (`SimulatingGameTicks`): the reaction is off, the correction is off.
10. **Tests are not deterministic** (physics on several threads, NPCs updated in parallel): checks need margins; run 3
    times.
11. **Two nodes named `head`** in the NPC models: the bone (child of `neck_01`) and a mesh node under `root`. Bones are
    looked up by name (`boneNodesMap`). Gore already uses `head` and works, so the bone is expected to win, but check it
    once (A3 step 1); if the lookup gives the mesh node, stop and ask (renaming nodes in the model is the user's call).
12. **Bone matrices carry the model's scale** (centimetre models). Decompose and drop the scale before treating a bone
    matrix as a rigid transform (A3, B, G); `AnimationPose` model transforms keep it, which is right for poses.

## 11. NPC code mapping after the rewrite (filled in before phase 0)

Written by whoever starts phase 0, as section 2a says: one line per NPC symbol this document names, old name ->
new name and file:line, or "gone" (then stop and ask). Empty until then.

| Name in this document (2026-12-13) | Now (after the rewrite) |
|------------------------------------|-------------------------|
