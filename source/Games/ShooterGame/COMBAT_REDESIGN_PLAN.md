# Combat redesign: implementation plan

**Section 13 (2026-12-22) is the current design. Where an older section says something else about the kick, the dash, the off-hands or juggling, section 13 counts.**

`COMBAT_DESIGN.md` (next to this file) is the contract: it says **what** the combat is. This plan says **what to build, in what order, and how to check each step**. It covers the **Launched core** (first build). Everything else in the design doc is listed in §9 and gets its own plan later.

When this plan and the code disagree, read the code again and then **stop and ask the owner**. Do not invent behaviour. A step marked **STOP** means: report what you found and wait.

## 0. Rules

1. Work only in `source/Games/ShooterGame/`. No engine changes (`source/Engine`). If you think you need one, **STOP**. (`Time::AddTimeScaleEffect`, `CharacterController::gravity`, `DebugDraw`, `AiPerceptionSystem::GetObserversInRadius`, `ThrownProjectileBase` already exist and are enough.)
2. Keep the architecture. Use `Entity`, `WeaponOffhand`, `WeaponFirearm`, `ThrownProjectileBase`, `WeaponDefs` rows, `Player::bodyAnimator`-style member objects, `Input::AddAction`, `CONSOLE_FUNC`. No Unreal-style wrapper layers, no data-driven rule engines. Tuning is C++ constants in one header (§2).
3. Search before you write a helper (`MathHelper`, `Time`, `RandomHelper`). Never duplicate one.
4. `Player.cpp` is 4000+ lines: new behaviour goes into the new classes of §2, `Player.cpp` only gets the calls into them.
5. Weapon grid, `WeaponDefs`, inventory mode and saves keep working. Nothing new is saved: Launched state, kick cooldown and projectiles are transient, cleared on load. Old saves must load.
6. Don't build or run the game unless the owner asks. The owner builds and judges the feel. After each phase, list exactly what the owner should look at.
7. Don't touch StealthAction, HorrorGame, SimGame or SlasherGame.
8. One phase at a time. After each phase **stop** and let the owner check it.

## 1. Decisions already taken

| # | Decision |
|---|---|
| D1 | The four main weapons are the existing ones, reworked: `weapon_revolver` = Six-Shooter, `weapon_shotgun` = Lever-Action Shotgun, `weapon_tommy`/`weapon_mpsd` = Clockwork Carbine, `weapon_sniper` = Artifice Arquebus. Same classes, same `weapon_defs.csv` rows. |
| D2 | The Sawed-Off becomes an **off-hand** (RMB). The existing main `weapon_sawed` stays as it is for now (it is a main weapon in the grid); the off-hand is a **new class** using the same model, **mirrored**. |
| D3 | Enemy `Launched` is built on the NPC's `CharacterController`: set velocity, scale gravity down while launched, player hits refresh the hang. No ragdoll for launching. The ragdoll stays for death and the existing stagger. |
| D4 | Off-hand weapons are drawn **only while in use** (done: `Player::UpdateWeapon`, applies to crucifix, cane and the new ones). |
| D5 | Inputs: **Kick = F** (tap / hold). **Q** cycles the off-hand weapon. **Left Ctrl is also crouch** (C stays). Ground slam = double crouch press (later phase, §9). Mouse wheel and number keys stay as they are. |
| D6 | The main shotgun no longer hides its left arm (done: `weapon_shotgun.cpp`). |
| D7 | First build = the Launched core: shared `Launched` state, Tap Kick, Sawed-Off off-hand, Grenade Launcher off-hand, Six-Shooter bonus. |
| D8 | The kick animation is `GameData/models/player/weapons/kick/kick.glb` (made by the owner). It has **no viewmodel and no arms model**: it is a body-skeleton model with its own mesh (jacket, pants, shoes, gloves, head) and two clips: `kick_in` (the held wind-up pose, its duration may be stretched and its last frame held) and `kick_out` (the kick itself). **Corrected by the owner 2026-12-20:** the kick is treated as another weapon: the kick is a **viewmodel attached directly to the camera** (like the weapons' viewmodels) made of **two models, like a weapon and its arms**: `kick.glb` (`kickMesh`) is never drawn and only DRIVES the animation; its pose is pasted by bone name (`PasteAnimationPose`) into a second `SkeletalMesh` (`kickModel`) loaded from `player_body.glb`, the same mesh and textures as the player body, which is the model that is drawn. (kick.glb has 4 extra bones, `weapon_l/r` and `muzzle_l/r`; the paste ignores them.) It never uses, moves, hides or restores `Player::bodyMesh` itself. **Owner 2026-12-20 (second correction):** the camera never becomes third person; in the Hold Kick pause the PLAYER orbits the enemy closely. The held weapons hide while it shows and come back up after it, like a draw. |

Proposed by this plan, the owner may overrule (marked **P** so they are easy to change):

| # | Proposal |
|---|---|
| P1 | `lastSlot` moves from Q to **X** (Q is taken by the off-hand cycle). |
| P2 | `block` moves from Left Ctrl to **Left Alt** (Ctrl is crouch now; the sword weapons read `block`). |
| P3 | Gamepad: Kick = right shoulder (`GamepadButton::RightShoulder`). The off-hand cycle gets no gamepad button (the D-pad already drives the grid, including the left-hand column). **STOP** and ask if `RightShoulder` is already bound; do not guess. |
| P4 | A heavy NPC (anything that is not fodder) resists `Launched` until its poise is fully broken (owner, 2026-12-21): only while it is staggered (`IsStunned()`, which only a full `PoiseBreakDebuff` sets). Poise damage alone is not enough. Fodder = every NPC class that does not override §3.5 `GetLaunchResistance()`. |
| P5 | Grenade Launcher has no model yet: use `GameData/models/player/weapons/cannon/cannon.glb` mirrored as a placeholder and tell the owner. |

## 2. New files and tuning

All new files go in `Entities/Player/Combat/` (new folder, same include style as the rest of `Entities/Player`). Check how CMake collects sources (glob or list); if it is a list, **STOP** and ask.

| File | Content |
|---|---|
| `LaunchTuning.h` | One `struct LaunchTuning` with `static constexpr` values (below). The only place numbers live. |
| `LaunchState.h/.cpp` | `class LaunchState`: the one `Launched` state shared by player and enemy (§3). |
| `PlayerKick.h/.cpp` | `class PlayerKick`: Tap Kick (§4). Owned by `Player` as a member, like `bodyAnimator`. |
| `LaunchBlast.h/.cpp` | What the launching blasts share (bowling, slam, grenade): find the enemies in a sphere, plain damage, throw them outward, the explosion effect without damage (`Explosion::visualOnly`). |
| `PlayerSlam.h/.cpp` | `class PlayerSlam`: the ground slam and the Meteor Slam (§12). Owned by `Player`. |

**As built (2026-12-20):** every number is in `LaunchTuning.h`, grouped and commented there; read it, not this file. Groups: `UpShare` (0.10: about 10% of a launch goes up, 90% along the direction), enemy flight (`EnemyTravelPerSpeed`, `EnemyRisePerSpeed`, `EnemyMinRise`, `EnemyFlightGravity`, `EnemyFlightDrag`, `EnemyApexBand`/`EnemyApexGravityScale`, `EnemyMaxFallSpeed`, landing skid and settle, hit pop/hang, `EnemyJuggleCeiling`, air time limits), player launch (`PlayerGravityScale` 0.6, `PlayerLaunchDrag`/`PlayerLaunchDragFloor`), post-kick float (`FloatTime`, ease in/out, `FloatApexBand`, `FloatGravityScale`), Tap Kick (`Kick*`), Sawed-Off (with `SawedEnemyDrag`, `SawedEnemyApexGravityScale`) and Grenade values. `GrenadeSuperHangMul` (1.6) divides the apex gravity: a longer float at the top.

## 3. Phase 2: the `Launched` state

Doc: §2 "Universal Launched State". One class, used by both the player and NPCs.

### 3.1 `LaunchState` (reworked 2026-12-20 for the kick)

Owner feedback on the first version: a plain physics launch read as a shove (it ended a moment after leaving the floor), had no hang and was unpredictable. **It must not follow realistic physics; it must be predictable and feel good, even a little cartoonish.** Owner feedback on the scripted flight that came next (2026-12-21): "almost all launch actions result in quick move and then freeze in air"; keep the general motion, but it must look much more natural. So (reworked 2026-12-21) **every launch is an arc that reads as natural**: it leaves fast, its horizontal speed tapers (drag), gravity is lowered and eases down further around the top of the arc (it rounds off and lingers a moment there without ever stopping), the fall speeds up smoothly, and a landed enemy skids briefly before the AI takes over. The same launch gives the same arc. The controller's velocity is read back each frame and carried on, so the physics resolves every contact (a wall takes away the speed into it, a ceiling ends the rise; no probes, no path tracking).

- **Enemy = flight** (`ApplyFlight(controller, velocity, hangScale, liftScale, ceiling)`; kick, test command). The launch "speed" maps to a distance and a height: travel = flat speed × `EnemyTravelPerSpeed`, rise = up speed × `EnemyRisePerSpeed`, at least `EnemyMinRise` × liftScale, capped by the ceiling above where it first left the ground. **Finished 2026-12-21:** the start speed that really covers that travel is worked out from the arc's air time, the drag and the landing skid (`TravelPerSpeed`); before, it left at travel × `EnemyFlightDrag`, which only covered about 40% of it. The horizontal push is wound in over `EnemyLaunchRampTime` (`StartRamp`/`AdvanceRamp`), the vertical speed is there at once (a standing body is held down by the controller until it rises). It rises under `EnemyFlightGravity`, falls under `EnemyFallGravityScale` of it (heavier), and is softer over the top (`EnemyApexBand`, `EnemyApexGravityScale` ÷ hangScale). A downward launch is driven along its push, at most `EnemyMaxSpikeSpeed` down. A level push with no lift slides along the floor at `EnemySlideDecel`. Gravity of the controller is off during a flight (`suppressGravity`, given back by `Clear`). After landing the horizontal speed fades at `EnemyLandingFriction`; on the ground and slower than `EnemySettleSpeed` the launch ends.
- **Enemy = ballistic flight** (`ApplyEnemyBallistic(controller, velocity, gravityScale)`; sawed-off): the same flight, but it starts with exactly this velocity, gravity = the controller's × gravityScale, `SawedEnemyDrag`, `SawedEnemyApexGravityScale`, the same skid on landing.
- **`Refresh(controller)`** (player hits only): the vertical speed is lifted to at least the flight's pop speed (kick flight: the speed that rises `EnemyHitPopHeight` under the hit float gravity; sawed-off: `SawedEnemyHitPopSpeed`), never above the juggle ceiling, and `EnemyHitHangGravityScale` stays on for `EnemyHitHangTime` (only once it is not rising fast). Not after it has landed. `AddImpact` (any point hit) adds a small shove (no lift while it slides on the ground); neither reacts to the launching hit itself (the kick's own damage lands in the frame of the launch, so a light kick gets no lift from it); the shoves of one frame add up to at most `EnemyImpactMaxSpeed` and are applied in the next `Update`. A relaunch in the air starts a new arc from where it is.
- **Player = physical launch** (`ApplyBallistic(controller, velocity, gravityScale, postKickFloat)`): velocity set once, gravity × `PlayerGravityScale`, normal air control; horizontal and upward speed above `PlayerLaunchDragFloor` fade together at `PlayerLaunchDrag`, so big launches taper and keep their direction. On the ground (a level recoil, or after the landing) it skids: `Player::UpdateGroundVelocity` scales the walking friction by `PlayerSkidFrictionScale` while `IsSkidding()`. `RefreshFloat` (a kill in the air) catches the fall and starts the float over. With `postKickFloat` the **post-kick float** starts as the rise slows under `FloatApexBand`: gravity eases toward `FloatGravityScale`, strongest at the very top and gone again as the fall speeds up, weighted in and out over `FloatTime`; nothing damps the motion itself. `CancelFloat` ends it (Jump, Dash, Crouch press, in `PlayerKick::UpdateBeforeMovement`). Landing after `PlayerMinAirTime` ends the launch.
- `Clear(controller)` gives back gravity (and `suppressGravity` if the flight took it); `Reset()` forgets without touching a controller. `DrawDebug(position)` is a member now: red ring while launched, cyan while floating (`combat.debug 1`).
- Nothing is saved; `Deserialize` clears it.

**Rule (owner, 2026-12-20): a launch is about 90% along the direction and 10% up.** `LaunchState::MakeVelocity(direction, speed)` builds it (`UpShare` = 0.10). `EnemyMinRise` makes short launches lift a bit more than 10% so they read as a flight.

### 3.2 Enemy integration (`NpcHumanBase` family) - built 2026-12-20

Decision (owner, 2026-12-20): the launchable enemies are the **`NpcHumanBase` family** (`npc_human_axe`, `npc_human_gun`, `npc_zombie`, `npc_knight`, `npc_dog` = `TestNpc`). The `NpcBase` family (`npc_guard_hybrid`, melee guards) is **not** launchable yet; a second step can hook it the same way.

How it is built:
- `LaunchState launch;` is a public member of `NpcHumanBase`. `Launch(velocity, hangScale = 1)`, `CanBeLaunched()`, `CanBeKicked()` (alive, not in a ragdoll; true for a heavy too), `IsLaunched()` and `virtual float GetLaunchResistance() const` (0 = fodder) are public on `NpcHumanBase`. `Launch` turns the enemy to face where the hit came from, so it reads as knocked back.
- `Launch` is ignored unless the peer owns the NPC (`isOwned`): only the owner simulates it, the position reaches the other peers in the snapshots. A launch from a non-owner player is dropped (multiplayer limitation, to revisit).
- `Launch` ends an attack or stun (`state = Idle`), calls the subclass hook `virtual void OnLaunched()` (Axe, Zombie, Knight, TestNpc clear the same attack flag their `Stun()` clears; Gun ends its burst), discards pending root motion, plays `idle` (there is no air clip yet) and applies the launch.
- Every subclass `AsyncUpdate` calls `launch.Update(controller)` right after `controller.Update(...)` and adds `|| launch.IsLaunched()` to its existing `if (IsDead() || IsStunned() || stunnedRagdoll || returningFromRagdoll) return;` line, so a launched enemy runs no AI and no movement. Landing ends the state and the normal AI resumes.
- A player hit (`DamageCauser == Player::Instance`) on a launched enemy does `launch.Refresh(controller)` in `NpcHumanBase::ApplyPointDamage`. Nothing else keeps it up. A leg hit does not start the stun ragdoll while it is launched (that would end the juggle).
- `Death()` clears the state (restores gravity) before the controller is destroyed; `Deserialize` clears it.
- Heavy resistance (P4): **only `npc_knight` is Heavy (owner, 2026-12-21)**: it overrides `GetLaunchResistance()` with 1.0f. The kick and the sawed-off push the player off it, blasts, bowling and the slam only damage it. It can be launched only while a full poise break staggers it (a parry breaks it at once; cane, crucifix and shotgun hits add up to it), and while it is already flying it can be juggled.
### 3.3 Player integration

- `LaunchState launch;` on `Player` (public). `Player::Launch(const vec3& velocity, bool postKickFloat = false)` → `launch.ApplyBallistic(controller, velocity, PlayerGravityScale, postKickFloat)`.
- `kick.UpdateBeforeMovement()` (float cancel keys), then `launch.Update(controller)`, once per frame in `Player::Update` before `UpdateWalkMovement`. Player Launched ends on landing after the min time. Mantle, ladder grab (only when the grab really happens, not every frame inside a ladder trigger: that was a bug), death and load clear it.
- Air control while launched stays the normal one (`UpdateAirVelocity`). `UpdateStateGroundAir` re-reads `velocity = controller.GetVelocity()` at its start every frame, so a launch set with `controller.SetVelocity` survives; `UpdateWalkMovement` itself is not edited, only `UpdateGroundVelocity` reads the skid friction. (Checked 2026-12-20. Air acceleration only adds speed below `maxSpeedAir`, so a launch faster than that is not clamped.)
- `launch.Update(controller)` goes in `Player::Update()` right before `UpdateWalkMovement(input)` (`if (on_bike == false)` block, ~line 2842).

### 3.4 Console commands (non-`DISTRIBUTION`, same macro as the existing ones)

- `combat.debug <0|1>`
- `combat.launch_self` : launch the player along the look direction, `TestLaunchSpeed` (10% up), no float.
- `combat.launch_target` : launch the NPC under the crosshair the same way (respects P4).

**Check (owner):** `combat.launch_target` on a cultist: it flies out and up in one arc that slows as it goes, rounds off and lingers a moment at the top without stopping, falls, skids a little on landing and resumes behaving. Shooting it mid-air keeps it up. A killed launched enemy ragdolls normally. `combat.launch_self`: the player is thrown up and can steer in the air. Save/load while airborne does not crash.

## 4. Phase 3: inputs and Tap Kick

### 4.1 Inputs (`GameStart.cpp`)

- New action `kick`: `AddKeyboardKey(SDLK_f)`; gamepad per P3. Register it in `InputActionRegistry` with `${INPUT_ACTION_KICK}` and add the key to `GameData/localisation/en|ja|ua/inputActions.json` (ja/ua: copy the English text and tell the owner they need translating).
  - **Built 2026-12-20:** `kick` = F + `GamepadButton::RightShoulder` (P3: RightShoulder is only read by the menu's `ui_tab_next`, never in play). Registered under `${INPUT_CATEGORY_COMBAT}`. Texts: en "Kick", ja "キック", ua "Удар ногою" (owner to check the translations). **Rebinding done 2026-12-21:** `slotMelee` Q, `lastSlot` X, `crouch` C + LCtrl, `block` LAlt (saved key maps store only overrides, so the new defaults apply unless the owner changed a key).
- `slotMelee` (today F, cycles off-hands): rebind to **Q**. Keep the name, it is the off-hand cycle.
- `lastSlot`: Q → X (P1).
- `crouch`: add `SDLK_LCTRL`. `block`: LCTRL → LALT (P2). Grep every `GetAction("block")` / `GetAction("crouch")` use (`Player.cpp`, `weapon_sword.cpp` read `block`) and check nothing else relies on the old key. **STOP** if the rebinding menu or a save of the key map would break.

### 4.2 `PlayerKick`

Doc §2 "Kick (Tap)" and "Hold". The surface kick (no enemy) is still §9.

**As built, second pass (2026-12-20 evening): Tap and Hold, "one pushes the other" (§11). Replaces everything below where they differ.**
- Phases: Idle, Lunge, Strike (tap), Pause (hold), Recover. `Update()` after the dash block in `Player::Update`; `UpdateCamera()` in `Player::LateUpdate` after the late mouse turn and the weapon rotation (orbit camera, then the viewmodel on the final camera); `UpdateBeforeMovement()` before `launch.Update`.
- Viewmodel: `kickMesh` (kick.glb) is the invisible animation driver; every frame `kickModel` (the body model, `IsViewmodel`) gets `PasteAnimationPose(kickMesh->GetAnimationPoseRef())`, `Camera::position + rotation * KickViewmodelOffset` and `Camera::rotation`, like `armsMesh`. The notes below on the file's origin and offsets describe kick.glb's pose, which is unchanged. kick.glb's origin is the eye point (head bone 0.48 m behind, 0.34 m above; hands static at ±0.57 m to the side and 0.18 m behind, so the arms are never in view; forward +Z, left +X). As authored the held `kick_in` foot is 37° below the view center, outside the 60° viewmodel view, so the default offset lifts it 0.2 m (24°). Hidden in third person only; it stays up through the whole kick, the pause too. While the kick is up: the held weapons' entities are `Visible = false`, `armsMesh` too, `Weapon::CanAttack()` is false; after it they rise back over `KickWeaponRaiseTime` (drop `KickWeaponLowerDrop`, tip `KickWeaponLowerPitch`).
- Press F: the lunge starts at once (zero latency). `kick_in` is scrubbed (not played) from 0 to `KickTapWindUp` (0.5 of the clip) over the lunge; the arrival is `KickLungeTime`. At the arrival: F released → with a target in `KickHitReach` Strike (`kick_out` at `KickOutSpeed`, blended in over `KickOutBlend`, the push fires on its strike frame along the look direction), with none a whiff (`kick_out`, no push, `KickWhiffCooldown`). F held → with a target the Pause; with none (nothing found, it died, or a wall stopped the lunge) a whiff, held or not: there is no charge without a target (owner 2026-12-20). In the pause `kick_in` charges on from `KickTapWindUp` to its last frame over `KickChargeTime` (1.0 s real time; scrubbed with `SetAnimationTime`), and the hold lasts at most `KickPauseMaxTime` (1.6 s). The charge (0..1) sets the push's range: speed (so travel) goes from `KickLightRange` (0.7) to `KickChargeRangeMul` (2.5) times `KickEnemySpeed`; the same factor scales the self-launch of a blocked push. A tap (charge 0) adds no vertical push: no `UpShare`, no minimum rise, no recoil lift (a level aim stays level); the lift, the rise and the recoil's up speed grow with the charge. Release or the limit: the pause fires its push. Jump, Dash or Crouch cancel it. The pause (only, locked on a target) forces the crouch state (`ForceCrouch` / `KeepCrouched` / `RestoreCrouch`: the player stands up again at the push unless they were crouched before). The player is on the orbit from the arrival; only the slow motion waits for the charge (`KickSlowMotionMinCharge`), so a light kick runs at full speed. The orbit does not limit the look up or down (`KickOrbitPitchUp/Down` removed); the player's eye never goes below the enemy's center (`KickOrbitMinEyeHeight`), so looking up past that only turns the view. While the kick viewmodel shows, `Player::bodyMesh` is hidden (`Visible = false` each frame in `Player::LateUpdate`, visible again the frame the kick ends; not in third person).
- Pause: `Time::AddTimeScaleEffect(KickPauseMaxTime, KickPauseTimeScale, key "kick_pause", blend in/out)`; the camera stays the first-person one. The mouse turns `cameraRotation` as usual (scaled by `KickOrbitSensitivity`, look not limited), the push direction is the look direction and is kept on the release, and the PLAYER orbits. **One placement for the lunge and the pause (2026-12-21):** `PlayerKick::PlaceOnTarget` runs every frame from the press to the push in `PlayerKick::UpdateCamera` (Player::LateUpdate, after the late mouse turn and every AsyncUpdate). `OrbitEye` works out the orbit point from this frame's look and the enemy where it is now; the lunge eases the player's EYE from where it started (kept relative to the enemy's chest) to that live point, and the pause simply stays on it, so there is nothing left to blend. `CenterForEye` hangs the body under the eye at the camera height of its stance, and `CharacterController::SetCameraHeight` (new) sets the camera height that fits, so the crouch easing no longer brings the view in too high. The eye sits `KickOrbitDistance` (1.4 m) from the enemy's chest on the camera's side of the push line, i.e. the crosshair stays on the chest; never below the enemy's center (`KickOrbitMinEyeHeight`), the feet never below the enemy's feet nor inside the floor under the player (`KeepAboveFloor`, a line straight down from the eye height). `CharacterController::disableGroundSnap` is on for the whole pause (the ground snap swept the body back to the ground every update), gravity off. While the kick magnets onto an enemy (the lunge and the pause) the player passes through all characters: `CharacterController::SetIgnoreCharacters(true)` (new, with `GetCollisionMask()`; it drops `CharacterCapsule` from the mask, adds ignore pairs with every existing character, and skips the stacking push; `EndMagnet()` gives it all back in `Fire`, `Whiff`, `Finish`). `Crouch()` rebuilds the body (and `Destroy()` clears that mode), so the kick crouches through `CrouchKeepingMagnet()`, which puts it back. The eye is that of `Player::UpdateBody`, the one the first person camera really uses (`Position + (0, GetCameraHeight() - height/2, 0) + 0.1 m forward`, the camera height easing after a crouch), not the `Position + 0.7` of `Player::Update`, which `UpdateBody` overwrites; `EyeOffset()` is shared by the placement and the camera. A kick at nothing lunges `KickWhiffLungeTime` (0.3 s) and plays `kick_out` at `KickWhiffOutSpeed` (1.0): slower than a kick at an enemy. The held `kick_in` pose stays up in the viewmodel through the pause. Preview (DebugDraw, dev builds only): green line = the enemy will fly, orange = blocked (with a short orange line from the player the other way), a yellow point on Enemy B. Release F or `KickPauseMaxTime` (real time) fires; Jump, Dash or Crouch cancel without a push. Every exit restores the time scale (same key re-added) and the camera (`Cancel()` snaps it for death, load, level end, mantle, ladder, bike).
- The push (tap and hold): blocked if the enemy cannot be launched (heavy) or `SphereTrace(chest, chest + dir * KickBlockedDistance, KickBlockedTraceRadius, World)` hits. Clear: `npc->Launch(MakePushVelocity(dir, KickEnemySpeed))` (a standing enemy pushed slightly down goes level; a flying one can be spiked down, `EnemyMaxSpikeSpeed`), damage, the player recoils back `KickRecoilBackSpeed` and up `KickRecoilUpSpeed` into the float. Blocked: damage only, the player is launched `-dir * KickSelfSpeed` with at least `KickSelfMinUpSpeed` up, into the float. Both: hit-stop and the camera thump. Looking down at a standing enemy more than about 32° is blocked by the floor (self launch up).
- Post-kick float (`LaunchState`, §3.1): around the top of the arc, `FloatTime` 0.6 s including a smoothstep ease in (`FloatEaseInTime`) and out (`FloatEaseOutTime`); its weight (times how close to the top the vertical speed is, `FloatApexBand`) blends gravity from `PlayerGravityScale` to `FloatGravityScale`. Weight 0 at both ends, so nothing snaps; no damping of the motion. Jump, Dash or Crouch end it at once.
- Cancel on weapon suppression: `CanKick()` has the same list as `Player::CanHoldWeapon()` except the sprint (a kick out of a sprint is wanted).

**As built, first pass (2026-12-20), partly replaced above.** Goal from the owner: predictable, forgiving, snappy, a little cartoonish; not physics.
- `PlayerKick kick` is a member of `Player` (friend, so it can stop the dash and the slide). Phases: Idle, Lunge, Recover. `Update()` runs in `Player::Update` right after the dash block; `UpdateMeshPlacement()` right after each `UpdateBody()` call (first person in `Update`, third person in `AsyncUpdate`); `UpdateBeforeMovement()` before `launch.Update`.
- Press F (fires on the press; the Hold-Kick split is marked in `PlayerKick::Update`): not dead, mantling, on a ladder or on the bike, cooldown free, not mid-lunge (a kick can restart during the recovery).
- Target: `FindTarget` = best `NpcHumanBase` with `CanBeKicked()` within `KickRange` of the camera and `KickConeDegrees` of the crosshair, line of sight against the world, aiming at the body point (knees to head) nearest the crosshair ray; nearest the crosshair wins, distance breaks ties.
- Lunge: always `KickLungeTime` from press to impact, whatever the distance. A scripted ease-out path to `KickStopDistance` short of the target, homing on it each frame. On the ground it is horizontal; in the air or at a flying target it moves in 3D with gravity off and ends with the feet `KickAirHeightOffset` above the target's feet. A wall (falling `KickLungeSlack` behind the path) makes the kick land from where the player is. Dash, slide and any launch/float are stopped at the start.
- Animation: kick body shown, player body hidden. `kick_in` plays squeezed to `KickWindUpTime` and holds its last frame; `kick_out` (at `KickOutSpeed`) is started so its strike frame (`KickStrikeTime`, 0.15 s, read from the foot's forward reach in `kick.glb`) lands on the impact. When `kick_out` ends the player body comes back. `Cancel()` (death, mantle, ladder grab, load, level end, or the kick conditions failing) restores the body at once.
- Impact, target alive within `KickHitReach`: `npc->Launch(MakeVelocity(flat look direction, KickEnemySpeed) + up KickEnemyPitchLift × lift)` where lift goes 0→1 between `KickPitchDeadZone` and `KickPitchFull` degrees of looking down (doc: aim down to angle it up). Damage `KickDamage` through `OnPointDamage` (player as causer). Player: `Player::Launch(back KickRecoilBackSpeed + up KickRecoilUpSpeed (+ KickRecoilPitchUp × lift), postKickFloat = true)`. Hit-stop `KickHitStopTime` at `KickHitStopScale`, a short pitch camera thump (about 4 Hz). Cooldown `KickCooldown`. A heavy that resists (P4) is not launched; the damage, recoil and hit-stop still happen.
- Whiff (no target, or it got away): the lunge goes `KickWhiffDistance` forward, no impact, cooldown `KickWhiffCooldown`.
- Crucifix parry: `Player::ResetKickCooldown()` from `weapon_crucifix.cpp` `OnParried()`.
- Multiplayer: only the peer that owns an NPC can launch it. Kicking an NPC another peer owns gives the damage, the recoil and the float, but the enemy does not fly.
- Kick body in first person: head hidden (`MeshHideList`), arms and gloves shown, as below. The weapon viewmodel stays.

The original plan:

State: cooldown `Delay`, `bool lunging`, lunge timer, `Entity` target handle (`EntityHandle`, not a raw pointer: the target may die).

`void Update()` (called from `Player::Update` next to the weapon input, only when not dead, not mantling, not on a ladder, weapons not suppressed):
1. `Input::GetAction("kick")->Pressed()` and cooldown not waiting → try a kick.
2. Find the best target: `Launch::FindTargetsInCone(origin = camera position, direction = camera forward, range = KickRange, cone = KickConeDegrees)` returns NPC candidates with line of sight, sorted by angle. Take the first. No target → kick the air: a short lunge forward (1/3 of the lunge), no launch, half the cooldown. (Surface kick is later.)
3. Lunge: the kick mesh is shown (see "Kick mesh" below) and `kick_in` is held. For up to `KickLungeTime` set the player velocity towards the target at `KickLungeSpeed` (also into `Player::velocity`, see §3.3). The lunge ends when within 1.4 m of the target or at `KickLungeTime`. Then `kick_out` starts, and the hit lands `KickStrikeTime` seconds into it (the owner reads the contact frame from the clip and tunes the constant). At that moment, if the target is alive and within 2.5 m:
   - `npc->Launch(LaunchState::MakeVelocity(away, KickEnemySpeed))`, where `away` = flat direction from the player to the NPC.
   - `Player::Launch(LaunchState::MakeVelocity(-away, KickPlayerSpeed))` (pops you back, a little up).
   - Small damage (5), `Time::AddTimeScaleEffect(0.06, 0.15, true, "kick", 0.0f, 0.04f)` hit-stop, camera shake: reuse `CameraShake` as the weapons do.
   - A heavy that resists (P4): no launch, the kick still pushes the player back and plays the hit-stop (feedback that it failed).
4. Cooldown `KickCooldown`. A parry (crucifix) resets it: expose `Player::ResetKickCooldown()`; the crucifix calls it in its parry-success code (read `weapon_crucifix.cpp` around `Time::AddTimeScaleEffect(0.3, 0.1, true, "parry"...)` ~line 304).

**Kick mesh (D8).** `PlayerKick` owns `SkeletalMesh* kickMesh`, created in the `Player` constructor next to `bodyMesh` and added to `Drawables` the same way (`bodyMesh = new SkeletalMesh(this); ... Drawables.push_back(bodyMesh)`). Load it where `bodyMesh->LoadFromFile("GameData/models/player/body/player_body.glb")` is called (`Player::LoadAssets`, ~line 3764), `LoadFromFile("GameData/models/player/weapons/kick/kick.glb")`, `Visible = false` at start, and preload it with the other player assets so the first kick does not hitch. The clips live on the same mesh, so `kickMesh->PlayAnimation(...)` drives it; there is no animator, no viewmodel and no arms.
- **Start of a kick:** `kickMesh->Visible = true`, `bodyMesh->Visible = false`, `kickMesh->PlayAnimation("kick_in", false, 0.05f)`.
- **While held:** every frame scrub it: `kickMesh->SetAnimationTime(kickMesh->GetAnimationDuration() * std::min(1.0f, elapsed / KickWindUpTime))` (the same technique `weapon_crucifix.cpp` uses with `SetAnimationTime(duration * delay.GetProgress())`). `KickWindUpTime` (start 0.12 s) stretches or squeezes the clip; after it the last frame is held until the lunge ends. The held pose is also the pose the later Hold-Kick uses.
- **Strike:** `kickMesh->PlayAnimation("kick_out", false, 0.0f)`, hit at `KickStrikeTime` into it. When `!kickMesh->IsAnimationPlaying()` (and the hit has happened) the kick is over: `kickMesh->Visible = false`, `bodyMesh->Visible = true`. A cancel (death, mantle, ladder, weapon suppression, level change) must do the same restore. **A hidden body must never be left hidden.**
- **Placement:** every frame after the body is positioned (read where `UpdateBody()` is called in first person: it only runs inside `AsyncUpdate` for third person, so find the first-person call), copy `bodyMesh->Position` and `bodyMesh->Rotation` into `kickMesh` (same crouch and slide offsets, same yaw). The camera is not driven by the kick mesh.
- **First person:** hide the head of the kick mesh with `kickMesh->MeshHideList.insert("citizen_man_01_head_01")` (the mechanism the weapons use for `muzzle`/`silencer`), so the camera is not inside a head. In third person clear the list. Arms and gloves are **not** hidden (the body mesh hides its arms in first person, the kick mesh must show them). If the camera clips into the jacket or the gloves look wrong, tell the owner and do not guess a fix.
- **Shadow/visibility:** `kickMesh` uses the same flags as `bodyMesh` (`TwoSided`, shadow casting) so it matches. Its cloth, if the `.skmm` is missing, is not needed.
- **Held weapon:** it stays as it is (not hidden). Say in the report what it looks like next to the kick so the owner can decide.
- **STOP** if `kick.glb` does not load or its skeleton has no `kick_in`/`kick_out` (the file has 66 joints and 2 clips; `player_body.glb` has 62 joints and 1 clip, `rest`).

**Check (owner):** F near an enemy: the kick body replaces the normal body, you snap in, the leg kicks, the enemy rockets away along your look direction, swoops up a little, hangs and floats down; you bounce back and up and float about 1.4 s (Jump, Dash or Crouch drops you out of it); the normal body comes back. F at nothing: the same, but a whiff. Tune `KickWindUpTime`, `KickStrikeTime` and `KickLungeTime` against the clip. Hold F does nothing special yet. Q cycles the off-hand, X is last weapon, Ctrl crouches/slides, Alt blocks with the sword. Crucifix parry makes F available again at once.

## 5. Phase 4: Sawed-Off off-hand

**Built 2026-12-21 (not built or tried in game), as owner clarified in §11, not exactly as the text below says:** `Entities/Player/Weapons/weapon_sawed_offhand.cpp` (in `Game.vcxproj` and `.filters`), `Entities/Pickup/Weapons/WeaponPickupSawedOffhand.cpp` + `item_weapon_sawed_offhand` in `GameData/entities.ent`, a row in `weapon_defs.csv`, `WEAPON_SAWED_OFFHAND` in the three `playerHud.json` (ja/ua are the sawed-off's text + " (off-hand)", owner to translate), `gore/sources.json`, and `kit.weapons` gives it. RMB (`attack2`) fires one shell: no pellets (owner 2026-12-21: bullets staggered the enemy through the poise debuff and cut it with gore): sound, flash and shake, and `SawedDamage` (3) as plain `OnDamage` to each enemy in the blast, so no hit reaction, no debuff and no gore; heavies are therefore never poise-broken and always push the player off, sound, flash and shake. The mirror is the akimbo left gun's trick (`Scale.x = -1`, `TwoSided`), and the arms mesh drops its other clavicle out of view the way `WeaponFirearm::AsyncUpdate` does for the akimbo gun. The launch is the kick's rule, in every direction: each enemy in the cone (`SawedConeDegrees`, `SawedRange`, up to 6, walls block) gets a real launch along the aim (`SawedEnemySpeed`, at least `SawedEnemyMinUpSpeed` up) with gravity at `SawedEnemyGravityScale`, light drag and a soft top, and skids to a stop where the arc lands (the ballistic flight of §3.1, `NpcHumanBase::LaunchBallistic`, `LaunchState::ApplyEnemyBallistic`; owner 2026-12-21: the scripted flight stopped abruptly and fell short; a player hit lifts vy to at least `SawedEnemyHitPopSpeed`) unless `PlayerKick::IsPushBlocked` (now a public static, shared) says it is blocked (a heavy, or world within `KickBlockedDistance` behind it), then the PLAYER is thrown opposite to the aim (`SawedSelfSpeed`, with the float), once however many are blocked. A shot with no enemy into a surface within `SawedSurfaceRange` does the same, only while airborne. No ground push, no bump for already flying enemies (the pellet hit refreshes its hang). Ammo: `ShotgunShells`, start 4. Tuning in `LaunchTuning.h` (Off-hand Sawed-Off).

New class `weapon_sawed_offhand : public WeaponOffhand` in `Entities/Player/Weapons/weapon_sawed_offhand.cpp`, registered with `REGISTER_ENTITY(weapon_sawed_offhand, "weapon_sawed_offhand")`. **Read `weapon_crucifix.cpp` first and copy its structure** (viewmodel and arms meshes, `LoadAssets`, `Start`, `Update`, `LateUpdate` visibility: `viewmodel->Visible = LeftHandBlend > 0.001f`, `arms->Visible = ...`, the `attack2` gate `Input::GetAction("attack2")->Pressed() && CanAttack() && !IsSuppressedByMainWeapon()`, `SetData`, `GetDefaultData` with `data.offhand = true`).

- **Model:** the main sawed-off model (`params.modelPath` of `weapon_sawed.cpp`) with its viewmodel, **mirrored**: `viewmodel->Scale.x = -1` and the same on `arms`. See how `PlayerRepresentation.cpp` (lines ~78 to 120, `isMirrored`) flips handedness for a mirrored mesh: a negative scale flips the triangle winding, so reuse that approach (`TwoSided`, or the flip it uses). **STOP** if the mirrored model shows inside-out faces or the arms mesh is wrong, and report what you tried.
- **Animation:** use the fire animation of the sawed-off (`params.fireAnimation = "attack"`) on the viewmodel and paste its pose into `arms` the way `WeaponFirearm::AsyncUpdate` does for the right hand (`arms->PasteAnimationPose(pose)`), but with the left-hand bone mapping the crucifix arms use. If the clip drives the right arm, the mirror handles it; confirm in game.
- **UsesLeftHand():** `true` while the fire animation plays / `attackDelay.Wait()` (same rule as the crucifix: "in use", so D4 draws it).
- **Fire:** on `attack2` press, if `attackDelay` is not waiting and a shotgun shell is available (`owner->GetAmmo(ShotgunShells) > 0`, `owner->ConsumeAmmo(ShotgunShells, 1)`):
  - sound, muzzle, smoke and recoil shake exactly as the main sawed-off does (reuse its `params` values; do not duplicate the grid pellet code, **fire the pellets through a `WeaponFirearm`-style helper if one can be shared, otherwise skip the pellets**: this weapon's job is the launch, damage is small).
  - `Launch::FindTargetsInCone(camera, forward, SawedRange, SawedConeDegrees)`, up to 6 targets. For each NPC: grounded → `npc->Launch(LaunchState::MakeVelocity(forward, SawedGroundedSpeed))`; already launched/airborne → `vy += SawedAirborneBump` and `launch.Refresh(...)`. Small damage (3). Apply `PoiseBreakDebuff` stacks 100/21 like the main sawed-off (`debuffOnHit`), so heavies become launchable (P4).
  - **Player:** if airborne (`!OnGround()`): `Player::Launch(LaunchState::MakeVelocity(-forward, SawedPlayerSpeed))`. On the ground: no push.
  - `attackDelay.AddDelay(SawedCooldown)`.
- `notifyNpcs`: noise like the main weapon (`NotifyNpcs` equivalent: `AiPerceptionSystem::EmitSoundAt(...)`).
- **Data:** `GetDefaultData()`: `className = "weapon_sawed_offhand"`, `offhand = true`, `AmmoType = ShotgunShells`, `startAmmo = 4`. `weapon_defs.csv` row: `weapon_sawed_offhand;-1;2;None;${WEAPON_SAWED_OFFHAND};<same model as weapon_sawed>;0;0;0` and the localisation key `WEAPON_SAWED_OFFHAND` ("Sawed-Off (off-hand)") in `playerHud.json` en|ja|ua.
- **Pickup:** `Entities/Pickup/Weapons/WeaponPickupSawedOffhand.cpp` like `WeaponPickupCane.cpp`, entity name `item_weapon_sawed_offhand`. Add it to the entity definitions the same way `item_weapon_cane` is (**grep for `item_weapon_cane` in `GameData/entities.ent` and any `.fgd`**; edit what the other pickups use). **STOP** if the file is generated.
- Give the player the weapon for testing: console command `give weapon_sawed_offhand` if a give command exists (grep `AddWeaponByName`), otherwise add one `combat.give_offhands` that calls `AddWeaponByName` for both new off-hands.

**Check (owner):** with a pistol in hand, RMB: the mirrored sawed-off slides into the left hand, fires, slides out (D4). A cultist up close goes up; hitting the same cultist mid-air again bumps it higher. In the air, the shot pushes you back and up. A brute is not launched until it has taken a shotgun hit. Q switches between crucifix and sawed-off.

## 6. Phase 5: Grenade Launcher off-hand

**Written 2026-12-21 (not compiled or tried in game):** `Entities/Player/Weapons/weapon_grenade_launcher.cpp`, `Projectiles/ConcussionGrenade.cpp`, `WeaponPickupGrenadeLauncher.cpp` + `item_weapon_grenade_launcher`, `weapon_defs.csv`, `WEAPON_GRENADE_LAUNCHER` in the three `playerHud.json`, `kit.weapons`. Differences from the text below: enemies are thrown with real speeds (`LaunchBlast::Throw`, `LaunchBallistic`) instead of the kick's distance mapping; the super-launch multiplies the enemy's real velocity (up at least `GrenadeSuperMinUpSpeed`), divides the gravity by `GrenadeSuperHangMul` and arms bowling; the damage is plain damage (no stagger, no gore). Placeholders: the main cannon's viewmodel mirrored, the thrown dynamite as the grenade, the parry ring as the ding, the dynamite explosion as the blast.

`weapon_grenade_launcher : public WeaponOffhand`, built exactly like §5 (same checks, mirrored placeholder model P5, same pickup/entity/csv/localisation steps with the names `weapon_grenade_launcher`, `item_weapon_grenade_launcher`, `WEAPON_GRENADE_LAUNCHER`). Ammo: **`WeaponAmmoType::CannonBullets`** (pool limit 12, `startAmmo` 4). One round per RMB press, `GrenadeCooldown`, `UsesLeftHand()` while its animation/cooldown runs. Use the sawed-off fire animation or the cane/crucifix attack clip as a placeholder; tell the owner.

Projectile: `ConcussionGrenade : public ThrownProjectileBase` in `Projectiles/ConcussionGrenade.cpp` (read `DynamiteProjectile.cpp` for how a subclass sets `OnImpact`, model, trail). `Throw(startPos = muzzle, velocity = camera forward * GrenadeSpeed, fuse = -1 (no fuse), owner)`, gravity 4.0 (flat arc), no bounce (explodes on first impact), model placeholder: the molotov/dynamite thrown model scaled up. Impact (`OnImpact`) and **direct hit** detection:
- Direct hit = the sphere sweep hit an NPC body (`hit.entity` is an `NpcBase`) rather than the world. **Read `ThrownProjectileBase::Update` to see what the sweep returns; if it only sweeps against the world (it uses `BodyType::World`?), extend the subclass, not the base, with an extra entity sweep (`BodyType::GroupHitTest & ~BodyType::World`) like `Bullet::AsyncUpdate`; keep a generous radius (0.35) for airborne hitboxes.**
- **Splash:** all NPCs within `GrenadeSplashRadius`, line of sight not required. `npc->Launch(LaunchState::MakeVelocity(outward, GrenadeSplashSpeed))`, damage `GrenadeDamage`. Already-launched NPCs just get `launch.Refresh`.
- **Super-Launch:** the direct-hit NPC, if `launch.IsLaunched()` before the hit: velocity `vy * GrenadeSuperLaunchMul` (at least `GrenadeSplashSpeed * GrenadeSuperLaunchMul`), gravity scale `EnemyGravityScale * GrenadeSuperHangMul` (longer hang), `Time::AddTimeScaleEffect(0.09, 0.05, true, "ding")` hit-stop, plus a placeholder sound (`SoundManager`, reuse an existing hit/ding event; grep `event:/`).
- **Player:** splash within `GrenadePlayerSplashRadius` launches the player: `Player::Launch(LaunchState::MakeVelocity(awayFromBlast, GrenadePlayerSpeed))` (straight up when closer than 1 m), **no damage**. Never damages the player.
- Explosion visual: `Explosion.h` exists (`Entities/Explosion.cpp`). Read it; reuse it with damage 0 if it supports that, otherwise a particle only (`GlobalParticleSystem::SpawnParticleAt`). Do not make a new effect system.

**Check (owner):** sawed-off a cultist, then a grenade directly at it: it gets a clearly bigger launch and a longer hang plus the hit-stop. A grenade at the floor next to you throws you up with no damage. A grenade at a group launches them all.

## 7. Phase 6: Six-Shooter (revolver) Launched bonus

**Written 2026-12-21 (not compiled or tried in game):** as below, with the refund in the base class: `WeaponFirearm::OnLaunchedHit` gives back `launchedRefundMin..Max` rounds, one more when both are launched (capped by the ammo limit), so other guns only need the numbers. `Bullet::LaunchedDamage` applies the bonus; only living enemies count (guards too, while the player is launched).

Doc §4, row 1: bonus damage when player or enemy is Launched, refund 1 to 2 bullets (extra if both).

- `FirearmParams` gets `float launchedDamageMultiplier = 1.0f;` and `int launchedRefundMin = 0, launchedRefundMax = 0;`. The revolver sets `1.5f` (equal to `EnemyDamageBonus`), refund 1 to 2. Other weapons keep the defaults (no behaviour change).
- `Bullet` gets `EntityHandle sourceWeapon` (set in `WeaponFirearm::FireSingleBullet`, next to `StealthGore::TagProjectile`). In `Bullet::TargetHit` (it already does `dynamic_cast<IEnemy*>`), **before** calling `OnPointDamage`: resolve the NPC (`dynamic_cast<NpcBase*>`), `bool enemyLaunched = npc && npc->launch.IsLaunched()`, `bool playerLaunched = Player::Instance->launch.IsLaunched()`; if either, multiply `Damage` by the weapon's `launchedDamageMultiplier` and call a new virtual `WeaponFirearm::OnLaunchedHit(bool enemyLaunched, bool playerLaunched)` (default does nothing).
- `weapon_revolver::OnLaunchedHit`: refund `RandomHelper` between min and max (`+1` when both launched, capped by the max) with `owner->AddAmmo(PistolBullets, n)`. The revolver has no magazine (`canReload = false`, `magazineAmmo` mirrors the pool), so adding to the pool is the refund. Note in the HUD nothing changes.
- The enemy hang refresh is already done in `NpcBase::OnPointDamage` (§3.2). The **launch** never comes from a bullet in this build.

**Check (owner):** launch a cultist (kick or sawed-off), shoot it with the revolver: it stays up, the damage is higher, your ammo count goes back up. Shooting it on the ground: nothing special.

## 8. Order of work

1. Phase 2 (§3) → owner check.
2. Phase 3 (§4) → owner check.
3. Phase 4 (§5) → owner check.
4. Phase 5 (§6) → owner check.
5. Phase 6 (§7) and the launch mechanics of §12 → owner check.
6. Update this file's "Implementation notes".

## 9. Not in this plan (later plans)

Slow-mo orbit charges (refilled by a parry or an airborne kill); the heavy kick or grenade breaking a Heavy's poise; Crucifix Blessed Round; Lever-Action Armor-Shatter and juggle pop, Clockwork Carbine heat, Arquebus Air-Rite crit; the doc §10 cues for release builds (red ring on launched enemies, outline on Enemy B: both are debug lines now), the rising pitch on juggle hits; ranged parryable projectiles.

## 10. Things not to do

- Don't add a ragdoll for launching (D3).
- Don't save Launched state, kick cooldown or projectiles.
- Don't scale the player's gravity anywhere but `LaunchState` (the launch and its float do that).
- Don't put launch tuning numbers anywhere but `LaunchTuning.h`.
- Don't change the main `weapon_sawed`, the sword weapons or the AI classes beyond what is listed.
- Don't invent animations or models: use placeholders and say so.

## Implementation notes

**Status (2026-12-21, evening): the launch mechanics of §12, the grenade launcher (§6) and the revolver bonus (§7) are written; nothing compiled or tried in game.** **Status (2026-12-21): the Hold Kick orbit rewritten (exact live placement, §4.2 "Pause") and every launch reworked into a natural arc (§3.1); not built or tried in game.** **Status (2026-12-20, night): the kick viewmodel is now two models (kick.glb drives, the body model is drawn) and the Hold Kick pause keeps the first-person camera while the player orbits the enemy (owner's second correction, see D8). Earlier the same evening: the kick reworked after the owner's feedback (camera viewmodel, held `kick_in`, shorter eased float) and the Hold Kick added (pause, orbit camera, blocked rule), §4.2 "second pass"; not built or tried in game.** Earlier the same day: the enemy launch became a scripted flight (replaced 2026-12-21) and the player got the post-kick float (§3.1); the kick is `Entities/Player/Combat/PlayerKick.h/.cpp` (in `Game.vcxproj` and `.filters`), as built in §4.2. Still open from Phase 3: the Q/X/Ctrl/Alt rebinding of §4.1. Earlier, Phase 2 added `Entities/Player/Combat/LaunchTuning.h`, `LaunchState.h/.cpp` (in `Game.vcxproj` and `.filters`), `Player::Launch`, `NpcHumanBase::Launch` and the hooks of section 3.2, and the console commands `combat.debug`, `combat.launch_self`, `combat.launch_target`. Done before this plan: off-hands drawn only while in use (`Player::UpdateWeapon`), main shotgun keeps its left arm (`weapon_shotgun.cpp`).

## 11. Owner clarifications from the Deadlock reference clips (2026-12-20)

Reference clips: `D:\Clips\Deadlock\Deadlock 2026.12.20 - 22.18.32.05.mp4` (Silver's Boot Kick, the reference for the kick; 13 s, 60 fps, AV1) and `D:\Clips\Deadlock\Deadlock 2026.12.20 - 22.18.14.04.mp4` (the off-hand shotgun; 8.4 s). (An earlier version of this line had the two swapped; the frames show Silver, the white-haired character, in 22.18.32.05.) Frames can be read without installing anything: the Windows AV1 extension is installed, and `MediaComposition.GetThumbnailAsync` from Windows PowerShell gives JPEG frames (Blender's ffmpeg cannot decode AV1).

### What the clips showed (frames read 2026-12-20, third-person Deadlock camera)
Boot Kick, five uses at about 1.0, 5.0, 8.4 and 11.5 s (2.8-4.4 s is movement, no kick):
- Lunge: about 4-5 m in 0.1-0.15 s, with a white flash; the enemy is "Immobilized" on contact.
- Contact moment: about 0.6-0.7 s in game time (no visible slow motion), in which the player turns the camera freely: at 5.1 s about 180° (the enemy is then kicked the new way), at 8.4 and 11.6 s straight down. The kick fires along the final camera direction. The over-the-shoulder camera does not zoom.
- Level push with open space behind (1.0 s, 5.8 s): the ENEMY flies far, about 8-10 m, rising 2-3 m, hangs about 0.4 s and falls; the player is pushed back 3-4 m and is on the ground again within about 0.3 s (no float).
- Push straight down (8.4 s, 11.6 s): the enemy stays nearly in place (slides 1-2 m along the floor); the PLAYER goes up high and hangs with a slow descent for 0.8 s or more.
Shotgun (1.5, 3.4, 6.8 s): point-blank, the enemy is thrown back 5-8 m in 0.3-0.5 s (higher when aimed up); the player is not moved.

**The idea in one line: one pushes the other.** A kick or a blast pushes along a direction the player chooses. If the enemy is free to fly that way, the ENEMY is launched. If the enemy would hit the ground or a wall right away, the PLAYER is launched instead.

### Boot Kick (Hold Kick = orbit)
- Tap F: the instant kick along the look direction (as built).
- **Hold F near an enemy:** the lunge, then a PAUSE (time slowed or frozen, see COMBAT_DESIGN.md, Hold Kick). During the pause the mouse orbits the player around the enemy and chooses the push direction (the direction from the player through the enemy, the crosshair line). Release F fires the push.
- **Blocked check (owner decision):** trace from the enemy along the push direction for about **2 m** (`KickBlockedDistance`). If it hits ground, a wall or a ceiling, the push is blocked: the enemy stays and the PLAYER is launched **opposite to the aim direction** (as if pushing off the enemy). If it is clear, the ENEMY is launched along the aim direction and the player recoils as in the tap kick.
- The hold-kick pause shows the push direction (a line, and the enemy B highlight from the doc) and the result (enemy or self) so it is readable before release.

### Off-hand Sawed-Off (all directions)
- In the reference game it is mostly horizontal. Here it works in **every direction**, including up and down.
- Enemy in the blast cone with free space behind it: the ENEMY is launched along the aim direction. (The blocked rule above decides if a blocked enemy launches you instead; owner to confirm when this phase starts.)
- A surface hit with no enemy: launches the PLAYER opposite to the aim, **only while the player is airborne** (owner decision). On the ground it does nothing to the player.

### Still open (to ask the owner in each phase)
- How long the pause is, and how much it slows time; whether the pause can be cancelled.
- Strength curves, and whether the blocked check also applies to the Sawed-Off.
- Whether a blocked heavy still takes the kick damage.

## 12. Launch mechanics from the design doc (written 2026-12-21, not compiled or tried in game)

All numbers are in `LaunchTuning.h`.

- **Bowling (enemy into enemy):** a kicked, sawed-off or super-launched enemy is armed (`NpcHumanBase::ArmBowling`). While it flies faster than `BowlingMinSpeed`, `UpdateBowling` (LateUpdate) looks one step ahead for another enemy; on contact `BowlInto` damages and launches everyone within `BowlingRadius` on along its way, damages it and throws it up, with a hit-stop. Enemies launched by a blast are not armed, so it does not chain by itself.
- **Surface kick:** no enemy found, F still held at the end of the kick, and a floor or wall within reach along the look: the player is launched off it along its normal, bent toward the look. No charge (the owner removed the charge of a kick with no target). A tap, or nothing in reach, stays a whiff.
- **Chain kick:** a kill by the player while either of them is launched (`Player::OnEnemyKilled`) opens a short window: the next kick is ready at once and reaches `KickChainRange`.
- **Launch chaining:** when both were launched, that kill also restarts the player's float with a small pop (`LaunchState::RefreshFloat`).
- **Slam:** crouch twice quickly in the air (`PlayerSlam`). Straight down, a shockwave launches the enemies near. Started while launched it is the Meteor Slam: wider, harder, and flying enemies near the player are spiked down with it.
- **Fast swaps:** while the player is launched a weapon swap does not wait for the old weapon, and firearms draw in `LaunchedDrawTimeScale` of the time.
- **Sawed-off on a flying enemy** bumps it higher (`SawedAirborneUpSpeed`).

## 13. Mobility and the finisher (owner, 2026-12-22; written, not compiled or tried in game)

The game is about high mobility. Nearly dead enemies are the tool: the player kicks them into the others and gets movement back for it. Weapons are not split into jobs, each one is a complete tactic. Juggling is not a core part of the combat. Numbers are in `LaunchTuning.h`, the dash and jump numbers in `Player.hpp`.

### Finishable enemy (`NpcHumanBase`)
- At `FinishHealthShare` of its health or less an enemy staggers for `FinishTime`, once in its life. Low health is the only way in: a parry does not do it.
- For `FinishProtectTime` the rest of the shot that staggered it (pellets) cannot kill it. One big hit still kills outright.
- The time runs only while it stands. It can be kicked while it lies or flies too.
- The stagger is the one-shot stun clip played once (it has root motion, never loop it): it slows down where the body is bent over, waits there, and the rest plays when the time is up (`GetStaggerClipSpeed`).
- Placeholder look: orange rim light and the word KICK over the enemy.

### Kick (`PlayerKick`, F)
- Works only on a finishable enemy within `KickRange`; otherwise the press does nothing (it is remembered for `KickPressBuffer`). It is not a hook: no lunge.
- **Tap:** thrown where the player looks, with a light aim help toward an enemy. The player is not moved, except for the small magnet that closes the last bit of distance, and that speed is taken away again.
- **Hold:** for aiming. Slow motion, the player orbits the enemy, the release throws; at most `KickPauseMaxTime`, no charge. The enemy that will be hit glows white, red when the body kills it. Jump, dash or crouch leave it without a throw.
- **Hold, aimed into a wall or steeply into the floor:** the body is slammed there and the player flies the other way.

### Throw
- The kicked enemy always dies (knights too, no poise break needed) and flies as a ragdoll. Every enemy it runs into (once per throw) takes `ThrowDamageShare` of the thrown enemy's max health and is always stunned (a plain stun, not the kickable stagger). One that is in the kickable stagger itself dies; the body goes on with `ThrowAfterHitSpeedScale` of its speed. No explosion.
- The push goes into the torso; head, arms and legs lag, turn on their own and are dragged behind it (`SetRagdollVelocity`, `TrailLimbs`), so the body does not fly in one pose.
- The hit is found in code (`UpdateThrown`): ragdoll bodies do not collide with living enemies.
- Ragdolls of living enemies are off for now (owner, 2026-12-22): `NpcHumanBase::LivingRagdolls`. On, a leg shot and a thrown body make them fall over and get up again; dogs and knights are stunned either way.
- Reward per throw (`Player::OnFinisherThrow`): one dash, the double jump, `FinishPlayerHealth` health.

### Parry
- Stays on the crucifix. The stun is as before; a stunned enemy takes `StunDamageMultiplier` damage.

### Dash and double jump
- Two dashes (`MaxStamina`), each back after 2 s, in the air too. A dash leaves the player with `DashExitSpeed`, which fades on the ground and stays in the air. Jumping out of a dash is free and keeps its full speed.
- One double jump per airtime, the same lift however fast the player falls. It only lifts, it does not steer. Ledge climb and wall jump come first.

### Out of the player's kit, code kept
- The off-hand sawed-off and the grenade launcher (`kit.weapons` no longer gives them). The launch flight, bowling and slam code stay, the kick no longer uses them.
- Removed: the kick's lunge, charge, chain window and surface kick, and the player's float restart on a kill. Shots no longer push or hold up a flying enemy.

### Not supported
- Guards (`NpcBase`) cannot be finished or hit by a body. Only enemies owned by this peer can.

### Talked about, not decided
- Weapon streaks, gunner changes (a telegraph, at most two shooting at once), the crucifix as a hook.
