# NPC AI — Design and Rewrite Plan (StealthAction only)

Status: design, 2026-11-23. Replaces the NPC parts of `COMBAT_AI_DESIGN.md` (that document is superseded:
the cutover to the new brain is done, §25.8). The code lives in StealthAction only: it is not copied to ShooterGame (user
decision, M1).

The game: a first-person immersive sim, "Cyberpunk-Dishonored about vampires". The player is a vampire
with powers (possession, stealing a likeness, teleport, feeding, mesmerize, mist form) and can build
toward stealth, blades, guns or powers. Every one of those is a full way to play, and they mix freely:
start quiet, go loud, break contact, vanish, strike again.

---

## 0. Pillars

1. **Readable, consistent, exploitable.** Same situation → same timing and same reaction, every time.
   Randomness is cosmetic only (which bark line, which clip variant). The player learns the rules and
   uses them (Splinter Cell Blacklist, Arkane, Hitman).
2. **No psychic knowledge.** An NPC knows only what it perceived or was told. Being told needs a real
   message (a shout, a report, a radio call, an alarm), so killing the messenger works.
3. **Loud play is a full playstyle.** Fights are fun with any build. Every enemy type has a strength,
   a weakness and a tell. The squad, not one NPC's cleverness, makes the pressure.
4. **Stealth and combat flow both ways.** A fight can start anywhere and stay local; breaking line of
   sight and moving away (powers make it easy) sends NPCs into chase, then search, so stealth is always
   one good escape away.
5. **The vampire is frightening.** Powers, feeding and fast kills break enemy nerve; ordinary people
   don't understand what they saw, hunters do.
6. **Elegant, not clever.** A few concepts with one job each (§4). No second copies of state, no hidden
   timers in files the code can't see, no system that fights another.

---

## 1. Decisions (from the design Q&A, 2026-11-23)

| Topic | Decision |
|---|---|
| Games | StealthAction only; ShooterGame keeps its own NPC code and is not synced |
| Depth | New brain (perception, knowledge, alert, investigation, combat, BT wiring); keep the body parts that work (controller, animator, ragdoll/stand-up, gore, weapon meshes, task points) |
| Brain driver | C++ skills chosen by priority; the engine behaviour tree is used only by a `Scripted` skill for authored sequences |
| Combat layer | Full replace of `Entities/Npc/Combat/*` (coordinator, tactics, cover finder, approach map, lanes) |
| Engine | Upgrade the engine `AiPerception` (shared with other games); further engine changes only where listed (§24) |
| Feedback | Detection meter over visible NPCs **and** screen-edge indicators for off-screen ones |
| Darkness | Affects detection a little (distance, stance and motion matter more) |
| Calming down | Per event: minor scares return to normal, bodies / fights / powers leave the area permanently wary |
| Bodies | Plan dead and unconscious bodies, waking up, moved and hidden bodies now (player verbs come later) |
| Likeness | A stolen face is that specific person: strangers accept it, people who know them notice odd behaviour, seeing the real one blows it |
| Possession | The host is treated normally unless it acts out of character; per-NPC setup; witnessing a power use blows that cover for the witness (and whoever they tell) |
| Teleport | Unseen in motion: only where you land matters |
| Witnessed powers | Possession, likeness theft, feeding, mesmerize, mist form |
| Vampire lore | Depends on faction: hunters / church know; commoners and ordinary guards are confused and scared, then learn from rumours |
| Civilians | Scream (fixed small radius), flee, report to a guard; silence the witness before it arrives and nothing is reported |
| Factions | Relation matrix (asymmetric, changeable at runtime) + player reputation per faction |
| Animations | Existing clips only |
| Scale | ~60 NPCs alive per level, 10+ in one fight |
| Co-op | Designed for several players from the start |
| Old saves | May break |
| Areas | Public / restricted (warn, escort, then attack) / hostile zones; a likeness of someone allowed there grants access |
| NPC types | VIP + bodyguards, vampire hunters, officers / leaders, dogs |
| Melee feel | Dishonored / Dark Messiah: one attacker at a time (two at most), slow clear wind-ups, attacks commit, parry gives a stagger, kick breaks a turtling player, the others circle |
| Routines | Keep task points and schedules; the brain pauses and resumes them through one clean interface |
| Voice | Plan a full tiered bark list (event names; recordings later) |
| Enemy toughness | Cyberpunk-like: mooks die fast, elites and heavies take effort (armour, weak points); builds change it a lot |
| Feeding | Both: stealth feeding is quiet and full; combat feeding on a staggered enemy is fast, partial and loud |
| Vanishing | Powers make it easy: break line of sight and move away → chase → search |
| Ambush | Instant takedown from behind on any NPC that does not see you, even mid-fight (so NPCs must cover each other's backs, §17.6) |
| Escalation | Alarms pull designer-placed reserve squads and hunters; finite; silencing the runner prevents it |
| Faction style | Division 2 traits per faction (aggression, organisation, training, tech) shape how the same archetypes fight |
| NPC explosives | Yes, with long readable tells |
| Accuracy | Two accurate shooters per player at a time, the others pressure with near misses; accuracy falls while the player moves fast; never accurate from off-screen |
| Infighting | Only factions hostile to each other fight; NPC friendly fire within a faction does nothing |
| Counters | Hunter gear, back-covering, supernatural enemies, adapting to a repeated trick within one fight |
| Evasion | Trained factions dodge (sidestep, slide); everyone has the pain ladder |
| Difficulty | Scales perception, aggression, lethality and chase length |
| Fight spread | Local by senses and messages, plus area alarms (alarm area knows roughly where, not exactly) |
| Morale | Low morale: some flee (often to raise an alarm); cornered and hopeless ones surrender; hunters and fanatics never |
| NPC guns | Any firearm, held with the pistol clips until proper clips exist |

Earlier user rules that still hold: every gunman who sees its target shoots (only token holders aim to
hit); NPCs never stand in view watching; sprinting between positions is fine; weapon type may only add
aggression. Think through moment-to-moment body behaviour (posture, pace, crouch, facing), not only
squad plans; flanking must follow real routes through doorways.

---

## 2. Why rewrite: what is wrong today

This section describes the old brain as it was before the rewrite. The code it names is deleted (§25.8), so the file and line
references below no longer resolve.

### 2.1 The "problem wrong facing" save

At game time 88.0 s in `aitest`, the player stands at (9.9, 6.8). Every living guard believes the
player is at (31.4, 18.8), where the player was about 20 s earlier, with a line-of-sight timestamp of
*now*.

Cause:

1. Dead NPCs keep their combat brain registered. `CombatCoordinator::UpdateBeliefs`
   ([CombatCoordinator.cpp:1163](Entities/Npc/Combat/CombatCoordinator.cpp:1163)) groups every
   brain with `IsEngaged()` ([:1171](Entities/Npc/Combat/CombatCoordinator.cpp:1171)). A dead NPC's brain stops updating, so
   its target view, and `target_sees` (true when it died), are frozen.
2. The first "seer" ([:1207](Entities/Npc/Combat/CombatCoordinator.cpp:1207)) is a dead guard. The squad belief stays `Visible`, and
   every frame `ShareWithSquad(..., view.position, true)` ([:1234](Entities/Npc/Combat/CombatCoordinator.cpp:1234)) sends the frozen
   position to every living member as a fresh line-of-sight sighting.
3. Living guards face that position (or the bend of their path toward it) while the strafe tactic
   picks spots around the player's *real* position (`FindAttackLocation` reads the target entity
   directly). The vision cone (±60°, from the animated head bone,
   [NpcBase.cpp:1119](Entities/Npc/NpcBase.cpp:1119)) never contains the player.

### 2.2 The structural problems behind it

| Problem | Where |
|---|---|
| Four copies of "where is the target": `knownTargets`, the `target_*` primary copies, the squad `TargetBelief`, the behaviour-tree blackboard. Each has its own lifetime and its own cheats (1 s true-position tracking, [NpcBase.cpp:1774](Entities/Npc/NpcBase.cpp:1774)) | NpcBase, CombatCoordinator, general.bt |
| State is ~20 booleans (`follow`, `underArrest`, `attack`, `sees`, `seesAndDetected`, `report_to_guard`, `found_guard`, `DoingTask`, ...) plus comparisons on the order of the `Crime` and `InvestigationReason` enums | NpcBase.h |
| Decisions are split between C++ and a 87 KB tree whose wait nodes are hidden timers ("wait 5 s, then lose the target") the combat code can't see | general.bt, `UpdateBT` ([:1029](Entities/Npc/NpcBase.cpp:1029)) |
| Facing has many writers: locomotion accumulation, `lockAtTarget`, investigation orientation, root motion, a `length < 0.5 → 0.3` hack ([:854](Entities/Npc/NpcBase.cpp:854)); nobody decides what the NPC looks at | `NpcBase::AsyncUpdate` |
| Vision is one binary cone with one ray, from the head bone's animated axis; detection speed ignores distance, light and stance | engine `Observer`, `UpdateObserver` |
| NPCs write each other directly (knowledge sharing, target-lost spreading, investigations started on other NPCs) | `ShareTargetKnowlageWithFinal`, `StopTargetFollowFinal`, `ApplyPointDamage` |
| Search walks random points in a circle for 10 s | `SearchInvestigationBase` |
| Melee: the wind-up is a frozen pause, the NPC turns toward the player through the whole swing (`IsRotationAllowedDuringRootMotion` returns true while the attack runs, [NpcGuardMelee.cpp:33](Entities/Npc/NpcGuardMelee.cpp:33)), the hit test is one 1 m sphere trace straight ahead ([:281](Entities/Npc/NpcGuardMelee.cpp:281)), a new spot every 0.28 s ([:128](Entities/Npc/NpcGuardMelee.cpp:128)) makes it jitter, blocking is a dice roll with instant reaction ([:420](Entities/Npc/NpcGuardMelee.cpp:420)) | NpcGuardMelee |
| Civilians: run to the nearest guard or flee; no scream, no cower, no staged reaction to a body | BT civilian branch |
| The combat coordinator is stepped from every NPC's `Update` ([:579](Entities/Npc/NpcBase.cpp:579)) | NpcBase |

---

## 3. What other games do, and what we take

| Idea | Source | Used in |
|---|---|---|
| Vision zones instead of one cone; a detection timer scaled by distance, light and NPC state; consistent timing, varied barks | Splinter Cell Blacklist (Walsh, Game AI Pro 2 ch. 28) | §5, §6 |
| Keyhole vision (angle shrinks with distance); timer runs up while seen, down while not; one visibility point: chest while sneaking, head in combat | The Last of Us (McIntosh, Game AI Pro 2 ch. 34) | §5 |
| A shared, timestamped last-known-position record; no cheating; the "5 m snuck away" check | The Last of Us | §6, §12 |
| Search map: cells reachable but not visible, spreading over time, cleared by what NPCs see | The Last of Us | §11.4 |
| Chase by flooding an influence map from the last known position with a barrier behind it, then a slow search; chase length per difficulty | Dishonored 2 (Couvidou, Game AI Pro Online 2021) | §11.3 |
| Area/choke graph: NPCs without line of sight watch doors and windows; sound distance along the area path | Blacklist (TEAS) | §5.4, §11.5 |
| Tiered barks: specific the first times, generic later | Blacklist | §18.2 |
| Off-screen NPCs hear the player's minor sounds at half range | Blacklist | §5.4 |
| Disappearing-NPC trick: in earshot 10 s, then silent 5 s → investigate | Blacklist | §13.3 |
| Alert ladder with thresholds and per-level decay; weapons drawn never drop back to unaware; team relations matrix, asymmetric, runtime changes | The Dark Mod wiki | §6.4, §15 |
| Knowledge services, situations with roles, behaviour zones for crowds (look / avoid / alert / scared / prone, strongest wins), panic flows to exits, VIP escort / evacuate / escort-search | Hitman (AI and Games) | §10, §14 |
| Role requests to a coordinator (Flanker, Approacher, Investigator, Opportunistic Shooter); post selectors (criteria multiplied) | The Last of Us | §10, §11.2 |
| Attack tokens per attack type, stealable; accuracy weighted by player movement; pain ladder to a finisher; no new attacks during a finisher | DOOM 2016 (AI and Games) | §17 |
| Faction traits (aggression, organisation, training, tech) over shared archetypes; reactions to being shot; readable wind-ups | The Division 2 (AI and Games) | §17.2 |
| Longer melee tells, tracking stops at a tagged point, attack start conditions | The Last of Us Part II (Chou, GDC 2021) | §17.8 |
| One attack every 2–3 s across the group, near/far groups, no attacks from off-screen, waiting enemies circle | Vossen, melee enemy design | §17.8 |
| Enemies counter the player's powers with their own | Cyberpunk 2077 2.0 | §16.6, §17.6 |
| Stolen face: victim unconscious, moving the victim breaks it, guards alerted end it, animals see through | Dishonored: Death of the Outsider (Semblance) | §16 |
| Enforcers who see through disguises; trespass → escort; suspicious actions | Hitman | §15.3, §16 |
| Sight radius / lose-sight radius hysteresis, stimulus age, team affiliation | Unreal AI Perception docs | §5 |
| Factions with enemy / neutral / friendly; coward behaviour | Emerald AI docs | §15 |
| Patrol / suspicious / alert / search ladders with a fill-and-drain meter, stepwise cool-down | Fab "Stealth AI Kit", StraySpark UE5 articles | §6 |
| Inconsistent rules ruin a multi-playstyle game | Deus Ex: Human Revolution post-mortem | Pillar 1 |

---

## 4. Architecture

```
            ┌───────────────── engine AiPerception (upgraded, §5) ─────────────────┐
            │  Observer: zones, gaze, results with strength  ·  sounds with loudness │
            └───────────────────────────────┬──────────────────────────────────────┘
                                            │ sight / hearing / smell / aura results
   ┌────────────────────────── one NPC (worker thread) ───────────────────────────┐
   │  Mind      memory records · awareness meters · alert · fear · concerns (§6)  │
   │    │                                                                          │
   │  Skills    each skill: Want(ctx) → priority; the best one runs (§8)           │
   │    │                                                                          │
   │  Body      one BodyIntent per frame: move, gait, stance, gaze, weapon, action │
   │            → CharacterController, animator, observer eye/gaze (§9)            │
   └──────────────┬───────────────────────────────────────────────────▲───────────┘
                  │ messages, role requests (queued)                   │ messages, roles granted
   ┌──────────────▼──────────── NpcDirector (main thread, once a frame) ┴──────────┐
   │  delivers messages (§7) · situations + roles (§10) · search maps, chase floods │
   │  area wariness, alarms, reinforcements · faction table + reputation (§15)      │
   └────────────────────────────────────────────────────────────────────────────────┘
   World data: AreaZone, AlarmPoint, SafeRoom, ReserveSquad, task points · NavGrid (§11)
```

### 4.1 The rules that keep it simple

1. **One source of truth for knowledge**: an NPC's `NpcMemory`. Situations read members' memories;
   they never keep a copy. Nothing else stores "where the target is".
2. **No psychic reads**: code may read a target's real position only inside perception, or when the
   NPC currently perceives it (this frame's sight result). Everything else uses memory records.
3. **NPCs never write each other.** Everything that crosses NPCs (telling, warning, damage reactions,
   role requests) is a message queued from the worker thread and delivered by `NpcDirector` on the main
   thread.
4. **Off means off.** Dead, unconscious, mesmerized, possessed or disoriented NPCs don't perceive,
   don't send messages and hold no roles (their situation memberships end at once).
5. **The Body has one writer per frame**: the running skill. Body reflexes (flinch, stagger,
   knockdown, hazard step) may override it.
6. **All timings are data** (`GameData/ai/*.json`), the same every time; difficulty scales them.

7. **Two bounded exceptions to rule 2, both data-driven and both documented here (Phase K).**
   - *The know window* (`combat.knowWindow`, 1.5 s): an NPC with a `fight` or `melee` skill that has just lost sight of a target it had identified keeps the
     record of him at his true position for that long (`NpcMind::TrackKnown`: source Saw, the meter's `lastSight` untouched), then the record is frozen: what
     it holds is where he was a moment after it lost him. A witness without those skills tells what it saw, not where he went; a surrendered, spared or broken
     NPC does not track. This is what an NPC that was looking at him would still know (he turned a corner, he ducked), not a read of where he is now.
   - *The hunt bias* (`status.huntBias`, `huntBiasRange`, `huntNoCloserThan`, `huntRadius`, `huntDrift`, `huntWalkScale`, `huntClaimSpacing`): while the target's status is Hunting, the
     search situation (a) keeps a record of the ground it has looked at and never sends anybody back to it while unlooked ground is left, (b) recentres its map, at each widening, up to
     `huntDrift` m from the last news toward where he really is (never to within `huntNoCloserThan` of him), and (c) scores a claim as
     `(1 + huntBias * clamp(1 - away / huntBiasRange, 0, 1)) * unlooked mass around the cell / (1 + walk / huntWalkScale)`, with hunters `huntClaimSpacing` m apart (25.21).
     The real position is read in `SearchSituation`, is never written to any `NpcMemory`, never decides where a head looks, and never ends a search. Without a status (a plain search)
     there is no bias and no record.

8. **Facing is a choice, not a side effect** (§9.2): the skill picks Movement, Entity or Position every frame, the Body turns to it at its one turn rate, and the gun fires only with the body turned to what it aims at.
   An Entity facing is turned into a place by `Npc` from the NPC's own memory and only while it sees the entity, so it is no exception to rule 2.

### 4.2 Frame order

1. Engine: `AiPerceptionSystem::Update` (parallel, observers time-sliced).
2. `NpcBase::AsyncUpdate` (parallel): read perception results → Mind → skill selection and update →
   BodyIntent → controller, animation, observer eye/gaze for the next perception pass. Outgoing messages
   and role requests go into the NPC's outbox.
3. `NpcDirector::Step` (main thread, once a frame): deliver messages, update situations, roles, search
   maps (time-sliced), alarms, area wariness.
4. `NpcBase::LateUpdate` (main thread): physics-rebuilding changes (crouch), damage application.

`NpcDirector` is an `Entity` placed by the game at level load (like `NpcSimulationManager`), with
`SaveGame = true`, so situations, area state and reputation save with the level.

### 4.3 Classes (game code, `Entities/Npc/`, plain members, engine idioms)

| Class | Job |
|---|---|
| `NpcBase : Entity` | The body of every NPC (abstract): controller, mesh and animator, damage, death, ragdoll, task points, doors, save/load of those. No decisions: the brain plugs in through virtual hooks. |
| `Npc : NpcBase` | The brain and the only NPC class. Map class names stay as aliases (`npc_guard`, `npc_civilian`, `npc_guard_melee`, `npc_guard_hybrid`, `npc_officer`) and pick a profile |
| `NpcProfile` (data) | Role, archetype, faction, voice, traits, identity setup, tuning ids (§19) |
| `NpcMind` | Memory, awareness meters, alert, fear, concerns, interpretation rules |
| `NpcSkill` + skills | Behaviour (§8) |
| `NpcBody` | BodyIntent → controller, locomotion, weapon posture, gaze, actions, doors, melee moves |
| `NpcDirector` | Message delivery, situations, roles, area state, alarms, reinforcements, faction table |
| `NpcSituation` + kinds | Shared plan around one subject (§10) |
| `SearchMap`, `ChaseFlood`, `PostQuery` | Spatial reasoning on the engine `NavGrid` (§11) |
| `FactionTable` | Relations, traits, lore, reputation (§15) |
| `AreaZone`, `AlarmPoint`, `SafeRoom`, `ReserveSquad` | Map entities (§15, §17.11) |

---

## 5. Senses (engine `AiPerception` upgrade)

### 5.1 Vision zones

Each `Observer` gets a `VisionProfile` (data per profile, scaled by alert, §6.4):

| Zone | Shape | Default (calm) | Strength factor |
|---|---|---|---|
| Focus | keyhole: half-angle 30° at range, widening to 60° inside 5 m | 25 m (40 m in combat) | 1.0 |
| Peripheral | half-angle 100°, short | 8 m | 0.35 |
| Near | sphere, 360° | 1.5 m, only a moving or noisy target | 0.6 |

Lose-sight hysteresis: a target already being watched stays in its zone 10% beyond the edge.

The observer eye is the head bone *position* with the **gaze direction from the Body** (§9.2), not
the head bone's animated axis. What the NPC visibly looks at is exactly what it sees.

### 5.2 Visibility of a target

`ObservationTarget` gets sample points (chest, head) set by its owner each frame, and a
`visibility` scale set by its owner (stance, mist form, power effects).

- Rays: to the chest point while the observer is not in combat; to the chest, then the head, in combat
  (The Last of Us: favours the sneaking player, keeps combat sharp). The first unblocked ray counts.
- Light: the engine samples the BSP light volume at the target's chest (throttled, 4 Hz per target) and
  stores `lightLevel` 0..1. It enters detection "a little" (§6.2).
- Result per (observer, target) per update: `SightResult { target, strength 0..1, zone, distance,
  point }`. `strength` = zone factor × distance factor × visibility × light factor.
  `visibleTargets` stays (targets with strength > 0) for existing users (SlasherGame).

### 5.3 Special senses (results of the same shape)

| Sense | Who | Rule |
|---|---|---|
| Smell | dogs | 10 m, ignores light, likeness, possession and mist; blocked by walls; follows a scent trail of the player's real path for the last 20 s (smell is honest, not a cheat) |
| Aura | hunters | 6 m, through likeness and possession (reveals the true identity), not through walls |
| Touch | everyone | bumping a body, being grabbed: instant, strength 1 |

### 5.4 Hearing

`AiPerceptionSystem::EmitSound(SoundEvent { position, loudness (m of radius), type, causerId,
apparentId })`.

- Propagation (decided: plain, no portal graph): straight from the source to the listener. Every solid
  world wall the segment crosses adds a penalty to the distance (6 m each, at most 3 counted; data), so a
  wall muffles a sound instead of stopping it. Heard if distance + penalties ≤ loudness; the loudness at
  the listener is `1 − effective distance / loudness`.
- Delivered: `HeardSound { perceivedPosition, loudnessAtListener 0..1, type, causerId, apparentId }`.
  The perceived position is exact for close or loud sounds and blurred by up to 25% of the distance for
  faint ones.
- Fairness: for player-caused minor sounds (footsteps, landing, door, thrown object) a listener that is
  off every player's screen and farther than 6 m hears at half radius (Blacklist).

Sound sources (types and radii are data): walk 0 / run 8 m / sprint 12 m / landing 6 m / crouch 0;
door 6 m; thrown object impact 10 m; melee clash 15 m; suppressed shot 10 m; gunshot 40 m; explosion
60 m; body falling 6 m; scream 15 m (also a message, §7); feeding (stealth) 4 m, (combat) 15 m;
breaking glass 20 m.

### 5.5 Scheduling

Observers update every 4th frame (as now), meters integrate with the real elapsed time. Candidate
targets are filtered by range and BSP cluster visibility before any ray. Budget: about 200 rays a
frame for 60 NPCs (§21).

---

## 6. Mind

### 6.1 Memory records (the single source of truth)

```
Record {
    subject      entity id (person, body, object) or event id
    kind         Person | Body | Event | Identity | Hazard
    position, velocity
    time         when it was true (kept as-is when told on: never re-stamped)
    source       Saw | Heard | Told | Felt (damage)
    certainty    0..1 (seen 1, heard by loudness, told 0.8 of the teller's)
    detail       concern type, apparent identity, body state and cause, culprit ...
}
```

One record per (subject, kind); the newest `time` wins. Person records about hostiles stay until the
subject is confirmed dead or the situation ends; event records expire (30–120 s, data).

This is what replaces `knownTargets`, the `target_*` copies, `TargetBelief` and the blackboard.

As built (M1): a meter holds only the strength of the awareness (the position of its last perception lives for one update
and is not saved), and a concern holds no position: it points at its subject's Person record
(`NpcMind::ConcernPosition`). Hearing an alarm sound and being hit write that record, so a concern never exists without one.

### 6.2 Awareness meters

One meter per (observer, subject), 0..1, in two equal halves (Phase G, §25.9). Per sense update:

```
fill/s = 0.48 × strength × motion × stateMul × acuity × suspiciousness
```

| Factor | Values (initial tuning) |
|---|---|
| strength | from §5.2: zone (focus 1, peripheral 0.35, near 0.6) × distance (1.0 up to 6 m, falling linearly to 0.2 at the zone range) × visibility × light (0.6 dark .. 1.0 lit) |
| motion | still 0.7, walk 1.0, run 1.6, crouch-walk 0.6, crouched still 0.4 |
| stateMul | Calm 1.0, Wary 1.5, Alarmed 2.0, Combat 6.0 |
| acuity | profile (default 1.0; dogs, hunters, officers higher) |
| suspiciousness | §6.3: 0 for someone who looks legitimate, up to 1 for a known hostile |

Thresholds (`meter` in `perception.json`):

- **Yellow, 0 to 0.5: "I saw something".** **0.3 Notice** (glance, "Hm?"); **0.5 Suspect = yellow full**: the guard
  investigates the spot (a Curious concern, §6.6: it walks to the place it saw the target and looks round
  from there, §12) and the alert goes up to Wary.
- **Red, 0.5 to 1.0: "I saw the target".** **1.0 Identify = red full**: react to what it is (Threat: combat or report,
  by the profile, as before).

It is one meter with stage thresholds, not two meters. Sound alone never gets past yellow full: red is for what the
guard saw (unless it saw the subject within the hold time). Decay: hold 1.5 s after the last stimulus, then −0.2/s
(−0.1/s when Alarmed or in Combat). Sounds add directly: +loudness × 0.5 × suspiciousness of the sound type.

**Losing the target.** When a guard that had its meter at yellow full or above goes into the search for a subject (it is in
the search situation for it), the meter for that subject drops to exactly yellow full (0.5) once the subject has been out of
sight for `targetLostAfter` and stays there for as long as the guard holds the concern about it (`NpcMeter::searching`,
saved). Seeing the subject again then needs only the red half, but still takes time, so the player can sneak. When the
search is over (the concern is settled or has run out) the normal decay applies. Only the NPC's own meter and concerns
decide this (§4.1): nothing is read from another NPC.

Examples (calm guard, s = 1, focus zone unless stated, the alert rising to Wary at yellow full): lit, walking at 5 m →
1.0 s to yellow full, 1.7 s to red full; at 15 m → 2.8 s to red full; crouch-walking in the dark at 10 m → 5.8 s;
walking in the peripheral zone at 5 m → 5.0 s; in combat at 15 m → 0.44 s. Before Phase G the same sightings took
about 15 to 25 % less (rates in §25.9).

**Shared combat is full detection (Phase K, decision 8).** An NPC that is engaged in a fight whose target status is in the Combat phase has its meter for that
target held at `identify` or more (`NpcMind::PinCombat`, from `NpcDirector::CombatSubjectsOf`): the group's contact (a shout, a report) carries the full
detection, and it ends with the status. Only the meter is held; what the NPC knows of where he is stays what it saw, heard or was told. One that surrendered or has
a report to make is out of the fight and does not get the pin. **The panicking kinds share it too** (25.24): an NPC whose profile has `morale.panics` and whose morale is Uneasy,
Shaken or Broken holds its meter of a player that is being fought anywhere in the level (`NpcDirector::SubjectsInCombat`, `NpcMind::PinCombatOfPanickers`) - but only one it
already knows of (a meter of him above 0, or a Person record of him). Unlike the fighters, one that is due to report is pinned as well: it is the witness, not the combatant. In the Hunting phase a sighting counts as news of him only when the meter is at least
`identify` (a glimpse does not restart Combat); detection there starts at half (the earlier phase G rule). In the Combat hold (10.1) the pin stays.

### 6.3 Suspiciousness (identity and context)

What the observer thinks it is looking at decides how fast the meter fills:

| Observed | s |
|---|---|
| A known hostile (hostile faction or reputation, or a compromised identity) | 1.0 |
| A stranger in a hostile zone | 1.0 |
| A stranger in a restricted zone | 0.8 |
| A weapon drawn where that is not normal for that identity | 0.6 |
| A legitimate identity acting out of character (§16.3) | 0.2–0.6 (×2 for acquaintances) |
| A body, blood, a dropped weapon | 1.0 (identified as "body", not as a hostile) |
| A legitimate identity behaving normally | 0 (glanced at, never suspected) |

### 6.4 Alert (per NPC) and area wariness

| Alert | Means | Senses | Body |
|---|---|---|---|
| Calm | nothing wrong | ×1.0 | routine, weapon holstered |
| Wary | something happened here | ×1.5 | routine with look-arounds, weapon held, pairs patrol closer |
| Alarmed | an intruder or threat is around, location unknown | ×2.0 | investigate, search, chase |
| Combat | a located hostile (fresh record) | ×6.0 | fight |

Escalation is instant (a concern sets it). Cool-down is stepwise: Combat → Alarmed after 8 s without a
fresh record and the chase is over; Alarmed → Wary when the search ends; Wary → Calm after 60 s,
only down to the **area floor**.

The area floor (per `AreaZone` wariness area, else a 30 m circle around the event) is set by events and
never lowered by time: noise, curiosity, a trespass warning → no floor; a body found, a fight, a power
witnessed → Wary for the rest of the level; an alarm raised → Alarmed for 3 min, then Wary.

### 6.5 Fear

One meter 0..1 for everyone; roles set the thresholds. Inputs (data): ally killed nearby +0.15
(+0.3 if fed upon), a power witnessed +0.2 (ignorant) / +0.05 (lore-aware), gunfire near +0.1,
heavy damage taken +0.2, officer killed +0.25 to the squad, outnumbered +0.1/s; officer nearby −0.1/s,
safety −0.05/s. As built (§25.7): the body inputs are `perception.json` `fear` (`gunfireNear`, `heavyDamage`, `bodySeen`,
`bodyDrained`, `safetyDecay`, `safeAfter`: the decay starts that many seconds after the last hostile was sensed) and the
profile's `morale` block (`outnumbered`, `officerCalm`, `officerKilled`); gunfire of an ally frightens nobody.

| Role | Uneasy | Scared | Panic / break |
|---|---|---|---|
| Civilian | 0.3 | 0.6 | 1.0 |
| Guard | — | 0.6 (shaken: prefers cover, worse aim) | 0.85 (flee or surrender, §17.10) |
| Hunter, fanatic, supernatural | — | — | never |

### 6.6 Concerns (interpretation rules)

A small C++ table turns an identified percept plus context into a concern. Concerns drive skills and
situations; the table is the only place where "what does this mean" lives.

| Identified | Context | Concern |
|---|---|---|
| Hostile person | any | Threat → Combat |
| Stranger | restricted zone, Calm / Wary | Trespass → Confront |
| Stranger | restricted zone, Alarmed / Combat | Threat |
| Drawn weapon | public, guard observer | Brandish → Confront |
| Drawn weapon | civilian observer | Fear +0.4 |
| Dead body | not in Combat | BodyFound → Alarmed, area floor Wary |
| Dead body | in Combat | noted only (context, Blacklist) |
| Drained body | lore-aware faction | VampireSign → Alarmed, request hunters |
| Unconscious body | guard | WakeUp |
| Noise (minor) | Calm / Wary | Curious → Investigate |
| Gunshot, explosion, scream | any | Alarm → search the source |
| Power use | ignorant | Unnatural → fear, report, guards treat as an assault |
| Power use | lore-aware or rumoured | Vampire → Combat, call hunters |
| Possession / likeness theft | any | Identity compromised (§16.4) + power-use concern |
| Ally missing | §13.3 | Missing → Investigate |
| Changed object (door, light) | on the NPC's routine path | Curious |
| Damage taken | any | Threat (attacker if seen, else Alarm at the shot's origin) |

---

## 7. Messages (how NPCs tell each other)

| Kind | Reach | Who can send | Cost |
|---|---|---|---|
| Shout | 15 m sound (muffled by walls like §5.4; louder voices further) | anyone | instant; a bark plays |
| Report | face to face, ≤ 2.5 m | anyone | 2 s talking, both stand |
| Radio / whistle | own squad / area | officers, hunters, organised factions | 1 s, a bark |
| Alarm | whole alarm area | anyone at an `AlarmPoint` (2 s to ring) | area Alarmed, reserves dispatched |
| Share | `share.radius` 15 m, clear eye-to-eye line (world geometry only) | an NPC in Combat with a target for more than `share.combatAfter` 1 s | instant, no bark; the receiver joins Combat at full meter with the sender's record as is (25.20) |

Payload: memory records (with their original time and certainty × 0.8), concerns, situation
invitations. The receiver merges records by the newest-time rule and reacts through its own Mind. A
receiver never gets more than the sender knew. Dead, unconscious, mesmerized, possessed or disoriented
NPCs can't send (this alone removes the bug in §2.1).

---

## 8. Skills

```
class NpcSkill {
    virtual const char* Id() const;
    virtual float Want(const NpcContext& ctx) const;   // 0 = not now; else priority
    virtual void Start(NpcContext&), Update(NpcContext&, float dt), Stop(NpcContext&);
    virtual float MinCommit() const;                    // seconds kept unless a higher band wants
    virtual nlohmann::json Serialize() const; virtual void Deserialize(const nlohmann::json&);
};
```

The highest `Want` runs. A running skill keeps a +0.1 bonus inside its `MinCommit`. Priority bands keep
the order obvious:

| Band | Skills |
|---|---|
| 90 survival | Flee, Surrender, AvoidHazard (fire, a lit fuse), Cower |
| 70 combat | Fight (archetype style, §17) |
| 60 duty | RaiseAlarm, Report, Evacuate (VIP) |
| 50 alarmed | Chase, Search, TendBody |
| 40 curious | Investigate |
| 30 social | Confront (warn, escort, detain), Greet |
| 20 escort | Bodyguard |
| 10 routine | Routine (task points and schedules) |
| data | Scripted (runs a behaviour tree asset; priority set by the designer) |

Roles decide which skills an NPC has (civilians: Flee, Cower, Report, Investigate-light, Routine;
guards: everything but Cower; dogs: Investigate, Search, Chase, Fight, Routine).

**Attention is not a skill.** Glancing at something noticed is done by the Body's gaze (§9.2) under
whatever skill runs, so a working guard can glance at a noise without dropping his job.

**Routine** wraps the existing task points (`TaskPoint` entities of the map, §25.12): it walks the NPC to the point
its task sends it to and the point does the rest. When another skill takes over, the task is let go: a takeover that
is not urgent waits until the task has finished what it must (a seated NPC stands up), an urgent one cuts it at once
(`GameData/ai/tasks.json`). When Routine wins again the NPC re-enters the task. No blackboard; the NPC's own
`TaskState` is the state, the point is the shared map state (who has it).

**Not skills, NPC states**: Possessed (the player drives the Body; Mind off), Mesmerized (stands,
Mind off), Disoriented (after possession, 4 s stun), Unconscious, Dead. Each ends situation memberships.

---

## 9. Body

### 9.1 BodyIntent

```
BodyIntent {
    destination, acceptRadius, gait (stand | walk | run | sprint | crouch-walk)
    stance (stand | crouch), facing (movement | entity id | position)
    gaze { point, priority, glanceAllowed }
    weapon (holstered | held | ready | aimed | lowered)
    action (clip request), lockRotation (melee commit)
}
```

Written once per frame by the running skill, then applied: path following (existing
`PathFollowQuery`), controller velocity, locomotion clip choice (existing `PickLocomotionAnimation`),
weapon layer, spine aim, doors on the path (existing `UpdateDoorUpdate`).

### 9.2 Facing and gaze (the facing fix)

**Facing** is where the body points, and it is the skill's choice, one of three, written into the BodyIntent every frame:

| Choice | The body turns to | Used when |
|---|---|---|
| `Movement` (the default) | the way it moves; a body that stands keeps the facing it has | everything on the way somewhere: walking, running, chasing, fleeing, a patrol, a search |
| `Entity` (an id) | the entity, **only while the NPC sees it** | fighting, confronting, backing away from or watching something that is in view |
| `Position` (a point) | a fixed place | only where facing a place is the point of the action (the list in §25.19) |

- **Entity needs sight, and the Body never reads the entity.** The skill gives an id. `Npc::UpdateBrain` turns it into the place the NPC's own memory holds, and only if `NpcMind::Sees(id)` is true this frame; otherwise the
  choice falls back to `Movement`. `NpcBody` is handed a point, never an entity, so a facing cannot be a psychic read (rule 2).
- **One turn rate.** The Body turns the mesh yaw toward the choice at one rate and nothing smooths it again: `body.turnRateStand` 240 °/s, `turnRateWalk` 120 °/s while it walks, `turnRateRun` 240 °/s from `body.runPace`
  (3.0 m/s) up; a melee blow overrides it (`intent.turnRate`). A run faces its way: the legs run forward, never backwards or sideways. `FightSkill` chooses `Movement` whenever it runs (a sprint to a post, a check, a flank)
  and keeps the gun down.
- **With the gun down the body goes where it goes** (25.23). A `Position` facing (an entity resolved to its place included) turns a moving body only while it is squared up to something: the gun Aimed, the
  blade drawn (`Sword`), a throw due, a slide or a blow under way (`Committed()`), or the skill's `BodyIntent::facingHolds` (a civilian stepping back from a gunman it watches, a gunman backing off from a hostile on
  top of it, a guard keeping up with a person it questions). Otherwise a moving body faces its way and the head carries the look (up to ±70°). `NpcBody::ApplyFacing` decides it; `FacingHeld()` reports it.
- **A turn is not a slide.** A dodge or a blow plays a clip that moves the body while the skill faces what it fights; the Body calls that `Committed()` for the clip and `body.slideOutTime` (0.5 s) after it.

**Gaze** is where the head looks, what the perception eye follows. What it looks at is chosen, not a side effect, in this order:

1. while the gun is **Aimed** (or a throw is due) the aim point, and nothing else: no glance, no look elsewhere. This is enforced in `NpcBody::ApplyGaze`, not asked of the skill;
2. a noticed stimulus: a glance of 0.8–1.5 s, if the skill allows glances (never with the gun up: glances happen with the gun down);
3. the skill's look point: a search frontier cell (§11.4), a watched door, an investigation point;
4. the path ahead;
5. the routine's orientation.

Head and spine turn up to ±70° from the body (existing `spineRotation` plus head); beyond that the skill that wants the look turns the body with `Position`. The perception eye uses this gaze direction, so the player can read
exactly where an NPC can see by looking at its head.

**The gun fires only with the body turned to it.** A shot, a suppressing shot and a thrown stick leave only when the body faces the aim point within `fight.fireFacingAngle` (20°, per role in `GameData/ai/roles`). A shot
that is held waits for the turn and does not count as a shot (`stats.shotsHeldForTurn`; the burst, the interval and the accuracy are untouched). `stats.worstShotFacing` keeps the worst facing error at a shot, for the tests.
The head too: a shot, a suppressing shot and a throw also wait until the gaze is within 15° of the aim point (`FireGazeAngle` in `SkillFight.cpp`, `NpcBody::GazeError`); `stats.worstShotGaze` keeps the worst.

### 9.3 Clips (existing only)

| Behaviour | Clips |
|---|---|
| Idle, walk, run, strafe, backpedal | idle, walk, run, walk_l/r/b, run_l/r/b |
| Crouch, crouch-walk | crouch_idle, crouch_f/b/l/r |
| Dodge (trained factions) | slide |
| Wary / searching idle | caution_idle (`animations/npc/caution_idle.glb`) |
| Look around, check a corner | idle or caution_idle + procedural head / spine sweep |
| Examine a body, wake someone | crouch_idle (+ stand_up on the woken NPC) |
| Cower, plead, hands up, surrender | scared (+ crouch_idle for cowering) |
| Wounded on the ground | inPain |
| Gun: hold, ready, aim tell, fire | pistol_hold, pistol_idle, pistol_aim, pistol_fire (also for rifles and shotguns for now) |
| Melee guard, walk, attacks, kick, block | sword_idle, sword_walk, sword_attack_main, sword_attack_break, sword_kick, sword_block |
| Flinch, falter, stagger, disoriented, parried | stun (cut short, full, or looped) |
| Knockdown, stand up | ragdoll + standUp |
| Sit, smoke (routines) | sit_down, sitting_idle, stand_up, smoking |

Melee wind-ups use the attack clips played slowly up to a commit marker (§17.8). Commit markers are
added as events to the `.skmm` metadata, not new clips.

---

## 10. Situations and roles (group play)

A **situation** is a shared plan around one subject: a noise to check, an intruder to find, a target to
fight, a VIP to protect. The first NPC that meets the concern opens it; others join when they learn of
the subject (their own senses or a message). A situation holds planning data (roles, the search map,
the chase flood, claimed posts) and **no knowledge**: it reads its members' memories (the freshest
record among them).

| Situation | Opened by | Roles (counts are data) |
|---|---|---|
| Investigate | Curious concern | Investigator 1, Backup 0–1 (Wary: 1); the rest stay on routine and glance |
| Search | target lost, body found, alarm | Searcher n, Watcher (chokes) 1–2, Checker 1, Leader (officer) |
| Combat | Threat concern, per hostile target and status (each player, and each group of one, separately: 10.1) | MeleeAttack 1 (2 on hard), AccurateShot 2, Throw 1 / 12 s, Flank 1, Approach 1, Counter (hunter) 1, AlarmRun 1, pairs for back-covering |
| Escort | a VIP's bodyguards | slots in formation, outward gaze sectors |
| Evacuate | threat near a VIP | Lead, Rear, flanks |
| Panic | civilians in one area | none (shared exits and flee flows) |

Roles are **requested** (`RequestRole(role)` → granted or denied, released on stop). Exclusive roles
(Flank, Checker, AlarmRun) go to the best candidate the situation picks each second (shortest valid
route), as in The Last of Us. Tokens can be stolen: a holder that can't use its token (no line of sight
for 1 s) loses it to a waiting member, so nobody idles in view.

A situation ends when its subject is resolved or it has no members; its members' alerts then cool down
by §6.4.

---

### 10.1 The target status (Phase K)

*A Share message (25.20) links statuses like any other message: the receiver joins the sender's status and situation, and it enters Combat at full meter. Nobody joins by reading another NPC's state.*

One **status** per (subject, group in contact), owned by `NpcDirector` (`TargetStatus`: id, subject, phase, since, lostSince, newsAt, seen, lost, members).
The Combat and Search situations of a player belong to a status (`NpcSituation::StatusId`, one per (kind, subject, status); 0 for a noise, a body, an NPC subject, and a plain search that
no fight started). A fighter that joins the Combat situation of a player with no status starts one (`StatusIdForJoin`). It moves **Combat -> Hunting -> Rest** (decision 9; there is no separate Search phase):

- **Combat** while anybody of it has him or the news of him is fresh, and for `status.combatHold` (15 s) after he is lost (nobody sees him and the position is not confirmed any more,
  12.1; `TargetStatus::lostSince` counts the hold). In the hold the pin stays (detection is not needed), and so does the pin of the panicking kinds that know of him (6.2, 25.24):
  the scared civilians do not spread detection the way the fighters do, so the ones that have already made him out hold it at full instead of each keeping a half-filled meter.
  The Combat situation has let go of its members (12.1) and they go on looking
  from the last known position: the chase and the search of the search situation (it has no hunt bias yet). Any sight of him, or news of him that makes the place fresh again (a sound, a
  report), ends the hold: he is not lost, the fight is on, and the hold starts again the next time he is lost.
- **Hunting** for `status.huntTime` (60 s) after the hold (and after the last news of him): detection starts at half (yellow full, red empty), the same search situation goes on and,
  with the bounded hunt bias (4.1), does not end on its map or clock while a status covers it (`UpdateHunt`; a map that has run out is seeded again wide, `WidenSearch`, the radius
  growing with the age of the news up to `huntRadius`), so the search spreads out from where he was lost and keeps finding new ground: what it has looked at is remembered for the hunt
  and not walked again while other ground is left, the map's centre drifts toward him by `huntDrift` m per widening, and the searchers are sent `huntClaimSpacing` m apart (25.21). A sighting that makes him out (meter at `identify`) puts the status back to
  Combat; any other sign only re-seeds the search.
- **Rest**: the status ends, the search ends, the meters decay like any other.
- **Groups share a status only when linked by a message** (`LinkStatuses`, from `Deliver`): two groups that fight the same player without ever speaking to each
  other keep two statuses **and two sets of situations**: separate beliefs (each pools only its own members' records, 4.1 rule 2), separate roles, separate search maps. An NPC that
  is only told is inert until it is engaged. When a message links two statuses the situations merge too (`NpcDirector::MergeSituations`): of each kind that both have, the one whose
  freshest record is newer takes over the members of the other (`NpcSituation::Absorb`: a role that the survivor already has a holder of goes back to None for the newcomer and is handed
  out again at the next step, the claims made on the other map are dropped; the Combat situation keeps the older `openedAt` and the newer sight); a kind only one of them has changes owner.
- Everything is data: `status.*` and the combat keys of `situations.json` (19).

## 11. Spatial reasoning

### 11.1 NavGrid (engine, new)

A sparse set of cells (1.25 m) sampled from the navmesh at level load, with neighbour links (including
up / down across stairs and drops), cell lookup by position, and a cell's floor point. It is the one
canvas for posts, chase floods and search maps (Dishonored 2's DSM idea). Built in the background at
load; cached next to the `.bsp.nav` file.

### 11.2 Posts and post selectors

A post query takes NavGrid cells around an NPC (≤ 20 candidates) and scores them with a **selector**:
a list of criteria, each 0..1, multiplied (The Last of Us). Criteria (data-composed):

`DistanceBand(min, max)`, `CoverFrom(threat)` (2 rays from the threat's eye to crouch and stand
heights), `SightTo(threat)`, `PathNotTowardThreat`, `NotBehindThreat`, `NotClaimed`,
`NotInAllyLineOfFire`, `Exposed` (DOOM "exposed cover" for aggressive factions), `NearChoke`,
`OnScreenFor(player)`, `Reachable`.

Selectors used: Cover, Shoot, Flank, Watch, Circle (melee ring), Retreat, Safety (civilians), Throw,
OpenPost (where the backup of an investigation stands; the investigator goes to the point), Surround.

Rays are time-sliced (≤ 160 a frame across all queries); results are kept 0.5 s.

### 11.3 Chase (Dishonored 2 flood)

When a fighting NPC loses sight of its target and has no fresher record, the Combat situation runs a
chase flood: seed heat (H = 20) at the last known cell, a barrier at the neighbours behind the last
known velocity, then propagate heat and barrier step by step; stop when no cell heats, more than
MH = 25 cells heat in one step, or MS steps are reached (difficulty: 20 / 30 / 40). The chase
destination is the warm cells' weighted centroid (snapped to a warm cell). Runs over 3 frames.

Chasers run there. A new high-priority stimulus re-runs it (at most 3 times per chase). On arrival
without contact: a disappointment bark and a look-around (2 s), then the search.

Corridors make long chases; open rooms stop early and go to search. Players learn to lure chasers
past traps, which is intended.

### 11.4 Search map (The Last of Us)

The Search situation keeps a probability per NavGrid cell, seeded at the last known position
(certainty-weighted), spreading to neighbours at the player's walk speed. Every frame, cells inside
members' vision zones with a clear ray are cleared (≤ 64 rays a frame per situation, round-robin).
Searchers claim the reachable cell with the best probability / path-length ratio that nobody else
claimed; watchers hold cells next to chokes with high outflow; the checker walks the original spot.

Search gaze: the frontier cell (visible boundary next to unvisited probability) with the most mass,
which is where a hidden player most likely is. This replaces "look at the bend of the path".

The search ends when total probability falls below 5% of the start, or after the difficulty's search
time (60 / 90 / 120 s). Its members then cool down; area floors stay.

### 11.5 Watching without line of sight

A Holder or Watcher that can't see the target faces the frontier cell or the choke (door, window) the
target must pass to reach it. With several NPCs, chokes are shared out (one watcher per choke).

---

## 12. Investigation and search: moment to moment

- **A noise, calm guard.** Glance at once (gaze, 0.3 s reaction). If the meter crosses yellow full or
  the noise was a "curious" type: one Investigator is granted; the others stay on routine and glance.
  The investigator barks ("What was that?"), walks (weapon held, `caution_idle` pauses) to the point
  itself (within `arriveRadius`; it neither stops at a post nor skips the walk because it can see the
  point from where it stands: what is round a corner is not seen from a few metres off), then looks
  around 3 s (head sweep) toward where the target could have gone from there: the nav-grid cell
  nearest the point, within `lookReach`, that the NPC could not see from where it noticed the target
  (cells from a `SearchMap` seed, rays from the eyes it made the approach from; the head sweeps
  `lookAroundYaw` round that direction, and falls back to the point when the map has no such cell). It
  barks ("Nothing.") and resumes routine. Wary: two go, one covers: the backup holds an open post
  2–4 m (plus `backupExtraDistance`) from the point, or where it stands when that has a view.
- **Spotted at the edge, then gone.** Meter in yellow or the start of red, then decays. The NPC walks to where it saw
  something (Investigate), gun ready, asking "Who's there?", to that very place, and looks round the corner you
  stepped behind (`stealth_investigate_corner_peek`: it arrives within `arriveRadius`, sweeps the shadow behind the
  corner, and finds a player still standing there). If it identifies you on the way → Combat.
- **Lost in a fight (the save case).** The last LOS record is the target's position at the moment it
  was lost (no tracking after that). Shooters suppress near that spot 2–4 s (near misses), Holders
  watch the frontier and chokes, the chase flood runs; if the player moved more than 5 m since that
  record according to *evidence* (a sound, a sighting), the Checker goes at once. Otherwise the
  Checker goes after 6–10 s. Then chase, then search. Nothing reads the player's real position.
- **The player vanished (teleport or mist) mid-fight.** A "vanish" event: barks ("Where'd he go?!"),
  pairs turn back to back (§17.6), the search map is seeded with every cell within the player's
  teleport range that the squad can't see; gaze sweeps those cells.
- **Giving up.** End-of-search bark ("He's gone."), the searchers walk back to routine, the area keeps
  its floor (Wary if it was a fight).

---

### 12.1 Losing sight (Phase K)

- The NPC that saw him tracks him for `combat.knowWindow` (4.1 rule 7), then his position is a frozen **last known position** that stays *unconfirmed* for up to
  `combat.unconfirmedTime` (5 s). Any sight or sound of him re-confirms it and starts the clock again.
- **Regain** (`NpcRole::Regainer`, `combat.regainers` 1): one fighter takes a post that sees the place or the way round cover (`regainBand` 3 to 12 m).
- **Check** (`NpcRole::Checker`): when he may have moved (the news is not a sighting and is `checkMoveDistance` 5 m from where he was seen) or the place is still unconfirmed
  after `checkAfter` (1.5 s), one member walks (runs) to the place, looks round for `checkLook` (1 s) and reports **Checked**; finding it empty ends the doubt at once
  (`emptyAt`). An empty place, or `unconfirmedTime` without news, is *lost*. The Combat situation lets go of the members as soon as the fight is lost when the target is a player (the status stays Combat for the hold, 10.1); a fight against an NPC (no status) lets go only when it is `combat.npcFightMinTime` (15 s) old, or a duel of two that lose sight of each other on the way in would turn into a search (`infighting_enemies_fight`).
- **Active searching (12.2, Phase K).** At each stop of a search (`SkillSearch`, `SkillChase` at the end of a run) the head goes through `pursuit.lookDirections` (3)
  directions, chosen by `NpcLookAround` from 12 traced directions: open for at least `lookMinOpen` (3 m), weighted by the unsearched probability of the search map along them,
  never a wall; the sweep lasts `searchLookPeriod`. While walking a search it glances to an open side every `glanceInterval` (2 to 4 s) for `glanceTime` (0.8 s) when that side is
  open for `glanceOpen` (4 m). The gait is `searchSpeed` (3.4 m/s). A claim is held for `claimDwell`.

## 13. Bodies and evidence

### 13.1 Bodies

Bodies are `ObservationTarget`s with a body record: state (dead / unconscious / drained), cause
(blade / gun / explosion / fire / drained / unknown), found-by. A found body does not trigger again.

Guard finds a body: Identify (suspiciousness 1) → shout "Body here!" (message) → TendBody: walk to it,
`crouch_idle` 2 s, read the cause → Search situation around the body (radius grows with how fresh the
kill is) and the area floor becomes Wary. A drained body for a lore-aware or rumoured faction:
VampireSign, request hunters.

Unconscious body: the guard wakes it (`crouch_idle` 3 s, the victim plays `standUp`). The woken NPC is
Alarmed, joins the search, and keeps what it saw before it went down (the apparent identity of its
attacker, if it saw one).

Moved and hidden bodies: a body only triggers when seen. Hidden spots (`HidingSpot` containers, dark
corners by light level) hide it. Seeing someone carry a body is a crime (Murder-level concern).

### 13.2 Civilians and bodies

Civilian sees a dead body: scream (message, concern BodyFound) → flee 10 m from it → Report to the
nearest guard it knows of. Unconscious body: no scream, Report. Drained body: as dead, +Unnatural fear.

### 13.3 Missing allies and changed objects

- Disappearing NPC (Blacklist): if NPC A had NPC B in earshot for 10 s and then hears and sees nothing
  of B for 5 s while staying in the area → Investigate B's last position ("Mike? You there?").
  Cooldown 60 s.
- A partner that leaves a chat task point (killed, taken, interrupted) → the chat stops and the other looks to where it stood, then waits for it or moves on (§25.12); whether it investigates is the missing-ally rule above, through its own Mind.
- Changed objects: a door or light whose state differs from what an NPC last saw on its routine path
  creates a Curious event with a 30 s lifetime; the first NPC to see it claims it.

---

## 14. Civilians, VIPs and bodyguards

### 14.1 Fixed fear rules

| Trigger | Fear |
|---|---|
| A stranger with a weapon drawn in view | +0.4 once, +0.1/s |
| A gun aimed at this civilian (player aim cone, < 10 m) | Scared at once: hands up, backs off |
| A gunshot within 25 m | +0.6 |
| Violence or a power seen | +1.0 (Panic) |
| A body seen | +0.8, and BodyFound |

Reactions: **Uneasy** (glance, step away, mutter), **Scared** (back away facing the threat, hands up if
aimed at), **Panic** (one scream, a 15 m shout; flee along the flee field, 14.1.2). **A civilian never crouches** (user,
25.22): where the field says there is no way out that does not pass the threat (Trapped) it stands still facing him,
out of his sight where it can be ("hiding"), and breaks out the way the ground leads when he sees it or comes near.
Same inputs always give the same reaction.

**14.1.1 Delayed reactions (Phase L).** A civilian does not react to a gunshot, a blast, a scream or a violence it
sees on the frame it happens. The reaction is scheduled (`NpcMind::React`) for `delayBase + delayPerMetre x distance
+ random spread` (data, `react` block of the role), and a startle comes first: it turns toward the place and
looks at it (`SkillAfraid`). Distance is the perceived distance (heard places are blurred). A room reacts as a wave
from the event outward. A delay of 0 applies at once (guards, test profiles).

What a civilian does with the event depends on the threat to it, from what it perceived:

| Event | Civilian | Reaction |
|---|---|---|
| gunshot | saw the shooter in the last `seenWindow` s, or the shot is within `nearGunfire` | Panic |
| gunshot | otherwise, within the alarm range | scared: `alarmSound` fear and a freeze (`freezeTime`, standing, looking at the sound; a civilian does not crouch) |
| blast | within `blastReach x blastMargin` | Panic |
| blast | farther, within `explosionRange` | scared: `alarmSound` fear and a freeze, no flight unless the fear builds |
| violence / a power seen | the civilian sees it | fear at once to the Panic level |
| others panicking, no danger known | sees panickers (tag "panicking", `panicMultiplier` lets it see them from far) | contagion: fear rises by `contagion` per panicker seen per s up to `contagionMax`, and it follows the heading of the crowd (`HerdDirection`) when it has no danger of its own |

A scream carries the danger records, so a civilian told by a scream joins the Panic situation by told
knowledge only. No civilian reads another's memory (4.1).

**14.1.2 The flee field: a safety map (Phase L, rewritten in 25.22).** One `FleeField` (`Entities/Npc/Spatial/FleeField.*`) per Panic
situation, over the engine nav grid, no exit or refuge entities, no tags (decision 4). It is a map of safety, not a list of targets;
the crowd behaves like a panicking crowd (the user asked for that): it runs away from the danger as far as it can, it does not stop at the
first cover, it does not run to the nearest guard, it does not crouch, and it runs on when the shooting goes on. Built from the freshest
position of the danger that any member knows (seen, or a shot heard), rebuilt when it moved more than `rebuildDistance`:
1. flood from the danger over the grid up to `maxRadius` (path distance D);
2. rays from the danger's eye (`BodyType::WorldOpaque`) to each cell: the cells it sees are exposed;
3. each cell has a seed value `S0 = -fleeWeight x min(D, farEnough) + exposedPenalty x exposed + nearPenalty x max(0, 1 - flat / nearRadius)`;
   "far enough" starts at `farStart` and grows by `farPerShot` for every gunshot of that danger a member hears (never shrinks);
4. relaxation (Dijkstra) `S(c) = min(S0(c), S(n) + step)`, where a step costs 1 per metre (x `exposedStep` when exposed, x `1 + congestion x load`
   in a narrow place), at most `0.9 x fleeWeight`, so a hidden cell is worth going to only if it is far enough, and an exposed one only if it leads
   on. Cells within `blockRadius` of the danger are not expanded: the way leads round him, not through him;
5. a civilian descends it (`FleeField::Step`: Flow while a lower neighbour is within two cells, Arrived at a local minimum, Trapped when that is
   less than `trappedBelow` metres of walking from the danger, Outside beyond the field).

**Hidden ways (25.22, follow-up 1).** The safety map says where to end up; the way there is a second field. *Safe ground* is every cell out of
the danger's sight and at least "far enough" of walking from it. A Dijkstra from all safe ground gives each cell the cost of its way there:
1 per metre hidden, `exposedRouteCost` per metre in the danger's sight (no clamp: a goal field has no false resting places), `nearRouteCost`
extra per metre within `nearRadius`, the same congestion, and nothing through `blockRadius`. Where that field reaches, a civilian descends it
(so it first gets out of sight by the short way and then moves on hidden); where it does not reach (no safe ground without passing the shooter)
it descends the safety map as before, and where that ends it is Trapped. A civilian standing hidden and far enough (`trappedBelow`) whose next
12 m of way would step into the danger's sight holds there (Arrived) instead of crossing the open. The sight rays go to head height (1.6 m
above the floor): a civilian never crouches, so a head over a low wall counts as seen.

**Where the danger is.** Of what the members took in at about the same moment (within 0.5 s of the newest record) the field goes by the surest:
a sighting, else the shot heard from nearest. A heard shot is placed off by up to a quarter of the distance, so taking just the newest record
moved the danger (and rebuilt the field, and turned the crowd) by the blur alone at every shot.

**Never back toward him.** One that has *got away* (it has rested in this flight, it started the flight more than `0.7 x farStart` from the
danger, or it is 10 m farther from it than where it started) does not take a way that heads back at the danger (within about 53 degrees of
straight at it) when the shooting goes on and the field changes: it stays where it is, facing him ("rest"), or breaks out when he sees it or
is near. In an open place the only hidden ground can be back on the shooter's side; a frightened person does not run back there.

Congestion: a cell with at most `chokeLinks` links (a door, a narrow passage) costs `1 + congestion x load`, where the load is the number of
civilians whose descent (traced `congestionLookAhead` cells) crosses it, smoothed by `loadKeep`; the field is re-solved with the load every
`resolveInterval` s, so a crowd spreads over the doors there are. The build and each solve are time-sliced (`raysPerFrame`, `cellsPerFrame`)
and double buffered. A spatial-hash separation push (`separationRadius`, `separationWeight`) keeps civilians off each other.

What a civilian does with it (`FleeSkill`, mode names in the debug text): *startle*: at the start of a flight, before the crowd's field is
solved, one the danger is not close to (beyond `nearRadius`) stands and turns to it for up to `panic.startleTime` (0.8 s) instead of dashing off
straight away and turning back when the field arrives; one that is close runs at once; *run* along the field, glancing back over the shoulder
(the head only) for `panic.glanceTime` (0.7 s) every `panic.glanceInterval` (3 to 6 s); *jog* (`pursuit.searchSpeed`) when out of the
danger's sight and past 0.75 x far; *rest*: stands where the field ends facing the danger; *hiding*: the same where it is Trapped; *break out*: when it sees the shooter, the shooter is within `nearRadius`, or it has
moved slower than `stuckSpeed` for `stuckTime`, it steers for `breakOutStep` metres of ground that leads away from him for `breakOutTime` s
(`PostQuery::GroundAway`) and then asks the field again. The Detour crowd (`CrowdAgent`) was not used: no NPC uses it, the mover steers
on the field directly (`BodyIntent.steer`), and it would be a second movement system.

### 14.2 Witnesses

A civilian who identified a crime, a culprit or a body becomes a **witness** (a HUD icon shows it).
It never moves toward the danger to report (Phase L). It runs to the nearest guard it knows of (seen in the last
2 min, or a guard post) when it is safe (the danger is `safeDistance` away and has not seen it for `safeSightTime`),
or when the guard is within `guardComes` of it, or when the guard is on its way anyway (within `routeReach` of
it and `routeAvoid` or more from the danger), and in every case only when the guard is not nearer to the danger than it is
(`SkillReport::SafeToReport`). **A witness whose nerve is broken (a civilian who panics, `morale.panics`) does not report at all** (user, 25.22):
the Flee skill owns it until fear has fallen (it falls 0.05 per s after `safeAfter` with no hostile in sight, about 16 s), and then the
report goes as above. **Fear does not fall while the attacker is still about** (25.22, follow-up 1): for a kind that panics, the decay
waits while `NpcDirector::SubjectActive` says the subject of its danger record is fought or hunted (it has a status), is the target of or a
fighter in a live Combat situation, or is a guard still in a status of the hunt. That reads the director directly, standing for what anybody
nearby would notice (the shots, the shouting, the running guards), like the area alert floor; it is a deliberate simplification. So a broken
civilian stays in its flight (resting or hiding far away) until the hunt is over, and then calms down in the usual time; its routine and the
calm/avoid settings are unchanged. The one exception to "no report while broken": a guard that comes within `guardComes` of a witness that
rests or hides, with no hostile in its sight, is told there, without the witness going anywhere (`SkillReport` `GuardCameToIt`).
The danger is `NpcMind::ReportDanger` (the hostile record, else the culprit of the news).
It reports (2 s), and the guard gets its records:
the place, the culprit's apparent identity, what happened. Silencing the witness on the way means
nothing is reported. Calm again (fear < 0.2 for 30 s): back to routine, avoiding the area.

Staff (servants, barmen) also Confront trespassers in staff areas mildly ("You can't be back here") and
report if ignored; guests only fear and report (Hitman).

### 14.3 VIP and bodyguards

Escort situation: bodyguards keep formation slots (1.5–3 m), each with an outward gaze sector (they
cover each other's backs). Threat: Evacuate to a designer `SafeRoom` along a route that avoids the
threat; the VIP follows. VIP missing (no sight for 10 s): Escort-search: the nearest bodyguard checks
the last position, then they fan out (Hitman). VIP dead: alarm + search; VIP unconscious: evacuate the
body to the safe room if possible, else guard it.

---

## 15. Factions, reputation, zones, crimes

*As built in Phase I: §25.11 (the numbers below are in `GameData/ai/factions.json`).*

### 15.1 Faction table (`GameData/ai/factions.json`)

- Relations: friend / neutral / hostile, asymmetric, defaults plus per-NPC overrides in the map,
  changeable at runtime by script events (saved by `NpcDirector`).
- Combat traits per faction (§17.2), lore awareness (ignorant / knows), voice set.
- Only hostile factions fight each other. NPC fire and blades never damage non-hostile NPCs; shooters
  hold fire when a non-hostile is in the line.

### 15.2 Reputation (per player)

Standing per faction, −100..100: ≤ −50 hostile, ≥ 50 friendly, else the faction's default for
strangers. Witnessed crimes attributed to the player's *own* identity change it (assault −30, murder
−60, feeding −80, trespass −5; helping a faction's member +10, data). Crimes done in a likeness or a
possessed body are attributed to that identity instead (§16.5).

### 15.3 Zones (`AreaZone` brush entity)

| Type | Strangers | With access (faction, role, identity list) |
|---|---|---|
| Public | fine | fine |
| Restricted | Trespass: Confront | fine unless acting out of character |
| Hostile | Threat: Combat | fine unless acting out of character |

Confront flow: "Hey! You can't be here." (meter shown) → 5 s to leave, the guard follows at 3 m →
second warning at 2 s left → leaving resolves it, staying or coming back within 30 s escalates to
Combat. An escort walks toward the zone exit, expecting the player to follow. Zones also define the
wariness and alarm areas.

### 15.4 Crimes

Trespass, Brandish, Assault, Murder, Feeding, PowerUse, BodyCarry, Theft (later). Each maps to a
concern and a reputation change; witnesses carry them in their records.

---

## 16. The vampire: powers, cover and lore

### 16.1 Identity

Every person has a true identity (who controls it) and an apparent identity (who it looks like):
the player normally (true = apparent = self), in a likeness (apparent = the victim), possessing a
host (the host's body: true = the player, apparent = the host).

Per-NPC identity setup in the map: `role`, `access` (zones), `acquaintances` (groups who know this
NPC: squad, household, colleagues), `possessable`, `likenessAllowed`, `inCharacter` overrides (may
this NPC draw a weapon, run, enter a zone...).

### 16.2 What an observer judges

1. Is this apparent identity compromised in my memory? → hostile (s = 1).
2. Do I know them (acquaintance)? → they notice odd behaviour twice as fast and greet them.
3. Are they allowed here (zone access for that identity)?
4. Are they acting in character?

### 16.3 Out-of-character signals (suspiciousness while seen)

Running while not alarmed 0.2; crouching 0.3; climbing or mantling 0.4; a weapon drawn without cause
0.5; somewhere their schedule doesn't put them (acquaintances only) 0.3; not answering a greeting
(acquaintances greet; walking past without stopping) 0.3; carrying a body: crime. Several add up
(capped at 0.8). At Identify an acquaintance asks first ("Bob? You alright?"); continuing → Compromised.

### 16.4 What blows a cover (for that observer, then for whoever it tells)

- Seeing the possession start (the host convulses, `stun` 0.5 s) or end (the player emerges).
- Seeing the likeness taken.
- Seeing the real person (awake or as a body) while knowing the copy is around (doppelgänger).
- A hunter's aura or a dog's smell within range.
- Seeing that identity commit a crime or use a power.
- Being told.

The cover then fails only for those who know. The HUD shows which NPCs see through you (§18.1).

### 16.5 Powers, one by one

| Power | Rule |
|---|---|
| Possession | Enter: a visible power use at the host. During: the host keeps its identity and access; others treat it normally unless it acts out of character. Its crimes are attributed to the host: witnesses treat that body as the intruder while possessed. Exit: the player emerges (visible); the host is Disoriented 4 s, then has "lost time": Wary, and reports it if left somewhere odd or hurt. Witnesses later *detain* the host (Confront → walked to an officer), they don't kill it |
| Likeness | Taken from an unconscious, unseen victim (Death of the Outsider). The victim's body is evidence (doppelgänger rule); moving it breaks the likeness (player-side rule). Ends when the player is identified as hostile |
| Feeding | From behind, unseen: quiet (4 m), full, leaves a drained body. In combat on a staggered enemy: fast, partial, loud (15 m), a power use for witnesses, +0.3 fear to allies who see it |
| Mesmerize | The target's Mind is off (stands, staring) up to 10 s or until hurt; afterwards it remembers nothing. Seeing a dazed person near the player: odd (0.4); lore-aware: power use |
| Mist form | Player visibility ×0.15, untouchable. The mist itself is a Curious stimulus for the ignorant; lore-aware and hunters identify it within 8 m; a flare cancels it |
| Teleport | Unseen in motion; the landing spot is perceived normally. Vanishing from an NPC's sight mid-fight is a "vanish" event (§12) |

### 16.6 Lore and rumours

| Level | Who | A witnessed power means |
|---|---|---|
| Ignorant | commoners, ordinary guards | Unnatural: fear, report; guards treat it as an assault and search |
| Rumoured | an area / faction after 2 unnatural reports reached a guard or officer | Vampire: alarm, request hunters; acquaintances greet-test each other (odd behaviour ×1.5) |
| Knows | hunters, church | Vampire: immediate Combat, counters used |

Rumours spread as told records (type Supernatural) and persist for the level.

Hunters: aura sense 6 m; flare (10 s of full light in 8 m: reveals mist, a teleport landing inside it is
seen at once); holy water (feeding or possessing them fails and staggers the player); crucifix ward (3 m:
no possession, feeding or mesmerize nearby). Dogs: smell (§5.3), barks are shouts to their handler, a
fast bite.

---

## 17. Combat

### 17.1 What makes loud play fun here

- Every archetype is strong against one style, weak against another, and has a visible tell.
- Enemies react to what the player does *now* (distance, weapon in hand, blocking, powers, hiding,
  standing on an unreachable spot), not to a build label.
- The player feels powerful: catching a gunman up close, staggering and feeding, breaking a squad's
  nerve. The fight stays threatening through numbers, roles and counters, not bullet sponges.
- Stealth tools work inside a fight (vanish, backstab, mist), and the squad has readable answers
  (back-covering, flares), so the mix is a skill, not an exploit.

### 17.2 Faction traits (Division 2)

| Trait | Low | High |
|---|---|---|
| Aggression | holds range, short bursts, relocates rarely | closes distance, circles, long bursts, rushes |
| Organisation | ignores allies, no callouts | ranks, callouts, radio, flank calls, back-covering pairs |
| Training | slow wind-ups, poor aim, no cover fire, no dodge | fast wind-ups, good aim, cover fire, flanks, dodges |
| Tech | blades, clubs, pistols | rifles, explosives, hunter gear |

Examples: Bandits (aggression high, organisation low, training low, tech low), City Watch (medium,
high, medium, medium), Hunters' Order (medium, high, high, high + holy gear), house guards (low, high,
medium, medium), ghouls (very high, none, none, none), rival vampires (high, medium, high, powers).

### 17.3 Archetypes

| Archetype | Wants | Strong against | Weak against | Tell |
|---|---|---|---|---|
| Watchman (sword + pistol, most common) | 4–10 m, swaps to sword under 4 m | mixed play | a focused build | weapon swap |
| Gunman (any firearm) | 8–20 m, posts by traits | blades at range | being caught (< 4 m: backs off, shoves, slow to re-aim), flanks, reloads | aim-up, reload bark |
| Swordsman / bruiser | 0–3 m | other blades (blocks, kicks) | guns, powers | guard stance, wind-ups |
| Thrower | 10–20 m, behind others | a player hiding or camping | rushes | lit fuse, bark, long wind-up |
| Hunter | 6–15 m | powers (aura, flare, holy water, ward) | blades and guns from ambush | flare, ward glow |
| Officer | behind the line | — (makes the squad better: radio, roles, morale) | being killed first | voice, gestures |
| Dog | 0–2 m | likeness, mist, darkness (smell) | guns, height | barking |
| Ghoul (supernatural) | 0 m, rushes | slow builds | blades, fire | screech |
| Rival vampire (supernatural) | any; teleports to flank posts, mist, lunge | everyone | hunters' gear works on them too | mist puff, sound |

Toughness (Cyberpunk-like): mooks die in 1–3 blade hits or 2–4 pistol shots; elites have armour plates
(shoot or break them off) and weak points tied to their gear (a thrower's satchel, a hunter's flare
pouch); heavies and supernatural enemies take real effort. Numbers are data per archetype and tier.

### 17.4 Roles and tokens (per player target)

MeleeAttack 1 (2 on hard), AccurateShot 2, Throw 1 per 12 s, Flank 1, Approach 1, Counter 1 (hunter),
AlarmRun 1. Every gunman that sees its target shoots; only AccurateShot holders aim to hit, the rest
fire near misses (they pressure, they suppress, they make noise).

### 17.5 Fairness

- Aim tell: the first shot after acquiring waits for the aim-up (`pistol_aim` held 0.5–0.9 s by
  training).
- Hit chance for token holders: base (training) × the player's movement (standing 1.0, walking 0.8,
  sprinting or sliding 0.45, mid-teleport 0) × visibility.
- Never accurate from off-screen: a shooter outside the player's view (±60°) misses on purpose; a melee
  attack never *starts* outside the player's view (±70°), the attacker steps into view first, or barks
  audibly.
- A damage-per-second cap per player (difficulty).
- No new attack starts against a player who is mid-finisher (combat feeding).

### 17.6 Back-covering and adapting (the answer to "instant from behind")

An instant takedown works on any NPC that does not see the player (meter below notice and the player
behind it). In Alarmed and Combat:

- NPCs within 6 m pair up; each pair member glances behind its partner's back every 2–4 s (head and
  spine turn, readable: the player times the moment).
- An NPC that sees its partner taken down is instantly in Combat with the player (no takedown on it).
- Adapting within one fight: the Combat situation counts the player's tricks (vanish + backstab,
  shooting from an unreachable spot, camping a choke, kiting with a blade). After the second use of
  the same trick: vanish + backstab → pairs tighten into back-to-back groups, hunters throw flares;
  unreachable → throwers flush, others fall back to cover the exits; camping → a flank plus a throw;
  kiting → gunmen stop chasing and hold posts. Each response is barked ("Back to back!", "He's on the
  roof again!") so the player learns why.

### 17.7 Ranged combat, moment to moment

- Acquire: aim-up tell, then bursts (length by traits), cooldowns between bursts.
- Posts: the Shoot selector (Cover for defensive factions, Exposed for aggressive ones). Reposition
  when exposed too long, flanked (the player's angle to the cover's normal > 70°), hit, or token lost;
  sprint between posts (weapon at the chest).
- Reload: weapon lowered, bark ("Reloading!"), a real window.
- **A crouch is held** (user, 25.22): a fighter that goes down behind low cover stays down for a time drawn from `fight.duckTime` (3 to 5 s,
  role data), not for the pause between two bursts. The hold starts when the burst is over and it stands at a post with low cover, it holds fire
  while down (the pause is extended to the end of the hold), and ends early only when the cover is lost, it leaves the post, it reloads, is hurt,
  dodges or gives ground. Every crouch is a hold: the out-of-sight crouch at a post is one too.
- Player closes in (< 4 m): gunmen back off (walk_b) and shove under 1.5 m (sword_kick); watchmen draw
  swords; organised squads call a swordsman ("He's on me!"). Catching a gunman pays off.
- Player hides in cover: holders watch, near-miss suppression 2–4 s, a flanker takes a route outside
  the combat vector (The Last of Us cost shape on the NavGrid), a thrower flushes after 4 s of camping.
- Player on an unreachable spot (no navmesh path): return fire from cover, cover the exits, flush with
  explosives, fall back if losses mount (Blacklist).
- Explosives: 1 s wind-up with a lit fuse and a bark, aimed at the player's cover or spot, never at
  point blank or near allies; molotov fire patches become hazards everyone avoids (path cost and
  AvoidHazard).

- **The blocked shot is the check (Phase K, decision 5).** There is no separate walk-up. The shooter reports `Blocked` after `fight.blockedAfter` of a post with no line; the
  first report asks for another post, a second one within `combat.checkBlockedWindow` (12 s) makes the shooter the **Checker** with `blockedCheck`. The situation sends it to a **post with a clear line**
  to the target's place (`PlanPost` for a checker: the post selector with `LineBlocked` from the post's gun height, a distance band `combat.checkBand` of 0.8 to 1.3 times the fight's range, no cover
  requirement), which takes it round the cover that stopped the gun (a flank), and it fights from there: the check ends when it stands at the post and `FightSkill::LineBlocked` is false (`Checked`),
  the post becomes its post. With no post it walks up on the place as before (until it has a line and, when it sees him, within `shoveDistance`). One checker at a time, the others fight on.
  A shooter that has been unable to hurt a target in view for `combat.checkStandoffAfter` (20 s) is made the checker the same way (`AssignStandoff`, `closeIn`: it goes to the same kind of post,
  stays close and keeps its job until the fight ends). Removed: `walkUpAfterPosts`, `walkingUp`, `walkUps`, `walkUpStartedAt`.

### 17.8 Melee, moment to moment (fixes §2.2)

Attack data (per attack, per archetype):

| Field | Meaning |
|---|---|
| clip | sword_attack_main (slash), sword_attack_break (heavy, breaks blocks), sword_kick (guard break, push) |
| windupScale | the clip plays at this speed (0.4–0.6) up to the commit marker: a slow, readable wind-up with the spine pulled back |
| commit | a `.skmm` event marker, ~0.18 s before the hit event: from here the NPC no longer turns (`lockRotation`) |
| active | hit event ± 0.08 s: capsule sweeps between the blade's previous and current positions each frame (weapon bone), not one ray |
| damage, poise damage | data |
| recovery | 0.6–0.9 s after the swing, open to punishment |
| parryable | yes for slash and heavy; the kick can't be parried, only dodged |

Rules:

- Turn taking: MeleeAttack tokens; at least 1.2 s between attack starts across the group; never two
  wind-ups in their commit phase at once.
- **In reach** (25.24): a blade within `melee.attackRange + 0.3` of the believed place is *in reach* (`SituationCombatHelpers.h`,
  the same share `MeleeSkill`'s AttackReach uses). The token goes to the blades in reach first, then to the ones the player is looking
  at, then to the nearest. A holder in reach keeps its token when the player does not face it - the "give the token to a blade he faces"
  rule is for holders out of reach, or for a faced blade that is in reach too. A blade in reach may start its swing out of the player's
  view when no token holder in reach is in it (`NpcOrder::attackUnseen`, set by `CombatSituation::AssignMelee`; or no order at all and the blade
  is in reach). Otherwise the view rule stays. The shooters are not changed: they go on shooting while the blades swing.
- Waiting attackers circle on a ring at 2.5–3.5 m (walk_l/r, sword_walk), one slot per NPC by angle.
  Re-slot only when the slot is blocked or the player moved more than 1.5 m (no jitter). Trained
  NPCs feint (step in, step back).
- Facing: during the wind-up the NPC turns toward the player at up to 180°/s; after commit it is
  locked; root motion carries the swing.
- Blocking is a visible stance (sword_block), not a dice roll: a swordsman blocks frontal attacks
  (±60°) while not winding up or recovering; training sets how often it chooses to stand guarded. A
  block breaks after 3 blocked hits or one heavy hit → falter.
- Parried → stagger (feedable). A turtling player gets kicked (after 1.5 s of blocking).
- Pain ladder (poise per archetype, regenerates after 2 s): flinch (short `stun`, never cancels a
  committed swing), falter (cancels the current action, 0.6 s), stagger (1.5–2 s, feedable),
  knockdown (ragdoll stun).

### 17.9 Dodging (trained factions)

When the player aims at one of them for 0.4 s within 15 m, or a lunge or power wind-up is visible, a
trained NPC may sidestep or slide (cooldown 4 s, never during its own commit). The dodge has its own
small tell (a crouch dip), so the player can bait it.

### 17.10 Morale: break, flee, surrender

At the break threshold (fear 0.85, §6.5): if a flee path exists, run (often to an `AlarmPoint` or the
reserves: the runner is a target worth catching); if cornered or the player is within 4 m aiming at
it, surrender (hands up, `scared`, weapon dropped). A surrendered NPC stays out of the fight; the player
can spare (walk away: it flees and reports later), knock out or feed. Hunters, fanatics and
supernatural enemies never break.

**The fighters are fearless by their role data** (the user turned the scared enemies off, 2026-12-12, 25.24): `morale.fearless` is
true in `bodyguard`, `dog`, `guard`, `officer`, `swordsman`, `thrower` and `watchman` (the hunter already had it), so `NpcMind::UpdateMorale`
keeps them Steady whatever their fear and no code changed for it. The morale code stays as it is for the panicking kinds (civilian,
servant, vip) and for any role that turns the flag back off.

Killing the officer: −0.25 to its squad's fear, and the situation
stops granting exclusive roles for 10 s (the squad fights as individuals).

### 17.11 Escalation

An alarm (bell `AlarmPoint`, an officer's radio, a runner reaching reserves) dispatches the area's
designer-placed `ReserveSquad`s and, for VampireSign concerns, hunters. Reserves are real, placed
NPCs: finite, and they arrive by walking (or running) from where they are. The alarm area becomes
Alarmed with a rough position (the alarm's report, ±10 m), not an exact one.

### 17.12 Supernatural enemies

They use the same senses, mind and skills, plus an ability set (data): teleport to a Flank post (mist
puff and sound as a tell), mist (untouchable 2 s), lunge (long-reach melee with a long wind-up).
Hunter gear works on them too.

---

## 18. Feedback

### 18.1 HUD (per local player)

- Over visible NPCs whose meter for this player is **rising**: a yellow "?" in the first half of the meter and a red "!"
  in the second, with the meter as a thin bar under it. A meter that holds or falls fades its marker out over
  `hud.fadeTime` (0.6 s, `perception.json`) so it does not flicker. A guard whose meter is full (red full, it has
  detected the player) or that is in combat shows nothing: only the guards still making up their minds are shown, not
  every guard that sees the player. Extra icons: searching for you, witness running to report, runner to an alarm,
  sees through your cover.
- Screen edge: arrows for off-screen NPCs within 30 m with a rising meter for you, under the same rules and in the
  same colours; a red flash for an incoming melee attack or a thrown explosive from off-screen.
- The markers are decided by `NpcAwarenessMarkers` (`UI/Player/UiNpcAwareness`), which keeps the last meter value and the
  time of the last rise per NPC; the HUD and the tests (`sense_hud_markers`) use the same class.

- **Status banner (Phase K).** A panel at the top of the HUD (`player_hud.xml`, `status`) shows the status of the hunt that is after this player: *Combat* (red) or
  *Hunted* with a bar that drains over the phase's time (Combat: full while he is fought or not yet lost, then draining over `combatHold` from `lostSince`; Hunting: `huntTime` from the last news). There is no Search banner.
  `NpcStatusBanner::Read(subject, now)` (`UiNpcAwareness`) gives the HUD and the AI tests the same answer; the labels are `PLAYER_HUD_STATUS_*` (en, ja, ua).

### 18.2 Barks

Three tiers (Blacklist): tier 1 specific (the first two uses per level), tier 2 generic, tier 3 very
generic. Arbitration: one bark per situation per 2 s, none overlapping within 10 m, the most important
wins. FMOD event names: `event:/Character/<Voice>/<bark>_t1|_t2|_t3`. Voices per profile (Guard1..n,
Officer, Hunter, Civilian male / female, Bandit).

| Bark | When | Tier 1 example |
|---|---|---|
| notice | meter crosses notice | "Hm? Something moved." |
| suspect | crosses yellow full | "Who's there? Show yourself." |
| identify_intruder | Identify, hostile | "Intruder!" |
| identify_vampire | lore-aware, power seen | "Bloodsucker! Here!" |
| unnatural | ignorant, power seen | "God's teeth, what was that?!" |
| investigate_start / _clear | Investigate | "I'll check it." / "Must've been rats." |
| heard_noise / heard_shot | sound concern | "Footsteps?" / "Shots! Over there!" |
| target_lost / vanished | lost LOS / vanish event | "Lost him!" / "He just— vanished!" |
| chase / give_up | chase, end of chase | "After him!" / "He's gone. Spread out." |
| search_start / search_end | Search | "Check every corner." / "Nothing. Stay sharp." |
| trespass_warn1 / warn2 / escort | Confront | "You can't be here." / "Last warning." / "Out. Now." |
| brandish | Brandish | "Put that away!" |
| body_dead / body_drained / body_unconscious | TendBody | "Man down!" / "He's... drained." / "Wake up, you oaf." |
| wake_up | woken NPC | "Someone hit me—" |
| missing_ally | §13.3 | "Mike? You there?" |
| flank / cover_me / reloading / grenade | combat roles | "Going round!" / "Cover me!" / "Reloading!" / "Fire in the hole!" |
| back_to_back / watch_backs / flare | §17.6 | "Back to back!" / "Watch your backs!" / "Light it up!" |
| roof_again / fall_back | adapting | "He's on the roof again!" / "Fall back!" |
| man_down / morale_break / surrender | morale | "We lost Tom!" / "I'm not dying here!" / "Mercy! Mercy!" |
| alarm_raise / reinforce | escalation | "Ring the bell!" / "We're here, where is he?" |
| greet / odd_ally / doppelganger / possession_seen | cover | "Evening, Bob." / "Bob? You alright?" / "Wait— Bob's over there!" / "His eyes— that's not Bob!" |
| civilian_scream / report / plead / cower | civilians | (scream) / "Guard! Someone's been killed!" / "Please, don't!" / (whimper) |

Today's 8 events map in: target_found → identify_intruder, arrest → trespass_warn1, arrest_final →
trespass_warn2, shots_fired → heard_shot, weapon_surrender → brandish, dead_body → body_dead,
heard_sound → heard_noise, target_lost → target_lost.

---

## 19. Data files

| File | Holds |
|---|---|
| `GameData/ai/perception.json` | vision zones, rates, thresholds, decay, motion and light factors, sound radii |
| `GameData/ai/situations.json` | message radii and delays (shout, report, radio), investigate roles, chase flood and search map tuning |
| `GameData/ai/factions.json` | factions, relations, traits, lore, voices, reputation rules |
| `GameData/ai/roles/<role>.json` | archetype profile: skills, tuning, weapons, poise, toughness, melee attack table, abilities |
| `GameData/ai/difficulty.json` | multipliers: perception, aggression (tokens, cadence, flank and throw frequency), lethality, chase length and search time |
| `GameData/ai/barks.json` | bark ids → tiers → FMOD events |

Per-NPC map properties: `profile`, `faction`, `squad`, `acquaintances`, `possessable`,
`likenessAllowed`, `voice`, `reserve` (belongs to a reserve squad), `target` (default task, as now),
`script` (behaviour tree asset for the Scripted skill). All JSON uses NLOHMANN structs, loaded in
`LoadAssets`.

---

Combat share keys in `situations.json`: `share.radius` 15, `combatAfter` 1, `interval` 0.5 (25.20).

Phase K keys in `situations.json`: `combat.knowWindow` 1.5, `unconfirmedTime` 5, `regainers` 1, `regainBand` [3, 12], `checkBand` [0.8, 1.3], `checkAfter` 1.5, `checkMoveDistance` 5, `checkLook` 1, `checkMaxTime` 20,
`checkBlockedWindow` 12, `checkStandoffAfter` 20, `liveTime` 20; `search.claimDwell` 2.4; the `status` block (`combatHold` 15,
`huntTime` 60, `huntBias` 1.5, `huntBiasRange` 20, `huntNoCloserThan` 8, `huntRadius` 30). Role files (`roles/*.json`), `pursuit`: `searchSpeed` 3.4, `searchLookPeriod` 2.4,
`lookDirections` 3, `lookMinOpen` 3, `lookRange` 15, `glanceInterval` [2, 4], `glanceOpen` 4, `glanceTime` 0.8 (`chaseLookYaw`, `searchLookYaw` and `walkUpAfterPosts` are gone).

Phase L keys. `roles/civilian.json`, `react`: `delayBase` 0.25, `delayPerMetre` 0.03, `delaySpread` 0.35, `seenWindow` 2, `nearGunfire` 8, `blastReach` 4, `blastMargin` 4, `explosionRange` 60,
`freezeTime` 1.5, `contagion` 0.13, `contagionMax` 0.97, `herdMemory` 2 (all 0 for a profile without a `react` block). `report`: `safeDistance` 12, `safeSightTime` 3, `guardComes` 6, `routeReach` 15, `routeAvoid` 6.
`perception.json`, `vision.panicMultiplier` 1.0 (sight range of a panicking NPC for others). `situations.json`, `panic`: `rebuildDistance` 6, `maxRadius` 70, `sightRadius` 45, `blockRadius` 3.5, `blockedCost` 400,
`nearRadius` 12, `nearCost` 3, `exposedCost` 4, `targetMin` 18, `targetMax` 45, `targetCount` 8, `refugeSpacing` 4, `refugeMin` 5, `refugePenalty` 150, `cornerCost` 300, `settleCost` 3, `chokeLinks` 5, `congestion` 1.2,
`congestionLookAhead` 8, `loadKeep` 0.5, `resolveInterval` 0.5, `raysPerFrame` 300, `cellsPerFrame` 2500, `separationRadius` 1.1, `separationWeight` 1, `stuckTime` 1.5, `stuckSpeed` 0.4 (`panic.spacing` is gone).

## 20. Save and load

- `NpcBase`: profile id, health, poise, fear, alert, memory records (times in game time), meters,
  current skill id + its state, body state (ragdoll / unconscious / stand-up), routine task state (`TaskState` and the id of the
  task point; the point saves nothing, the NPC takes it again on load, §25.12).
- `NpcDirector`: situations (members, roles, the search map's cells above 1%; chase floods are re-run),
  area floors, rumours, alarms, reputation per player, faction runtime overrides.
- Old saves don't load NPC state (decided).

---

## 21. Performance (60 NPCs) and co-op

| Part | Budget |
|---|---|
| Perception | each observer every 4th frame; range + cluster filter first; ≤ 2 rays per candidate; ~200 rays a frame |
| Mind + skills | full rate within 40 m of a player or when Alarmed / Combat; 5 Hz when Calm and far |
| Body | animation and hitboxes gated by visibility (as now) |
| Posts | ≤ 20 candidates, ≤ 160 rays a frame in total |
| Search map | ≤ 3000 cells per situation, ≤ 64 clearing rays a frame per situation |
| Chase flood | ≤ MS steps over 3 frames |

Tracy zones per layer. Co-op: subjects are entity ids; meters, tokens, roles, HUD, identity and
reputation are per player; nothing special-cases "the" player except the fairness rules, which apply
to every player.

**Measured baseline (2026-12-04, Phase L code, `-perf_crowd`, test3.bsp, 60% civilians, mean frame ms).** Headless: 120 NPCs 3.4 calm / 7.2 combat / 9.3 search; 250: 7.3 / 20.9 / 25.2; 500: 12.5 / 68 / 131. Rendered 500: 24 / 60 / 62. Cost is superlinear in NPC count and the frame is bound by the game update (the Mind's per-sighting work), not by render. Budgets above are not met at 500; the targets are unverified until the fixes are done.

**Render fixes (2026-12-04, `-perf_crowd 500` rendered, 1080p, MSAA 8, Tracy profile build, mean of the calm phase).** NPC detail shadows (stencil volumes) were ~90% of the GPU time, and `Renderer::DrawDetailShadows` grouped its casters in O(n²). Now a shadow budget in `GameData/render.json` (`detailShadows.maxDistance` 15 m, `maxCount` 28; engine defaults 0 = no limit, set in `GameStart::ApplyRenderSettings` into `Renderer::DetailShadowMaxDistance` / `DetailShadowMaxCount`) lets only the nearest meshes cast, whole meshes at a time, with a hysteresis (a mesh that cast last frame keeps casting up to +1 m and +4 ranks); the player's own meshes are exempt (`AlwaysCastDetailShadows`). The grouping is a sorted sweep with union-find (same groups as before). Default camera (~130 NPCs visible): GPU 25.1 -> 24.0 ms with the grouping fix alone, -> 11.8 ms with the budget; frame 25.1 -> 24.7 -> 18.9 ms. All 500 visible: GPU 41.5 -> 40.8 -> 8.5 ms; frame 52.4 -> 44.9 -> 21.1 ms; detail-shadow CPU 38.4 -> 17.2 -> 0.3 ms. The rest of the frame is the game update.

---

## 22. Situations walkthrough (expected behaviour)

1. **Crouch-walking behind a patrolling guard in a dim corridor.** Near zone ignores a quiet target;
   focus is ahead. If the guard glances back (Wary look-around), the meter fills slowly (0.6 × 0.6 ×
   light 0.6): the "?" appears, the player has seconds to step out of view.
2. **Spotted at 20 m in the open.** "?" fills over ~3 s; the guard turns its head first (readable),
   then walks toward the spot, "Who's there?". Break line of sight before "!" and it investigates.
3. **Fight, the player ducks round a corner (the save case).** Suppression at the last LOS spot,
   watchers face the corner's frontier, a checker comes after 6–10 s, then chase and search. Gaze always
   points at the frontier, never at a stale squad position.
4. **Silent kill next to two chatting guards.** The chat task point is a group: the partner hears the
   body fall (6 m) → "Hey, did you hear that?"; killed out of earshot → the disappearing-NPC rule
   after 5 s.
5. **A civilian sees a body.** Scream (others within 15 m: Uneasy / Panic by distance, each after its own
   delay, startle first), flee down the flee field, report to a guard once safe or when one comes (never toward
   the culprit; witness icon). Kill or mesmerize it on the way → nothing reported.
5a. **Shots in a crowded room.** Those who see the shooter panic after 0.3 to 1 s, in a wave; those far off
   or behind a wall freeze and look; the crowd leaves through the doors it can reach, spreading over several,
   hides out of the shooter's sight, and the ones who cannot get away cower.
6. **Likeness of a servant in the kitchen.** The cook (acquaintance) greets; walk past without stopping
   → "Bob? You alright?"; sprinting there → "Bob" is compromised for the cook, who shouts.
7. **A guard sees the player possess his partner.** "His eyes— that's not Bob!": the host is hostile for
   that guard and everyone he shouts to; others still accept "Bob".
8. **A blade build charges three gunmen.** Aim tells; while sprinting their hit chance is 0.45; the
   nearest backs off and shoves, a watchman draws its sword ("He's on me!"); a staggered gunman is fed
   upon, the others' fear jumps; one breaks and runs for the bell: catch him or face reserves.
9. **Sniping from an unreachable roof.** Return fire from cover, others cover the stairs, a thrower lands
   dynamite on the roof (lit fuse, bark); second time: "He's on the roof again!" and they fall back.
10. **Vanish and backstab twice.** First time works. Second time pairs turn back to back, a hunter fires a
    flare; the third attempt needs better timing (glance rhythm) or another tool.
11. **Co-op.** One player is fought in the courtyard, the other sneaks in the cellar: the cellar guard
    hears shots (Alarmed, searches toward the sound) but has no record of the second player, whose meter
    starts from 0.

---

12. **He breaks line of sight in a fight, then slips round a corner.** The guard that had him tracks him for 1.5 s, then holds the place; one fighter moves to see it, another walks up and
   finds it empty; after at most 5 s unconfirmed the fight has lost him, and the status stays Combat for the 15 s hold (the banner drains) while the guards chase and search from where he was lost, with looks round at every
   stop and side glances on the way; any sight or sound of him puts the fight back on. After the hold it is Hunting (the banner says Hunted): detection starts at half, the search spreads out over new ground, never walking
   again what it has looked at while other ground is left, drifting toward where he really is without ever putting anybody next to him (25.21); after 60 s without a sign it is Rest.

## 23. Debugging and tests

- Debug panel (look at an NPC, as now): alert, fear, meters per subject, memory records (age, source,
  certainty), concerns, skill wants, situation and role, BodyIntent, gaze, last messages in / out.
- World overlay: vision zones from the gaze, the gaze ray, last-known-position ghosts (developer view),
  search map heat, chase flood, post scores.
- Headless scenario tests `-npc_selftest` on `aitest` (run when asked; the user checks feel in game):
  detection times at set distances (±10%); a dead NPC never sends a message or holds a role; lost
  target → chase → search → give up, gaze on the frontier; body found → shout → search; witness reaches
  a guard → report, witness killed → no report; trespass warn → escort → combat; melee: only token
  holders attack, no attack starts off-screen, no turning after commit; save / load mid-search;
  possession seen → host compromised for the witness and those told only; two players keep separate
  meters.

### 23.1 As built: `-ai_test` (2026-11-23, compiled and run)

The harness lives in `Debug/AiTests/` (`AiTest.h` is the overview). It replaces the flag name `-npc_selftest` above.

- **Run:** `Debug/AiTests/run_ai_tests.ps1 [-Filter sense,chase,squad] [-Runs N]`, or by hand
  `StealthAction.exe -headless -no_map -ai_test <filter> -ai_runs N` with the working directory `source/Games/StealthAction`.
  Results: `SaveData/ai_tests/summary.log`, `result.json`, `trace_<scenario>.csv` (a row per NPC, four a second; the `yaw` column is
  where the head looks, the last column `mode` is the skill's debug text). The map's level scripts do not run in a test.
- **Pictures (debug tool):** `-ai_shots <seconds>` adds a top-down picture every that many simulated seconds to `SaveData/ai_shots/`
  (`-ai_shot_view oblique`, `-ai_shot_height <m>`, `-ai_shot_follow <npc name>`; see `Debug/AiTests/AiTestShots.h`). The camera frames
  all living NPCs; a red line shows where each one looks, a green one its velocity, a magenta point the puppet. NPC bodies do not show
  in these pictures yet (only the puppet's), so the lines are what to read.
- **How it works:** the engine got one hook (`EngineMain::FrameHook`, §24): the runner loads each scenario's map through the
  normal loader, then runs the scenario inline, stepping `GameUpdate` + `FinishFrame` with a fixed 1/30 s step (no
  rendering, so far faster than real time). The puppet is the real `Player`: it walks, runs and crouches along a
  navigation path (`NavigationSystem::FindSimplePath`) through the real character controller (the movement actions
  and the crouch the keys toggle), carries a real weapon (`Loadout`: `weapon_mpsd` is an illegal firearm, so
  `CombatTargetView::hasGun` and the `illegal_weapon` tag are real; `weapon_sword`; none), so the observation target,
  the footsteps and the combat AI's view of the target are the real ones. Only `TeleportTo`, `Park` and the gun's noise
  (`Shoot`: a gunshot sound and the violent-crime delay) are scripted. A move with no path, or with no progress for
  2 s, fails the scenario with a clear line. Scenarios read NPC state through `Probe` snapshots and fail through
  `Ctx::Check`.
- **Invariant, every step of every chase and squad scenario: no knowledge without perception.** While no NPC has seen
  the puppet or heard a sound it made for 1 s, the point where the squad believes the puppet is (last sighting while
  visible, the estimate while concealed or lost) must not move toward the puppet's true position by more than 0.3 m a
  step. The chase scenarios do not expect the fight to end at a fixed time: it has to end within the designed window
  after the last evidence of the puppet (`concealedMax` + `lostMaxTime` + search `timeout` + 5 s = 36 s); a puppet an
  NPC finds again says so in the log and the fight rightly goes on.
- **Built scenarios:** `sense_*` (on the new `npc`: the sight zones and their strength, sight by distance, posture and
  motion, and the whole path to identification, each held against `perception.json` and the Mind's formula within
  8 to 20%; footsteps and gunshots; the HUD value for both classes), `combat_*` (hide, leave the map and come back,
  fly straight up, run away, two guards hunting, doorway squad; they replaced the old `chase_*` and `squad_*`). Planned
  ones are in §25.
- **Baseline before the Phase A fixes (old harness, three runs):** `chase_escape_to_hidden_spot` and
  `chase_fly_straight_up` failed every run and `chase_run_away` one run in three. The causes, as verified: (1) the old
  guards saw with one 150 m cone (`observer->maxDistance`), so a player hovering 100 m up was fought for good; (2)
  `CombatCoordinator::TrackByEar` gave the squad the target's true position (+-1.5 m) whenever a member was within 8 m,
  or within 25 m while it moved faster than 3 m/s, with no sound and no wall in the way: a psychic read; (3) the guards
  followed the real position for 1.0 s after losing sight instead of the designed 0.4 s while engaged; (4) the old
  puppet moved by a teleport a frame along a straight line, so it stuck on walls in view of the guards, which made
  part of the escape failures test artifacts. Phase A fixed (1) by giving the old guards the vision profile of the
  new `npc` (`NpcVisionTuning::ApplyTo`), (2) by deleting `TrackByEar` (real footsteps, landings and shots already
  reach the squad as sounds), (3) with `belief.lostSightTrackTime`, and (4) with the navigation puppet. Result with
  the new harness, three runs of sense, chase and squad: all 45 pass.
- **What the chase results say:** a puppet that goes to ground is often found again: the squad's search walks into
  a line of sight on it from 20 to 30 m (the combat sight range is 40 m), and the fight then goes on for as long as it
  is seen. In the three runs the hidden-spot scenario ended its fight 30 s after the last sighting twice and went on
  once, and run-away went on all three times. That is reported as "found", not failed; whether the squad should find
  a crouched player at that range is a question of feel for the user.
- **Stealth and social tiers (M1 sign-off, M2 core):** `stealth_*` (routine post and patrol laps, the noise investigation
  against the profile timings, the alert cycle, save and load mid-investigation, W1, W2) and `social_*` (shout range and
  walls, dead and destroyed shouters, report and radio, investigate and search roles, lost target to chase to search to
  give up, the search gaze, the search leak invariant). Social scenarios run the runner's invariant on the `Npc` minds
  too: no Person record about the puppet may be newer than the last perception plus 0.3 s. Messages are queued through
  `TestMind().outbox` the way a mind queues them. A scenario that stops before its first step leaves the previous
  frame's render list pointing at removed NPCs and crashes the exe: the runner now writes `last_scenario.log` at once.
- **Writing scenarios:** do not teleport the puppet while NPCs still see it (one stale frame gives the squad the true
  position: not real play); walk it with `ctx.Travel(...)`. The guards only react to an armed, visible player (crime
  tags): the puppet carries the illegal gun by default and `Shoot()` makes it a violent criminal for 6 s. The player can
  run (hold dash), which makes footstep sounds. The harness must advance
  `EngineMain::frame` (observers update one in four frames) and must not set `SimulatingGameTicks` (`Player::Update`
  returns early).
- **Phase I tiers:** `factions` (24 scenarios: zones, the confront flow, crimes and standing, brandish, staff and guests, reserves,
  relations, who is an authority) and the civilians tier's additions (recognising a guard by sight, the witness icon and told crimes, a
  cornered civilian, calming down, safe rooms per zone, a body where it fell); see 25.11. The zones the scenarios need are spawned
  by the scenario (`World::SpawnZone`), like the alarm points and the safe rooms.
- **Limits:** the engine's random generators are not seedable, so runs are not bit-identical: checks use windows and
  `-ai_runs` repeats a scenario. Scenarios find their places on the navigation grid (`World::FindClearSpot`,
  `FindHiddenSpot`) instead of hard-coded coordinates, and say so in the log when the map has no such place.

---

## 24. Engine changes

1. **AiPerception** (`source/Engine/AiPerception`): vision profiles and gaze input, target sample
   points and visibility scale, strength results, light level from BSP light volumes, special senses
   (smell, aura, touch) hooks, `EmitSound` with loudness, type and wall-muffled propagation, debug draw.
   `visibleTargets` and the hearing API stay compatible for SlasherGame.
2. **NavGrid** (`source/Engine/Navigation`): sparse navmesh cell grid, neighbours, lookup, cache file.
3. **EngineMain::FrameHook** (`source/Engine/EngineMain.h`): a game can take over a frame's game update
   (`std::function<bool()>`, called once per main-loop frame before `GameUpdate`; returning true skips the engine's
   own update and finish for that frame, rendering still runs), with `RunGameStep()` and `RunFinishFrame()` to step
   the simulation. Only the automated tests (`-ai_test`, §23.1) use it; nothing runs without it.
4. **`SoundManager::Muted`** (`windows_main.hpp`, `linux_main.hpp`): `-headless` sets it, and `SoundManager::UpdateContext`
   sets the OpenAL listener gain to 0 and `UpdateFmod` mutes the FMOD master group, so automated runs are silent even after
   the settings load puts the volume back (muting by `GlobalVolume = 0` did not last).

### 24.1 M0 as built (2026-11-23, not yet compiled or run: the user builds)

- `Observer`: `useVisionProfile` + `VisionProfile` (zones, hysteresis, light), `extraSenses` (smell, aura:
  radius, optional wall block), `traceHead`, `ownTarget`; results in `sightResults` (`SightResult`: sense,
  zone, strength, distance, point), `touches` (from `AiPerceptionSystem::Touch`). The gaze is `forward`, the
  eye is `position`. With the flag off the old cone runs unchanged (SlasherGame, old NPCs).
- `ObservationTarget`: `chestPoint` / `headPoint`, `visibility`, `moving`, `sampleLight` -> `lightLevel`
  (sampled at 4 Hz on the main thread from the BSP light volumes).
- `AiPerceptionSystem::EmitSound(SoundEvent)` (walls muffle, `soundSettings` is the data, `isOnPlayerScreen`
  is the game's hook for the fairness rule), `DrawDebug()`; `HeardSound` gained `perceivedPosition`,
  `loudnessAtListener`, `apparentId`.
- `NavGrid` (`Navigation/NavGrid.h`): `Build()` after the navmesh (called from `Level.cpp`), cache
  `<map>.navgrid`, `FindCell`, `CellsInRadius`, `DrawDebug()`. Toggles: ImGui "navigation" window ->
  "draw nav grid", "draw perception" (StealthAction; the toggles also exist in ShooterGame's engine-side overlay).
- Not done on purpose: closed doors do not muffle sound (doors are `MainBody`, not world); dynamic
  navmesh obstacles are not in the grid; cell links across drops (one-way) wait for M2's needs.

4. **AiPerception, M2 core:** `AiPerceptionSystem::MuffledDistance(from, to)` (distance plus the wall penalty; `EmitSound`
   uses it, and the director uses it for shouts) and a public `Observer::ZoneAt(point)` (the vision zone a point is in,
   from the same `ClassifyZone` helper `UpdateVisibilityProfiled` uses; the search map clears cells with it).

5. **Phase E (game code the NPCs share with the player, not engine):** `ThrownProjectileBase` has a virtual `HazardRadius()` (0 by
   default; `DynamiteProjectile` returns its blast radius) and, while the fuse is lit, an `ObservationTarget` tagged `hazard`
   that follows it, so any NPC can see a lit stick. `NpcBase::KnocksDown(bone, damage)` is a pure virtual that `Npc` implements with the
   pain ladder. The test harness `Puppet` zeroes the controller velocity of a parked
   player each frame (a parked player used to sink).

6. **Phase I: none.** Zones, factions, crimes and reserves are game code; the hitbox fix of 25.11 is in `Npc::Start`, not in `SkeletalMesh`.

Animation playback speed per action clip already exists (`Animation::Update(timeScale)`); commit
markers are `.skmm` event data.

---

## 25. Rewrite plan

The new brain is built next to the old one under a new class (`Npc`) so the game stays playable; the
map class names (`npc_guard`, `npc_civilian`, ...) switched to the new class at M3 (§25.8). Each milestone is
complete for its scope (no placeholders). Nothing is copied to ShooterGame.

| M | Scope | Done when |
|---|---|---|
| **M0** engine | AiPerception upgrade, NavGrid, debug draw | SlasherGame builds and behaves as before; overlay shows zones and NavGrid on `aitest` |
| **M1** core | `Npc` with profile data, Mind (records, meters, alert, fear, concerns), Body (intent, gaze, locomotion, doors), skill framework, Routine (task points), Investigate, HUD meter + edge arrows, save/load, debug panel | A calm guard on `aitest` glances, investigates and returns with the §6.2 timings; the HUD matches its meter; save/load mid-investigation |
| **M2** social | Messages, `NpcDirector`, situations + roles, NavGrid posts, chase flood, search map, Search / Chase / TendBody skills, bodies (dead / unconscious / drained), missing ally, changed objects, area floors, alarms + `AlarmPoint`, barks (tiers, arbitration) | Body found → shout → search → give up; killing the shouter first keeps others calm; alarms reach only their area |
| **M3** combat + cutover | Combat situation, tokens, Shoot / Cover / Flank / Circle selectors, ranged and melee modules (§17.7–17.8), pain ladder, fairness rules, morale (flee, surrender), throwers, unreachable handling, back-covering and adapting, dodging, faction traits, difficulty; map classes switch to `Npc`; old NPC code leaves the build | The §22 combat cases (3, 8, 9, 10) play as written; no NPC faces a stale position; melee never homes after commit |
| **M4** civilians | Fear rules, Flee / Cower / Report / Surrender, witnesses, staff vs guests, VIP Escort / Evacuate / Escort-search, `SafeRoom` | §22 case 5; a VIP is evacuated and searched for |
| **M5** world | Faction table + reputation, `AreaZone` (confront, escort, hostile), crimes and attribution, hostile-faction infighting, reserves (`ReserveSquad`: built as the `reserve` key on an npc that names an alarm point) | Trespass flow; bandits and watch fight each other; an alarm brings reserves (25.11; the infighting in 25.13) |
| **M6** vampire | Identity and cover, acquaintances, out-of-character signals, compromise rules, possession / likeness / feeding / mesmerize / mist / vanish reactions, lore and rumours, hunters (aura, flare, holy water, ward), dogs (smell, scent trail), supernatural enemies | §22 cases 6, 7; rumours turn "unnatural" into "vampire" across an area |
| **M7** finish | Performance pass for 60 NPCs (Tracy), co-op checks, delete the old code | Frame budget held with 60 NPCs on a test map; the old NPC code is gone from StealthAction |

Player-side work the AI depends on (not in this plan): takedown / knockout, carrying bodies, feeding,
possession control of a host, likeness, mesmerize, mist form, aiming cone exposure for civilians. The AI
exposes the hooks (events and identity state) from M1 on.

### 25.3 M1 as built

Files: `Entities/Npc/Npc.h/.cpp` (`Npc : NpcBase`, map class `npc`, keys `profile` and `target`),
`Entities/Npc/Brain/` (`NpcData` tuning + profile loading, `NpcMemory`, `NpcMind`, `NpcBody`, `NpcSkill`
framework, `SkillRoutine`, `SkillInvestigate`, `NpcSounds`), `UI/Player/UiNpcAwareness` (HUD marker + edge
arrows, owned by `PlayerHud`). Data: `GameData/ai/perception.json` (vision, meter, alert, fear, `sounds`
table) and `GameData/ai/roles/<profile>.json` (`guard`, `civilian`). `entities.ent` has the `npc` point class.

How it runs: `NpcBase` gained virtual hooks (`UpdateBrain`, `ComputeFacingLock`, `UpdateWeaponPosture`,
`UpdateObservationTarget`, `KnocksDown`, `OnNearMiss`; all pure virtual since Phase F). `Npc` runs
Mind -> skill choice (Routine 10, Investigate 40 (Curious, only as investigator or backup); a hostile is the Fight skill of phase D and an Alarm the Search skills of M2; running skill +0.1
within its commit time) -> one `BodyIntent` -> `NpcBody`. Hits from other threads are queued under a mutex.
Routine drives task points through the `DoingTask` / `Task_TargetReached` bridge of `NpcBase` (reworked in §25.12).

Player side: `Player::UpdateAiPresence` fills the observation target (sample points, light, motion) and
emits footstep (running only, every 1.8 m) and landing sounds. `WeaponFirearm::NotifyNpcs` now emits a
`Gunshot` sound (walls muffle it, also for old NPCs).

Save / load: key `npcBrain` (profile, mind with record ages, current skill id and its state); restore does
not call Start again.

Deferred on purpose: `caution_idle` clip (Wary and Investigate use `pistol_hold`), bodies and other NPCs as
perception subjects (M2, next phase), area floors (M2, next phase), Fight (built in phase D, section 25.6), factions and zones (built in phase I, section 25.11), closed doors do not muffle sound.

Unverified in game (check first): head / spine gaze axes and signs (copied from the pistol aim code), HUD
screen y direction and `Camera::projection * Camera::view` order, arrow texture and "?" / "!" glyphs in the
HUD font, gunshot hearing of old NPCs behind walls.

### 25.4 M1 sign-off and M2 core as built

M1 signed off with the `stealth` tier. Fixes it needed: a heard sound of the curious kind now raises a Curious concern at
Notice (`meter.curiousSound`), before only Suspect did, so ordinary noises never started an investigation; and
`NpcBase::UpdateTask` no longer restores `DesiredTask` after a task point's update, which sent every patrol point
straight back to the first one (a patrol never advanced).

M2 core, files in `Entities/Npc/Director/` (`NpcDirector`, `NpcSituation`, `SituationSearch`), `Entities/Npc/Spatial/`
(`PostQuery`, `ChaseFlood`, `SearchMap`), `Brain/` (`NpcMessage`, `SkillChase`, `SkillSearch`), data
`GameData/ai/situations.json` and `roles/officer.json` (a guard with a radio, for the tests):
- **Director:** an Entity (`npc_director`, saved) made by the first NPC that starts. Its `LateUpdate` runs after all NPC
  updates on the main thread: collect outboxes (a dead or destroyed NPC sends nothing), deliver due messages (the sender
  must still act), step the situations, put `ended` notes in inboxes. NPC threads read situations lock free because
  nothing changes them during the async phase.
- **Messages:** shout (muffled distance <= 15 m, 0.4 s), report (straight <= 2.5 m, 2 s), radio (same faction within
  100 m, 1 s, profile with `radio: true` only). The receiver stores the record as Told with certainty x 0.8 and the
  original time; a "hostile" record raises an Alarm concern. A guard shouts when it crosses Identify (cooldown 6 s).
- **Situations** are identified by (kind, subject). Curious concerns map to Investigate (one investigator, one backup
  while somebody is Wary, the rest glance). Alarm concerns, and a Threat concern whose hostile is lost, map to Search:
  Chase (flood from the last record, chasers run to the heat centroid), Search (checker at
  the original spot, searchers claim map cells at least 5 m apart, up to two watchers at chokes). The search map starts at
  the freshest record, spreads at walk speed and is cleared by what members' eyes reach; it ends under 5 % or at 90 s.
- **Roles live in `SituationMember.order`; a situation holds planning data only.** Where the subject is comes from the
  members' memories (`Freshest`). No situation, flood or map is ever fed the puppet's true position.
- **Not done yet:** Leader use. (Civilians flee, cower and report since Phase H, §25.10.)

### 25.5 Phase C as built (rest of M2)

Bodies, missing allies and changed objects, area wariness, alarms, barks, report and radio senders. Tests: `social_body_*`,
`social_unconscious_*`, `social_missing_ally`, `social_door_changed`, `social_area_floors`, `social_alarm_*`,
`social_barks_arbitrated`, `social_report_to_squadmate`, `social_officer_radio`, `social_save_load_with_body`
(`Debug/AiTests/Scenarios/Bodies.cpp`). New data: `ai/barks.json`; new blocks in `perception.json` (bodies, objects, missing)
and `situations.json` (floors, alarm, bodySearch, reportCooldown); `guard`/`officer` get the skills `raise_alarm` and
`tend_body` and the keys `tend`, `alarmRunner`, `reports`.
- **Bodies (`Npc::GetBodyInfo`, `NpcBodyInfo.h`):** alive / unconscious / dead plus cause. A body is an observation target with
  the tags `body` and `body:<state>:<cause>`; light is sampled for it (4 Hz), a body in the dark is seen from
  `darkSeenDistance` only, a hidden body (`SetBodyHidden`) has no visibility. An unconscious NPC reuses the stunned ragdoll,
  takes part in nothing (`CanAct`) and wakes after `bodies.wakeTime` or when a guard shakes it. Falling makes a
  `BodyFall` sound with causer `fall:<id>` (it does not collide with the person's own record).
- **Finding a body** gives a Body record and a Body concern (alert Alarmed). A Body concern opens a Search situation that
  skips Chase: the checker is `TendBodySkill` (walk, crouch, tend for the data's time, then
  `RequestAreaEvent(BodyFound)` or `RequestWake`), the others search a map seeded round the body (radius by the body's age).
  A found body is not reported again by the same NPC; telling only counts records newer than what the NPC knows.
- **Missing ally / changed objects (§13.3):** `Mind::UpdateMissing`: same squad key, in earshot 10 s, silent 5 s, the place
  in view with a clear ray, no Body record of it: Curious, record "missing", cooldown 60 s. `WatchedObject` (on `Door`
  and `PickupBase`) puts a `state:<x>` tag on an observation target once the state has held `objects.settleTime`; a state
  different from the remembered one makes an Event record `changed:<id>` (30 s) and a Curious concern. A picked-up item is
  destroyed with its entity, so its "gone" state is seen only while the entity lives (open: the item is not kept as a ghost).
- **Area wariness (§6.4):** `NpcDirector::RaiseAreaEvent` / `FloorAt`. Noise leaves nothing, a body leaves Wary (raised when
  the tending is done, so killing the finder first keeps the area calm), a fight Wary (on identifying a hostile or damage), the
  alarm Alarmed for 180 s then Wary. The Mind never goes below `FloorAt(position)`.
- **Alarm (§17.11):** `AlarmPoint` entity (`alarm_point`, key `radius`). The Combat situation (25.6) picks the runner once
  (exclusive, sticky role `AlarmRunner`, chosen by straight distance to a bell within `maxRunDistance`); `RaiseAlarmSkill` runs
  there, rings for `ringTime`, then `RequestAlarm`. The director checks the bell and the runner's place, raises the alarm
  floor and delivers the identification as a Told record whose position is a deterministic hash offset (5 to 10 m, snapped
  to the grid, certainty 0.4) to everyone in the radius. A runner killed on the way rings nothing (tested with a lone guard; whether
  another guard takes over is not covered).
- **Barks (`ai/barks.json`, `NpcBarkTuning`):** minds queue barks, the director arbitrates once a frame: priority order, one
  per speaker (1.5 s), per situation (2 s) and near voices (10 m, 2 s) unless the bark outranks the voice that is in the
  way, at most 3 starts per second, tier by uses (2 and 6). A missing FMOD event plays nothing (the bank gets the lines later).
- **Senders:** a shout (and, with `radio`, a radio message) on identifying a hostile; `Report` to a squadmate within 2.5 m
  in sight (hostile and dead-body records, cooldown 20 s). Both stand still while a report is told since Phase H (§25.10).
- **Engine and shared code:** none changed. `NpcBase::UpdateObservationTarget` became a hook that `Npc` fills in;
  `NpcBase::Deserialize` no longer touches a controller that a dead NPC no longer has.
- **Known limits:** the door's sight point is one-sided (in front of the leaf); a looked-away NPC is not counted as "silent".

### 25.6 Phase D as built (ranged combat, first part of M3)

Files: `Brain/Skills/SkillFight` (the Fight skill), `Brain/Body/NpcGun` (magazine, reload window and bullet, shared with the old
`RangedFireControl`, which now holds an `NpcGun` and nothing else of its own), `Brain/Skills/NpcFightStats` (flags the situation reads
and counters the tests read), `Director/SituationCombat.cpp` (`CombatSituation`), `Spatial/ApproachMap` (moved from `Combat/`,
now built from `ApproachTuning`), `Spatial/PostQuery` (cover from the threat's eye, low cover, allies). Data: the `fight` block of
`roles/guard.json` and `officer.json`, the `combat` block of `situations.json`, `ai/factions.json` (aggression, organisation,
training, tech; the guard faction tag is `citizen`), `ai/difficulty.json` (aggression, lethality, extraShooters; `current` picks
one). Two-number values run from trait 0 to trait 1 (`NpcByTrait`). Tests: tier `combat` (`Scenarios/Combat.cpp`).
- **Who fights:** a Threat or Alarm concern about a hostile Person record opens a Combat situation for every member that has the
  fight skill and saw it within `combat.joinWindow` (or was told). Members join through their own senses or messages only. Search
  has no Contact phase any more: Combat is the engaged phase, Search the lost phase.
- **Roles (`SituationMember.order`):** Shooter (an AccurateShot token, `accurateShooters` + difficulty; given to a member that
  sees the target, preferably one the player is looking at, taken back after `tokenStealAfter` s of blindness), Flanker (a lane
  of the approach map outside the front lane, by the shortest real route; needs `flankMinMembers` and `flankOrganisation`),
  Approacher (pushes to a nearer post; `approachMinMembers`, `approachAggression`), AlarmRunner (given only when an AlarmPoint is
  within `maxRunDistance`; a fight with no bell in reach runs nowhere), Released (no job once the target is lost). Pairs
  (`order.partner`, organisation) look behind each other while the target is out of view.
- **Posts** are chosen by the situation (`PostQuery`: shoot / cover / flank selectors, cover from the threat's eye, time-sliced);
  the skill executes `order.destination`. A post is replanned when it is exposed too long, flanked beyond `flankedAngle`, hit, blind
  or its token is lost (`NpcProgress::Reposition`). Far posts are sprinted to with the gun at the chest.
- **Fight skill:** react, aim-up tell (`aimUp` by training, `peekAimUp` from cover), bursts (length and pause by aggression, the
  pause divided by `difficulty.aggression`), duck behind low cover between bursts, reload as a window (`gun.reloadTime`) with the
  `reloading` bark, back off under `backOffDistance`, shove (the melee module's kick) under `shoveDistance`, suppression (near misses at the
  last place seen while the fight keeps it), glances behind a partner.
- **Fairness (17.5), all in the skill:** a hit roll exists only for a token holder; chance = training x target motion x visibility x
  distance falloff x lethality; zero when the shooter is outside `offscreenAngle` of the player's view and on the first shot of a
  sighting; the damage a player takes per second is capped (`damagePerSecond` x lethality shared by the tokens). Misses land 0.8 to
  1.6 m off the aim point (they used to clip the player). NPC gunfire emits a `Gunshot` sound since phase E (§25.7).
- **Target hides:** members hold the fight while the target was in view `releaseAfter` s ago or less (ducking and reloading count
  only inside that window), then the ones with no job are Released and join the Search chase, whose holders are the Search
  watchers (`search.maxWatchers`); a Search opened while the fight is on the subject starts with the chase whatever the age of the
  record. After `liveTime` the fight is over for the situation. The target gone (flying up, leaving the map) is the same case: no
  record is refreshed and everything above runs out; coming back is a new detection.
- **Not in this phase:** melee module, pain ladder, morale and surrender, throwers, dodging, unreachable spots (all built in
  phase E, §25.7), supernatural enemies (M6), the map class cutover and deleting the old code (the phase after E).
- **Engine:** none changed.

### 25.7 Phase E as built (rest of M3: melee, pain, morale, throwers, dodging, unreachable targets)

Files: `Brain/Body/NpcMelee` (blows), `Brain/Body/NpcPain` (the ladder), `Brain/Body/NpcDodge`, `Brain/Skills/SkillMelee`, `Brain/Skills/SkillFlee` (flee and
surrender), `Brain/Skills/SkillAvoidHazard`; `Brain/Skills/SkillFight` gained the throw and the dodge; `Director/SituationCombat.cpp` gained
`UpdateReach`, `AssignMelee`, `AssignRing`, `AssignThrower` and officer tracking. Data: the roles `guard`, `officer`, `civilian` now
carry `melee`, `pain`, `morale`, `hazard`, `fight.dodge`, `fight.throwing`; new roles `watchman` (pistol, sword drawn under 4 m),
`swordsman` (blades only) and `thrower` (a guard with sticks of dynamite); `situations.json` `combat` (`meleeAttackers`, `attackGap`,
`officerDownTime`, `unreachableHeight`, `unreachableAfter`, `reachInterval`, `throwMaxTime`), `difficulty.json` (`extraAttackers`),
`barks.json` (`grenade`, `morale_break`, `surrender`). Tests: the `combat` tier, `Scenarios/Combat.cpp`.
- **Melee (17.8):** a swing is a timeline in wall time from the attack data (commit, hit, activeHalf, recovery), not from animation
  events (the animator only runs for a mesh that was rendered). The blade is an analytic swept sphere on an arc in front of the NPC.
  The clip plays at `windupScale` up to the commit and at full speed after; the body turns at `windupTurnRate` in the wind-up and not
  at all after the commit. Tokens: `meleeAttackers` + difficulty `extraAttackers` blades hold the MeleeAttacker role; the director
  gives `attackGo` to one of them when `attackGap` has passed since the last start and no blow is on its way. A holder the player no
  longer faces, and that is not mid-blow, gives its token to a blade he does face (no swing starts off-screen). The others wait on a
  ring 2.5 to 3.5 m out (one place each, kept until the target moves 1.5 m), guarding now and then, with a feint when trained.
  Heavy against a blocking player, kick against one who has blocked for `turtleTime`. A block is a stance: `OnPointDamage` stops a
  frontal blade while the guard is up; `blocksToBreak` blocked hits or one `heavyDamage` blow break it and the NPC falters; a parry
  staggers. The gunman's shove is the `kick` attack of its `melee` block (the old `CombatTuning.shove` numbers live there now).
- **Pain (17.8):** the `pain` block: `flinchDamage`, `falterDamage`, `staggerDamage`, `knockdownDamage` pick the step by the damage
  of one hit; `poise` is worn down by every hit and staggers at zero, and is whole again after `regenDelay` s without a hit. A flinch
  never cancels a committed blow; falter and worse cancel it. Knockdown is the ragdoll; it comes with a hit that lands on the body
  (a bullet, a blade), not with a blast (explosion damage tops out at stagger).
- **Morale (6.5, 17.10):** fear >= `breakAt` is Broken, <= `rallyAt` steady again, >= `shakenAt` Shaken (prefers cover, aims at
  `shakenAccuracy`). A broken NPC is in no situation. FleeSkill runs it to an unrung bell (and rings it) or to a place out of the
  hostile's sight and `fleeMinDistance` from it (PostQuery); SurrenderSkill (hands up, weapon holstered, `scared`) takes over when a
  hostile within `aimedDistance` has a gun on it, or there is nowhere to run while a hostile is about. With nobody about and
  nowhere to run it crouches where it is. Left alone for `spareAfter` s a surrendered NPC runs. Officer killed: +`officerKilled`
  fear and the exclusive roles are dropped for `officerDownTime` s; an officer within `officerRadius` calms; `outnumbered` adds per
  second when more hostiles than friends are in view. `fearless` exists as a flag only (hunters and the supernatural are M6).
- **Hazards and throwers:** a lit stick is seen like any target (tag `hazard`), remembered as a `Hazard` record with its blast radius
  and a lifetime of its fuse plus 1 s, and AvoidHazardSkill (want 92, above the fight) runs the NPC to a floor point outside
  `radius + hazard.margin`, not past the stick, preferably behind cover. It works the same for a stick the player threw and one an
  NPC threw (the NPC reads the projectile, not its owner). A thrower (`fight.throwing.enabled`, `stock` sticks) is sent by the combat
  situation when the target has been hidden for `campAfter` s, or is out of reach but in view; nobody of the squad may be within
  `blastRadius + allyMargin` of the believed place and the NPC must be between `minRange` and `maxRange` of it. It says `grenade`,
  winds up `windup` s facing the place and lets go a ballistic lob (the low arc, else the high one, rejected when the world is in
  the way) of the game's own `dynamiteProjectile`, with the NPC as owner and causer (the spawn is queued and done on the main
  thread in `Npc::LateUpdate`). One thrower at a time, `cooldown` s apart.
- **Dodging (17.9):** a gunman with training >= `minTraining` that the player has aimed at for `aimTime` s within `range` and
  `aimCone` degrees crouches for `tell` s and slides `distance` m sideways at `speed`; `cooldown` s apart. Swordsmen do not dodge.
- **Out of reach (17.7):** every `reachInterval` s the fight asks whether the nearest member has a path to the nav cell under the
  belief (`unreachableHeight`); not reachable for `unreachableAfter` s sets `Unreachable()`: no flank, approach or melee orders
  (running ones are dropped), shots go on while he is seen, a thrower may be sent, and the fight ends by the usual rules once he
  leaves (live time, then the search).
- **Gunfire:** an NPC shot emits a `Gunshot` sound with the shooter as causer (queued, emitted on the main thread; only the fight
  skill emits, so old NPCs stay silent). A guard that hears the gunfire of a friend (a causer it knows as an ally, not itself) gets a
  `fight:<id>` Person record at the place it heard and an Alarm concern, not a hostile record: it learns nothing of the target.
  The gunfire of an ally causes no fear. A guard already in Combat ignores it. Phase F: the hearer goes to help (the support skill,
  §25.8).
- **Tests** (all in `combat`, with the shared fairness checks and the knowledge watch): `combat_pain_ladder` (each step by its damage,
  a stagger lasts 1.80 s of the data's 1.80, poise staggers on the third falter-size hit and is back after a pause, every reaction
  within 0.03 s), `combat_swordsmen_attack` (one swing at a time, 1.97 s between starts, none starting off-screen, 0.0 degrees of
  turn after the commit, a flinch mid-blow does not cancel it, the blows land), `combat_watchman_draws` (sword out at 3.5 m, away
  again beyond 6 m), `combat_morale_breaks` (no break at 0.77, flee within 0.03 s of the break, out of sight or 14 m away, no shots,
  rally 6.3 s after he is gone), `combat_surrenders` (surrender 0.3 s after the break with his gun on it, no shots, runs 5.1 s after
  he leaves), `combat_blast_from_player` and `combat_blast_from_thrower` (everybody 1.8 to 2.0 m outside the 4 m blast when it goes,
  nobody hurt, the stick thrown 8.3 s after he hid), `combat_dodges` (none while he looks away, 8 in 30 s of aim at a 4 s cooldown,
  5.9 m/s), `combat_out_of_reach` (flagged 2.8 s after he rose, 140 shots, no flank or approach, nobody nearer than 11 m to the
  place under him, the fight ends 10 to 17 s after he leaves), `combat_ally_gunfire` (see §25.8), `combat_doorway_squad` (see §25.8).
- **Limits and findings:** (1) and (2), the search map's choke rule and the guard that heard an ally's fight and stayed near its post,
  are resolved in Phase F (§25.8). (3) The player's blocks and parries have no scenario (the puppet has no block verb); the
  melee stats count them (`blockedByTarget`, `parried`). (4) `combat_fly_up` failed in 2 of about 60 runs (the guards, wary at their
  posts, did not see the returning player for 20 s); in Phase F it passed in 75 further runs and the cause is still unknown (§25.8).
- **Engine:** none changed; game code shared with the player: §24 item 5.

### 25.1 Deleted in Phase F

Done (the list of what went is in §25.8): `Entities/Npc/Combat/*` (coordinator, tactics, cover finder / map / planner, belief, fire
control, `cover_point`), `Entities/Npc/Investigations/*`, `Ai/BehaviorTreeTasks/*`, `GameData/behaviourTrees/*`, the classes
`NpcGuardBase` / `NpcGuardMelee` / `NpcGuardHybrid` / `NpcBanditTest` / `NpcCivilianBase`, the types `Crime` / `TargetInfo` /
`CombatMoveOrder` / `NpcStance` / `NpcFacing` / `NpcWeaponPosture` / `NpcType`, and the legacy parts of `NpcBase`. `COMBAT_AI_DESIGN.md`
is marked superseded.

### 25.2 Kept

`CharacterController` use, `NpcAnimatorBase` family (fed by BodyIntent), ragdoll / stand-up, gore, weapon meshes, bullets, task
points (`TaskPoint` and subclasses) and `NpcSimulationManager` schedules, doors: all in `NpcBase` (the body) or next to it.
`Entities/Enemy/*` (older enemy classes) is out of scope.

### 25.8 Phase F as built (cutover and deletion, 2026-11-27)

- **Cutover.** `Npc` is the only NPC class. The map class names are aliases: the factory registers `Npc` under each of them
  (`MapClassRegistrator`, `Npc.cpp`), the entity keeps the name it was made as (so ids such as `$npc_guard_0` and old saves resolve
  to the same NPC), and the profile comes from the `profile` key, else from the class:

  | Map class | Profile |
  |---|---|
  | `npc`, `npc_guard` | `guard` |
  | `npc_guard_melee` | `swordsman` |
  | `npc_guard_hybrid` | `watchman` |
  | `npc_officer` | `officer` |
  | `npc_civilian` | `civilian` |

  `Npc` reads the keys the old maps used: `target` (start task point) and `squad`. An old save has no `npcBrain` block: the body
  (position, health, dead, task) loads as before, the Mind starts empty and the NPC is calm (nobody remembers a fight from before
  the update). `entities.ent`: the spawner default is `npc_guard`. Maps checked: of `GameData/maps`, `aitest.bsp` (8 `npc_guard_hybrid`),
  `l1_town` (2 `npc_guard`), `lvl1_proto` (1) and `test` (1) use these classes; the other maps use the older `Entities/Enemy/*` classes
  (`npc_human_axe`, `npc_zombie`, `npc_dog`), which are untouched. `aitest.bsp`, `lvl1_proto.bsp` and `test.bsp` were loaded headless:
  the NPCs spawn (the guard model is loaded) and no error in the log mentions an NPC; the only errors are the missing `_em` emissive
  textures and the weapon slots that were in the log before. `l1_town` has no compiled `.bsp`, so it was not loaded (the engine
  crashes when asked for a map file that does not exist: not related). `sense_map_classes` makes one of each class and checks the
  profile, the kept class name and a short run.
- **Deleted.** 81 files and 10 965 lines against HEAD in the game code and data (`Entities/Npc/Combat/*` 39 files,
  `Entities/Npc/Investigations/*` 19, `Ai/BehaviorTreeTasks/*` 11, `GameData/behaviourTrees/*`, `NpcGuardBase`, `NpcGuardMelee`,
  `NpcGuardHybrid`, `NpcBanditTest`, `NpcCivilianBase`, the scenario file `Chase.cpp`). `NpcBase.cpp` went from 3 854 to about
  1 170 lines and `NpcBase.h` is an abstract body: no behaviour tree, no investigations, no combat behaviour, no `Crime` /
  `TargetInfo` / `CombatMoveOrder` / `NpcStance` / `NpcFacing` / `NpcWeaponPosture` / `NpcType`, no `PerformShove` or
  `CombatTuning.shove`, no melee warnings, no root motion, no phrase delay. `NpcProfile::role` was unused and is gone, as are the
  unused animator state (`PainProgress`, `inPain`) and the warning `weapon_twinsword` gave the old melee guard. The Visual Studio
  project and filters were pruned (77 entries each), the CMake glob was rerun, and the old brain's debug panel went with its
  classes. Greps for every deleted symbol find nothing in code or data.
- **Scenarios.** The old `chase_*` and `squad_*` scenarios are gone. What they covered is `combat_escape` (to a hidden spot),
  `combat_fly_up` and `combat_leave_map`; new are `combat_run_away` (he runs over open ground, then hides: fight and search end within
  their times and everyone is back on its routine) and `combat_two_guards_hunt` (two guards: no flanker is given, `flankMinMembers` is 3,
  but the hunt goes on: one gets within 5.8 m of the hidden puppet and none stands still more than 1.7 s while the search is on,
  unless it holds a doorway). The old `noise_far_away` is dropped: the `sense` sound scenarios cover it.
- **Ally gunfire.** A guard that hears a friend's shots (a `fight:<id>` Person record, an Alarm concern) goes to help: the support
  skill (`Brain/Skills/SkillSupport.cpp`, priority 45, below the fight) runs at the chase speed to a post 4 to 9 m from the shooter's place
  (`PostQuery::FindOpenPost`, `support` in the profile), keeps its gun ready, looks at the place, and picks a new post when the fight
  record moves 3 m. It learns the friend's place and never the player's. It ends when the guard sees a hostile itself (the fight
  skill takes over) or when the gunfire has been quiet for `combat.releaseAfter` (3 s); the search of the place follows by its normal
  rules, and `Npc::SyncSituations` does not start it while the gunfire is still heard. `combat_ally_gunfire`: heard at 3.9 s and
  supporting at once; the hearer closed from 14.6 m to 8.7 to 10.0 m of the shooter; it saw the player at 4.7 to 5.7 s and fought from
  6.3 to 7.4 s, never before it had seen him, and it knew nothing of him before.
- **Chokes.** `SearchMap` marks a cell as a choke when, along some axis, it has links both ways and the straight run across it is at
  most `search.chokeWidth` (3) cells wide: a doorway or a narrow passage of one to three cells. `aitest` has 191 such cells of
  2 622 (before: 0). `combat_doorway_squad`: two holders (`search.maxWatchers`) are posted at chokes of the search map, looking at them,
  in every run; nobody else is frozen (0 of 6), six moved on, and the flanker goes round by a route outside the fight.
- **The search map ages (found on the way).** `SearchMap::Seed` takes the age of the news and spreads the first mass by what the target
  could have walked since (`search.spreadSpeed`). Without it, a target that went out of sight while the news was a few seconds old
  was searched for on the one cell where he had been seen; the guards saw that cell empty at once, the map held no mass and no
  watcher could be posted. The scenarios that hide the puppet show him to the guards on the way (a teleport from the middle of the
  fight to a place 16 m off is not something the guards can follow).
- **Harness.** `Abort` throws a stop that records FAIL with its reason, ends the scenario, settles two frames (nothing half-spawned
  is rendered) and goes on to the next run or exits. A crash makes `run_ai_tests.ps1` stop the game, move the dump to the temp
  folder and report it.
- **Results.** All 65 scenarios, three runs each (sense 24, stealth 21, social and bodies 72, combat 78 runs): 195 passed, 0 failed.
  Single failures seen on the way were scenario faults, fixed there: `combat_target_hides` counted guards firing at the place he was
  as idle; `combat_ally_gunfire` required a fight after a glimpse that never identified him; `combat_run_away` gave the guards 90 s
  to walk back from 100 m away; `sense_hearing_gunshot` read the alert in the frame of the first reaction.
- **Open.** `combat_fly_up` failed in 2 of about 60 runs before Phase F (the wary guards at their posts did not see the returning
  player for 20 s); since the cutover it passed in about 75 runs. The cause is not found; the guess (unproven) is that none of them
  had the puppet in its vision cone when he appeared, a matter of where the scenario places him. `l1_town` could not be loaded
  headless (no compiled map).
- **Engine:** none changed (§24).
- **What M4 needed (done in Phase H, §25.10).** The cutover made `npc_civilian` a `civilian` profile whose skills are `avoid_hazard`, `investigate` and `routine`
  only: it no longer runs to a guard or flees as the old class did, so M4 (§22 case 5) starts with the Flee, Cower, Report and
  Surrender skills, the fear rules, witnesses, staff and guests, the Panic situation and the VIP Escort, Evacuate and Escort-search
  roles with `SafeRoom` (§14, §10). The pieces they build on are in place: the Mind, the director, the post and route queries, and the
  scenario harness (a `social` or `bodies` tier file for each).

### 25.9 Phase G as built (two-stage detection meter and the HUD rule, 2026-11-27)

The user's decisions: one awareness meter per subject in two equal halves (yellow "I saw something", red "I saw the target");
red full takes a little longer than Identify did; losing the target puts the meter at exactly half and keeps it there during the
search; the HUD shows only the meters that are rising. Nothing else in the Mind changed: it is still one meter with stage
thresholds (§6.2), and every number is in `GameData/ai/perception.json`.

- **Numbers (`meter`, `hud`).** `fillRate` 0.6 → **0.48**, `notice` 0.35 → **0.3**, `suspect` 0.7 → **0.5** (now yellow full),
  `identify` 1.0 (red full); new `hud.fadeTime` **0.6** s. The modifiers (distance, zone, light, motion, crouch, state
  multipliers, sound fill, hold and decay) are untouched. Why 0.48: yellow full raises the alert to Wary (x1.5), so a calm
  guard's time to red full is 0.5/r + 0.5/(1.5 r) = 0.833/r with r = fill per second. The old meter needed 0.7/r0 + 0.3/(1.5 r0)
  = 1.5 s at r0 = 0.6 (strength 1, walking); 0.48 gives 1.74 s, **+16 %**. A guard that starts Wary or Alarmed (the multiplier is
  the same from the first second) takes +25 % (0.6 / 0.48). Yellow full comes at 1.04 s where Suspect came at 1.17 s, and the
  glance at 0.63 s where it was 0.58 s, so the reactions of the first half are as quick as they were.

  Measured (`sense_red_full_against_legacy_*`: seconds in sight, a still player in front of a calm guard, the old meter fed the
  same sightings):

  | Distance | Old Identify | New red full | Longer by |
  |---|---|---|---|
  | 10 m | 2.50 s | 2.93 s | 17 % |
  | 15 m | 3.27 s | 3.77 s | 15 % |
  | 20 m | 4.50 s | 5.13 s | 14 % (granularity of 1/30 s; the formula says 16 %) |

- **Yellow (`NpcMind::Evaluate`).** Notice (glance, bark) and yellow full (Curious concern, "suspect" bark, Wary, the Investigate
  situation) are as the old Notice and Suspect, at the new thresholds; red full is the old Identify (Threat concern, `hostile`
  record, call, area event). Sound alone is capped at yellow full (it was Identify − 0.05), so red is only for what the guard saw.
- **Losing the target.** `Npc::SyncSituations` tells the Mind (`NpcMind::SearchingFor`) which subjects it is in the Search for; a
  meter of a person at yellow full or above is flagged `searching` (saved). `DecayMeters`: a searching meter that is not seen for
  `alert.targetLostAfter` is set to exactly `meter.suspect` and held there while the Mind still has a concern about the subject; when the
  concern is gone (the search ended, `Resolve`, or the lead ran out) the flag is dropped and the usual hold and decay apply. A
  meter that is seen again rises from there, so the red half is all that is left, and falls back to yellow full when it is lost again
  while the search lasts. The head turns and the walk to where the target was partly seen are unchanged (they come from the same
  records and glances). Nothing is read from another NPC.
- **HUD.** `NpcAwarenessMarkers` (`UI/Player/UiNpcAwareness`) keeps the last value and the time of the last rise per NPC; its
  marker is fully shown on a frame in which the meter rose, then fades linearly over `hud.fadeTime`. No marker (and the track is
  dropped) at red full, for an NPC in Combat, or with no meter. Yellow `?` below `meter.suspect`, red `!` from it. The on-screen
  marker and the edge arrow use the same marker (alpha and colour).
- **Tests** (all in the `-ai_test` suite; the old meter's constants live in `LegacyMeter` of `Sense.cpp` for the comparison):
  `sense_red_full_against_legacy_10m/15m/20m`, `sense_yellow_full_investigates` (a Curious concern and an Investigate membership
  at yellow full, red not reached), `sense_hud_markers` (shown and coloured while rising, none at red full or in combat, faded
  within `fadeTime` when it holds), `stealth_lost_target_holds_yellow` (exactly 0.5 for the whole search, then the normal decay to
  nothing) and `stealth_lost_target_respot_red_half` (seen again during the search: the rise is the red half and takes time
  crouching). The tests that read levels of the meter (`sense_sight_distances`, `sense_sight_motion`: now 0.45, inside the yellow
  half where the alert stays as it was; `sense_sight_identify`: staged formula to red full; `stealth_w2_spotted_then_gone`: the
  player leaves at 0.6) were updated.
- **Results.** All 72 scenarios (8 of them new), three runs each: 216 passed, 0 failed.
- **Engine:** none for Phase G (the HUD and the Mind are game code). `-headless` now mutes through `SoundManager::Muted` (§24 item 4);
  the headless test runs build and pass with it.

### 25.10 Phase H as built (M4: civilians and VIP, 2026-11-27)

- **Fear rules (§14.1) are data.** `NpcFearRules` in each profile (`fear` block of `roles/*.json`; `perception.json` keeps only the
  shared `heavyDamage`, `safetyDecay`, `safeAfter`): alarm sound 0.6 within 25 m of the NPC (by where it was *heard*, which is blurred
  by distance), body 0.8, drained 1.0, weapon drawn +0.4 once and +0.1 a second while in view, a gun aimed from under 10 m floors fear at
  0.6, violence seen 1.0, a scream 1.5 x (1 - distance / 15 m). A guard has none of the stranger rules (all 0). `NpcMind::SenseStranger`
  writes a Person record "armed" for a stranger that frightens it, so there is a place to back away from (`Danger()` counts it only
  while seen within `safeAfter`). Civilian morale: uneasy 0.3, scared (Shaken) 0.55, panic 0.95.
- **Skills.** `afraid` (uneasy and scared civilians back away facing the danger, hands up when aimed at), `report` (run to the nearest
  known guard, both stand while it is told, a witness mid-panic runs to a guard only when it is nearer than the danger and not past it),
  `escort` (VIP and bodyguards by order role). `flee` gained the cower latch and uses `PostQuery::FleeSelector` and `GroundAway`
  (also used by `fight`); a spared NPC (surrender released) gets `reportDue` and reports later. Scream = one Shout message with
  `scream` set (listeners take distance-scaled fear); a bark that outranks the NPC's own last bark is heard (`ArbitrateBarks`),
  scream priority is 72.
- **Witness and Report.** A witness profile sets `reportDue` on identifying a hostile (violence seen) or a body; `Report` to an
  authority adds an `NpcListen` to the addressee so both stand for the report delay. What is told is the witness's own records
  (kind, place, original time, certainty x 0.8), never the culprit's live position; a dead witness sends nothing (delivery needs
  `CanAct`). Guards are known through `Ally` records (a new record kind) made by sight.
- **Situations.** `Panic` (one per danger: places shared with `PostQuery::NotClaimed`, spacing 3 m) and `Escort` (VIP plus bodyguards:
  Escort slots round the VIP, Lead and Rear in an evacuation, `Evacuee` for the VIP; evacuation to the nearest `SafeRoom` whose way
  avoids the threat). `SafeRoom` is a map point entity (`safe_room`, registered in `entities.ent`). A VIP missing 10 s
  (`missing.vipSilentTime`) is an Alarm concern, so the normal Search runs (checker, searchers); a dead VIP's body raises the Alarm
  area floor. Bodyguards look round at their VIP every `checkPeriod` (3 s) for `checkTime` (0.7 s), longer while a body is being made
  out: that is how they notice it gone or dead. A VIP is seen from afar (`noticeMultiplier` 1.0 in `vip.json`; everyone else 0.3).
- **Data.** New: `roles/bodyguard.json`, `roles/vip.json`; `civilian.json` rewritten; `authority` on the guard roles; `escort`,
  `panic` in `situations.json`; barks `uneasy`, `scared`, `scream`, `witness`.
- **Tests.** Tier `civilians` (19 scenarios, `Scenarios/Civilians.cpp`, knowledge watch on). Fear: `fear_gunshot`, `fear_weapon_drawn`,
  `fear_aimed`, `fear_violence_panic`, `fear_body`, `fear_body_drained`, `fear_body_unconscious`, `scream_by_distance`,
  `panic_shares_places`. Witness: `witness_reports`, `witness_runs_at_once`, `witness_killed_on_the_way` (§22.5: nothing reported),
  `witness_killed_while_talking`, `body_witness_reports`. VIP: `vip_escort_formation`, `vip_evacuated`,
  `vip_missing_searched`, `vip_dead_raises_alarm`. Harness notes: the puppet must be moved away at once and unarmed (`Room()`), bodies must be placed where a ground-level line from the eye is clear. (The "garbage pelvis point"
  noted here in Phase H was a real bug in the hitbox set-up, fixed in 25.11.)
- **Results.** All 91 scenarios, three runs each: 273 passed, 0 failed.
- **Engine:** none changed (§24).
- **Not done (since done in 25.11).** Cower has no scenario, the HUD witness icon and the "avoid the area" timer of §14.2, who counts as an
  authority per faction, staff against guests as witness rules, zone-dependent fear, and the guard recognised from 7.5 m only (the scenarios
  gave the civilian the earlier sighting as a memory): all built in Phase I. Still not done: carrying an unconscious VIP to the safe room; the
  uneasy "step away" needs `afraid.uneasyDistance` (6 m) above the distance the player stands at.

### 25.11 Phase I as built (M5: factions, zones, crimes, reserves, 2026-11-28)

- **Factions (§15.1) are data, authority is the faction's.** `factions.json` holds the traits, `authority`, `strangers` ("hostile" or
  "neutral": what a stranger is where no zone says), `relations` (friend / neutral / hostile, one way), and the shared `standing`
  (hostile at -50, friendly at 50, limit 100), `suspicion` (hostile 1.0, restricted 0.8, brandish 0.6: how fast a stranger of that kind
  fills the meter) and `crimes` (reputation change and a 30 s cooldown per culprit, faction and crime). Three factions: `citizen`
  (strangers neutral, friend of the watch), `watch` (authority, strangers hostile, friend of citizens, enemy of bandits), `bandit`.
  The guard roles (guard, officer, swordsman, thrower, watchman, bodyguard) are faction `watch`; `civilian`, `vip` and the new `servant`
  are `citizen`. The map key `faction` on an `npc` overrides the profile's; `NpcBase::GetFractionTag()` is the one accessor every
  skill reads. The profile's old `authority` and `defaultSuspicion` fields are gone. `NpcDirector::RelationOf` (static) is the table
  with the script changes on top (`SetRelation`, saved). Only hostile factions hurt each other with bullets (`MayHurt` in
  `Bullet.cpp`, near-miss suppression follows the rule). Ground with no zone is "where strangers are hostile" for the watch, so the
  old `aitest` (no zones) keeps its fight-on-sight behaviour; a level that has zones covers its ground with a public one.
- **Zones.** `area_zone` is a brush entity (`AreaZone : AreaBase`, `BodyType::Area3`, registered in `entities.ent`): `type` public /
  restricted / hostile, `allow` (crimes that are no crime here: "brandish assault ..."), `targetname`. `AreaZone::At(point)` asks the
  physics for the zone of a point (the most restrictive wins). A named zone is also the area of the events in it (`AreaFloor.zone`;
  `FloorAt` uses `Contains`), so a long hall is wary end to end and the ground beside it is not. The same act is different by zone:
  a drawn weapon frightens a civilian and is a matter for words for a guard in a public zone, and is nothing where `brandish` is
  allowed; a blow is a crime unless `assault` is allowed. Access lists (§15.3 third column) need identities: M6.
- **Stance (`NpcMind::Judge`, read from the Mind, nothing psychic).** A stranger in view is a hostile when its meter is past yellow,
  its standing is at or under the hostile line, it is seen being violent where that is a crime, the zone is hostile, a restricted zone
  is met while the NPC is Alarmed or worse, or strangers are hostile and there is no zone. A trespasser in a restricted zone (calm NPC)
  fills the meter at the restricted suspicion up to yellow and no further, with the offence "trespass"; a drawn illegal weapon where it
  is not allowed does the same with "brandish" (only for NPCs whose profile `confront` is on). Crossing yellow on an offence records the
  crime (`RecordCrime`: a `Crime` record and a `Crime` request to the director), and adds a `Confront` concern (new type between Curious
  and Body). A subject that was warned, then seen putting it right or out of sight for a moment, and is back within `returnWindow`
  (30 s) is a hostile at once.
- **Confront (`SkillConfront`).** Wanted (45) by the investigator of the Confront concern: react (0.4 s), walk to 6 m, warn (`confront_warn`),
  then 5 s (`leaveTime`) to leave: the guard stands 3 m from him on the exit side (`AreaZone::ExitPoint`), facing him, and says
  `confront_final` with 2 s left. He leaves or puts the weapon away: `confront_thanks` (priority 61, so that the spacing rule of the
  barks does not swallow it a second after the warning), the meter is forgiven (`NpcMind::Forgive`), the concern is settled. He stays:
  a guard `Escalate`s (hostile, Combat), staff mark `reportDue` and settle. The skill holds after the warning while the concern is the
  same person's or none, because the concern is about the offence the warning was to end. The HUD meter's red half carries the
  warning's progress (`ConfrontSkill::Progress`, merged into `hudMeters`), so the player sees the 5 s run out.
- **Staff and guests (§14.2).** A profile `staff` flag plus the `confront` block make staff (`roles/servant.json`: civilian with
  `confront.escalates` false and `fear.trespass` 0) speak first and report only when ignored. A guest (civilian, `fear.trespass` 0.35)
  is uneasy and has `reportDue` at once; it has nobody to speak to but a guard.
- **Crimes and reputation (§15.2, §15.4).** Reputation is per player and faction (`NpcDirector::Reputation`, `ChangeReputation`, saved).
  Seen: the witness's Mind records the crime and the director changes the standing with the witness's faction (cooldown per culprit,
  faction and crime). Told: the news a report carries includes the Crime records and the trespass / brandish Person records, so the
  receiver's faction learns of it when it is told, and a told offender gives a guard a Confront concern. Unseen: a murder nobody saw
  changes nothing, not even when the body is found. Murder and feeding come from `Npc::OnDamage` (`killerId`, only for a `Player`
  causer) through `NpcDirector::CommitCrime`: the witnesses are the NPCs whose Mind sees the culprit at that moment with a clear line to
  the place (`NpcWitnessed` in the inbox). A zone that allows the crime makes it none.
- **Reserves (§17.11).** The map key `reserve` on an `npc` names an `alarm_point`. The first ring of that bell puts its name on the Alarm
  message (`NpcMessage.bell`) and `Deliver` lets those NPCs hear it from anywhere; they then do what the existing Alarm does (alarmed,
  told where the intruder roughly is, Search, Combat). No new system: the call is finite because `bellsCalled` is saved, and a reserve
  that arrives after the first ring is not called again.
- **Calm timer and avoid area (§14.2).** Profile `calm` block: after its fear has been under `calmBelow` (0.2) for `calmTime` (30 s in
  `civilian.json`, 0 is off) the routine goes on; until then `AfraidSkill` (want 45, "calm down") stands and watches. For `avoidTime`
  (120 s) the routine does not take it within `avoidRadius` (12 m) of where the trouble was: it waits instead.
- **Safe rooms per zone (§14.3).** `safe_room` gained the key `zone`: a room with a zone is for the VIPs standing in that zone only. A
  VIP with no room that fits does not evacuate.
- **HUD witness icon (§14.2, §18.1).** `Npc::IsWitnessAbout(subject)` is true while the NPC `reportDue` has news about the subject, the
  running skill is `report` and the two are not yet talking (`NpcMind::NewsSubjects` says who the news is about). `UiNpcAwareness` draws
  a blue "!" over the witness (on screen only, no edge arrow; beside the awareness marker when both show). Nothing else shows it, and
  no marker shows at all unless something is building up.
- **6a. Recognising authority.** `vision.uniformMultiplier` (1.0, `perception.json`): a target of an authority faction is noticed from
  max(profile `noticeMultiplier`, this) of the sight range, separate from the generic multiplier (0.3 for a person, so a person is made
  out from 7.5 m and a uniform from the full range). It is the smallest change that lets a civilian know a guard 18 m away by sight, so
  `Stage()` of the civilian scenarios no longer injects an `Ally` record. Side effect: guards see their authority-faction squadmates from farther, so a squadmate that walks off in plain view is seen to
  the end of its walk, and "missing" (the place last sensed must be within the 12 m reach) does not apply to one that was last seen 20 m away:
  `social_missing_ally` keeps its checks and its geometry, with its squadmate in plain clothes (the map key `faction` = citizen, so it is made
  out from the short range as before), and its position check measures against where the squadmate really was last in view (2 m). Cost for M7: more authority-vs-observer rays per update.
- **6b. The garbage pelvis point: a real bug, fixed at the root.** `NpcBase::LoadAssets` creates the hitboxes before the mesh stands
  anywhere, so they sit at the origin until the first `UpdateHitboxes`; an NPC that is not on screen only gets that after its tick
  interval (0.15 s + distance / 200, up to 1.7 s). The first update moves them from the origin to the NPC at the speed of a teleport,
  and `SkeletalMesh::UpdateHitboxes` stores that as the hitbox's velocity, which `StartRagdoll` hands to the ragdoll. Measured before
  the fix: an NPC killed at 0 s had its pelvis (the sight point of a body) 12.5 m away, at 0.6 and 1.5 s the corpse was thrown 16.7 m,
  and only after about 3 s was it right. The harness workaround was the wrong reading of this ("a body made of a later NPC has no place
  to be seen at"). Fix: `Npc::Start` places the hitboxes once the mesh has its transform and again at once, which clears the velocity
  of the move. No engine change. New scenario `civilians_body_where_it_fell` (killed 0, 0.05, 0.2, 0.6 and 1.5 s after the spawn: the
  pelvis is within 0.5 m of where the NPC stood). The `Stage()` comment and the spawn order of the victim are gone.
- **Data.** New: `roles/servant.json`, barks `confront_warn` (60), `confront_final` (55), `confront_thanks` (61), `calm` and
  `fear.trespass` in `civilian.json`, `confront` in the six guard roles (and the skill in their lists), `strangers`, `relations`,
  `standing`, `suspicion`, `crimes` in `factions.json`. Entities: `area_zone`; keys `faction`, `reserve` (npc), `zone` (safe_room).
- **Tests.** Tier `factions` (24 scenarios, `Scenarios/Factions.cpp`, knowledge watch on, zones built per scenario with
  `World::SpawnZone`): trespass warn / escort / combat (final warning 3.0 s after the first, fight 5.03 s after it, the guard 2.3 m
  from him on the exit side, the meter rising through the red half), leave resolves, return escalates (fight 1.9 s after coming back,
  no second warning), return after the window warns again, hostile and public zones, standing makes hostile, murder seen (-60) and
  unseen, assault seen (-30) and allowed, crime cooldown, weapon fear (public against allowed), brandish confronted / stays armed /
  allowed, staff confront then report, guest fears and reports, zone alert floor, relations at run time (one way, saved), reserves
  called (arrive 14 s after the ring; a second ring does not call a late one; no ring, no call), authority is the faction's. Civilians
  tier additions: guard recognised at 17.7 m, witness icon and told crime (citizens -30 at once, the watch when told), witness
  silenced, cower cornered, calm timer and avoid area (calm 29.9 s, goes there at 135 s), safe room of the zone (and of another zone:
  none), body where it fell.
- **Cower scenario.** `FindCorner` scans the navigation grid with the very query the civilian uses (`PostQuery::FleeSelector` over
  `CellsAround`) for a place and a threat 4 to 8 m away in view where it finds no place to run to; the map has such places (a dead
  end the threat stands in front of), so no geometry is built. The civilian cowers, stays down while the danger stands there, and gets up
  after the danger has not been seen for the safe time (`fear.safeAfter`, 6 s) and then for the release time: a cornered civilian knows only where
  the danger was last seen, a few metres off, so "far away" alone would have kept it down for good (a freeze bug of Phase H, fixed in
  `FleeSkill`).
- **Results.** All 123 scenarios (the 91 of Phase H, 24 in the new `factions` tier, 8 more in `civilians`), three runs each: 369 passed, 0 failed,
  with the knowledge watch and the fairness checks on. Two things the new scenarios found in Phase H code were fixed: the hitbox set-up
  (6b) and a cornered civilian that never got up (`FleeSkill`).
- **Engine:** none changed (§24).
- **Not done (done in 25.13).** Hostile-faction infighting (bandits against the watch): the Mind, Fight and situations are player-only (`IsPlayer`),
  and nothing in M5's list asked for it; the hostile relation drives bullets, reports, the radio and ally logic only. Access lists on
  zones and acting out of character (identities, M6). The officer's radio call and a runner that reaches the reserves (only the bell
  calls them). A civilian that avoids an area waits where it stands rather than walking round.
- **M6 needs (all built in 25.13 except supernatural enemies).** Identity (cover, likeness, possession) for zone access and for attributing crimes to the identity that did them
  (`CommitCrime` and `RecordCrime` take the culprit's id: that is where the identity goes); powers as crime sources (`PowerUse`,
  `BodyCarry` have no tuning row yet); hunters and dogs as factions with their own `strangers`; NPC-vs-NPC combat if bandits are to fight
  the watch (the Combat situation needs a subject that is not the player).

---

### 25.12 Task points as built (2026-11-28)

The map task entities (TaskPoint, TaskWaypoint "nav_point", TaskSimpleAction "task_smoke", TaskPhasedAction "task_chair", TaskPairedAction "task_chat") are driven by the routine skill through NpcBase's task code. There is no second system; this section is the rule set.

**State.** The NPC owns a `TaskState` (stage, timers, `HidesWeapon`, `DoingJob`, `CanBeCanceled`, `AllowWeapon`; serialized with defaults so old saves load). The point is shared map state: an exclusive point holds an `EntityHandle occupant`, which is never saved. On load the NPC re-claims its point by id (`taskPointId`; old saves fall back to the name lookup) through `NpcRestored`. Stages: waiting, entering, loop, exiting, leaving, acting, reacting, `_waitingForTurn_`; an empty stage means interrupted.

**Release.** `UpdateTask` calls `StopTask` whenever the NPC cannot act (`CanAct()` false: dead, knocked out, possessed, mesmerized, disoriented), and `Destroy()` does the same. `StopTask` exits the point, stops the animation and resets the state. `Occupant()` also reads as free when the holder cannot act. An NPC that wakes re-enters the point from the start (the empty stage triggers `NpcEntered`).

**Interruption (GameData/ai/tasks.json).** The routine is only asked to yield through `NpcSkill::Yields`. Polite takeover: it sets `taskWrapUp`, the point runs its own exit (`NpcTryInterrupt`: the chair stands up, "leaving"), and the skill hands over when the task reports `CanBeCanceled`. Urgent takeover cuts at once: a skill in `urgentSkills`, a hit or near miss within `underFireWindow` s, or a `closeSkills` skill with its top concern within `closeDistance` m. A glance (head turn) is not a skill and never interrupts. All of these numbers are in tasks.json (`urgentSkills`, `closeSkills`, `closeDistance`, `underFireWindow`, `queueDistance`, `queueRadius`, `queueTimeout`, `partnerLookTime`).

**Paired chat.** Partner effects go through the shared point state, not NpcDirector: each half reads the partner point's occupant and stage (`PartnerNow`: none, away, present) and its last occupant (`PartnerLost`). Nothing is written to another NPC, so there is no cross-thread write and an interrupted pair resumes by itself (an away partner sends the other back to "waiting", keeping its timer). A lost partner leads to "reacting": look toward the partner point for `partnerLookTime`, then finish or move on. The wait for a partner that never comes ends by the point's own timeout.

**Waiting for a turn.** A second NPC at an exclusive point walks to `queueDistance` from it, faces it, and claims it when it is free. After `queueTimeout` s it moves on to the point's `target`. Two NPCs never hold one exclusive point.

**Weapons.** A Wary armed NPC (`alert >= Wary`) puts its weapon in its hand; a task with `HidesWeapon` is not started then (arrival is withheld), and a running one with `AllowWeapon` false is wrapped up.

**Chains.** A missing or self `target` logs one warning and ends the chain ("done"); a missing `partner` is the same for the pair. Patrol loops resume at the waypoint the NPC was heading for.

**Tests.** Tier `tasks` (Debug/AiTests/Scenarios/Tasks.cpp, 32 scenarios): release (chair death, despawn, possession; smoke knockout, mesmerized, despawn), interruption (glance keeps sitting, curious stands first, hit cuts, combat at close range cuts), chat (goes on, partner despawned, killed, interrupted and resumes, never comes, missing, dead beforehand), waiting (near and facing, timeout moves on, three NPCs one chair), save/load (chair at every stage, smoking, chatting, waiting, old save format), patrol (resume at the right point, three laps), chain ends (missing and self target), Wary does not smoke. All pass 3 of 3. Not covered by a scenario: a near miss alone cutting the task (an unseen shot makes no skill take over, so there is nothing to observe; the window is shared with the hit case in `Urgent`).

**Engine changes:** none. `NpcBody` `Arrived()` now also requires the path target to equal the destination (a stale arrival from the previous goal fired early).

### 25.13 Phase J as built (M6: identity, powers, hunters, dogs; infighting; the investigate walk, 2026-11-28)

- **Investigate walks to the point (§12).** A lead investigator of a yellow / Curious / Suspect lead walks to the point itself (`arriveRadius` 1.2 m),
  whether or not it can see the point from where it stands, and then sweeps its head toward the cells beyond the point that its eyes could not see when
  it set off (`SearchMap` seeded round the point, `ClearView` from the eye position it noticed with: the way the target could have gone round a corner).
  The backup keeps its post `backupExtraDistance` farther out; the Threat approach keeps `holdDistance`; the reaction time and the head turn are as before.
  `stealth_investigate_corner_peek` (partly seen from a corner, steps back: the guard goes to the corner and looks behind it) passes.
- **The stop-short arrivals had two causes, neither a bug of the walk.** (1) A sound is placed by ear: `AiPerceptionSystem` blurs a heard position by up to a
  quarter of the distance (5.4), so the guard walks to where it *believes* the noise was, up to about 2 m from the true place, and the scenarios measured against
  the true one (before the fix, from 8.5 m away: 1.5 to 2.1 m from the true place, always within 1.5 m of the believed one). The scenarios now measure against
  the concern's position (`NpcMind::ConcernPosition`). (2) The path follower's acceptance was the whole arrive radius, judged against the navigation point nearest
  the goal with positions one path query old, plus a 0.3 m slack in the skill, so a stop was anywhere from 0.9 to 1.5 m of the believed place. `InvestigateSkill`
  now asks the follower for 0.3 m only (a goal off the mesh still ends at the mesh's edge) and decides "close enough" itself, every frame, by the flat distance to
  the place (`arriveRadius`; 0.8 m for the backup's post). Measured after: it looks round from 1.1 to 1.2 m of the believed place in every run (noise,
  save/load mid-investigation) and 0.9 to 1.3 m of the place it saw him at (corner peek, lost target). The scenario tolerance is `arriveRadius + 0.15` (a frame
  of walking), it was `+ 0.5`.
- **Identity and cover (16.1-16.4).** Map keys `squad`, `acquaintances`, `access`, `possessable`, `likenessAllowed` and `character` (what is in character for it:
  weapon, run, crouch, climb). `NpcDirector` keeps who wears whose face (`ApparentOf`); `NpcMind::PersonaOf` says who a person in view looks like and `Judge`
  what that is worth: a face that may be where it stands is no stranger (zone access through `AreaZone::Admits`); the out-of-character signals of 16.3 add up to
  `identity.cap` (running counts while the NPC is not Alarmed, was Calm only: the question puts the NPC on edge and the second run must still count); an
  acquaintance notices twice as fast, greets from `greetRadius` (bark `greet`), asks at Identify (`greet_check`, `NpcMeter.asked`) and the face is blown when the
  answer is more of the same. A curious sound adds nothing to the awareness of somebody that is in view: sight decides about that one (a colleague's running steps
  were filling its meter and taking it Wary). Identity records (`NpcRecordKind::Identity`: "blown", "possessed", "worn") are news, so what one guard learns the
  ones it tells learn.
- **Crimes by identity (15.4).** `RecordCrime` and `CommitCrime` take the identity that did it. New rows in `factions.json`: `powerUse` (-60), `bodyCarry` (-30).
  A carried body is read from the observation tag `carrying_body`, which `Player::carryingBody` sets (the hook for the player's carry code, which does not exist
  yet): seen, it is a hostile at once and a crime unless the zone allows `bodyCarry`.
- **The player's powers (16.5, 16.6).** The verb is `NpcDirector::UsePower(power, user, where, victim)`: whoever is looking at the user and can see the place has
  seen it; it is a crime on the name of the face; a hunter's ward, holy water and the map's `possessable` / `likenessAllowed` make it fail (false: the player's side
  staggers him). Possession puts the host off (`Npc::BeginPossession`, `convulse`) and witnesses hold the host for the intruder; the release makes the host
  Disoriented (`disoriented` s, then lost time and Wary) and forgives it; mesmerize holds a host off up to `mesmerize` s or until hurt and wipes its memory. Ignorant
  witnesses are afraid and report; after `rumourAfter` reports the faction is Rumoured and acquaintances test each other (x1.5); hunters and the church know
  (`LoreOf`). The player has no vampire powers yet: the director verb is the whole hook, and the scenarios call it as the player's code will.
- **Hunters.** Faction `hunter`: strangers neutral, `knowsVampires`, `authority`. `roles/hunter.json`: `aura` 6 m (the face under any disguise, `SenseKind::Aura`),
  `ward` 3 m, `holyWater`, `morale.fearless`. **Dogs.** `roles/dog.json` on the existing `npc_dog` model and clips (there is no other dog art): `smell` 10 m
  (`ExtraSense` Smell: through disguises, stopped by walls), a fast bite (`melee.attacks.slash`, clip `attack`), the dog animator, barks through the dog's voice and,
  as shouts, to the guards at its side. Tracking is new: `NpcDirector` lays the player's path on the ground (`powers.scentStep` 0.5 s, `scentLife` 20 s: `LayScent`
  in `Step`, read with `ScentNear`), and `NpcMind::SenseScent` moves the record of a hostile that a dog has on its mind and does not see to the newest bit of
  trail within reach of its nose (source `Smelled`). The scent is the local player's only (`Player::Instance`) and is not saved.
- **NPC-vs-NPC combat (user decision): one combat, and the subject is any person.** The subject of the Combat situation, the Fight and Melee skills, the dodge and
  the Mind is an entity id; what was the player's is now a test on the subject: the shooters' tokens (`AssignTokens`), the off-screen miss rule (`HitChance`), the
  damage cap (`Shoot`), the melee view rule and the dodge (it reads a player's weapon) apply only when the subject is a `Player`. The Mind judges a person of a
  faction `RelationOf` says is hostile as a hostile (`Judge`, `PersonaOf`) and perceives it like the player (`SenseSubject`: sight, hearing, the two-stage meter; no
  read of its position, and the watchKnowledge check covers NPC subjects). `Bullet::MayHurt` lets a shot hurt a hostile faction. A hostile that is down is no more
  a hostile and no body to look into (`ConfirmDown` forgets it, resolves the concern and ends the alarm with `FinishSearch`), so a survivor goes back to its routine.
  Losers flee or surrender by morale as ever. The first duel showed a fault of the general code that holds for a player target too: a gun whose muzzle is behind a wall
  the eyes see over (a 0.9 m wall) shot that wall for ever. `FightSkill::Shoot` now fires nothing at a target with a wall between the muzzle and it (further than
  `suppressMaxBlock` short of the target) and asks the situation for another post after `fight.blockedAfter` (1.5 s); `PlanPost` does not pick again the post it was
  asked to replace; `NpcBase::MuzzlePosition` says where a bullet leaves. The duel scenarios pick open ground on one level (a clear lane at every height).
- **Tests.** Tier `powers` (17 scenarios), `infighting` (5), `factions` (+2: body carry). All 180 scenarios, three runs each: 540 passed, 0 failed.

| Scenario | Key metrics |
|---|---|
| `powers_acquaintance_asks_then_compromises` | the question (`greet_check`) 6.0 s after the first greeting, then the face is blown and it is a fight |
| `powers_dog_follows_the_trail` | the dog learns where he went from the trail (source `Smelled`) and bites him in his hiding place 5.5 to 5.8 s after he left |
| `infighting_enemies_fight` | combat 3.5 to 3.6 s after they are in view, each noticed the other through its meter first, first hit on an NPC 5.3 to 5.5 s, no shooters' token |
| `infighting_melee_enemies_fight` | one goes down at 107 s; the other is back on its routine skill, holds no record of the one it put down, and is out of combat |
| `infighting_friends_do_not`, `_neutrals_do_not`, `_unseen_enemies_are_not_known` | no fight in 30 s; enemies behind a wall know nothing of each other |
| `factions_crime_body_carry`, `_allowed_in_zone` | hostile within 3.1 s and the watch's standing -30; allowed: nothing for 8 s and standing 0 |
| `stealth_investigate_noise`, `stealth_save_load_mid_investigation` | looks round from 1.1 to 1.2 m of where it heard the noise (was 1.5 to 2.1 m of the true place) |

- **Data.** `powers.scentLife`, `scentStep` (perception.json); `fight.blockedAfter` in the seven shooter roles; `factions.json` rows `powerUse`, `bodyCarry`;
  `roles/hunter.json`, `roles/dog.json`.
- **Engine:** none changed (§24). Game: `Player::carryingBody` and the tag `carrying_body`.
- **Not done.** Supernatural enemies (17.12: teleport to a Flank post with a tell, mist, lunge) and the player's mist form; the hunters' flare and the crucifix ward;
  hunters sent by a rumour (the area becomes Alarmed, nobody is sent); the scent of a co-op player or of a body the player is in. A lone gunman whose target cowers
  behind a low wall it cannot shoot through stays where it is (a squad of four pushes and three flank, 17.7, a lone shooter does neither), so a gun duel on ground
  with low walls can stand off: the gun duel scenario checks the first hit, the blade duel the end.
- **M7 needs.** Performance for 60 NPCs: the authority-vs-observer rays (25.11), the aura and smell senses (an extra sense per hunter and dog), the muzzle ray per
  shot. Co-op: `LayScent` and the carry tag for every player, `UsePower` for a remote player, tokens per player target. Deletion of the old NPC code as listed in 25.8.

---

### 25.14 Phase K as built (losing sight, the status of the hunt, active searching, 2026-12-03)

Built from `NPC_AI_NEXT.md` 1 to 3 and its decisions (those sections are marked as moved).

- **Losing sight (4.1 rule 7, 12.1).** `NpcMind::TrackKnown` (know window), the roles `Regainer` and `Checker`, `NpcProgress::Blocked`, `CombatSituation::{AssignRegain, AssignCheck, AssignStandoff, StepChecker}`; `Lost()`
  is `!seen && !holding && (now - newsAt >= unconfirmedTime || emptyAt >= newsAt)`; the Combat situation releases its members as soon as it is lost for a player (corrected in 25.17). `SkillFight` lost its walk-up (the
  blocked shot is reported and the check handles it); `NpcFightStats` lost `walkingUp`, `walkUps`, `walkUpStartedAt`; the rule `FreeToWalkUp` and `blockedPosts` are gone.
- **The status (10.1).** `NpcDirector::{TargetStatus, StepStatuses, LinkStatuses, StatusFor, StatusOfSubject, Statuses, CombatSubjectsOf}`, saved and loaded with the level, with lines in the debug UI.
  `SearchSituation::{UpdateHunt, WidenSearch}` and the bounded bias in `ChooseClaim`. `NpcMind::PinCombat` is decision 8.
- **HUD (18.1).** `status` panel, `statusText`, `statusBar` in `player_hud.xml` / `.css`, `PlayerHudView::RefreshStatus`, `NpcStatusBanner::Read`. `SaveData/UIStudio/uidb.json` was not touched.
- **Active searching (12.1).** Header-only `NpcLookAround` (`Begin`, `Gaze`, `SideGlance`), used by `SkillSearch` and `SkillChase`.
- **Data** (19): see the list there.
- **Own decisions** (not in the NEXT decisions): the stand-off check (`checkStandoffAfter`, `closeIn`), `liveTime` 20, the know window only for NPCs with a `fight` or `melee` skill and not for a surrendered, spared or broken one,
  Hunting counts a sighting as news only at `identify`, the pin only for engaged members that are not out of the fight.
- **Scenarios added** (Combat tier unless noted): `combat_check_on_blocked_shot` (replaces `combat_walks_up_on_blocked_shot`), `combat_blocked_shots_send_the_checker`, `combat_know_window`, `combat_sound_reconfirms`,
  `combat_unconfirmed_place_is_checked`, `combat_status_timeline` (with the banner), `combat_hunt_cheat_is_bounded`, `combat_shared_combat_is_full_detection`, `combat_statuses_follow_contact`, and
  `social_search_looks_around` (Social tier). Scenario helper `Kit::HideTime()` (`knowWindow + 0.5`): a scenario that teleports the puppet out of sight and parks him far away waits that long first, as the
  guards follow him for the window. `CheckNpcKnowledge` allows `knowWindow` more slack.
- **Scenarios changed:** `combat_two_guards_hunt` (the window is `combatHold + 45` and "close" is `huntNoCloserThan + 4`, the bounded bias keeps searchers 8 m off), `combat_blast_from_thrower` (the landing is judged
  against where he was when the guard lost him, the know-window place), `sense_hud_markers` (in Combat the meter is held full by the pin, so the check is that the meter stays full and no marker shows), the scenarios that
  hid the puppet with a 0.4 s wait now use `Kit::HideTime()`.


- **Review fixes (2026-12-03).**
  1. *Situations belong to a status.* A Combat or Search situation of a player is keyed (kind, subject, `statusId`) (`NpcDirector::FindSituation`, `FindSituationOf`, `StatusIdForJoin`; the auto-create in `StepStatuses` is gone), saved with its
     `statusId`. `LinkStatuses` calls `MergeSituations`: per kind the one with the fresher record keeps the other's members (`NpcSituation::Absorb`; roles kept where the survivor has no holder, claims dropped;
     `CombatSituation::Absorb` keeps the older `openedAt` and the newer sight). NPC subjects are unchanged. Effect on scenarios: a pack of guards that each noticed him on their own is several statuses until a
     shout reaches them (15 m, 0.4 s delay).
  2. *The checker's post.* `PlanPost` for a checker (also the stand-off check) uses `checkBand` [0.8, 1.3] of the range, the criterion `!FightSkill::LineBlocked` from the post's muzzle height (`NpcBase::MuzzleHeight`) and
     no cover requirement; `StepChecker` only walks to the belief when there is no post; the check ends (`Checked`) when it stands at the post with a line. `FightSkill::LineBlocked` is public.
  3. *Natural blocked reports.* `combat_check_on_blocked_shot` has no injection: the player crouches where a low wall stops the gun and not the eyes, and the shooter's own two `Blocked` reports (`NpcFightStats::blockedReports`)
     make it the checker. The injection scenario `combat_blocked_shots_send_the_checker` stays.
  4. *Headless.* `InitImGui` sets `io.IniFilename = nullptr` when `g_Headless` (windows and linux mains).
- **Scenarios changed for the fixes:** `combat_statuses_follow_contact` (rewritten: two far groups, separate statuses and situations, no belief leak, no approach for 20 s, then a radio from an officer links them into one status and one
  situation per kind); `combat_check_on_blocked_shot` (above); `infighting_enemies_fight` (metrics only); `Surround(..., together)` puts the guards of `combat_token_holders`, `combat_alarm_with_bell`,
  `combat_swordsmen_attack`, `combat_doorway_squad` within earshot so a shout chains them, and `Watch` counts tokens, watchers and runners only while the pack is under one status; `combat_doorway_squad` measures from the start of the
  search (it now begins when the fight has lost him, not at a fixed time) with the puppet parked after the know window; `PlaceListeners` puts the listener beyond the bell's area 30 m (was 15 m) further out, since a guard
  told of the intruder fights and its shots carry (`social_alarm_reaches_area`).
- **Results.** Clean build; the full suite 570/570 over 3 runs; the named scenarios 3/3. The duel `infighting_enemies_fight` is still hit-rate limited, not stable: kill times 56 to 78 s in the passing run (run before: 74 to 125 s, passing
  about 50 to 60 %), the checker fires 90 to 130 shots and hits for about 0.5 hp per shot (10 % of the nominal 5): a shot at a crouched NPC aims at the capsule centre (`AimPointAt`), which lies on the leg hitboxes,
  and the leg zones carry a low damage multiplier. Not changed (balance); the fix would be an aim at a chest bone or a crouch lift in `AimPointAt`.

### 25.15 Phase L as built (civilian reaction, flee field, reporting, scale, 2026-12-03)

Built from `NPC_AI_NEXT.md` 4 (marked moved) and the decisions 4 and 7.

- **Aim fix (step 0).** `NpcBase::AimPointAt` aims at `ObservationTarget::SightPoint()` of a non-player target; every NPC publishes chest and head sample points (`Npc::UpdateObservationTarget`), from
  the `spine_02` and `neck_01` hitboxes, with a capsule fallback (headless hitboxes are stale and upright; the capsule-only version failed `infighting_enemies_fight` 0/10). Duel times (s, 120 s limit): 73.0,
  32.3, 93.1, 86.7, 65.5, 92.8, 91.1, 96.3, 95.7, 35.3 (10/10).
- **Reactions.** `NpcMind::{React, ResolveReactions, ApplyReaction, FearViolence, Startled, Frozen, HerdDirection, Panicking, ReportDanger}`, `NpcReactTuning` (`react` in the role), `SkillAfraid` (startle,
  freeze), the `Explosion` entity emits a sound (`NpcSoundType::Explosion`) at its start, `Npc::panicking` and the "panicking" tag, `vision.panicMultiplier`. Scream events are no longer a danger record.
- **Flee field.** `FleeField` (14.1.2), `PanicSituation::{Step, Field, LastStepMs}` writes `order.flee` per member, `SkillFlee::RunFromDanger` (Flow, Arrived hide, Cornered / stuck cower, run away while a threat is
  inside the field radius, follow the herd with none), `BodyIntent.steer` / `NpcBase::steerDirection` (move along a direction and open doors on it).
- **Reporting.** `SkillReport::SafeToReport`, `report.{safeDistance, safeSightTime, guardComes, routeReach, routeAvoid}`. A broken NPC within `2 x arriveRadius` of an authority reports (Talking 91).
- **Scenarios added** (Panic tier, `Scenarios/Panic.cpp`, each 3/3): `panic_reaction_wave`, `panic_far_gunfire_scares`, `panic_sees_shooter_flees`, `panic_blast_near_and_far`, `panic_contagion_follows_the_crowd`,
  `panic_indoor_flight`, `panic_crowd_spreads`, `panic_blocked_by_the_shooter_hides`, `panic_report_not_toward_the_danger`, `panic_report_once_safe`, `panic_crowd_budget` (120 civilians). The scenario helpers of
  `Civilians.cpp` moved to `ScenarioKit.h` (`Kit::Spawn`, `Room`, `Stage`, `Corner`, `ReactionTime`, ...).
- **Scenarios changed.** `civilians_fear_gunshot` and `civilians_fear_violence_panic` (wait the reaction time of the distance, not a fixed 0.6 s / 0.03 s); `civilians_scream_by_distance` (listeners face away so
  contagion does not confound; the gain is the one-frame jump); `civilians_panic_shares_places` (`panic.spacing` is gone: at least 0.5 m apart and 10 m from the danger); `civilians_witness_reports` (the puppet is parked, then
  0.5 s, then the record is read: the civilian still looks at him during its reaction delay); `civilians_cower_cornered` (`FindCorner` uses the field); `civilians_calm_timer_avoids_the_area` (measured from when fear first rose);
  `civilians_witness_runs_at_once` removed (its premise, a guard closer than the culprit, is replaced by the safe-report rule and `panic_report_not_toward_the_danger`, `panic_report_once_safe`).
- **Costs** (`panic_crowd_budget`, 120 civilians in the arena, headless, 3 runs): the Panic situation step 0.09 ms mean, 0.43 to 0.48 ms worst; the frame 0.95 ms idle and 5.0 to 5.3 ms while all panic (about 0.035 ms per
  civilian, mostly the bodies and animation, not the field); the first panic frame about 26 ms (the field is built over several frames, the 120 reactions start). Budgets asserted: situation 4 ms mean and 12 ms worst, frame
  8 ms over idle. At the end about 105 to 109 of 120 are far or hidden, none stuck for more than 1.5 s. AI level of detail was not started (decision of the brief).
- **Fixes found by the full suite.** (1) `NpcMind::Receive` skips a record about the NPC itself: a shout of an enemy told the one who heard it that it was the hostile, so it joined a Combat situation about itself and stood
  still ("to the last place") for about 90 s in `infighting_melee_enemies_fight`. (2) `NpcBase::InFight()` (Combat alert): an NPC in a fight poses its hitboxes every frame; off screen, and always in the headless tests,
  they were up to 1.5 s stale, so blows and shots tested against where the body was a second ago (the swordsmen's duel took 107 s to 120 s or more, now 21 s; the gun duel `infighting_enemies_fight` 30 to 43 s, was 32 to 96 s).
- **Not used.** The Detour crowd: `CrowdAgent` exists in the engine but no NPC uses it. The existing mover is kept.
- **Own decisions.** `safeDistance` 12 (a refuge about 14 m off must count); in an open arena there are no hidden targets within `sightRadius`, so the crowd takes the nearest refuge (cover behind a pillar); `nearGunfire` panic
  is by perceived distance (blurred, so unreliable, and `seenWindow` carries the rule); `chokeLinks` 5 (a cell next to a wall counts as narrow, so a wall-hugging path is a little dearer, which also spreads the crowd).
  `Explosion` emits its sound with an empty causer when it has no damage causer.

### 25.17 Status correction (decision 9, 2026-12-04)

The user had described one phase after combat; the separate Search phase (25.14) was not theirs. The status is now **Combat -> Hunting -> Rest**:

- **Dropped:** `TargetPhase::Search`, `status.searchTime`, `status.combatMinTime`, the "at least 15 s of fight" rule, `SearchSituation::Exhausted()` (nothing read it any more), the `PLAYER_HUD_STATUS_SEARCH`
  key (en, ja, ua), the `search` class of the banner and its css, `TargetStatus::combatSince`.
- **Combat** holds for the new `status.combatHold` (15 s) after the fight has lost him (`TargetStatus::lostSince`, set when `lost` becomes true, cleared when it goes false: a sight, or a sound or report that makes the
  place fresh). `CombatSituation::ReleaseOrHold` releases its members at once when lost (a player target; an NPC target, which has no status, still keeps its posts until the fight is `combat.npcFightMinTime` old), so the guards chase and search from the last known place in the hold (the existing behaviour, no new one); the pin
  (`PinCombat`) keeps the detection full while the phase is Combat. Then **Hunting** for `status.huntTime` (60 s from the last news): detection at half, the same search situation with the bounded hunt bias (the
  bias and the wide `WidenSearch` seeding only run in Hunting, `SearchSituation::UpdateHunt`), so the old Search and Hunting are one phase in which the search starts around the last known place and widens to
  `huntRadius`. Then Rest.
- **Banner:** Combat (timer 1 until lost, then draining over `combatHold`) and Hunted (draining over `huntTime`).
- **Saves:** the status keeps `phase` (0 Combat, anything else Hunting, so a save with the old Search phase loads as Hunting) and writes `lostAge` instead of `combatAge`.
- **Scenarios:** `combat_status_timeline` rewritten (Combat holds `combatHold` after lost, detection full in the hold, Hunting `huntTime` starting at the yellow half, Rest, banner phases and draining timer);
  new `combat_hold_resumes_on_sight` (a sight in the hold ends it: not lost, banner full); `combat_unconfirmed_place_is_checked` (the search starts once the fight has lost him, status still Combat), `combat_doorway_squad`
  (waits for the search situation, not the Search phase), `combat_two_guards_hunt` / `combat_hunt_cheat_is_bounded` (window `combatHold + 45`).

### 25.18 The flaky gun duel: a body through the floor (2026-12-04)

`infighting_enemies_fight` failed 6 runs in 60, always at the 120 s limit. Per-frame traces of both duellists (position, order, mode, belief) showed the same thing in every one: a duellist crouched at its post, then fell **straight
down through the floor** (x and z unchanged, y from 1.4 to -7, the world floor still at 0.5 over it, the next level 8 m below). Nobody had a line to anybody any more, the Combat situation released them (the fight had no sight
for `npcFightMinTime`), the faller stood on the lower level and the other in its crouch, both went back to their routine at about 60 s, and there were no shots after the first dozen. Phase N (release when lost) and the aim
point were not the cause; they only decided what the pair did once one of them was gone.

- **Cause.** A stance change rebuilds the character body (`CharacterController::Crouch` / `UnCrouch`), and in the frame after a crouch the new body is not grounded yet (`onGround` false, vy -0.8). `FightSkill` ducks between
  bursts (`stats.ducked`: `burstLeft <= 0 && now < burstPauseUntil`), so a duck can end a frame after it began, and `NpcBase::ApplyStance` stood the NPC up at once. The controller's air branch keeps a player's *camera* where it was
  (`deltaPos.y = (newHeight - oldHeight) * 0.5 + (oldCam - newCam)`: standing up in the air moves the body centre 0.3 m down), which puts the feet of the standing body 0.8 m under the floor: inside the world mesh, so it fell.
  Measured: `req=1 crouched=0 onGround=1 y=1.43` at 10.74 s, `req=0 crouched=1 onGround=0 y=1.00 vy=-0.83` at 10.77 s, then y 0.28, -0.1, -1.0 ... -7.1. It can hit any NPC that crouches and stands up within a frame or two (a duck
  between bursts, cover, a door); a gun duel is where that cadence is frequent enough to show.
- **Fix.** `NpcBase::ApplyStance` changes the stance only while the controller is on the ground (an NPC never jumps; the request waits a frame). The engine controller is unchanged: the camera rule is right for a player.
- **The second failure kind** (about 2 runs in 100, seen once the first was gone): both guards are dead 20 s after the first one went down. The dying one's last burst was in the air, a trade and not a stall (`health_of_a` 5 and
  `health_of_b` 0 when the first fell, both dead a second later; the dead keep `skill fight` and `alert combat`). The scenario now ends there with the metric `traded_kill` and checks the aftermath only when one of them is left.
- **Results.** The gun duel before: 6 of 60 at the limit. After the fix: first kill at 20 to 43 s, no run at the limit in 400 runs, 4 trades in 340 (the scenario passes them). `infighting_melee_enemies_fight` 40/40. The full suite 603/603 twice.

### 25.19 Facing and gaze: NPCs ran backwards and shot looking away (2026-12-04)

Reported: NPCs run backwards or sideways when they chase, and look away while they shoot.

- **Causes** (each found in the code, not guessed).
  - `FightSkill` set a point facing every frame, also while the NPC ran to a post, so the legs ran one way and the body pointed at the target.
  - The partner glance (§17.6) took the gaze on the frames a suppressing shot was due, so the head looked at the partner with the gun up.
  - A shot had no facing check: the gun fired while the body was still turning.
  - Facing was decided in about fifteen places (skills, `NpcBase`, the Body), each with its own rule, and `NpcBase` smoothed the result a second time with `Interp`, so the body lagged the order.
- **Design.** §9.2: the skill chooses `Movement` (default), `Entity` (only while seen) or `Position`; the Body carries the choice out at one rate-limited turn; the head is locked on the aim point while the gun is Aimed or a throw
  is due (in `NpcBody::ApplyGaze`, so no skill can break it); the gun and the thrown stick leave only with the body within `fight.fireFacingAngle` (20°) of the aim point. §4.1 rule 8.
- **No psychic read.** An `Entity` facing is an id. `Npc::UpdateBrain` looks it up in the NPC's own memory and uses the place there only when `NpcMind::Sees(id)` is true this frame; the Body gets a point and never touches the
  entity. A skill that asks for an entity it does not see gets `Movement`.
- **Deleted.** `NpcBase`: `lockAtTarget`, the `movingDirection` accumulation with its `Interp`, the Normalize block, `desiredLookVector` (member, init, serialize, deserialize) and `ComputeFacingLock` (now
  `ComputeFacing`, one call into the Body). `NpcBody`: `Start()`, `FacingLock`, `gazeBeyondHead`, `facingLocked`, `lockedLook`, `facingDirection`, the path/point/gaze facing enum. `Npc`: the `facing = Path` of the hurt branch. Each
  skill's own facing lines became one `FaceEntity` / `FacePosition` call or were dropped (Movement is the default).
- **Numbers in data** (`GameData/ai/roles/*.json`, defaults in `NpcData.h`): `body.turnRateRun` 240, `body.runPace` 3.0, `body.slideOutTime` 0.5, `fight.fireFacingAngle` 20, `fight.throwing.lobRadius` 0.1. No accuracy, damage,
  time limit or combat timeline value changed.
- **Harness checks** (`Debug/AiTests/AiTestRunner.cpp`, `Ctx::CheckNpcBodies`, run every step of every scenario).
  1. A running NPC (travelling, not committed to a blow or a slide, faster than `runPace` + 0.5 m/s) faces within 30° of its velocity: a failure is more than 30° off for over 0.6 s (a start from a standstill or a turn about takes
     time). With `FightSkill` forced to `Position` while running, 31 failures in the combat tier (the mutation check of the sustained form).
  2. No shot, suppressing shot or throw leaves with the body more than `fireFacingAngle` + 1° off the aim point (`worstShotFacing`). With the gate in `Shoot` disabled, "fired with its body 60 / 81 /
     109 / 118 degrees off the aim point" in 17 scenarios.
  3. While the gun is Aimed the head is within the tolerance of the aim point ("has the gun up and looks 9.3 m from where it aims"). With the lock in `ApplyGaze` disabled, 5 scenarios fail.
- **On the old code** (before the first change, the first form of check 1 being instantaneous): the three checks failed 84, 9 and 3 times, in 24 of 41 scenarios run.
- **What the tests then showed, and the fixes that were AI and not test.**
  - A run that could not turn first (a start, a reversal) is legitimate for a moment, hence the sustained check. A cap that held the pace to a walk until the body had turned was tried and removed: it slowed the squad's timeline
    (`combat_doorway_squad`, the search began 1.9 s late).
  - `civilians_vip_escort_formation`: a bodyguard that stands at its slot now faces its sector (`Position`, the head sweeps across it) and turns to where the VIP was for its look round (`civilians_vip_dead_raises_alarm` needs it to see a body behind it): the old rule turned
    the body when the head could not reach, which Movement does not.
  - `combat_offscreen` (at least 3 shots in 15 s): the first post of a shooter was behind a corner its gun does not clear (the eyes see over it), so it reported a blocked shot and walked a check. A post that never gave the gun a
    line is now replaced by one that has it when there is one (`CombatSituation::PlanPost`); a post that did shoot is replaced as before (`combat_check_on_blocked_shot` still needs its second blocked report).
  - `stealth_lost_target_respot_red_half` (1 run in 4 once the old second smoothing was gone): a searcher that began to walk turned its body away at once and its head, whose glance had run out, went with it, so the
    guard lost a player it was half way to identifying and had to start the awareness again. A person in sight whose awareness is going up and is not full yet keeps the head now (`NpcMind::MakingOut`, `Npc::UpdateBrain`
    refreshes the glance; the 2nd priority of the gaze, §9.2). 0 in 40 after.
  - `combat_blast_from_thrower` (1 run in 40): `SolveLob` checked the lob with a line, so a flat lob next to a wall corner passed and the stick bounced back to the thrower's feet. It checks with a sphere of `lobRadius` now.
- **Results.** Full suite 603/603 (201 scenarios x 3) twice in a row (a third pair had one `tasks_release_smoke_knockout` failure in 603; that scenario then passed 450 of 450 with its neighbours, and 960 of 960 in the whole tasks tier, so it is a rare race that is not in facing). Focused: `combat_offscreen` 12/12 (0/12 before the post fix), `combat_doorway_squad` 12/12, `combat_check_on_blocked_shot` 12/12, `combat_blast_from_thrower` 60/60, `civilians_vip_escort_formation` 12/12, `stealth_lost_target_respot_red_half` 40/40, combat tier x6 and civilians tier x6 clean. Not verified: how it looks in game (the turn feel, the walk-to-run start, the aim lock), that is for the user.
- **Where `Position` is still chosen, and why.** Everything else is `Movement`, or `Entity` while the entity is seen.
  1. `FightSkill` throw: a lob at a place (`FacePosition(believed)`, with `intent.throwing`).
  2. `FightSkill` suppress: a shot at a place the target is believed to be (`FacePosition(believed)`).
  3. `FightSkill` standing at a post with the target out of view (a post held, the look of a check): the place is the point.
  4. `SkillRoutine` task point with `HasToLookAtTarget`: the task's set facing.
  5. `SkillReport`: while it talks (the talk point) and while it waits to be heard by the guard it came to (the place); only standing.
  6. `SkillRaiseAlarm`: the bell, while it rings.
  7. `SkillTendBody`: the body, once it is there and tends it (the walk to it is Movement).
  8. `SkillAfraid`: startled or frozen at a place it heard, standing (the place is the point of the reaction).
  9. `SkillEscort`: a bodyguard standing at its slot faces its sector, and the place where its VIP was while it looks round for it.
  `Entity` while seen: `FightSkill` (target, kick), `NpcMelee`/`SkillMelee`, `NpcDodge`, `SkillConfront`, `SkillFlee` (surrender), `SkillAfraid` (back away, watch).

### 25.20 Group detection: one guard saw him, the others only walked around (2026-12-04)

**Bug (user).** "Detection logic isn't properly shared. When only 1 NPC notices me from a group, the group doesn't know about me. They walk around slightly, but are not engaged in combat."

**Cause.** The only thing the group got from the spotter was the shout (15 m, muffled, once per identification, 6 s cooldown). It gives the receivers a `Told` record at 0.8 certainty and an Alarm concern, so they end Alarmed, never in Combat. The status pin only fills the meter of a status member that is already Engaged; the Threat concern (and so the Combat alert) is created only by an NPC's own sight at identification. A guard that cannot see him joined the Combat situation only while its `lastSeen` was inside `joinWindow` (3 s), then was released to the search and walked around.

**Rule (user).** "Fix this issue by just giving NPCs share radius that requires LOS. They share target they are in combat with. It doesn't share detection progress, but if NPC is in combat for more than 1 second - NPCs in share radius enter combat by having full detection and all information about target that sender has."

- Sender: an NPC that can fight and has been in Combat with a target (Combat alert, full meter, hostile, Threat concern) for more than `share.combatAfter`, while its own record of the target is at most `combat.joinWindow` old. The clock (`NpcMeter::combatSince`) is runtime only. It repeats every `share.interval` (0.5 s) while the conditions hold.
- Receiver: within `share.radius` of the sender, clear eye-to-eye line (`Physics::LineTrace`, `WorldOpaque` only), friendly to the sender in both directions (`RelationOf`), able to fight (skill fight or melee, not Broken, not surrendered), not the target, not already in combat with him (checked before the trace). Civilians have no fight skill, so they keep their own panic and reporting; a hostile faction is not friendly.
- What arrives: the sender's records of the target (position, velocity, time, source, certainty) as a `Share` message the receiver processes itself (`ReceiveShare`): the record is remembered as is, the meter is raised to full, a Threat concern is added. The receiver joins the sender's status and situation like any linked message. `lastSight` is not set: sharing is not a psychic read of the target.
- Never shared: detection progress (a rising meter shares nothing), anything outside the radius or without a line.
- Chaining is natural: a receiver that stays in Combat for more than a second shares onward. No separate chain mechanism.
- Cost: no all-pairs check per frame. A sender queues at most one message per 0.5 s; the director delivers it on the main thread with one pass over the NPC list, squared distance first, then the cheap state checks, and the line trace last. Only the few NPCs in a fight are senders.

**Data.** `situations.json`: `"share": { "radius": 15.0, "combatAfter": 1.0, "interval": 0.5 }`, struct `NpcShareTuning` in `NpcData.h`.

**Overlap with existing mechanisms (recommendation).** The shout (7) does a different job: it tells everything within earshot, through walls, that something is wrong, and raises Alarm concerns. The share is what makes the group fight. They overlap on a spotter in the open: the shout makes the group Alarmed, and a second later the share turns them to Combat. Recommendation: keep both. Nothing was deleted. Whether the shout's Alarm should be dropped for receivers the share will reach is a design choice for the user.

**Consequences for old scenarios (the only two changed, both because the rule deliberately changes the behaviour, no check relaxed).** `combat_statuses_follow_contact` assumed an officer next to the gunmen radios; a guard pulled in by the share has no identification of its own, so it never radios. The officer is now placed beyond the share radius of both gunmen, so only the radio can link the statuses. `civilians_spared_reports_later` assumed a guard that sees the player is ignorant until told; the other guard now looks away, since one that sees him is in the fight and there is nothing to report.

**Tests (`combat_share_*` in `Debug/AiTests/Scenarios/Combat.cpp`).** (1) a group of four in the open, only the spotter facing the player: all in Combat after 1 s with a full meter and the spotter's record; (2) nothing changes before 1 s of combat; (3) a guard behind a wall and a guard outside the radius are not reached; (4) chain A to B to C; (5) a rising meter shares nothing; (6) a civilian and a hostile-faction NPC are not pulled in. Mutations (no line check, no radius check, no relation check) each failed the matching scenario. Results: the six scenarios pass in every run of the combat, social and stealth tiers; the full suite (207 scenarios, 3 runs each) passed 621/621 twice at the end.

### 25.21 Hunting search walked the same two metres (user, 2026-12-04)

**Bug (user).** "when hunding for player they seem to just walk over same spots. Most usually it's just 2m around point where they started search behavior. Search vehavior should be more complex. I don't really notice that magnetistic behavior. By looking at code I see that there already is some advanced behavior in code, but it doesn't look smart in game."

**Cause.** (1) The search map is a probability field that is reseeded uniformly at each widening and spreads again; nothing remembered what had been looked at, so a cleared cell was as likely as an unvisited one after every widen and the claim score (probability per walk, nearest first) kept picking cells near where the hunters stood, the start. (2) The lean toward him (`huntBias` 1.5, faded to nothing 28 m from him) could not bend a map that was centred on the last news and weighed by walk distance. (3) Claims were dropped and chosen again at every reseed, and the hunt kept its fight's claim spacing (5 m), so the squad bunched up on the same few cells.

**Rule (user, approved).** A per-hunt looked-at record; the map recentres toward him by a bounded step per widening; the claim score weighs the unlooked probability around the cell; a claim is kept until arrival or until its cell is seen; hunters keep apart.

- *Looked-at record* (`SearchSituation::looked`, NavGrid cell -> time last looked at): written by `ClearSeen` (the cells a searcher sees) and by a claim's dwell (the look-around at the stop). It survives `WidenSearch`; a reseed gives zero probability to looked cells (`SearchMap::SeedRadius` with the record); while Hunting `Spread` does not flow into looked cells. Only when no unlooked cell is in reach does a searcher take the looked cell that was looked at longest ago (nearest on ties within 1 s). New news about him (a record newer than the one the hunt began with, by more than 0.5 s) clears the record and recentres on the news. Saved with the situation (`looked` as grid + age pairs, `huntCenter`, `huntNewsAge`).
- *Drift*: at each widening while Hunting, the map centre moves from where the news put it toward his real position by at most `huntDrift` (20 m), never to within `huntNoCloserThan` (8 m) of him, snapped to a walkable cell of the map. The radius still grows with the age of the news, capped at `huntRadius`. His position never enters an `NpcMemory`, no head looks at him, no cell within `huntNoCloserThan` is claimed.
- *Claim score* (hunting): `lean * areaMass / (1 + walk / huntWalkScale)`, with `lean = 1 + huntBias * clamp(1 - away / huntBiasRange, 0, 1)` and `areaMass` the unlooked probability within the claim spacing (`SearchMap::AreaMasses`). `huntBias` is 4 (was 1.5), `huntWalkScale` 40 m (the fight's search uses 10), hunters keep `huntClaimSpacing` (10 m) apart. Claims are carried over a reseed by their NavGrid cell (the map renumbers its cells; carrying them by index was a bug the first draft had: a claim ended up 5 m from him) and are dropped only on arrival, when their cell is seen, or when it was looked at since they were made.
- *Look-around at every stop* already existed (`NpcLookAround::Begin` weights directions by the map's probability, so looked cells are excluded, and it runs at every standing stop). Verified, unchanged.
- Not done, by decision: pairs, hiding-spot/corner checks, a new Search phase.

**Data.** `situations.json` `status`: `huntBias` 4.0 (was 1.5), new `huntDrift` 20.0, `huntWalkScale` 40.0, `huntClaimSpacing` 10.0, `huntStuckTime` 2.5; the same keys in `NpcStatusTuning` (`NpcData.h`).

**Tests (`combat_hunt_*` in `Debug/AiTests/Scenarios/Combat.cpp`).** Eight guards in a corner of the arena (about 63 m from him) fight, lose him, and he hides (parked in the air above the middle for the sweep and fan scenarios, or teleported to the far hiding place for the drift one); 45 to 55 s of Hunting are watched.
- `combat_hunt_sweeps_new_ground`: claims sent to already looked ground while 20 or more other uncrowded unlooked cells held probability < 15% (with fewer, a few scattered cells are what is left of a swept map; one run of ten went to 20% on the looser reading, where any single cell counted); the looked-cell count grows after each sweep while 20 or more cells are left; nobody spends more than 10 s within 4 m of the lost point after the first 10 s.
- `combat_hunt_drifts_toward_player`: the mean searcher distance falls by at least 8 m (compared only when the hunt lasts 25 s or more: a guard that happens upon him earlier ends it before the squad has walked the distance); the map centre moves toward him (checked when the hunt lasts 12 s or more; a guard that happens upon him in the first seconds ends it before any progress shows, about one run in twenty), at most `huntDrift` plus a cell or two per move, never away, never within `huntNoCloserThan` (less 2 m for where it lands); no claim nearer than `huntNoCloserThan`; no NPC memory record of him newer than the last sight or sound (plus hide time).
- `combat_hunt_fans_out`: claims always at least `huntClaimSpacing` apart after 3 s; at most one claim dropped before arrival on unlooked ground.

**Numbers (10 runs each, simulated).** Baseline (all four parts off, `huntBias` 1.5) against the fix:

| measure | baseline | fix |
|---|---|---|
| sweeps: claims on looked ground while other ground was left | 42 to 71% (mean 51%) | 1 to 10% (mean 5%) |
| sweeps: scenario | 0 of 10 pass | 10 of 10 pass |
| drift: mean searcher distance at the nearest (start about 63 m) | 60.0 m mean | 48.5 m mean |
| drift: map centre moves toward him | 0 moves | 1 to 3 per hunt, 19 to 58 m |
| fans: closest pair of claims | 5.0 m | 10.0 m |
| longest stay within 4 m of the lost point | 3.5 s mean (1.2 to 8 s) | 3.6 s mean (1.8 to 6.4 s) |

The last row does not separate the two in this arena (it is small and the squad sweeps all of it within the 60 s either way); the looked-ground share is what shows the repeat walking.

**Mutation check (each part switched off in turn, 10 runs of the three scenarios).** Looked-at record off: `combat_hunt_sweeps_new_ground` fails 10 of 10 (claims on looked ground). Drift off: `combat_hunt_drifts_toward_player` fails 10 of 10 (the map centre does not move). Claim score and spacing off: `combat_hunt_fans_out` fails 10 of 10 (claims closer than 10 m). Claims-kept off: 2 to 10 claims of about 115 are dropped before arrival (against 0 with the fix), caught by the `fans_out` check at most 1 (the first version of that check, a tenth, did not catch it).

**Follow-up: hunters stood still for 15 to 30 s (coordinator, 2026-12-05).** Traces showed searchers at one spot for 15 to 30 s while hunting, and `combat_hunt_sweeps_new_ground` failing about one run in fifteen on "no searcher stays over 10 s within 4 m". Checked in the scenario with a temporary dump per searcher standing (path state, role, skill, claim): the path was never the problem (target found, path calculated, a path of 14 to 30 points), and `ChooseClaim` never returned -1 (every standing searcher held a claim). Two causes:
- *The Report skill (cause of the long stands, in nearly every run).* `NpcMind::Seen` makes any guard (`reports` true) that sees another guard within `messages.report.radius` (2.5 m) send it its news, and both then stand `report.delay` (2 s) with the Report skill at 85 (wins over the Search skill at 50): the reporter by `Report`, the listener by the `NpcListen` the director queues. The hunters bunch round the place he was lost, there are 8 of them and the cooldown is per listener (20 s), so each stood in pairs for 2 s at a time until every pair had spoken: 14 s and more in a row. Fix: `ReportSkill::Want` is 0 for a member of a search that is Hunting (`SearchSituation::Hunting()`): what it knows is in the situation, and nothing in a hunt is told face to face. The message still goes (the listener learns it); nobody stops for it. Nothing outside a hunt changes.
- *A claim that cannot be reached (found after the first fix, a searcher stood 25 s and more at 1.7 m from its claim).* The searcher's skill counts a stop at `arriveRadius + 0.3` (1.5 m), the director counts arrival at `arriveRadius` (1.2 m), and the path ends 1.7 m short of a cell shut in by a wall: it never walked on, never arrived, and the claim was never spent. This is a consequence of "a claim is kept until arrival" that I wrote. Fix: a hunter that has come no nearer its claim (by 0.5 m) for `status.huntStuckTime` (2.5 s, new key) gives it up and the cell counts as looked at (`UpdateClaims`).

**Rule.** A hunting searcher is never idle for longer than its look-around at a stop (2.4 s) plus the 2.5 s it is given to come nearer a claim. Test: `combat_hunt_sweeps_new_ground` also checks that no searcher stands in one place (0.3 m) for more than `2 * huntStuckTime + claimDwell + 1.5` (8.9 s) after the first 3 s of the hunt (metric `hunt_longest_stand_s`; the longest seen in 120 runs is 4.2 s). The same check is in `combat_hunt_fans_out`.

- *A third kind, left alone.* Where two hunters stand 0.9 m apart head on in a narrow place the walk of both stalls (the path is there, `Travelling` is true, nobody moves): a movement jam, not a search choice. The stuck rule gives each its claim up after 2.5 s and the next claim usually frees them (the longest stall in the fans scenario fell from 9.6 s to 2.9 s with the shorter time); it is not solved at the root (that is path avoidance between NPCs).
- *Also corrected in the test's reading of the sweeps check:* `UnlookedCells` (what the scenario counts as other ground) now counts a cell only when `Nearby` is above the 1e-6 the claim choice itself uses, so dust is not ground to go to (the 20% run came from counting such cells).

**Not verified.** How it feels in the game with real levels and the user's saves, and whether `huntDrift` 20 m and `huntClaimSpacing` 10 m suit the real map sizes (the test arena is 65 m across, so a full-radius hunt saturates it: the looked count reaches about 2500 of about 2600 cells).

**Follow-up 2 (2026-12-05).**
- *A searcher walked away from somebody it was making out.* A hunter that saw the crouched player 6 m in front kept walking to its claim with its back to him; the meter fell back and it identified him 19 s later from 28 m (`stealth_lost_target_respot_red_half` failed 2 of 3). Now a searcher (not a watcher) whose Mind is making somebody out (`NpcMind::MakingOut`, which now also gives the subject) stops, faces him (Entity) and looks at him until it is sure or he is gone. After: identified in 1.4 s, 10 of 10.
- *The look-around never turned the body.* `body.headYawLimit` (70) clamps the head, and since the facing rework (25.19) nothing turned the body for a look beyond it, so a look to an open direction behind a guard stopped at 70 degrees (`social_search_looks_around` failed about 1 in 8: 2 of 12 sectors). Now at a stop, a look the head cannot reach turns the body to it (Position facing, only then); a look the head reaches leaves the body. After: 30 of 30, at least 3 sectors.
- *Test reading corrected:* `social_search_gaze` counted look-around frames (which by design point at the look directions) against the frontier gaze; with the body now reaching those directions it fell to 67-69%. It now counts only frames on the move, where the gaze is the frontier's; the look-around is checked by `social_search_looks_around`. Result 74% or more, 30 of 30.
- *Share scenarios and the user's 7 m radius.* The `combat_share_*` scenarios placed their guards for a 15 m radius and failed at the user's 7 m. Laid out as parts of the radius, five of six still could not run at 7 m: the aitest map has no ground that near a spotter that the player's start cannot see, and the wall guard got a line too early. User decision (2026-12-05): the share scenarios run at their own 15 m (`AtShareRadius`, through the test-only `NpcSituationTuning::ForTests()`, not in DISTRIBUTION builds) and put the data back after; the game keeps 7 m. Their placement is now written as parts of the radius, which at 15 m gives the old distances.
- Full suite (`-Runs 3`): 630 passed, 0 failed.

**Follow-up 3 (2026-12-05): calmer searching heads.** The user: "enemies turn their heads too fast or too agresively or too often when searching. Make it as parameter". The search skill set no head speed of its own, so its looks ran at `body.headSpeed` (420 deg/s) with a new look every 0.8 s (2.4 s split over 3 directions), and the body turned for a look at `turnRateStand` (240 deg/s). Now:
- `BodyIntent.headSpeed` (negative: the profile's) lets a skill set the head's speed; the search skill sets `pursuit.searchHeadSpeed` (90 deg/s) for the look-around and the glances on the move. A person it is making out is faced at the body's own rates.
- A look past the head's reach at a stop turns the body at `pursuit.searchTurnRate` (90 deg/s, through `BodyIntent.turnRate`).
- Pacing defaults: `searchLookPeriod` 4.5 s (1.5 s per look), `glanceInterval` 3 to 6 s, `glanceTime` 1.5 s. All are written out in the role files' `pursuit` blocks (`lookDirections`, `glanceInterval`, `glanceTime`, `searchHeadSpeed`, `searchTurnRate`).
- Full suite (`-Runs 1`): 210 passed, 0 failed.

### 25.22 Fighters hold a crouch; civilians flee like a panicking crowd (user, 2026-12-10)

**User.** "Civilian flee behavior is SHIT. They just run away to closest guard and just sit near them. They don't have sence of fear of active shooter. Also they love spamming crouch near points that are considered cover, but are not covering ahything. Civilians should not crouch. They should just run away from danger as far as possible while avoiding LOS. You basically need to rethink their run away behavior." And: "Enemies crouch mid combat for short durations. Make them crouch for minimal time of 3-5 seconds." And: "think more on fleeing behavior. Think from about how crowds usually behave in panic situations." Also: "While editing run only tests that are related to changes. Test all only in the end." (User choice: no exit markers.)

**Part A: a crouch is held 3 to 5 s (17.7).** `fight.duckTime` (role data, all seven fighter roles, `[3.0, 5.0]`); `FightSkill::StartDuck` draws the hold, sets `duckUntil`, extends `burstPauseUntil` to it and zeroes the burst. The hold starts at a post with low cover when the burst is over; it ends early only when the cover or the post is lost, on a reload, when hurt, on a dodge or when it gives ground; the crouch at a post with no sight of the target is a hold too. It does not fire while down. Consequence to know: a covered fighter shoots less (about 1 to 1.5 s of fire per 3 to 5 s down); `duckTime` is the knob. Accuracy, damage and the combat share are untouched.

**Part B: the crowd (14.1.2).** What was wrong: the field had target and refuge points (the nearest hidden cell), so a civilian stopped at the first cover (often a guard post, hence "sit near guards"), nothing scaled with the danger still shooting, a civilian crouched at cover points and cowered in dead ends. Panicking crowds run away from the source, keep running while it fires, bunch up at exits only when there are exits, and freeze only when they cannot go on. Rebuilt as a safety map (a Dijkstra descent of "far enough from the danger and hidden"): no targets, no refuges. "Far enough" is `farStart` and grows `farPerShot` for every shot heard. A civilian that cannot get farther stands and watches ("rest"), or "hiding" when the field says it is trapped; it breaks out when he sees it or comes near. It does not crouch at all, in any skill (`morale.panics` NPCs: the freeze in `SkillAfraid` stands now). A broken civilian does not report (`SkillReport::Want` is 0 for `morale.panics` NPCs while Broken; it reports after calming, about 16 s out of sight of a hostile, as fear decays then). Non-civilians whose morale breaks keep the old behaviour (they use the same field, but `SkillReport` and the crouch/cower rule for them are unchanged).

**Final values.** `situations.json` `panic`: rebuildDistance 4, maxRadius 90, blockRadius 3.5, nearRadius 12, fleeWeight 2, exposedPenalty 25, exposedStep 1.5, nearPenalty 30, farStart 35, farPerShot 10, trappedBelow 20, chokeLinks 5, congestion 1.2, congestionLookAhead 8, loadKeep 0.5, resolveInterval 0.5, raysPerFrame 300, cellsPerFrame 2500, separationRadius 1.1, separationWeight 1, stuckTime 1.5, stuckSpeed 0.4, breakOutStep 8, breakOutTime 3. Removed keys: sightRadius, blockedCost, nearCost, exposedCost, targetMin/Max/Count, refuge*, cornerCost, settleCost, and `morale.cowerReleaseDistance/cowerReleaseTime`. Roles: `fight.duckTime` [3, 5].

**Tests.** New: `combat_duck_holds` (no crouch under 3 s, no shot while down, at least two completed crouches; with the hold switched to 0.8 to 1.2 s it fails 3 of 3), `panic_flees_far_out_of_sight` (fails with `farStart` 12 at the cover check), `panic_scatters_outward` (fails with `fleeWeight` 0), `panic_keeps_running_while_shooting` (fails with `farPerShot` 0), `panic_trapped_hides_standing` (fails when the trapped mode is not "hiding"), `panic_ignores_guard_while_broken` (fails when `SkillReport` ignores the broken state), `panic_moving_shooter` (fails with `rebuildDistance` 1000). Replaced: `civilians_cower_cornered` is `civilians_cornered_stands_deepest`. A global check in `AiTestRunner.cpp` (`CheckNpcBodies`) fails any scenario in which a `morale.panics` NPC requests a crouch. Changed existing checks: `combat_hit_chance` runs with `duckTime` zeroed for its guard (the hold left too few hit rolls: failed about half of the runs); `panic_indoor_flight` uses `trappedBelow` instead of `targetMin`; `panic_blocked_by_the_shooter_hides` expects standing and no crouch; `panic_crowd_budget` counts "joined" at the peak (civilians who rest rally and leave the situation before the end) and calls a civilian safe when far or out of sight.

**Results.** Related sets during work: all green after fixes (`combat_blast_from_thrower` failed 2 of about 50 runs, before and after the change, with the hold at 0 too: an older flake). Full suite `-Filter all -Runs 3`: 651 passed, 0 failed (217 scenarios). Crowd budget (120 civilians): situation 0.24 to 0.26 ms mean and 0.67 to 0.99 ms worst (before 0.122 and 0.474; limits 4 and 12), a frame with the panic 1.8 to 2.0 ms over idle (limit 8).

**Not verified.** How it feels in the game; the 3 to 5 s hold lowers a covered fighter's fire, to be judged by the user.

**Follow-up 1: hidden ways, and no calming down while the attacker is about (user, 2026-12-11).** "civilians should also try avoid LOS of
danger when moving. Also they should not reset to clam state untill attacker is in combat with somebody or hunted... Since right now civilians
calm down very fast and return back to danger." A wider task-avoid radius was rejected (the user: it "can break level logic"); routines, tasks
and the calm/avoid settings are unchanged. Built:
- the route field to safe ground (14.1.2 "Hidden ways"), the 12 m hold before open ground, sight rays to head height;
- the fear-decay hold while `SubjectActive` (14.2), counting the target, the fighters of a live Combat situation, and the guards in a status;
- the "guard came to it" report exception (14.2);
- the panic tag is shown only while a broken civilian runs (over 1 m/s): one that stands or hides spreads no contagion, so two civilians who
  see each other at rest no longer hold each other's fear at the top forever;
- `congestion` 1.2 to 2.5 (the crowd uses more doors);
- AI tests no longer run the map's level scripts (`StopLevelScripts`: a teleport trigger left in the test map moved NPCs).

After a look at the flight (traces with the new `mode` column and top-down pictures, `-ai_shots`, see AI tests below), four things that did
not look natural were fixed: the dash-then-turn-back at the start of a flight (the startle), glances back held 1.5 s while sprinting (flight
glances of their own, 0.7 s), civilians running back toward the shooter for a hiding place after a shot (the "never back toward him" rule:
12 to 16 m back before, under 3 m after), and the danger jumping by the blur of heard shots (the surest record wins).

New keys: `panic.exposedRouteCost` 6, `panic.nearRouteCost` 3, `panic.startleTime` 0.8, `panic.glanceTime` 0.7, `panic.glanceInterval`
[3, 6]. `panic_flight_stays_hidden` also checks that nobody who got 25 m away comes back toward him by more than 6 m (fails 3 of 3 with the
rule off: 13 m); `panic_keeps_running_while_shooting` asks 2.5 m more walking after the second shot instead of 3 (it measured 3.1 before the
rule, 2.9 to 4.2 after: the ones whose way leads back toward him stay). New tests: `panic_flight_stays_hidden` (mean seen time of a ring of 8 under
4 s; about 3.1 s with the route field, about 5.1 s with `exposedRouteCost` 1), `panic_stays_scared_while_hunted` (broken for the whole fight
and hunt, calm after; fails with the hold off and without the fighter clause). Dropped as unrealistic or stale (the user: "I think you might
overcomplicate stuff or even create unrealistic test scenarios"; "That target is not to make extreamely smart AI. You need to make AI that is
belivable"): the moving-shooter "crowd moved on by 5 m" check (the crowd was already hidden and far), and the planned `panic_route_hides` and
`panic_witness_tells_guard_who_comes` scenarios.

### 25.23 Body polish: the body goes where it walks, the head goes with the shot (user, 2026-12-12)

**User.** "general polishing of NPC behavior. They should not make unnatural turns, shooting while not directly looking, not looking in movement direction while not aiming, etc."

**New body checks** in every scenario (`AiTest::Ctx::CheckNpcBodies`, beside the run-facing and shot-facing ones of 25.19):
- 5. a body walking faster than 1.2 m/s that is not squared up (`FacingHeld()` false) faces within 50° of its way; 0.8 s grace, restarted while the error is still falling (a body turning to its way at its walk rate is not a fault);
- 6. the head is not more than 70° off the way for over 2 s while walking with the gun not Aimed (a glance back is a glance);
- 7. no snap turns: the mesh yaw changes at most 1.5 × the profile's fastest turn rate per step (a load that puts a body back and the ragdoll get-up are not turns);
- 8. no shot or throw leaves with the head more than 15° off the aim point (`worstShotGaze`).

What they found with the old behaviour (after the two narrowings above): 6 walks facing off their way (skills walking to a post or a search point with a `Position` facing and the gun down) and 4 shots with the head off
the aim point. Check 6 and 7 found nothing.

**Fixes.** One rule in `NpcBody::ApplyFacing` (9.2: with the gun down the body goes where it goes, unless squared up), `BodyIntent::facingHolds` for the three skills where facing while stepping is the point
(`SkillAfraid` stepping back, `FightSkill::GiveGround`, `SkillConfront` keeping up), and the gaze gate on shots and throws (9.2). No tuning key changed.

Known and left: a searching gunman whose travel direction flips between samples can now and then be reported by check 5 (seen about twice in ten full runs, not reproduced alone).

### 25.24 Fearless fighters, a blade in reach always swings, and the scared civilians share the combat detection (user, 2026-12-12)

**User.** "disable feature of enemies being scared. Also enemy that attacks in melee should always take force priority. Distant enemie should
also attack, but if there are more than 0 enemies in melee range - at least one of them should be able to attack.
Also panicing civilians don't spread dection same way as combating guards. As a result - some civilians are detecting you while you
are in combat. It creates visual clutter."

**1. The fighters are fearless (17.10).** Data only, no code: `"fearless": true` in the `morale` block of `GameData/ai/roles/` bodyguard,
dog (the key was added), guard, officer, swordsman, thrower and watchman - the hunter already had it. `NpcMind::UpdateMorale`
(`NpcMindFear.cpp`) already keeps a fearless NPC Steady and returns, so nothing else changed; civilian, servant and vip are untouched and
still panic. The morale code stays for them and for any role that turns the flag back off.

**2. A blade in reach always gets to swing (17.8).** `CombatSituation::AssignMelee` (`SituationCombatMelee.cpp`):
- "in reach" is the flat distance to the believed place within `melee.attackRange + 0.3`, named once as `ReachMargin` in
  `SituationCombatHelpers.h` (the same share `MeleeSkill`'s `AttackReach` uses) with the helper `InReach`;
- the token score puts the blades in reach first (a 10000 term ahead of the view and distance terms), then the ones in the player's
  view, then the nearest;
- a holder in reach keeps its token when the player does not face it: the "give the token to a blade he faces" rule now skips candidates
  that are out of reach when the holder is in reach;
- the new `NpcOrder::attackUnseen` (`NpcSituation.h`) is set on a token holder that is in reach when no token holder in reach is in the
  player's view, and reset on every other member at each assignment.

`MeleeSkill::FightWithTheBlade` (`SkillMelee.cpp`) starts a swing out of the player's view when `order.attackUnseen` is true, or when
there is no order at all and the blade is in reach; otherwise the view rule is as it was. The gap between swings, one blow on its way at
a time, the token count and the individuals swinging at will are unchanged, and the shooters are not touched.

**3. The panicking civilians share the combat detection (6.2, 10.1).** A fleeing civilian kept its own half-filled meter of the player,
and the HUD (`UI/Player/UiNpcAwareness.cpp`, read only) draws a marker for every value between 0.01 and `identify` - visual clutter over
a fight. Now:
- `NpcDirector::SubjectsInCombat` (`NpcDirectorHunt.cpp`, declared in `NpcDirector.h`) gives the subjects of all the statuses that are in
  the Combat phase, whoever is a member of them;
- `NpcMind::PinCombatOfPanickers` (`NpcMindAwareness.cpp`, declared in `NpcMind.h`) holds the meter of such a player at `identify` for an
  NPC whose profile has `morale.panics` and whose morale is Uneasy, Shaken or Broken - but only one it already knows of (a meter of him
  above 0, or a Person record of him). Only the meter; what it knows of where he is does not change. It is called from `PinCombat`
  *before* the `surrendered || reportDue` early return, which is for the fighters: a civilian that is due to report is pinned as well.
  When the status leaves Combat the meters decay as they did.

**Tests.** Removed `combat_morale_breaks` and `combat_surrenders` (they tested the feature that is now off) and replaced them with
`combat_fighters_never_break`: a guard that has shot three times, its fear pushed past `breakAt` on every step, the player up close with
his gun on it - for 8 s it stays in the fight, is never Broken, never Surrendered and shoots again. Added
`panic_civilians_share_combat_detection` (guards fight the player in view of four civilians that panic: while the status is in Combat
every scared civilian that has a meter of him holds it at `identify`, and once he is gone and the status has left Combat the meters go
down again), `combat_melee_in_reach_swings` (three swordsmen, the player facing away from the nearest: one of them in reach starts a
swing he cannot see) and `combat_gunmen_shoot_beside_melee` (one swordsman and two guards: the gunmen go on shooting while the blade in
reach swings). `combat_swordsmen_attack` keeps every check; its "no swing starts at a player who cannot see the swordsman" now counts
only the swings that broke the new rule (a swing out of view is allowed when, at its start, no swordsman within `attackRange + 0.3` of
the player was in his view).

**Mutation checks** (each undone afterwards).
- `guard.json` `"fearless": false` → `combat_fighters_never_break` fails on all five checks (the guard breaks, surrenders, leaves the
  fight and stops shooting).
- the `PinCombatOfPanickers` call commented out → `panic_civilians_share_combat_detection` fails (0 of 4 civilians have a meter of him).
- the old token score and the old `inView` rule put back → `combat_melee_in_reach_swings` fails (no swing from a blade in reach that the
  player cannot see).

**Known and left.** `combat_fighters_never_break` needs a short settle after the player teleports close: the guard gives ground and walks
to the post it takes next, and a crouch behind cover between bursts (17.7) can otherwise swallow the whole 8 s window. The same reason
makes `combat_gunmen_shoot_beside_melee` take its shot count once a gunman has just fired.

**Also removed: `civilians_spared_reports_later`** (`Civilians.cpp`). It spawned a guard, pushed its fear past `breakAt`, and expected it to give
itself up, be spared and report later. No fighter gives itself up any more, and no role that still panics gets there either: they are faction
`citizen` with `strangers` neutral, so a civilian never identifies an armed stranger and is never hostile-spared. The surrender, spare and
report code stays for a role that turns `fearless` back off.

## 26. Open items and risks

- Two-handed guns on pistol clips look wrong until new clips exist (accepted).
- Dogs use the existing `npc_dog` (TestNpc) model and clips (25.13); there is no dedicated dog art.
- NavGrid build time on large maps: measure on `l1_town`; bake if needed.
- Walls muffle sound by a flat penalty (no portal routing): a loud sound next door is heard, a faint one is not; tune the penalty. Closed doors are not counted as walls yet.
- Tuning is the bulk of the work after M3: the debug panel and overlays exist from M1 for that reason.

---

## Sources

- Martin Walsh, "Modeling Perception and Awareness in Tom Clancy's Splinter Cell Blacklist", Game AI Pro 2 ch. 28 — http://www.gameaipro.com/
- Travis McIntosh, "Human Enemy AI in The Last of Us", Game AI Pro 2 ch. 34 — http://www.gameaipro.com/
- Laurent Couvidou, "Flooding the Influence Map for Chase in Dishonored 2", Game AI Pro Online 2021 — https://www.gameaipro.com/GameAIProOnlineEdition2021/GameAIProOnlineEdition2021_Chapter06_Flooding_the_Influence_Map_for_Chase_in_Dishonored_2.pdf
- Sadoulet & Couvidou, "Taking Back What's Ours: The AI of Dishonored 2", GDC 2017 — https://www.gdcvault.com/play/1024660/Taking-Back-What-s-Ours
- Tommy Thompson, "The AI of Hitman (2016)" — https://www.gamedeveloper.com/design/the-ai-of-hitman-2016-
- Tommy Thompson, "Endure and Survive: The AI of The Last of Us" — https://gamedeveloper.com/design/endure-and-survive-the-ai-of-the-last-of-us
- Tommy Thompson, "Designing the Enemy AI of The Division 2" — https://gamedeveloper.com/design/designing-the-enemy-ai-of-the-division-2
- Tommy Thompson, "Cyber Demons: The AI of DOOM (2016)" — https://www.gamedeveloper.com/design/cyber-demons-the-ai-of-doom-2016-
- Tommy Thompson, "Bringing Balance to Stealth AI in Splinter Cell: Blacklist" — https://gamedeveloper.com/design/bringing-balance-to-stealth-ai-in-splinter-cell-blacklist
- "How Naughty Dog defined melee attacks and behaviors in The Last of Us Part II" — https://www.gamedeveloper.com/design/how-naughty-dog-defined-melee-attacks-and-behaviors-in-i-the-last-of-us-part-ii-i-
- Bart Vossen, "Enemy design and enemy AI for melee combat systems" — https://gamedeveloper.com/design/enemy-design-and-enemy-ai-for-melee-combat-systems
- The Dark Mod wiki: AI stats, Visual scan, AI Relations, Sound Propagation — https://wiki.thedarkmod.com/index.php/AI_stats
- Unreal Engine, AI Perception — https://dev.epicgames.com/documentation/en-us/unreal-engine/ai-perception-in-unreal-engine
- Emerald AI wiki, Faction Relations and Coward AI — https://black-horizon-studios.gitbook.io/emerald-ai-wiki/emerald-components-required/detection-component/faction-relations
- Fab "Stealth AI Kit" — https://www.fab.com/listings/2a2b4da2-8bb7-4b6d-bc90-0866539d33aa
- StraySpark, stealth detection gauges and attack tokens in UE5 — https://www.strayspark.studio/blog/stealth-detection-gauge-ue5-perception-alertness-memory
- Dishonored: Death of the Outsider, Semblance — https://www.pcgamesn.com/dishonored-2/dishonored-death-of-the-outsider-semblance
- Cyberpunk 2077 2.0 changes — https://www.pcgamer.com/cyberpunk-2077-2-0-patch-breakdown/
- Dishonored alertness states (2012 interview) — https://gameranx.com/updates/id/7591/article/dishonored-offers-intelligent-ai-no-new-game-plus/
