# NPC AI: requested changes (2026-12-03)

This is a write-up of the user's latest feedback on the NPC AI, with what the code does today and a proposed design for each point.
The user answered the open questions on 2026-12-03; see **Decisions** at the end, which override the proposals where they
differ. The agreed parts move into `NPC_AI_DESIGN.md` and get built.

What it covers:
1. Losing sight of the target: short-term knowledge and the last known position.
2. Shared combat status, search and hunting, shown on the HUD.
3. Active searching, and looking around at every stop.
4. Civilian panic: delayed reactions, threat by distance and sight, realistic indoor crowds, no risking their lives to report.
5. Performance target: 500 NPCs at 200+ fps.
6. Items carried over from earlier messages.

---

## 1. Losing sight of the target (MOVED: built in Phase K, NPC_AI_DESIGN.md 4.1 rule 7, 12.1, 17.7, 25.14)

### What the user asked
- Today an enemy that loses line of sight acts as if the target is lost. Enemies should know where the target is for some time
  after losing sight of it.
- At least one attacking enemy should try to keep line of sight.
- The target's position counts as **unconfirmed** for at most **5 s**. Confirmation can come from sight or sound.
- If the target isn't at that position, the enemies **start searching**.
- Enemies know the target's location for **1–2 s** after they stop seeing it.
- If they suspect the target has moved away, at least one enemy from the group moves to the **last known position**.

### Today
- While engaged, an NPC keeps tracking the target for 0.4 s after losing sight (`belief.lostSightTrackTime`).
- `combat.hiddenAfter` is 1.5 s. After `combat.releaseAfter` (3 s) without sight, members with no job are released into the Search
  chase.
- In `combat_escape` the fight was over about 10.5 s after the target was lost.
- The behaviour that comes out of this is "lose sight, go to the Search state". The user sees it as giving up.

### Proposed
- **Short knowledge (1–2 s, data).** For `knowWindow` seconds after losing sight, the enemy that saw the target keeps updating its
  record to the target's real position. This is the "he ducked behind that crate, I know he is there" knowledge that
  Splinter Cell's last-known-position system models. After the window, the record freezes into the **last known position (LKP)**.
  This is deliberate and bounded, and is the only exception to "no psychic reads". It is written down in §4.1 as such.
- **Unconfirmed position (up to 5 s, data).** The squad keeps fighting the LKP:
  - shooters suppress it;
  - at least one member (the **regain** role) moves to a post that can see the LKP, or around the cover it is behind;
  - any sight or sound of the target within this time confirms the position again and resets the 5 s.
- **Suspected move.** If the target is not confirmed again, or a sound says he moved (footsteps going away), one member (the
  **check** role) walks or runs to the LKP itself, not to a post near it.
- **Empty LKP.** If the check member sees the LKP empty, or the 5 s run out, the group switches to Search (§2).
- **Who does what.** The roles go to the best-placed members through the existing Combat situation (`SituationCombat`), using the
  existing post queries. This is not a new system.

---

## 2. Shared combat status, search and hunting (Hitman-style) (MOVED: built in Phase K, NPC_AI_DESIGN.md 6.2, 10.1, 18.1, 25.14)

### What the user asked
- Enemies fighting the target share timers on that target.
- The target counts as **in combat** for **15 s** after the enemies lose it.
- An enemy in combat with the target does not need to fill its detection meter: seeing the target means it is recognised at once.
- After **15 s** (or more) of combat, the search becomes **Hunting**:
  - enemies actively search the areas where they suspect the target could have gone;
  - detection starts from 50% (yellow full, red empty, as already built);
  - it can last about **a minute**;
  - after that they go to **rest**.
- The search may **cheat slightly**: it can nudge enemies to walk around the area where the player really is, but with limits, so
  it doesn't feel like they know where the target is.
- The states can be shown on the HUD.
- This is what games like Hitman do. It feels more gamey and is more predictable, but it is believable on a large scale.
- The timer is shared between groups. Groups and squads probably exist already.
- The user's message broke off here: *"Main point is that if there are 2 groups of enemies that player engaged with, but they
  didnt…"*. See open question Q1.

### Today
- Each NPC has its own meter.
- The Combat situation lives while somebody sees the target, plus `releaseAfter`. The Search situation ends when the search map's
  mass falls below `endMass`, or after `timeout` (90 s).
- There is no shared status the player can read, and no "hunting" phase.
- During the search the meter holds at 50%.

### How Hitman does it (reference, from general knowledge of Hitman 2016–3)
- The HUD shows a global status: *Trespassing*, *Searching*, *Hunted*, *Combat*, *Compromised*.
- Guards share what they know by radio.
- After a fight, guards keep searching for a while. While any of them is still looking, the player stays "Hunted". When they give
  up, the status clears.
- It is readable and predictable, and on a large map it feels fair because the rules are the same everywhere.

### Proposed: one target status per player, shared by every group that is in contact with him
The status is a small state machine owned by NpcDirector on the main thread, per player. Every group that engaged the player shares
its timers. Groups that never engaged him don't share them; see Q1.

| Status | Starts when | What NPCs do | Detection | Ends |
|---|---|---|---|---|
| **Combat** | a member identifies the player as hostile | fight (§17); §1's unconfirmed 5 s, LKP check | none: seeing him recognises him at once | lost for `combatHold` (15 s) |
| **Search** | Combat lost for 15 s (in the user's words, "after 15 s or more of combat") | the existing Search situation, run actively (§3) | 50% start | the search map is cleared, or he is seen again (back to Combat) |
| **Hunting** | Search found nothing | sweep the areas he could have reached, in pairs, quickly | 50% start | `huntTime` (~60 s) without contact |
| **Rest** | Hunting ends | back to routine, with the area alert left at Wary / Alarmed (existing area floors) | normal | — |

- **Shared timers.** "Lost for 15 s" is one timer per player and status, not per NPC. Any member of any group in contact resets
  it by seeing or hearing him.
- **The slight cheat (bounded).** When Search and Hunting pick which cells to send searchers to, the score of cells near the
  player's real position gets a bonus. It is bounded so it never reads as knowing:
  - only cells the search map already says he could have reached are scored (the chase flood or search mass is not zero);
  - the bonus is capped at `huntBias`, so the search still spreads over the rest of the area;
  - no searcher is sent to a cell within `huntNoCloserThan` (e.g. 8 m) of him;
  - nothing is aimed at him, no gaze is pointed at his cell, and his true position never enters NpcMemory.

  It is written down in §4.1 as the second deliberate exception, next to §1's short knowledge.
- **HUD.** A status banner shows the state (Combat / Searching / Hunted) and a timer bar that drains with the shared timer. It
  follows the "markers only while something builds up" rule: no per-NPC markers in Combat; the banner replaces them.
- **Data.** `combatHold`, `huntTime`, `huntBias`, `huntNoCloserThan` and `knowWindow` all go in `situations.json`.

---

## 3. Active searching and looking around (MOVED: built in Phase K, NPC_AI_DESIGN.md 12.1, 19, 25.14)

### What the user asked
- Today enemies search very passively and walk around.
- An NPC walks around and stares into a wall while the player is not far away and could be noticed if the NPC turned its head.
  Fix it by adding a look-around every time an NPC stops during a search.

### Proposed
- **Look-around at every stop.** Whenever a searcher or investigator stops (arrives at a claimed cell, a post, the LKP, or pauses
  on a path), it plays a look-around:
  - the head and upper body sweep toward the **open, unsearched directions**: the search map's uncleared cells and the frontier,
    weighted by how much each direction can see;
  - a wall is never chosen, and the NPC never stands facing one;
  - the duration and sweep angle are data (the existing `lookAroundTime`/`lookAroundYaw` become the base).
- **Glances while walking.** A searcher on the move glances toward side openings it passes (doorways, room entrances), so a
  corridor walk checks the rooms beside it.
- **Active pace.**
  - Search and Hunting use a brisk gait (between walk and run, data), not the patrol walk.
  - Members split the frontier between them (the existing claims), keep moving, and check hiding spots near their claim:
    behind cover and room corners.
  - The search should not end because everyone walked a little and the map's mass decayed. It ends on cleared cells or the
    status timers in §2.

---

## 4. Civilians: panic, crowds, reporting (MOVED: built in Phase L, NPC_AI_DESIGN.md 14.1, 14.2, 19, 25.15)

### What the user asked
- Civilian panic should produce **realistic panicking crowds**.
- Civilians should **not risk their lives** to inform a guard.
- Work out how a panicking, fleeing crowd forms **indoors**, where most of the action happens. Running in a straight line away
  from the threat is a bad idea there.
- Reactions are **delayed**, and the delay depends on distance to the danger.
- The reaction depends on whether the danger is still dangerous to that NPC:
  - an explosion makes NPCs close to it run away; those farther off just look at it, scared;
  - with the player shooting, an NPC that is far enough away and doesn't see the shooter is only scared; one that sees the shooter
    panics.
- Keep thinking in that direction.

### Today
- Fear rises with distance-scaled rules. Scream radius 15 m.
- Panic starts almost at once (0.03 s in `civilians_fear_violence_panic`).
- Fleeing uses `PostQuery` FleeSelector/GroundAway: a place away from the danger, with 3 m spacing between members of a Panic
  situation.
- A witness in panic runs to a guard when the guard is closer than the danger and not past it. That can still mean running
  near the shooter.

### Proposed

**4.1 Delayed, staggered reactions.**
- Reaction delay = `base` + `perMetre` × distance + random spread, all data, roughly 0.3 s near and up to 1.5–2 s far.
- Each NPC first turns toward the event (startle), then reacts. The result is a wave rippling outward, not a whole room snapping at
  once.

**4.2 Reaction by threat to me, not just loudness.** Each civilian classifies the event from what it perceives:

| Situation | Reaction |
|---|---|
| inside the danger's reach (blast radius × margin, or sees the shooter) | **panic**: flee (4.3) |
| sees the shooter but is far away | **panic**, but first looks for cover out of his line of fire, then flees |
| hears gunfire or a blast, doesn't see the source, far away | **scared**: freezes, crouches, looks toward the sound, then moves away calmly or hides in the room it is in |
| sees others panicking, no danger in view | **contagion**: fear rises (weaker than direct), follows the crowd if it is heading to an exit |
| explosion far away | looks at it, scared; no flight unless fear builds |

**4.3 Indoor flight: flow fields over the nav grid, not straight lines.**
- **Calculated target points, no exits (decision 4).** No exit or refuge entities. The Panic situation computes flee target
  points from the nav grid: reachable cells far from the danger by path distance, out of its sight and line of fire, and not
  past it. Several points spread the crowd.
- **One flee field per Panic situation.**
  - A Dijkstra flood over the nav grid from the computed target points.
  - Cells near the danger, or in its line of fire, are penalised heavily.
  - Every fleeing civilian follows the field downhill: around corners, through doorways, toward an exit, and never past the
    shooter.
  - One field serves hundreds of NPCs, which also suits §5.
- **No way out.** When the danger stands between a civilian and every exit, the field leads it to the nearest refuge out of sight.
  Hiding in a side room and cowering behind furniture are the existing cower behaviour.
- **Crowd shape.**
  - Local avoidance through Detour's crowd (the engine already has `CrowdAgent`).
  - Natural queueing and jostling at doors.
  - Herding: an NPC that doesn't know a way out follows others heading to an exit.
  - Stragglers: slower NPCs and stumbles add variety.
- **Doors and stairs.** These are bottlenecks. The field's cost includes congestion, so a crowd spreads over several exits when
  they exist.

**4.4 Reporting without risk.**
- A civilian never moves toward the danger to report.
- It reports only:
  - once it is safe (out of the danger's area and sight), or
  - when a guard comes to it, or
  - when a guard is on its flight route anyway (the field already leads past him).
- This replaces the "guard closer than the danger" rule.
- A killed witness still reports nothing, as today.

---

## 5. Performance: 500 NPCs at 200+ fps

### What the user asked
This PC is powerful, and the game should run on weaker hardware. Target at least 500 NPCs at a stable 200+ fps here.

### Today
- §21 of the design budgets 60 NPCs.
- 200 fps means a 5 ms frame for everything, rendering included, so the AI share is about 1–2 ms.

### Proposed directions (to be measured with Tracy first)
- **AI level of detail.**

  | Tier | Who | What runs |
  |---|---|---|
  | Full | NPCs in combat or alarmed, or near a player | full rate |
  | Reduced | far and calm NPCs | 2–5 Hz Mind and skills, no head IK |
  | Simulated | off-screen and far | routine as schedule only, no physics controller, no animation |

- **Perception.**
  - Time-sliced, with a fixed ray budget per frame.
  - Civilians react to events (shots, blasts, screams) as broadcasts rather than running their own full sight checks on everything.
  - Sight checks only against hostiles and players in range.
- **Movement.**
  - Flow fields for crowds (4.3) instead of a path per NPC.
  - Detour crowd for local avoidance.
  - Cheap kinematic movement instead of a physics controller for far NPCs.
- **Animation and rendering.** Off-screen animation is already gated. 500 skinned meshes on screen needs animation level of
  detail and fewer bones for far NPCs; this is engine and render work, not AI.
- **Benchmark.** A `-perf_crowd`-style scenario (SlasherGame has one): 500 NPCs of mixed tiers, with a panic event, reporting
  frame time per layer.

---

## 6. Carried over from earlier messages

- **Lone gunman stand-off.** The user said "walk up". The walk-up on a blocked shot is half built (builds, not finished). The NPC
  duel showed the real cause is poor accuracy against a crouched hider in cover, not a blocked line. §1's unconfirmed-5 s / check
  role and §2's statuses address the same "he's behind that cover" case and may replace a special walk-up rule. See Q5.
- **Supernatural enemies (§17.12):** not built. Teleport to a flank post with a tell, mist and lunge, the player's mist form, the
  hunters' flare and crucifix ward, and hunters sent on a rumour. See Q6.
- **Sword duel between NPCs** took 107 s before one went down. It needs tuning, to be judged in game.

---

## Decisions (user, 2026-12-03)

These override the proposals above wherever they differ.

1. **Shared timer between groups: only if they communicated.** Two groups that both engaged the player share the status and its
   timers only when a message linked them (shout, radio report, alarm). Two groups that each fought the player without ever
   communicating keep separate statuses.
2. **Combat → Search needs at least 15 s of fighting.** The status stays Combat while the target is lost until the combat has lasted
   `combatMinTime` (15 s). Search starts once the target is lost (the §1 unconfirmed window ran out or the LKP was found empty)
   **and** the combat is at least 15 s old.
3. **HUD: a status banner with a draining timer.**
4. **No exits for NPCs.** No exit or refuge entities and no tags. Civilians run away naturally to a **calculated target point**:
   the flee target is computed from the nav grid (far from the danger by path distance, out of its sight and line of fire,
   never past it), and the crowd follows a field toward the computed point(s). §4.3 is rewritten on this basis.
5. **Walk-up folds into §1's check role.** The separate blocked-shot walk-up rule is removed. One member walks to the LKP or
   around the cover when the target is unconfirmed or the shot is blocked.
6. **Supernatural enemies: not now.** Leave them until they are explicitly needed. The priority is making the AI fully work.
7. **500 NPCs: 60% civilians, and all of them may be active at once if the player is reckless enough.** Design for the worst case:
   500 active, about 200 of them fighting.
9. **Status timeline corrected (user, 2026-12-04), replaces decision 2 and the Search phase.** The status is
   **Combat → Hunting → Rest**, with no separate Search phase (the separate Search phase was the orchestrator's addition, not
   the user's). Combat holds for **15 s after the target is confirmed lost**: first the 5 s unconfirmed window and the check of
   the last known position; once the enemies decide he is gone, Combat stays another `combatHold` 15 s (about 20 s in total),
   with detection still not needed. Any sight or sound of him during the hold puts the fight back on. Then **Hunting** for
   `huntTime` (~60 s): detection starts at 50%, an active search spreading out from where he was lost, with the bounded cheat.
   Then **Rest**. The "at least 15 s of fighting" rule is dropped. The HUD banner shows only **Combat** and **Hunted**, each
   with its draining timer.
8. **Shared combat means full detection (new).** An enemy that joins the combat through the shared status (its group, or a group
   linked by a message) gets the same detection level: full. Example: a group of enemies is standing together, one of them
   identifies the player, so all of them have identified him. This is carried by the group's contact and messages, not by a
   psychic read, and it ends with the status.
10. **Share radius with line of sight (user, 2026-12-04).** "Fix this issue by just giving NPCs share radius that requires LOS. They share target they are in combat with. It doesn't share detection progress, but if NPC is in combat for more than 1 second - NPCs in share radius enter combat by having full detection and all information about target that sender has." Built as `share` in `situations.json` (radius 15, combatAfter 1, interval 0.5); see NPC_AI_DESIGN.md 25.20.
11. **Hunting search must cover new ground (user, 2026-12-04).** "when hunding for player they seem to just walk over same spots. Most usually it's just 2m around point where they started search behavior. Search vehavior should be more complex. I don't really notice that magnetistic behavior." Built as a per-hunt looked-at record, a map centre that drifts toward him by `huntDrift` per widening, a claim score on unlooked probability per walk with `huntClaimSpacing` between hunters, and claims kept until arrival; see NPC_AI_DESIGN.md 25.21. No pairs, no hiding-spot checks, no new phase.
12. **Fighters hold a crouch 3 to 5 s; civilians flee like a panicking crowd and never crouch (user, 2026-12-10).** "Civilian flee behavior is SHIT. They just run away to closest guard and just sit near them. They don't have sence of fear of active shooter. Also they love spamming crouch near points that are considered cover, but are not covering ahything. Civilians should not crouch. They should just run away from danger as far as possible while avoiding LOS. You basically need to rethink their run away behavior." "Enemies crouch mid combat for short durations. Make them crouch for minimal time of 3-5 seconds." "think more on fleeing behavior. Think from about how crowds usually behave in panic situations." Built as `fight.duckTime` (3 to 5 s hold, role data) and a rewritten flee field (a safety map with a "far enough" distance that grows with every shot, no refuge or target points, no exit markers: user's choice), a broken-nerve civilian neither crouches nor reports until it has calmed; see NPC_AI_DESIGN.md 25.22.
13. **Civilians flee along hidden ways and stay scared while the attacker is about (user, 2026-12-11).** "civilians should also try avoid LOS of danger when moving. Also they should not reset to clam state untill attacker is in combat with somebody or hunted... Since right now civilians calm down very fast and return back to danger." A wider task-avoid radius was rejected ("sounds like something that can break level logic"): routines, tasks and the calm/avoid settings stay as they are. Built as a route field to safe ground in the flee field (`panic.exposedRouteCost`, `panic.nearRouteCost`), a fear-decay hold while `NpcDirector::SubjectActive`, and a "guard came to it" report exception; see NPC_AI_DESIGN.md 14.1.2, 14.2 and 25.22 follow-up 1. Goal for all of it (user): "That target is not to make extreamely smart AI. You need to make AI that is belivable."
