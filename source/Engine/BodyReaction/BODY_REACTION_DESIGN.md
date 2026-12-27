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
10. Never commit, push or stash.
11. Threads: the NPC update that uses all of this (`NpcBase::AsyncUpdate`) runs on worker threads, several NPCs at the same
    time. Physics steps only at the start of the frame (`EngineMain::GameUpdate` -> `Physics::Simulate`), so between steps
    it is safe to read and write *your own* bodies and to run traces. Never touch another NPC's bodies. Anything shared
    between NPCs needs a mutex.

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
   Changed by the user on 2026-12-23 for a bullet on a standing NPC: that is a pain reaction, not a physical one. The hit
   may push the trunk, but it does not run down the skeleton: legs, hands and head keep their places and the gun stays on
   its target (5.6).
   Changed again the same day: "Euphoria like hit active ragdolls. Now physical reaction is not physical enough." A bullet on a
   standing NPC now simulates its whole body (5.6). Hands, head and gun still try to keep their places. How it reacts depends
   on the part: the chest is easy (the hand goes there, the posture changes slightly), a leg changes the posture more and moves
   the body by physics.
   And after trying that: "Right now one hit basically makes them unable to combat. They should be able to sustain multiple
   shots", "there should be short term, mid term and long term effect. Only some short term effects should make enemy unable to
   fight back", "multiple shots to legs should stack", "Chest should be just pain reaction" (5.6, the table of effects).
3. **Bullets** cause physical reactions that do not change what the NPC is doing (it keeps walking and shooting) until it
   loses balance. **Parry and melee stay animations** (unchanged).
4. **Disturbances stack.** Shot and then pushed: it falls. Only pushed: it catches itself with a few steps.
5. **Falling over obstacles:** obstacles up to a configurable height (default: the middle of the spine) can be fallen
   over. The system **helps** the body over a railing, to sell it and for fun.
6. **Budget:** dropped. Every NPC that was hit is simulated until it has recovered; nothing limits how many at once.
7. **Ragdoll rig:** feet, hands and head bodies are added to the existing hitboxes (one set of bodies for damage, gore and
   physics).
8. **Physics can escalate gameplay:** the pain ladder still picks the reaction, and physics may turn it into a fall. The
   AI is told. A hit arm makes the aim stray until it has recovered.
9. **Stumble legs:** simulated (5.8). Directional clips with foot IK were the first plan and did not look physical (the user,
   2026-12-23). The IK of the `AnimationPose::` API puts the drawn legs on the feet.
10. **Get-up:** the two clips (front, back), followed by the simulated body (5.13). They are a little shorter than at first, but
    no quick movement in them is faster than it was (the user, 2026-12-24: "too fast in some places").
11. **Ragdoll correction:** an optional `SkeletalMesh` setting that moves bodies after the physics step so that a ragdoll
    never stays stretched at its joints and never stays half through a wall after strong impulses. No speed limits.
12. **Extras:** catch fall / protect head are done (5.9), teeter at edges is for later (section 9). Not wanted: writhing on the
    ground, grabbing for support.
13. **Testing:** automated tests first (`-ai_test`), then the user tests the feel in the game.
14. **Other games:** none now, but the bone names come from a rig struct so another skeleton can be used later.

## 2. Answered questions (the user, 2026-12-14)

| # | Question | Answer |
|---|----------|--------|
| Q1 | Fixing the hitbox-mass bug (A1) changes ragdoll weight in **every** game that has masses in its `.skmm`. Global fix or opt-in? | **Global fix.** |
| Q2 | With a separate `head` body, which hitboxes count as headshots? | **`neck_01` keeps x5 and the new `head` gets x5 too.** |
| Q3 | Where do the stumble clips come from? | No longer needed: there are none (5.8). |
| Q4 | Bullet hits and the pain ladder (section 8.3). | Mapping as in 8.3, plus the balancing rules (decision 15 below). |

15. **Balancing rules** (Q4): while the NPC is balancing (`IsBalancing()`, section 5.5), it cannot crouch or run (its
    AI's crouch and run requests become standing and walking). An NPC that is crouched when it starts balancing falls.
    A fall stops every action: the AI does nothing until the get-up has finished.

## 2a. The NPC code is being rewritten first (read before phase 0)

Before this work starts, the StealthAction NPC code is rewritten back to its older shape (a few C++ archetype classes;
plan). Everything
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
  does nothing today (kinematic bodies ignore impulses); on a ragdoll it throws it. (Since 2026-12-24 a bullet only knocks a
  ragdoll, `BulletImpulse`: it threw a body at 4 to 10 m/s, which the user found way too strong.)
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
  smoking, stand_up. **There are no stagger or stumble clips, and none are needed (5.8).**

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
| `ActiveBalance.h/.cpp` | the simulated body that keeps itself on its feet (5.8) |
| `FallBrace.h/.cpp` | an awake body on its way to the ground (5.9) |
| `GetUp.h/.cpp` | the simulated body that works itself up from the ground (5.13) |
| `Topple.h/.cpp` | a body that goes over what it ran into (5.9) |
| `ShotReaction.h/.cpp` | the posture of someone who was shot: bent over the wound, hands on it (5.12) |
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
                                           3. stumble: the whole body is simulated (5.8), probes for trip / go over
                                           4. motor targets of powered bodies from the (stumble-layered) pose
                                           5. physics -> pose (rotations only) -> finalPose
                                         paste finalPose (or animatedPose); handle events (fall -> StartStunnedRagdoll + ApplyFallKick)
  UpdateReturnFromRagdoll()              get-up: ragdoll -> clip blend (phase G), then reaction->GetUpWith(pose): the body does it (5.13)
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
```

`RegionOf(rig, bone)`: pelvis -> Pelvis; spineLower, spineUpper -> Spine; neck, head -> Head; the three arm bones of a side
-> ArmL / ArmR; thigh, calf, foot of a side -> LegL / LegR. Unknown bone -> Spine.

All tuning in one struct with defaults (units in the comments). These defaults are the starting point; the user tunes
them by feel later.

```cpp
struct BodyReactionTuning
{
	// --- A hit on a body that is simulated already (it staggers) ---
	float hitStrengthMin = 0.25f;        // strength of the hit body right after the hit
	float hitStrengthNear = 0.6f;        // strength of its parents right after the hit
	float strengthHoldTime = 0.08f;      // s at the low strength
	float strengthRecoverTime = 0.45f;   // s from the low strength back to 1
	int poweredAncestorDepth = 1;        // hitbox parents of the hit body that go loose too
	// Max motor torque in N*m at strength 1, per child bone of the joint (the hitbox bone).
	float torqueSpineLower = 400.0f, torqueSpineUpper = 350.0f, torqueNeck = 80.0f, torqueHead = 50.0f;
	float torqueUpperArm = 120.0f, torqueLowerArm = 70.0f, torqueHand = 20.0f;
	float torqueThigh = 400.0f, torqueCalf = 250.0f, torqueFoot = 80.0f;

	// --- Balance ---
	float hitDisturbanceScale = 1.0f;    // disturbance += horizontal(impulse) / bodyMass * this
	float swayThreshold = 0.12f;         // m of capture distance the body absorbs without a step
	float swayDamping = 6.0f;            // 1/s, how fast a small disturbance dies out
	float perStepStabilityCost = 0.06f;  // the legs tire with every step it needs
	int maxSteps = 7;
	float maxCapture = 1.8f;             // m: more than this and it falls at once
	float minStabilityToStand = 0.05f;
	float stabilityRegenDelay = 0.6f;    // s after the last hit
	float stabilityRegenRate = 0.5f;     // per s
	float hitStabilityCostLegs = 0.38f, hitStabilityCostPelvis = 0.25f, hitStabilityCostSpine = 0.15f;
	float hitStabilityCostHead = 0.15f, hitStabilityCostArms = 0.05f;
	float hitStabilityReferenceImpulse = 30.0f; // N*s: a hit this strong costs the full amount, weaker ones less
	float keepMoveFraction = 0.3f;       // how much of the AI's own walk is kept while stumbling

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

	float balancingCapture = 0.08f;      // m of capture distance from which the NPC counts as balancing
	bool crouchedFallsWhenBalancing = true; // a crouched NPC that starts balancing falls

	// --- Staying on its feet (ActiveBalance) ---
	// Steps.
	float stepTimeMin = 0.17f, stepTimeMax = 0.27f;   // s a foot is in the air, a short and a long step
	float stepLift = 0.06f;              // m a foot is raised at least
	float strideMax = 0.7f;              // share of the leg length a foot is put away from the hips at the most
	float stepCatch = 0.8f;              // 1: a step stops the body dead, less: it needs the next ones
	float stepMargin = 0.03f;            // m the capture point may lie outside the feet before a foot moves
	float feetApart = 0.24f;             // m, sideways
	float stanceError = 0.1f;            // m off its place in the animation a foot may stand when all is over
	// Balance.
	float steer = 0.9f;                  // how eagerly the body is brought back over its feet
	float stayUpright = 2.0f;            // 1/s, help that slows the body down while a foot is on the ground
	float hipShare = 0.3f;               // share of the push from the ground that acts on the hips alone
	float pushOnHips = 0.55f;            // what a push gives the hips, the chest gets the rest
	// Legs and trunk.
	float legStiffness = 13.0f;          // 1/s, how fast the hips come back to their height
	float legForce = 2.4f;               // body weights the legs can carry
	float lowestHips = 0.8f;             // share of the standing hip height they go down to for a wide step
	float kneeBend = 0.05f, weakKneeBend = 0.16f;    // share of the hip height lost while fighting for balance, and with no strength
	float uprightStiffness = 13.0f;      // 1/s, how fast the hips straighten up
	float uprightTurn = 170.0f;          // rad/s^2 at the most
	float bendPerSpeed = 0.14f;          // rad per m/s the trunk bends
	// Arms and muscles.
	float muscleTension = 0.5f;          // of the torques above, while it staggers
	float armReach = 0.85f, weaponArmReach = 0.35f;  // how far the arms leave the animation to balance
	// Giving up.
	float giveUpHeight = 0.62f;          // share of the standing hip height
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
```

### 5.4 Events and state

```cpp
enum class BodyReactionState : uint8_t { Upright, Reacting, Stumbling, FallPending, Fallen };
enum class FallKind : uint8_t { BalanceLost, Trip, Over, Forced };

struct ReactionHit { std::string bone; vec3 point = vec3(0.0f); vec3 impulse = vec3(0.0f); }; // world, N*s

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
struct BodyReactionEvent { BodyReactionEventType type; FallRequest fall; };
```

* **Upright**: nothing simulated. **Reacting**: a hit posture (5.6, 5.12), nothing simulated, no steps. **Stumbling**: steps (with or without
  powered bodies). **FallPending**: a fall was requested this frame; the owner must switch to ragdoll and call
  `ApplyFallKick`. **Fallen**: the mesh is a ragdoll (knockdown); the reaction only runs the fall assist, then waits for
  `OnStoodUp()`.

### 5.5 The balance model (`BalanceModel`)

How hard the character was thrown and how much it can still take. State: `vec3 disturbance` (horizontal), `vec3 walk` (the
way the owner goes by itself), `float stability = 1`, `int stepsTaken`, `float regenDelayLeft`.

* `AddHit(region, impulse)`: `disturbance += XZ(impulse) / rig.bodyMass * hitDisturbanceScale`;
  `stability -= cost(region) * min(1, length(impulse) / hitStabilityReferenceImpulse)`; `regenDelayLeft = stabilityRegenDelay`.
  Only hits in the legs take the stability below `hitLeastStability`; when they use it up (`LegsGiveOut`), the NPC falls.
  `shotLoad += length(impulse)`, forgotten within `shotLoadTime`.
* `StandsUpTo()`, 0..1: how well it takes the next bullet. 1 up to a load of `shotLoadFrom`, 0 from `shotLoadMost` on, and 0 while
  it fights a push (`pushed`): shot and then pushed it still falls.
* `AddPush(velocity)`: `disturbance += XZ(velocity)`; `regenDelayLeft = stabilityRegenDelay`.
* `Capture() = length(disturbance) * sqrt(comHeight / 9.81f)`: how far away the foot would have to stand to stop it.
* `Update(dt)` returns one of `None, StartStumble, Fall`: above `maxCapture` it falls at once, also in the middle of a
  stumble (there only what it was thrown with counts, not its own walk). Above `swayThreshold` the stumble starts.
  Below, `disturbance *= exp(-swayDamping * dt)`.
* During a stumble `disturbance` is the measured velocity of the simulated body, and `stability` its strength.
* `TakeStep()`, for every step it needed to stay up: costs `perStepStabilityCost`; false when the legs give way
  (`minStabilityToStand`, `maxSteps`). Steps that a few bullets cause cost nothing.
* `AddWallImpact(normal)`: the part of `disturbance` going into the wall is replaced by `-wallBounce` times itself;
  `stability -= wallStabilityCost`.

### 5.6 A hit on a standing body

What a hit does lasts for three different times, and only the first can keep the NPC from fighting:

| | What | How long | Can it fight? |
|---|---|---|---|
| short | the flinch; a stagger (`Staggers`) from hits in the legs, many bullets at once or a push | at most `shotStaggerMost` after the last bullet | it holds its fire while it staggers (`FightSkill::Shoot`) |
| middle | pain: the posture and the hand on the wound (5.12) | about `painReachTime` | yes |
| long | the limp: by where it was hit, `legLimpThigh`, `legLimpCalf`, `legLimpFoot` | 1 to 5 s | yes, but it neither runs nor crouches |

One bullet never brings it down, whatever part it hits and whatever the NPC is doing. Hits in the legs that come quickly one after
the other add up: three do. A blast of pellets from up close may. The `reaction_fight_*` tests hold this, each fought ten times with
the bullets at another moment of its step every time (a bullet between two steps is what used to fell it).

The method is the one shown by Euphoria and studied in the delirium-physics project (GPL, a port of GTA IV's binary: only the
method was looked at, no code and no numbers may be taken from it): the bullet is a real impulse on a simulated body that is busy
balancing, the muscles round the wound go loose and tighten again, and the hands and the head try to stay where they were.

1. **In the trunk, an arm or the head** a bullet hurts (5.12) and jolts (`ShotReaction::Jolt`), and the legs go on with their animation.
   A body that is simulated walks with its own steps, wider and lower than the clips: a guard who was backing off lunged and
   sank by 18 cm from the lightest bullet, which the user found way too strong (2026-12-24).
   **Everything is simulated** (`ReactiveBody::TakeHit` -> `ActiveBalance::Begin`), with the speeds the animation had, from a hit
   in a leg or the hips on, from `shotLoadFrom` of bullets at once, and from a push. Never simulated is a body that does not stand by itself: one that sits, and one that crouches (the folded legs of a kneeling body
   push it about). Those get the jolt of `ShotReaction::Jolt`.
2. **The impulse** goes where the bullet hits (`Strike`). A light part takes at most `hitPartSpeed`; the rest goes through the joint
   into what it hangs on, so that no hand flies off. The trunk stands up to a share of what gets to it (`shotAbsorbed` x
   `StandsUpTo`). (Taking the push off again with an opposite one on the whole body does not work: the trunk swings.)
3. **Loose muscles.** The part drops to `hitStrengthMin`, its parents to `hitStrengthNear`, for `strengthHoldTime`; the strength is
   back after `strengthRecoverTime`. A trunk that is hit from behind keeps `hitStrengthArch`: it tightens and arches.
4. **Balance** (5.8) catches the push, with steps if it has to. Off its feet by more than `shotStagger` it is a stumble (5.7), which is
   over as soon as it is back over its feet (`Caught`). Until the hits have added up it holds out (`holdsOut`): the legs find the
   strength for `legHoldOut` of the weight, and a body on the move waits for its feet instead of losing them.
5. **Hands, head, gun** (`HoldInPlace`): the arms reach from the shoulders as they are for where the hands should be, the neck
   turns the head back. The gun stays on its target as well as its arm can (`aimSteadiness` x the strength of that arm).
6. **Walking.** A body on the move keeps its pace: only what differs from its walk counts as trouble, and its pace changes by
   `paceChange` at most, so that a guard who runs backwards is not asked to stop dead. Faster than `runFrom` both feet may be off
   the ground.

**A leg** (`HurtLeg`, `KickFoot`), hits add up:

* right away the foot is knocked loose (unless it is the only one on the ground) and the leg carries nothing for `legGiveTime`: the
  hips drop and the body catches itself on the other leg;
* it is weak for `legWeakTime` more (`legHurtCarry`);
* after that it carries again, but it limps, for as long as the part asks for, and `legHurtFade`: the weight stands over the good
  leg, the trunk leans there, the heel of the hurt one stays off the ground, a hand goes to the thigh or the knee. Walking, the good
  foot hurries, the hurt one drags, the hips sink while it carries (`legHurtSink`), and it goes at `legHurtWalk` of its pace. It
  neither runs nor crouches (`Limps`);
* a hit on the hip hurts the leg under it a little (`legHurtHip`). A shin hit does not start the ragdoll by itself.

### 5.7 The stumble

Starts when the balance model says StartStumble. State `Stumbling`, event `StumbleStarted`. The body is simulated (5.8) and
the capsule goes with it: `StumbleVelocity()` is the velocity of the body plus what closes the distance between the capsule and
the simulated hips. The owner tells the module every frame where it wants to walk by itself (`SetWalk`); `keepMoveFraction` of
that is what the body tries to go on with. The NPC keeps facing and aiming as its AI says, and its animation, which plays its
own walk and not the stumble, is the posture the muscles hold.

**Crouched:** the owner tells the module every frame before `Update` whether the NPC is crouched (`SetCrouched(bool)`).
If it is crouched and `crouchedFallsWhenBalancing`, then in the frame it starts balancing (`IsBalancing()` turns true)
it falls instead: fall request of kind BalanceLost, direction = the disturbance's direction (the mesh's backward
direction if the disturbance is zero), speed = the disturbance's length.

**Obstacles (`FindObstacle`, every frame while stumbling):**
* From the hips along the way it goes, a sphere trace at each of `probeHeights`. For what is hit, a line trace down just behind
  its face gives the height of its top over the feet. The feet are those of the simulated body: the capsule may have climbed the
  thing already. Lower than `stepHeight` is no obstacle, up to `tripMaxHeight` (the knee) it is a **Trip**, up to `overMaxHeight`
  (the middle of the spine) an **Over**, anything higher a **Wall**. How deep the top is and whether there is a drop behind it
  are measured too.
* Nothing happens because an obstacle is near. Its own steps bring the body there, and it falls over the thing when it **runs
  into it**: the hips, or a chest, knee or foot ahead of them, come within `contactDistance` of the face. What counts is the speed
  it had a moment ago (`arrivalFade`), since the collision itself takes it away.
* Too slow (`tripMinSpeed`, `overMinSpeed`), or a wall: `balance.AddWallImpact(normal)`, event `WallImpact` (at most once per 0.3 s).
* A fall that begins for another reason (balance lost, thrown too hard, forced) with an obstacle at most `obstacleAhead` metres
  that way becomes a fall over it.

### 5.8 Staying on its feet (`ActiveBalance`)

No clips: every step is worked out while it happens. This is how Euphoria does it (sources at the end of this section): the
whole body is simulated, and a behaviour only sets where the muscles pull and where the feet go.

**What is simulated.** `Begin` turns every hitbox powered with the velocity it had and throws it; the chest gets more of a push
than the hips (`pushOnHips`). The feet do not collide: they are put down by the steps, on ground they have looked for.

**Balance.** The mass above the legs is an inverted pendulum on the feet, `w = sqrt(9.81 / hip height)`:
* The capture point `centre + (velocity - walk) / w` is the spot to stand on to come to rest.
* The feet press on a point inside the hull of the soles on the ground. It is put past the capture point (`steer`), which
  pushes the body back. That needs no step as long as the capture point lies within the soles.
* `stayUpright` is the cheat, as in Euphoria: a help that slows the body down while a foot is on the ground.
* Up: a spring carries the hips at the height the legs reach (`legStiffness`, `legForce`), lower for wide steps.
* The hips and the chest straighten up with a limited torque (`uprightStiffness`, `uprightTurn`), bent by the speed.

**Steps.** When the capture point leaves the soles by more than `stepMargin`, a foot goes to where the body will be when it
lands. It lands short of the capture point on purpose (`stepCatch`): a step that stops the body dead looks like a lunge, one
that is a bit short needs the next ones. When it is slow already, or goes sideways (the legs do not cross, so only every other
step helps), the step goes all the way. The feet take turns; the one that only closes up is quick. Safe again, the feet are
put back under the body one after the other: these light steps go on carrying weight and do not tire it.
A foot the body has moved away from further than the leg reaches (`stepStretch`, `stepStretchBack`) steps at once, however
safe the balance is; otherwise the leg trails in the air. Going backwards it waits longer, and longer still when the other
leg is hurt: lifted too early, the body sits down over the hurt leg.
A planted foot does not move. When its leg gets too short it rolls over the edge of the sole.

**Arms.** `ReachOut` spreads and swings them, the more the further it is from balance (`armReach`, the gun arm less). They
hang on the chest as it is, so they also reach out when it is bent over.

**Muscles.** Every joint has a motor to the wanted posture. A hit part goes loose and gets its strength back; a hit during a
stumble also kicks the foot of a hit leg away. `strength` (the stability) weakens all of it.

**The end.** Recovered: standing still over both feet, or walking on at its own pace; the pose blends to the animation over
`recoverBlend`. Falling (`GaveUp()` says why): the hips too low, the trunk tipped over, no foot near enough, no ground
under the foot, or the legs give way (5.5). The ragdoll takes over the bodies as they are.

**The drawn pose** takes the rotations of the bodies and the position of the hips, with the legs on the held feet by IK.

Sources (method only, no code taken; delirium-physics is GPL-3):
[NaturalMotion's parameter notes](https://gist.github.com/alexguirre/915f90002f44622e09dc5c793c18b3ef),
[delirium-physics](https://github.com/PVCPC/delirium-physics),
[SIMBICON](https://www.cs.ubc.ca/~van/papers/2007-siggraph-simbicon.pdf).

### 5.9 Falls

A fall is requested by the balance model (BalanceLost), the probes (Trip, Over), or from outside (`ForceFall`, the pain
ladder's knockdown: kind Forced). `Update` then sets state `FallPending`, emits `FallRequested` and returns without
pasting a pose. The owner, in the same frame:

1. calls its own knockdown (StealthAction: `StartStunnedRagdoll()`, which calls `mesh->StartRagdoll()`),
2. calls `reaction->ApplyFallKick(request)`.

`ApplyFallKick` (state becomes `Fallen`), on every active body of the mesh:
* Horizontal velocity along `direction`: if the body's speed along `direction` is lower than `request.speed`, raise it
  to `request.speed` (keep the other components).
* Spin (not for Trip and Over): add angular velocity `cross(up, direction) * fallSpin` to pelvis, spine_01 and spine_02, where
  `up = (0,1,0)`. (`cross(up, dir)` turns the top of the body towards `dir`.)
* `OnStoodUp()` (the owner calls it when the get-up has finished): `balance.Reset()`, state Upright.

No velocity is ever capped or clamped (rule 5).

**A fall out of a stumble** (`alreadyFalling`) gets no kick: the body is on its way down.

**Going over an obstacle (`Topple`)**, Trip and Over alike. The body turns about the edge it ran into:
* from when it is there (`toppleContact`), the hips come up to the edge, so that it bends over it at the waist;
* the trunk turns about the edge (`toppleTurn...`, by the speed it arrives with), the legs follow once it has tipped;
* only the parts still on the near side are helped, along the arc about the edge and then across the top. They do not weigh
  on it meanwhile. A part that is past the far edge just falls, and that pulls the rest along;
* on something deeper than `toppleMaxDepth` it ends up lying on top;
* it is slippery meanwhile (`toppleFriction`), for at most `toppleTime`.
It must not look like a launch: the first version threw the whole body upwards as soon as the obstacle was near, and the user
saw it hop and land in front of it. `reaction_goes_over_obstacles` and `reaction_goes_over_askew_and_sideways` check that the hips
get to the far side and are not thrown up.

**Bracing (`FallBrace`)**, when the owner says the character is awake (`Brace()`, right after the switch to ragdoll):
* the posture it fell from gives out over `braceGiveOutTime`, so knees buckle instead of vanishing;
* the hands go out ahead of the chest, which brings them down onto the ground; on its back they reach past the sides;
* the head is held back from the ground in front, or tucked in when it goes over backwards;
* `braceRelaxTime` after the chest is down everything is loose.
`GoLimp()` ends it (knocked out). A dead body never braces. The motors go through `SetHitboxMotor`, which works on the joints
of a ragdoll too.

### 5.10 Budget (dropped)

There were four slots for characters with a simulated flinch. Bullets simulate nothing any more, and whoever staggers or falls
is simulated in any case.

### 5.11 `ReactiveBody` API

```cpp
class ReactiveBody
{
public:
	ReactiveBody(Entity* owner, SkeletalMesh* mesh, CharacterController* controller,
		const BodyReactionRig& rig, const BodyReactionTuning& tuning);
	~ReactiveBody();

	void LoadAssets();   // main thread, after mesh->CreateHitboxes(): bind-pose heights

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
	// Owner, every frame the get-up animation plays, after Update: `pose` is what it wants, replaced by what the body does.
	void GetUpWith(AnimationPose& pose, float timeLeft, float dt);
	float GetUpPace() const;                  // 0..1, how fast that animation may go on
	bool GettingUp() const;
	void OnStoodUp();                         // get-up finished
	void Reset();                             // teleport, load, death: everything off, bodies kinematic
};
```

`Update` must do nothing (return false, clear the queues, `Reset()`) while `EngineMain::MainInstance->SimulatingGameTicks`
is true (fast-forwarded ticks at 5 to 20 Hz would explode the physics).

---

### 5.12 Pain (`ShotReaction`)

What a bullet does to a body beyond its push: a posture that lasts for a few seconds while the character goes on with what it
does. It changes the *animated* pose, before the balance (5.8) follows it, so it is the same whether the body
is simulated or not: for a simulated one it is what the muscles pull towards. It works like the shot behaviour of Euphoria: a pain lean that fades,
a turn with the bullet, hands that go for the wound a moment later, and eyes that go back and forth.

* **Posture by place.** Belly and hips: it folds over the wound and sinks into the knees. Chest: the hand goes there and the
  posture changes only slightly. Back: it arches with the arms flung out, then bends. Arm: the shoulder goes with the
  bullet. Thigh: it bends down to it; hit below the knee, it holds the leg above it. Neck and head: it ducks. The shock is over in about a second, the pain fades to half
  and stays while the hands hold the wound. Both feet keep their place when the hips sink.
* **Hands.** A hand without a gun goes to the wound. A wound in the middle gets both hands, one after the other; one at the
  side gets the hand of that side below the ribs and the other one above. A wounded arm is held against the belly while the
  other hand, if it is free, holds the wound. Shot from behind, the hands go to where the bullet would come out. The gun hand
  never lets go of the gun and stays on what it aims at (`SetGun`, every frame), and a gun that is drawn in the
  meantime takes its hand off the wound.
* **Contact.** The middle of the hand goes on the skin, palm to the body, elbow out, and in front of the body when the hand
  goes over to the other side.
* **Eyes.** The head goes between the wound and what it was looking at, at random intervals.
* **More hits** jerk it again, prolong the pain and move the hands to the new wound; the posture does not start over. A lighter hit within 0.15 s of a worse one changes nothing. Strength and
  times vary a little, so that two hits do not look the same.
* A fall ends it (`Reset`).

### 5.13 Getting up (`GetUp`)

The clip says what the body wants; the body does it. State stays `Fallen` until the owner says it stands.

* **Every frame of the get-up** the owner gives the pose it would have pasted (lying pose blended into the clip, and at the end
  into the standing one) to `GetUpWith` and pastes what comes back. The clip runs at `GetUpPace()`.
* **Following.** Every part is powered and collides with the world, but for the feet. The trunk, the hands and the feet are carried
  along with the pose by a critically damped spring with a limited force, the limbs mostly by the motors in their joints.
  It starts weak and gathers its strength in `getUpGatherTime`.
* **It waits for itself.** The further the trunk is off the pose, the slower the clip goes on.
* **Shot while it gets up.** What is hit is thrown and goes loose like in a standing body, and the whole body loses strength for a
  moment: it sags, and pushes itself up again. Hits add up (`Shake`) and are forgotten in about half a second; at
  `getUpGivesOut` it cannot go on and asks for a fall (four pistol bullets in quick succession, three in the legs). `ForceFall` does the
  same, and pushes count for a part of their momentum. After that it lies and starts again like after any fall. A bullet in the
  head knocks it down at once, as it does a standing one.
* **Stuck.** Held back for `getUpStuckTime` without being shot, the animation takes over within `getUpHandOver`: something in its way
  must not keep it on the ground for good.
* **The end.** In the last `getUpHandOver` seconds the simulated pose is blended into the wanted one, so that nothing jumps when
  `OnStoodUp` hands the parts back.
* **Saving.** Nothing of it is saved. A get-up that was saved goes on where the clip was, and is simulated again as soon as the
  bodies are in place.
* NPCs without a reaction play the clip as before.

Tests: `reaction_getup_physical`, `reaction_getup_no_slide`, `reaction_gets_up_beside_obstacles`; films `getup_*`.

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
	float gapPatience = 0.0f;          // s a gap under twice the tolerance may last before it is corrected
	float wallMargin = 0.03f;          // m kept between a corrected body and the wall
	bool fixTunnelling = true;         // a chain root went through a wall since its last good position
	bool fixLimbsThroughWalls = true;  // a body is on the other side of a wall from its joint
	bool fixStretch = true;            // a joint came apart
	bool renderWithoutStretch = true;  // the drawn ragdoll takes rotations from the bodies, lengths from the skeleton
	// A root that comes to rest this high over the ground is propped on its limbs (face down on its knees), which floor
	// grip alone can hold for good; it is pushed along the ground, away from the rest of the body, until it lies. 0: never.
	float proppedHeight = 0.0f;        // m
	float proppedPushSpeed = 1.0f;     // m/s
	// Folded legs can hold a knee up for good in a body lying on its back. The foot of such a leg is slid along the floor
	// down the body until the knee is below raisedKneeTarget, for 1.5 s at most and once in a fall. When both knees
	// are up the second foot starts 0.2 s after the first. 0: never.
	float raisedKneeHeight = 0.0f;     // m over the ground
	float raisedKneeTarget = 0.2f;     // m
	float raisedKneeSpeed = 0.75f;     // m/s
	// The hitboxes it looks at: the feet (left, right; their parents are the calves) and one high on the trunk.
	std::string leftFootBone = "foot_l";
	std::string rightFootBone = "foot_r";
	std::string chestBone = "spine_02";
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
  `lowerarm_r` and 150 N*s to `hand_r` (`Physics::AddImpulse`). Wait 2 s. Checks: `AllFinite`; no body ends beyond the
  wall; final joint gap at most 0.02 m (changed 2026-12-22). `Metric("max_gap", ...)`.
* `reaction_ragdoll_tunnel` (added 2026-12-22): a ragdoll body launched at a thin (5 cm) owned wall at 300+ m/s, with the
  correction on and off (and the same with the hand alone). Bodies ending beyond the wall are reported for both. Measured:
  none in either, so the correction has nothing to beat there.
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
2. Bend direction `u`: first swing `B - A` by the rotation from `normalize(C - A)` to `t` (the limb turns as a whole
   toward the target), then take the part of that swung vector perpendicular to `t`, normalised. Without the swing a
   nearly straight limb bends the wrong way when the target moves to the other side of the upper segment's line. If the
   part is shorter than 1e-4, use `normalize(cross(cross(t, C - A), t))`, and if that fails too, return unchanged.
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
   * Decided while implementing (2026-12-22): the motor spring of a powered body is 20 Hz (10 Hz when off), damping as
     before. At 10 Hz a powered arm never came within `settleAngle` of its animated rotation, so it never settled and its
     budget slot leaked.
   * The joint limits of a powered body are widened to hold its motor target (10 degrees beyond it) and restored when it
     goes kinematic or ragdoll; without this an animation pose outside the limits (a raised gun arm) could not be reached.
     A powered body also has gravity factor `1 - strength`.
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

Implement sections 5.3 to 5.11 exactly. Order inside the phase: types and tuning -> `BalanceModel`
-> `ReactiveBody` (hits, powered bodies, physics-to-pose, aim) -> `ActiveBalance` + probes -> falls and kicks -> `FallBrace`.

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
* `reaction_steady_aim`: three shots in the chest of a guard that aims: the gun stays as well on the player as unhurt.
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
   end). Replace the blend-in: `s = smoothstep(0, 1, clipTime / 0.8)`; `pose = Lerp(ragdollPose, clipPose, s)` (all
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

### Phase H: stumble clips (dropped)

Clips were made and tried, and looked like clips: the stumble is simulated now (5.8). The get-up clips stay
(`sourceAssets/StealthAction/animations/npc/stand_up.blend`), 5.8 s from the front and 5.9 s from the back (7.0 and 7.6 s
originally: only the calm parts are shorter).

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

### 7.4 Feet

A body that is dragged along with its feet looks like it skates; feet that are placed and a body that follows them look like
weight. So the feet are held where they were put, whatever the bodies do, and the test measures the corner of the sole a foot
stands on: under 2 cm for a whole step (`reaction_stumble_straight`, `reaction_stumble_diagonal`).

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

While the body is simulated (`MovesOwner()`) `velocity = BodyVelocity()`, which already has `WalkShare()` of the AI's own walk in it. The capsule collides as usual; the probes look ahead so the
fall over a railing starts before the capsule hits it.

### 8.3 Pain ladder mapping

| Cause | Pain ladder result | What happens |
|-------|--------------------|--------------|
| Gun | none, flinch, falter | AI: nothing (`hitPain` = None). Body: physical hit reaction + balance. |
| Gun | stagger | AI: stagger as now (helpless for `staggerTime`). Body: hit reaction + a push of `staggerPushSpeed`, so it stumbles. |
| Gun | over 50 damage | The ragdoll at once (`StartStunnedRagdoll`); the reaction goes Fallen. |
| Explosion | any | Hit reaction + push by damage; the pain ladder as now (usually knockdown). |
| Blade, Fire, Unknown | any | Unchanged (animations, parry, clips). |
| Physics | balance lost, trip, over | Knockdown for the AI. |

---

## 9. Later (not in this work)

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
6. **A held foot** that its leg no longer reaches rolls over the edge of its sole (5.8), the leg is never stretched.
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

**Decisions 2026-12-22**

These override the text of the phases above and the findings listed at the end of this section.

1. No stagger push. It goes with the pain ladder. A bullet acts only through its hit impulse in the balance model
   (`AddHit`), and stacked hits do the rest. In F2 remove the `staggerPushSpeed` branch (and the "Gun, stagger" row of
   8.3). Explosions keep their push.
2. A fall stops every action. When the NPC goes to the ragdoll (`StartStunnedRagdoll`, whatever the cause), a melee
   blow under way is cancelled. To do in phase F (F2), not before.
3. Feet knock down like calves: `KnocksDown` treats `foot_l` / `foot_r` as it does `calf_l` / `calf_r`. Done with the
   foot hitboxes, so finding 5 and the `KnocksDown` row below are settled.
4. The dog never gets a reaction. `UsesBodyReaction()` returns false in `NpcBase`; only the human archetypes return
   true, never `NpcDog`. To do in phase F.
5. `ApplyVelocity` feedback (finding 3) was to be decided at phase F. What the code did before it:
   * `MoveThisFrame` set `desiredDirection = vec3(0)`, called `FollowThePath` or `SlowToAStop`, then `FaceTheWayItGoes`
     and `ApplyVelocity`.
   * `FollowThePath` and `SlowToAStop` eased `desiredDirection` from `MathHelper::XZ(controller->GetVelocity())`
     (`Interp` is `mix(current, target, 1 - exp(-speed * dt))`, `source/Engine/MathHelper.hpp:17`).
   * `ApplyVelocity` handed `desiredDirection` to the controller with its own vertical velocity kept.
   * `StunInPlace` set the velocity to `(0, y, 0)`, and `BodyOnDamage` halved it on a hit with an attacker entity.
   So the velocity set last frame was the start of this frame's `desiredDirection`. With
   `move = StumbleVelocity() + desiredDirection * 0.3`, the last stumble velocity `s` would have come back in: at 30 fps,
   with a constant `s` and a walk wish `m`, the velocity settles near `1.34 * s + 0.06 * m` (`1.30 * s` when slowing to
   a stop). This was worked out from the code, not measured. The way out was to keep the AI's own velocity in a member of
   its own, ease that one, and add the stumble velocity only when it is handed to the controller.
   **Decided in phase F: that way out.** While the NPC is stumbling, `FollowThePath` and `SlowToAStop` start from the
   AI's own velocity kept in `NpcBase::ownVelocity` (read through `OwnVelocity()`), and the stumble velocity is added only
   to what `ApplyVelocity` hands to the controller. `StunInPlace` drops the kept velocity. Reason: an NPC without a
   reaction, or one that is not stumbling, reads the controller's velocity exactly as before, so its movement does not
   change, and the stumble velocity never feeds back into the AI's own.

**Decisions 2026-12-22, made while implementing**

* A reset (the game not simulating ticks) is skipped while the reaction is `Fallen`; the reaction says `Fallen` for as
  long as its owner is a ragdoll or getting up.
* A push or hit that takes the capture point past `maxCapture` is an immediate fall in every state, stumbling included.
* The reaction is created at the end of `NpcBase::Start` (the controller it needs does not exist in `LoadAssets`).
* The reaction is `EnterFallen` on death and after loading a dead or stunned NPC.
* While `Fallen`, animations are not forced to a full update (the ragdoll is driven as before).
* Walls: when undoing a joint stretch would pull a limb through world geometry, the correction leaves it; a short
  stretch is better than a limb through a wall.
* Over a railing (5.9): every body of the ragdoll gets the upward speed, not only pelvis, spine_01 and spine_02. With the
  trunk alone the legs dragged the pelvis back and the body stayed on the near side; the earlier test pass came from the
  old get-up, which put the capsule 1 m above the pelvis hanging on the railing and so carried the guard across.
* Get-up (phase G): the mesh is put 3 cm over the traced floor, where the controller's ground cast holds a standing body,
  and the capsule's gathered fall speed and step smoothing offset are cleared, so it does not sink and rise as it gets up.
* Get-up beside things: the clip's feet can be up to 0.8 m from the lying pelvis, which after a trip is inside the box it
  fell over. `HasRoomToStand` checks the place; if it is not free, the lying body turns (30 degree steps) and slides (up
  to 0.6 m) as little as it can to one that is, over a longer blend (`ragdollBlendTime`). With none free it gets up as is.
* `CharacterController` (engine bug, older than this layer): when a character passed straight from one body to another, the
  attach point was stored in the old body's space and read in the new one's, and it was moved by the distance between
  their origins (up to 10 m). Test: `reaction_changes_ground_in_place`.
* Get-up blend: turning a limb from the lying pose into the clip pose swings it through an arc that can dip into the
  floor. During the blend a hand or a foot is not taken lower than it is at either end of it (two bone IK).

**Decisions 2026-12-23**

* The stumble is simulated instead of played (5.8), an awake body braces for the ground (5.9).
* While stumbling, "thrown too hard" does not count the character's own walk (`BalanceModel::walk`): a walking NPC would
  fall from a push that a standing one takes.
* "Arrived" is asked for a place (`NpcBody::ArrivedAt`): the flag of the last point also counted for the next one, and a chain
  of points without a wait was skipped through without a step.

**Decisions 2026-12-22, after the first look at it**

* A task that locks the body in place (a seat, a smoking spot, any task not yet under way) is let go while the NPC is
  balancing, so a push moves it; the task takes it back afterwards (`NpcBase::UpdateTask`).
* Ragdoll feel: loose and heavy, no springs, no motors in a dead or a knocked down ragdoll
  (`RagdollPoseFollowStrength = 0` for the knockdown), no velocity limits. Three settings per mesh, whose defaults keep the
  old behaviour: `SkeletalMesh::RagdollAngularDamping` (-1 = the hitbox damping of 10; StealthAction NPCs use 0.5),
  `SkeletalMesh::RagdollJointDamping` (per second, 0 = off; NPCs use 2) and `SkeletalMesh::RagdollJointFriction`
  (0 = none; no game sets it, owner: "better remove friction"). The measure is the scenario `reaction_ragdoll_feel`.
* The bodies are hardly damped, the joints are: damping the bodies' own turning slows the whole fall, reads as stiff and
  changes with the frame rate. Joint damping only acts on how a part turns relative to its parent. Before every physics
  step (`SkeletalMesh::StepRagdolls`, called from `EngineMain::GameUpdate`) each joint of a dead, knocked down or limp
  body gives up the share `1 - exp(-c * dt)` of that relative turning, with equal and opposite impulses on the two sides
  of the joint. Each side is everything joined to the pivot on it, moved as one piece (`Physics::DampJoint`): the pair
  keeps its momentum, the other joints are not disturbed, and the result does not depend on the step rate. It is zero at
  rest, so it never holds a posture. Damping only the two hitboxes of a joint does not work: a leg swinging from the hip
  crossed its rest 7 times at any strength, because the hip sees the thigh alone while the whole leg swings.
* What stops the to and fro also takes from the first swing, so the damping is light: a free limb may swing (owner: not
  stiff, not springy). `reaction_ragdoll_feel` lets a hanging leg cross its rest 3 times from the hip and every other
  joint twice. At 4 every joint crosses once at most and the arms and legs give about a third less.
* The renderer is not needed to test: `run_ai_tests.ps1 -NoRender` starts the game with `-renderapi noop`, which on
  Windows reads the Direct3D 12 shader files (`Shader::GetPlatformRendererFolder`). Captures render, no faster than 30
  frames a second (`AiTest::Shots::PaceRender`).
* A body lying on its back can rest with a knee standing on its folded leg (about 0.5 m): the foot grips the floor while
  the body slides back over it, and the pose is stable. `RagdollCorrectionSettings::raisedKneeHeight` (default 0 = off,
  guards 0.25 m) slides that leg's foot down the body at 0.75 m/s, for 1.5 s at most, until the knee is under 0.2 m.
  The calf is moved at half the foot's speed, so the shin swings about a knee that stays put (moved as fast as the foot
  it dragged the knee and the whole body after it), and neither part grips the floor meanwhile. The joints take from a
  speed that is set, so a foot that moves slower than asked is given more. With both knees up the second leg starts
  0.2 s after the first, so they do not move as one. It runs with the joint damping, once a physics step, so it works for
  a body nobody sees. Measured at 30 steps a second: falls end at 0.13 to 0.14 m. A leg folded flat, its knee bent the
  full 155 degrees, takes longest, as the knee has to rise before it can come down (with a 1 s limit 4 of 9 knees of a
  guard shot in the calf ended at 0.38 to 0.47 m). With 1.5 s, 8 of 9 end at 0.12 to 0.16 m and one at 0.27 m. In play
  the get-up, about 2 s after the hit, ends a knocked down guard's slide in any case.
* A body that loses its legs is on the floor at once: pelvis under 0.35 m within 0.8 s and lying on the floor at rest
  (under 0.25 m); scenario `reaction_knockdown_drop`. Joint limits that stopped this were widened in the guard, base and
  mobster rigs: knee flexion 155 degrees (80 before), hip extension 25 (0 before), ankle swing 45 (30 before). A limit
  narrower than the body needs turns the leg into a stool.
* Knees that fold that far let a body come down face first onto them and stay there, hips in the air. Two things stop
  it: the guards' hitboxes have a floor friction of 0.5 instead of 0.9 (`NpcBase::BodyLoadAssets`; the over assist gives
  each body back the friction it had), and `RagdollCorrectionSettings::proppedHeight` (default 0 = off, guards 0.29 m)
  pushes a pelvis that rests that high along the ground until it lies. At 0.24 m it also caught, at 60 steps a second,
  a body whose pelvis rested on a folded leg (0.25 m) and slid it half a metre.
* The joint gap allowed at rest by the wall stretch test is the correction's `jointGapTolerance` plus 1 mm for rounding.
  The correction brings a joint to 0.85 of the tolerance, so a wedged limb that the next step pushes out again stays
  inside it.
* `RagdollCorrectionSettings::gapPatience` (default 0, guards 0.5 s): a gap under twice the tolerance is only
  corrected once it has stayed that long. With the loose ragdoll, correcting a passing gap just over 2 cm kept disturbing
  a leg on the floor until the drawn foot went 9 cm under it. The stretch correction also no longer carries a body, or one
  that hangs below it, down into the floor it lies on.
* A knocked down body lies still (every body under 0.1 m/s) within 2.3 s of its pelvis reaching the floor; checked by
  `reaction_ragdoll_feel`. This is measured behaviour (1.47 to 2.23 s at 30, 60 and 144 steps a second), not a target
  met by tuning. The known cause of the long times is a late tip of a thigh or a foot by 1-2 cm, after the knee slides
  are over; with hardly damped bodies it comes and goes between runs and between step rates.
* Kinematic hitbox velocities are the move divided by the time it took: a mesh nobody sees is placed only every few
  seconds. Velocities older than a frame are not handed to a ragdoll or to a part that starts to be simulated, and
  `StartRagdoll` first puts bodies that old where the pose is now. Before
  this an unseen guard was thrown to the floor at up to 11 m/s; check in `reaction_knockdown_drop`.
* A powered joint (a part hit while standing) has a spring of 20 Hz with damping 2.0 while its motor is on, and the
  ragdoll's 10 Hz when off (`Physics::UpdateSwingTwistMotor`). At 10 Hz the head and neck hung over 10 degrees under
  their target.
* The two bone IK first swings the whole limb onto the line to the target and only then bends it, so a nearly straight
  leg cannot bend backwards (`SkeletalMesh_AnimationPoseManip.cpp`).
* Debug keys, only with `-reaction_debug`, on the NPC under the crosshair: F8 push 2 m/s, F9 push 4 m/s, F10 force a fall,
  F5 shoot the right calf (`Debug/ReactionDebugKeys`).
* Look captures: `-headless -no_map -reaction_look <case[,case]|all> -reaction_look_dir <folder>` films the cases of
  `Debug/AiTests/Scenarios/Reaction.cpp` with a fixed camera, a PNG every 1/15 s and `positions.csv` with the pelvis, head,
  hands and feet.

Written by whoever starts phase 0, as section 2a says: one line per NPC symbol this document names, old name ->
new name and file:line, or "gone" (then stop and ask). Empty until then.

Paths are relative to `source/Games/StealthAction/`; `N/` is `Entities/Npc/`. Line numbers as of 2026-12-22. "Gone" rows
that a later phase needs are the open questions listed under the table.

**Classes and files**

| Name in this document (2026-12-13) | Now (after the rewrite) |
|------------------------------------|-------------------------|
| `NpcBase` | `NpcBase` (`N/NpcBase.h:50`), derives from `Entity` directly; code split over `NpcBase.cpp`, `NpcBaseBrain.cpp`, `NpcBaseDamage.cpp`, `NpcBaseSave.cpp`, `NpcBaseMessages.cpp` |
| `Npc` (class), `Npc.h/.cpp` | Gone: merged into `NpcBase`. Kinds are subclasses: `NpcGuardRanged/Melee/Hybrid` (`N/NpcGuard.h:7-32`), faction classes (`N/Factions/`), `NpcCivilian` (`N/NpcCivilian.h:6`), `NpcDog` (`N/NpcDog.h:6`). What the document says for `Npc` goes into `NpcBase`, but `NpcDog` has a quadruped rig and must not get a `ReactiveBody` |
| `NpcBody` | `NpcBody` (`N/Body/NpcBody.h:102`, `N/Body/NpcBody.cpp`), a member `NpcBase::body` (`N/NpcBase.h:479`) |
| `Brain/Body/NpcPain.h` | Gone (deleted). See "Pain and knockdown" below |
| `Brain/NpcData.h` | `N/NpcTuning.h` (`NpcProfile` at 701) |
| `Entities/Explosion.cpp`, `Bullet.cpp`, `weapon_cane.cpp`, `weapon_crucifix.cpp`, `weapon_twinsword.cpp`, `CaneProjectile.cpp` | Same places |

**Hit path, pain and knockdown**

| Name in this document (2026-12-13) | Now (after the rewrite) |
|------------------------------------|-------------------------|
| `Npc::OnPointDamage` | `NpcBase::OnPointDamage` (`N/NpcBaseDamage.cpp:67`): melee guard block, then `BodyOnPointDamage` |
| `NpcBase::OnPointDamage` (damage multiplier) | `NpcBase::BodyOnPointDamage` (`N/NpcBase.cpp:113`) |
| `NpcBase::ApplyPointDamage` | Same (`N/NpcBase.cpp:129`): `Entity::OnPointDamage`, `StealthGore::OnNpcPointDamage`, `KnocksDown` -> `StartStunnedRagdoll` and a `PendingHit` with `knockdown`; the body reaction gets the hit through `NpcBase::OnReactionHit` (`N/NpcBaseDamage.cpp:40`) |
| `Npc::OnDamage` | `NpcBase::OnDamage` (`N/NpcBaseDamage.cpp:98`), Health in `NpcBase::BodyOnDamage` (`N/NpcBase.cpp:152`) |
| `NpcBase::OnDamage` halves velocity and `speed` | `NpcBase::BodyOnDamage` (`N/NpcBase.cpp:152`), only when `DamageCauser != nullptr` |
| `CauseOf(weapon)` | Same mapping, free function in `N/NpcBaseDamage.cpp:12` (file-local) |
| `NpcBodyCause` (`Gun`, `Explosion`, `Blade`, `Fire`, `Unknown`) | Same (`N/Detection/NpcBodyInfo.h:16`) |
| `lastDamageCause` | Same (`N/NpcBase.h:514`), set first thing in `NpcBase::OnDamage` |
| `KnocksDown` | `N/NpcBase.h:459`: `profile.knockedDown` and (`calf_l`/`calf_r`/`foot_l`/`foot_r` or damage after the hit zone multiplier > 50) |
| `pain.Hit(...)`, `hitPain`, `NpcPain`, `NpcPainTuning`, `profile->pain` | Gone. No ladder: a gun hit does nothing to the body unless `KnocksDown`; any other hit with damage >= 3 plays the whole stun clip once (`hit.stun`, `N/NpcBaseDamage.cpp:116`) |
| `NpcPainLevel` (None, Flinch, Falter, Stagger, Knockdown), `staggerTime` | Gone. Only two reactions are left: stun (`painUntil`, `N/NpcBase.h:501`; `InPain()` 433) and knockdown (`StartStunnedRagdoll`; `IsKnockedDown()` 434) |
| `Npc::StartPain(level, time)` | `NpcBase::StartPain(double now)` (`N/NpcBaseDamage.cpp:164`): the stun clip only; does nothing while knocked down |
| `StartPain(Knockdown)` (the AI treats it as a knockdown) | No such call. A knockdown is `StartStunnedRagdoll()` plus a `PendingHit` with `knockdown = true` (`N/NpcBase.cpp:129`), which `TakeHits` counts |
| `painStats.knockdowns` | Same (`N/NpcBase.h:425`, `GetPainStats()` 431) |
| `PendingHit` | `NpcBase::PendingHit { stun, knockdown, amount, attackerId, origin }` (`N/NpcBase.h:486`), guarded by `hitMutex` (495) |
| `TakeHits` | `NpcBase::TakeHits` (`N/NpcBaseDamage.cpp:137`), called from `UpdateBrain` (`N/NpcBaseBrain.cpp:441`), not while unconscious |
| `mind.OnDamaged` | `NpcMind::OnDamaged` (`N/Detection/NpcMind.h:153`): only for hits with an attacker or damage (`N/NpcBaseDamage.cpp:148`) |

**Update, movement, animation, ragdoll**

| Name in this document (2026-12-13) | Now (after the rewrite) |
|------------------------------------|-------------------------|
| `NpcBase::AsyncUpdate` | `N/NpcBase.cpp:400`: `TickTheController` (405), `UpdateBrain`, dead: `UpdateWhileDead` (415), `PutTheVoiceOnTheHead` (419), `StunInPlace` or `MoveThisFrame` (422, 424, stunned when `isStunned()` or `mesh->InRagdoll`), `UpdateAnimations`, `PlaceTheMesh` (432), `UpdateBodyReaction`, `UpdateReturnFromRagdoll` (441), `RefreshHitboxes` (444), `UpdateWeaponMesh` (448), `TickTheHitboxDelay` (451) |
| `ApplyVelocity` | `N/NpcBase.cpp:618`: `desiredDirection` (a velocity, m/s), the stumble velocity while stumbling, and the controller's vertical velocity. See note 5 |
| `desiredDirection`, `movingDirection` | Same (`N/NpcBase.h:133-134`) |
| `UpdateAnimations(forceFullUpdate)`, `PasteAnimationPoseWithCloth` | `N/NpcBase.cpp:888`; with a reaction the paste is in `UpdateBodyReaction` (951). Also called by `UpdateWhileDead` (479) |
| `PlaceTheMesh` | `N/NpcBase.cpp:647` (yaw from `movingDirection`) |
| `RefreshHitboxes` (rendered or fighting) | `N/NpcBase.cpp:661` (`mesh->WasRended`, `InFight()` or an active reaction, else once per `tickIntervalDelay`) |
| `UpdateWeaponMesh`, `weaponMesh`, `weapon` bone | `N/NpcBase.cpp:698`; `weaponMesh` `N/NpcBase.h:81` |
| `NpcBase::FireShot(aimPoint, ...)` | `N/NpcBase.cpp:823`, called by `NpcGun` (`N/Body/NpcGun.cpp:56`) |
| `StartStunnedRagdoll` | Same (`N/NpcBase.cpp:180`, public `N/NpcBase.h:191`) |
| `UpdateStunnedReturn` | `N/NpcBase.cpp:204`, called from `StunInPlace` (521) |
| `StartReturnFromRagdoll` | `N/NpcBase.cpp:233` |
| `UpdateReturnFromRagdoll`, `returningFromRagdoll` | `N/NpcBase.cpp:299` |
| clips `front` / `back`, `standUp.glb`, `getFromRagdollAnimation` | Same; loaded in `BodyLoadAssets` (`N/NpcBase.cpp:1010-1011`) |
| `pelvisBlendTimer`, `animationStateSaveData` | `N/NpcBase.h:113`, `:66`; saved in `BodySerialize` (`N/NpcBase.cpp:1042, 1049`), loaded in `BodyDeserialize` (1096, 1103) |
| `Serialize` / `Deserialize` | `N/NpcBaseSave.cpp:5`, `:34` (they call `BodySerialize` / `BodyDeserialize`, `N/NpcBase.cpp:1025`, `:1087`) |
| `NpcBase::LoadAssets`, `mesh->CreateHitboxes(this)` | `NpcBase::LoadAssets` (`N/NpcBaseBrain.cpp`) -> `BodyLoadAssets` (`N/NpcBase.cpp:974`), `CreateHitboxes` at 1000 |
| `Death()` | `N/NpcBase.cpp:67` |
| `controller` (protected), `mesh`, `KnockOut()` (public) | `N/NpcBase.h:58` (`mesh` is `Entity`'s), `KnockOut` at 337; `NpcBase::KnockOut` (`N/NpcBaseDamage.cpp:242`) |
| `controller->isCrouched` | Same; `IsCrouched()` (`N/NpcBase.h:207`) |
| `isStunned()` | Same (`N/NpcBase.cpp:175`, not const): `returningFromRagdoll \|\| stunnedRagdoll` |
| `NpcBody::Apply`, `npc.crouchRequested = intent.crouch` | `N/Body/NpcBody.cpp:92`, crouch order at 125 (applied on the main thread by `ApplyStance`, `N/NpcBase.cpp:873`). `intent` there is already a copy of the skill's wish |
| `npc.speed = PaceFor(intent)` | `NpcBody::ApplyMovement` (`N/Body/NpcBody.cpp:132`, speed set at 146 and 167); `PaceFor` at 83 (`intent.speed` wins over the gait) |
| `NpcGait::Run` / `NpcGait::Walk` | Same (`N/Body/NpcBody.h:16`); walk and run speeds `NpcProfile::walkSpeed/runSpeed` (`N/NpcTuning.h:709-710`) |
| `LetASkillRun` only when `isStunned() == false` | `N/NpcBaseBrain.cpp:457` (call), `:527` (function). See note 2 |

**Test harness (section 4.4, phase 0, test scenarios)**

| Name in this document (2026-12-13) | Now (after the rewrite) |
|------------------------------------|-------------------------|
| `Ctx`, `World`, `Puppet`, `Scenario`, `Register` | Same (`Debug/AiTests/AiTest.h`); `Scenario` also has `watchHostile` |
| `Kit::CleanRoom(ctx)` | `Debug/AiTests/Scenarios/ScenarioKit.h:115` |
| `Kit::SpawnGuard(ctx, name, floor, yaw, task, profile)` | `ScenarioKit.h:56`: the last argument is the entity class name (default `npc_guard` = `NpcWatchGuardRanged`, `N/Factions/NpcWatch.cpp:38`) |
| `Kit::SpawnTaskPoint`, `Kit::CentreOffset` | `ScenarioKit.h:69`, `:87` |
| `RegisterAllScenarios`, `ScenarioList.cpp`, `Scenarios/Bodies.cpp` | Same |
| tier `combat` | `combat` |
| tier `bodies` | No scenario registers it: the body scenarios (`Bodies.cpp`, `social_body_*`) are in tier `social`. Regression filter: `combat,social` |
| combat setup of `Combat.cpp`; bullet stand-in | `Surround` / `Appear` helpers in `Combat.cpp`; `PainRules` there already uses `Entity bullet; bullet.ClassName = "bullet";` |

**Models**

| Name in this document (2026-12-13) | Now (after the rewrite) |
|------------------------------------|-------------------------|
| `base.glb`, `guard.glb`, `mobster.glb` | Guards use `guard.glb` (`N/NpcTuning.h:703`), civilians `base.glb` (`N/NpcCivilian.cpp:7`), no class uses `mobster.glb`; the dog uses `models/enemies/dog/dog.glb` (`N/NpcDog.cpp:13`) |

**Findings that need a decision before phases F and G**

1. The pain ladder is gone, so section 8.3 cannot be done as written. Gun none / flinch / falter is what a bullet does today
   (nothing to the AI), so the F2 edit of `OnDamage` is not needed. "Gun, stagger -> push of `staggerPushSpeed`" has no
   trigger any more: when, if at all, does a bullet push the NPC? For `OnBalanceLost` the matching thing is to count a
   knockdown the way a hit does (`PendingHit::knockdown`), not `StartPain`.
2. A skill cannot run while the NPC is down, but a melee blow already under way goes on: `body.Apply` still runs
   `NpcMelee::Update` (no `isStunned` check, and a knockdown does not call `Cancel`). F2 says to stop and ask.
3. F1's `move = StumbleVelocity() + desiredDirection * keepMoveFraction` cannot be used literally: `FollowThePath` and
   `SlowToAStop` start `desiredDirection` from `controller->GetVelocity()`, so the stumble velocity feeds back into it
   (about 1.3 times the disturbance, and the AI's own walk mostly lost). The AI's own velocity has to be kept apart.
4. `NpcDog` shares `NpcBase`: `UsesBodyReaction()` has to be true for guards and civilians only (mapping of `Npc` above).
5. With `foot_l` / `foot_r` hitboxes (A3) a shot in the foot is no longer reported as `calf_*`, so `KnocksDown` does not
   fire for it. Should the feet knock down too?
---

## 12. How to try it

**Command line** (from `source/Games/StealthAction/`, with a build of this branch):

```
StealthAction.exe -map lvl2.bsp -reaction_debug
```

`-reaction_debug` draws the probes and balance lines and turns on the keys below. They act on the NPC under the
crosshair:

| Key | What it does |
|-----|--------------|
| F8 | push at 2 m/s the way you look |
| F9 | push at 4 m/s |
| F10 | force a fall |
| F5 | shoot the right calf |

**Films without a window** (fixed camera, a PNG every 1/15 s and `positions.csv`):

```
StealthAction.exe -headless -no_map -reaction_look fall_dead,calf_knockdown_prone -reaction_look_dir D:/BodyReactionLook
```

`-look_fps 60` films at the uneven frame times of real play, `-look_short` stops a second after a fall.
`-reaction_look all` films every case; the case names are the list at the end of
`Debug/AiTests/Scenarios/Reaction.cpp` (without the `look_` prefix).

**Which values to change.** The first group is in `NpcBase::BodyLoadAssets` (`Entities/Npc/NpcBase.cpp`), the joint
limits are in the `.skmm` of the model, the rest are fields of `BodyReactionTuning` (`BodyReactionTypes.h`), changed per
NPC kind by overriding `NpcBase::ReactionTuning()`.

*Looser or stiffer ragdoll*

| Value | Now | Effect |
|-------|-----|--------|
| `mesh->RagdollJointDamping` | 2 /s | lower: limbs swing more and to and fro (the hip first); higher: stiffer |
| `mesh->RagdollAngularDamping` | 0.5 | damps every body's turning, the whole fall included; keep it low |
| `mesh->RagdollJointFriction` | 0 (none) | a share of the weight hanging below a joint; holds knees raised |
| floor friction of the hitboxes (`Physics::SetFriction` loop) | 0.5 | lower: slides more; higher: a body on its face stays propped on its knees |
| `RagdollCorrection.proppedHeight` | 0.29 m | a pelvis resting higher than this is pushed along the floor until it lies |
| `RagdollCorrection.raisedKneeHeight` | 0.25 m | a knee left standing higher than this on a body on its back is slid down; 0: off |
| `twistParameters` in the `.skmm` | per joint | how far a joint bends; too narrow and a leg becomes a stool |

*Stronger or weaker stumble*

| Value | Now | Effect |
|-------|-----|--------|
| `hitDisturbanceScale` | 1.0 | how much a hit pushes |
| `swayThreshold` | 0.12 m | how much is taken without a step |
| `stayUpright` | 2.0 /s | the main one: lower, it staggers further and falls more often; higher, it stops sooner |
| `maxSteps`, `perStepStabilityCost` | 7, 0.06 | how long it can stagger before its legs give way |
| `stepStretch`, `stepStretchBack` | 1.04, 1.12 | of the leg's length; lower: the foot left behind comes along sooner, below about 1.08 backwards the NPC falls |
| `stepCatch` | 0.8 | lower: more and smaller steps; 1: each step stops it dead |
| `strideMax` | 0.7 | how far a foot goes, as a share of the leg |
| `uprightStiffness`, `uprightTurn` | 13, 170 | lower: the trunk swings and tips more |
| `muscleTension` | 0.5 | lower: looser arms, head and spine |
| `armReach`, `weaponArmReach` | 0.85, 0.35 | how much the arms fight for balance |
| `braceEffort`, `braceHold` | 0.6, 0.35 | how hard it catches itself on the ground, and how slowly it gives out |
| `keepMoveFraction` | 0.3 | how much of its own walk it keeps |
| `aimSteadiness` | 0.85 | how well it keeps the gun on its target while it staggers (it does so fully when it is only shot) |
| `hitMostCapture` | 0.07 m | over 0.12 (`swayThreshold`) bullets alone make it stagger |

*A bullet*

| Value | Now | Effect |
|-------|-----|--------|
| `ReactionImpulseBase`, `ReactionImpulsePerDamage` (`NpcBaseDamage.cpp`) | 4, 0.35 N*s | how hard a bullet pushes: the main one. Change it, and `shotLoadFrom`, `shotLoadMost`, `painReferenceImpulse` and `hitStabilityReferenceImpulse` go with it by the same factor, or it falls and hurts sooner or later than before |
| `BulletImpulse` (`ReactionImpulse.h`) | 4 + 0.8 per damage, N*s | how hard a bullet knocks somebody it brings down or who lies there already; loose things get (damage + 3) x 10 |
| `BodyReaction::Strength` | 1 | push and posture of every reaction together; Page Up / Page Down with `-reaction_debug`. How much a body takes before it falls stays as it is |
| `hitPartSpeed` | 2.5 m/s | how fast a light part is thrown |
| `ReactionFullDamage` (`NpcBaseDamage.cpp`) | 10 | bullets of less damage (pellets) push less |
| `shotAbsorbed` | 0.6 | higher: the trunk is thrown about less |
| `shotLoadFrom`, `shotLoadMost`, `shotLoadTime` | 36, 60 N*s, 0.7 s | from how many bullets at once on the whole body is simulated, and where it stands up to none (one of 25 damage has 13); lower: a shotgun fells more often |
| `shotStagger`, `shotCaught`, `shotStaggerMost` | 0.14 m, 0.15 s, 1 s | how easily and how long a bullet makes it stagger, and so hold its fire |
| `strengthHoldTime`, `strengthRecoverTime` | 0.1, 0.45 s | how long what was hit stays loose |
| `hitStrengthMin`, `hitStrengthNear`, `hitStrengthArch` | 0.3, 0.5, 0.6 | how loose: lower, and the part swings about more |
| `handsHold`, `headHold` | 0.75, 0.7 | how well hands and head keep their places |
| `keepPace`, `paceChange` | 2.5 /s, 3.5 m/s2 | how well it walks on through a hit |

*A hurt leg*

| Value | Now | Effect |
|-------|-----|--------|
| `legHurtPerHit`, `legHurtThigh` | 0.6, 0.75 | how badly one hit hurts it |
| `legGiveTime` | 0.22 s | how long it carries nothing: longer, and it falls more often |
| `legWeakTime`, `legHurtCarry` | 0.5 s, 0.3 | how long it is weak after that, and what it still carries then |
| `legHoldOut` | 0.75 | lower: falls sooner from two quick hits in the legs |
| `legLimpThigh`, `legLimpCalf`, `legLimpFoot`, `legHurtFade` | 0.8, 1.5, 4.5 s, 1 s | how long it limps by where it was hit |
| `legHurtWalk`, `legHurtSink`, `legHurtHeel` | 0.4, 0.045, 0.55 rad | how it limps: pace, dip, raised heel |

*Pain*

| Value | Now | Effect |
|-------|-----|--------|
| `painReferenceImpulse`, `painLeast` | 13 N*s, 0.45 | the hit that bends it in full, and the share the lightest one still asks for |
| `painReachDelay` | 0.2 s | until the hands go for the wound |
| `painReachTime` | 2.6 s | how long they stay (0.6 of it after a light hit) |
| angles in `ShotReaction::Pose` | | how far it bends, turns, leans and sinks per part of the body |

*How easily a guard falls*

| Value | Now | Effect |
|-------|-----|--------|
| `maxCapture` | 1.8 m | lower: falls at once from weaker hits |
| `minStabilityToStand` | 0.05 | higher: falls sooner after several hits |
| `hitStabilityCostLegs` and the other costs | 0.38 (legs) | what a hit on each region costs; the legs decide how many quick hits in them it takes (3) |
| `hitLeastStability` | 0.55 | what hits anywhere else leave of it at least |
| `hitStabilityReferenceImpulse` | 14.5 N*s | the hit strength that costs the full amount |
| `stabilityRegenDelay` / `Rate` | 0.6 s / 0.5 per s | how fast it recovers |
| `NpcBase::KnocksDown` | damage over 50 | what throws it down whatever the balance says |

*Help over a railing*

| Value | Now | Effect |
|-------|-----|--------|
| `toppleTurnPerSpeed`, `toppleTurnMin`, `toppleTurnMax` | 1.6, 4.5, 6.5 rad/s | how quickly it turns over the edge |
| `toppleSlideMin`, `toppleSlideMax` | 0.8, 2 m/s | how quickly it slides across the top |
| `overMinSpeed`, `tripMinSpeed` | 0.6, 0.7 m/s | lower: it goes over from weaker pushes |
| `toppleMaxDepth` | 1 m | on anything deeper it stays lying on top |
| `toppleFriction`, `toppleTime` | 0.05, 1.3 s | grip on the edge, and how long the help lasts at most |
