# NPC AI — Design (StealthAction)

What the NPC AI is now. The code is the truth; this doc follows it.
Code lives in `Entities/Npc/`: `NpcBase*`, `NpcGuard.*`, `NpcCivilian.*`, `NpcDog.*`, `NpcTuning.h`,
`AreaZone.*`, and the folders `Detection/`, `Investigations/`, `Skills/`, `Combat/`, `Body/`, `Spatial/`,
`Factions/`, `Animators/`, `Ai/`. Tests: `Debug/AiTests/`.

## 1. Pillars

- **Believable, not smart.** NPCs act on what they saw, heard or were told. They make mistakes, lose
  people, look in the wrong places. Nothing reads the player's real position.
- **Numbers in code.** Every tuning number has a default in `NpcTuning.h` (and `NpcFactionTable` in the
  same file). There are no json tuning files and no roles. A class sets its profile in its constructor.
- **Disk reads only in LoadAssets.** Tuning, gore profiles, schedules, HUD icons, inventory models and
  every entity an NPC spawns (`PreloadEntityType`) are read while the level loads. Nothing is read
  during play.
- **One worker thread per NPC, one main thread.** A worker (`AsyncUpdate` → `UpdateBrain`) writes only
  its own NPC. Other NPCs and the shared state are reached through queues the main thread drains in
  `LateUpdate` (§10).
- **The shared state is small.** One `CombatCoordinator` entity per level holds the situations, the hunt
  statuses, the message delivery, the alarm areas, the walker claims and the bark spacing. Everything
  else is per NPC: the Mind (memory, meter, concerns), the skills, the body.

## 2. Archetypes and the classname table

Archetypes are C++ classes. `NpcBase` (`NpcBase.h/.cpp`, `NpcBaseBrain.cpp`, `NpcBaseDamage.cpp`,
`NpcBaseSave.cpp`) holds the Mind, the body, the skills and the entity plumbing. The subclasses set an
`NpcProfile` in their constructor: model, faction, voice, skills, speeds, fight and melee numbers.

- `NpcGuardBase` — the guard defaults (alarm runner, confront enabled, wider gun miss).
- `NpcGuardRanged` — shoots; keeps the kick (shove) as its melee attack.
- `NpcGuardMelee` — the slash instead of the gun.
- `NpcGuardHybrid` — both; draws the sword under 4 m (`drawSwordUnder`).
- `NpcCivilian` — unarmed, `panics`, `witness`, acuity 0.8, slower walk and run.
- `NpcDog` — see §8.

Faction subclasses only set the faction (plus the officer's radio and eyes). The registered classnames:

| Classname | Class | Faction | Notes |
|---|---|---|---|
| `npc_guard` | NpcWatchGuardRanged | watch | |
| `npc_guard_melee` | NpcWatchGuardMelee | watch | |
| `npc_guard_hybrid` | NpcWatchGuardHybrid | watch | |
| `npc_officer` | NpcWatchOfficer | watch | radio, acuity 1.2 |
| `npc_bandit` | NpcBanditGuardRanged | bandit | |
| `npc_bandit_melee` | NpcBanditGuardMelee | bandit | |
| `npc_bandit_hybrid` | NpcBanditGuardHybrid | bandit | |
| `npc_civilian` | NpcCivilian | citizen | |
| `npc_guard_dog` | NpcDog | watch | `owner` targetname key (§8) |

The skills each kind runs, from the constructors:

- ranged guard: avoid_hazard, flee, report, raise_alarm, fight, tend_body, chase, support, search,
  confront, investigate, routine.
- melee guard: the same with `melee` instead of `fight`.
- hybrid guard: `melee` first, then both.
- civilian: avoid_hazard, flee, report, confront, investigate, routine.
- dog: melee, flee, chase, support, search, investigate, follow_owner, routine.

## 3. Factions and zones

The faction table is in `NpcTuning.h` (`NpcFactionTable`). Each faction has traits (aggression,
organisation, training — numbers 0..1 the fight and search code scales with), `authority` (its members
wear the uniform and enforce its law; witnesses report to them), `strangers` (what a stranger is to it)
and relations by faction.

| Faction | Strangers | Relations | Authority |
|---|---|---|---|
| citizen | neutral | watch: friend | no |
| watch | neutral | citizen: friend, bandit: hostile | yes |
| bandit | hostile | watch: hostile | no |

Watch and citizen are neutral to strangers; bandit is hostile. `Judge` makes a stranger (the player, or
an NPC of no known faction) hostile where the observer's faction has `strangers = hostile`, anywhere. A
Person record marked "hostile" — seen before, or told by a friend — makes him a hostile at once.

`area_zone` (brush entity, `AreaZone.h/.cpp`) says what a stranger in it is:

- `type`: `public` (strangers are fine), `restricted` (a stranger trespasses: warn, escort, then
  attack) or `hostile` (a stranger is a threat).
- `factions`: the factions that own the zone, space separated. Only their NPCs go by it — a bandit
  hideout is hostile to the bandits' strangers, not to a watch guard passing by. Empty: everybody's.
  `AreaZone::At(point, faction)` returns the most restrictive zone that applies to that faction.
- `access`: who is let in without a word — factions and NPC names, space separated; the map key
  `access` of an NPC names the zones it may enter (`Admits`).
- `allow`: crimes that are no crime here (`assault`, `bodyCarry`, `brandish` — the maps use these
  words). The same act is fine in one zone and a crime in another (`Allows`).
- `targetname`: a named zone is also the area of the events inside it; what happens there keeps its
  whole area on alert.

## 4. Detection and crimes

### The meter

One awareness meter per (observer, subject), 0..1. Per sense update:

```
fill/s = 0.48 × strength × motion × stateMul × acuity × suspiciousness
```

- strength: vision zone (focus 25 m / 30°, focus-wide 5 m / 60°, peripheral 8 m / 100° at ×0.35,
  near 1.5 m at ×0.6) × distance (full to 6 m, falling to 0.2 at the zone range) × visibility × light
  (0.6 in the dark). The focus range scales with the alert level: ×1.0 calm, ×1.2 alarmed, ×1.6 combat.
- motion: still 0.7, walk 1.0, run 1.6, crouch-walk 0.6, crouched still 0.4.
- stateMul by alert: Calm 1.0, Wary 1.5, Alarmed 2.0, Combat 6.0.
- acuity: the profile (civilian 0.8, guard 1.0, officer 1.2, dog 1.5).
- suspiciousness: 1.0 for a known hostile, a stranger in a hostile zone, or where strangers are hostile;
  0 for someone who looks legitimate. (`NpcSuspicionTuning` keeps only `hostile`.)

Thresholds (`NpcMeterTuning`): **0.3 notice** (a glance), **0.5 suspect = yellow full** ("I saw
something": a Curious concern, the alert rises to Wary), **1.0 identify = red full** (react to what it
is). Yellow is what was glimpsed; red is what was seen. Sound alone never gets past yellow full: a
sound adds loudness × 0.5 × the sound's suspicion, straight onto the meter. Decay: hold 1.5 s after the
last stimulus, then −0.2/s (−0.1/s while Alarmed or in Combat).

Alert levels: Calm (nothing wrong), Wary (something happened here), Alarmed (a threat is around,
location unknown), Combat (a located hostile). Escalation is instant; cool-down is stepwise:
Combat → Alarmed after 8 s without a fresh sighting, Alarmed → Wary when the search ends, Wary → Calm
after 60 s.

A fight shared is full detection: an NPC in a Combat situation with a target has its meter for that
target held at identify or more (`NpcMind::PinCombat`); the group's contact carries the full detection.
When the subject leaves Combat for Hunting the pin drops the meter to yellow (searching) and the alert
Combat → Alarmed (`CombatCoordinator::HuntsFor`).

### The crimes

`Detection/NpcCrimes.h` holds the old crimes. The worst one a neutral NPC sees a stranger commit
decides how fast its meter fills for him:

| Crime | Speed | Violent |
|---|---|---|
| WeaponFire (seen doing violence) | 5.0 | yes |
| NearBody (a body it can see, or carrying one) | 5.0 | yes |
| WeaponFireAttack (near where it was shot at from) | 3.0 | yes |
| WeaponFireSound (beside a shot it heard a moment ago) | 1.5 | yes |
| WeaponHolding (a weapon drawn where that is not allowed) | 1.0 | no — words |
| Trespassing (a restricted zone, the player's `trespassing` tag) | 0.63 | no — words |

`NpcMind::WorstCrime` picks the worst: a violence tag → WeaponFire; carrying a body → NearBody; within
8 m of a body seen this second → NearBody; within 10 m of where it was hurt from by him in the last
25 s → WeaponFireAttack; within 6 m of a gunshot heard in the last 10 s → WeaponFireSound; an illegal
weapon (confronting NPCs only) → WeaponHolding; a restricted zone or the `trespassing` tag →
Trespassing. Violent crimes fill the meter at their speed as for a hostile. A neutral NPC without a
crime fills nothing. Words (Trespassing, WeaponHolding) fill the
whole meter too, but full means **caught**, never hostile (`NpcMeter::words`): past yellow and gone again
is a glimpse to look into (Curious); at red full it is a crime noted and a matter for the confront skill.
A weapon drawn is warned about, then fought over if he keeps it out. NearBody and WeaponFireSound are a
fight, not an arrest — there is no arrest state.

### Trespass

A trespasser is never fought for trespassing alone.

- **Guards follow him** (`ConfrontSkill::Follow`, every guard that caught him): they keep up, tell him to
  leave every 10 s, and are done once he has not trespassed for `stopTime` 1 s. Out of sight they know
  where he is for `knowTime` 4 s; then their idea of the place is pulled after him (`pull`) until
  `huntAfter` 12 s, when he is hunted.
- **The hunt** is the Search situation under a `TargetStatus` marked `trespass`: in the phase Hunting from
  the start, and no fight. It is over when somebody catches him again (he is followed, and those in
  earshot are told), sees him for 1 s where he may be, or after `huntTime`. A hunter he attacks makes it a fight.
- **Civilians** (`confront.escalates` off) come up, ask him to leave, and after `leaveTime` 5 s tell a
  guard (§7); a trespasser is no danger they keep away from. Until the guard is told, and for 30 s after,
  they only watch him. The map key `noticeTrespass` 0 makes trespassing nothing to a civilian.

### The suspicious tag

A visible target carrying the tag `suspicious` (the crouched player) is a strange-looking person. It is
no crime: it triggers no crime reaction — no record, no concern, no investigation, no confront, no bark,
no alarm. Within `eyeRange` (10 m, `NpcSuspicionTuning`) and in sight, the observer's meter for him fills
at the usual rate but is clamped at `eyeLevel` x identify (0.7), silently: no HUD meter, no icon. The
head stays on him while the meter eyes (the `MakingOut` look), the skill unchanged. With a crime the
normal rules apply and continue from the current value, so a crime seen from a full eye is identified
faster. Out of range, out of sight or with the tag gone the meter decays as usual.

### in_trouble

An NPC in pain or knocked down carries the `in_trouble` tag (its observation target). A friend that
sees it and does not panic takes an Event record `trouble:<id>` and a Curious concern, and investigates
it (§5, reason NpcInTrouble — only fighters go: they are the ones who can help).

## 5. Investigations

One `Investigation` per NPC (`Investigations/Investigation.h`), all on its own: it stands and turns to
the place, walks there, and looks round toward where the target could have gone from there.

Reasons, in priority order (a lower value is the more important matter):

1. `TargetSeen` — it glimpsed somebody it is not sure of.
2. `NpcInTrouble` — a friend is down or reeling from a blow.
3. `Noise` — it heard something worth a look.
4. `LookAt` — somebody else walks there: it looks at the place from where it is.

The gate (`NpcBase::TryStartInvestigation`, fed by `NpcBase::SyncInvestigation` from the Mind's Curious
concerns): news of the same causer retargets the running investigation; another causer replaces it only
at equal or higher priority. A friend in trouble is only for the fighters (a `fight` or `melee` skill).

Phases: Orient (stands and turns to the place, for the reaction time), Approach (walks there),
LookAround (the head sweeps toward where the target could have gone — the places its eyes could not see
from where it set off).

The walker claim: of several NPCs that look into one place, the first to claim the spot with the
`CombatCoordinator` walks there (`WalkerAt`/`Claim`: 5 m reach, 10 s, ignored when the walker cannot
act). The walker runs `InvestigateSkill`. The others get a `LookAt`: their heads turn to the place while
news of it comes and for 2 s after (`Investigation::WatchTime`); they keep their routine, and a seated
NPC stays seated.

The confront skill uses the same claim, except for guards after a trespasser, who all follow him: one goes to
speak to the stranger, the others watch him and drop the matter
2 s after the last news. When the stranger is out of sight for 1 s while the NPC walks up to him, the
confrontation becomes an investigation of the place (`NpcMind::LookInto`): it walks there and looks round.
An NPC that has just seen such a person (4 s, `HasMatterInHand`) does not stop to tell a friend or to
listen to one: the report is told, but nobody turns away for it.

Somebody seen doing wrong but not made out yet is watched from `keepOff` 4 m while he is in sight. A guard
who comes to speak about a weapon takes the claim over from a civilian.

There are no search investigations: alarm and body searches stay on the Search situation (§6), the
shared map.

## 6. Combat

### The CombatCoordinator

`Combat/CombatCoordinator.h` is what the NPCs of a level share. One entity, made by the first NPC,
saved with the level. Its `LateUpdate` runs once a frame on the main thread, after every NPC's update:
it collects the outboxes, delivers the messages that are due, steps the situations and tells the NPCs
what became of them. NPCs never write each other.

It holds:

- **Situations** (`NpcSituation.h`): Combat (a hostile in sight or just been — one per target), Search
  (a hostile to find or a body to look round: chase, then search), Panic (the civilians running from
  one danger — §7). Members get roles: Chaser, Checker, Searcher, Watcher, AlarmRunner, Shooter,
  Flanker, Approacher, Regainer, MeleeAttacker, Released.
- **Tokens.** The AccurateShot tokens ration what hits the player: at most `accurateShooters`
  (+ difficulty `extraShooters`) shooters that aim to hit; the rest shoot beside. A holder with no view
  of the target for a while loses the token to one that has it. The MeleeAttack token is the one that
  may swing.
- **Posts** (`Spatial/PostQuery.h`): cover, shoot, flank and watch posts scored around the fight.
- **Flank / approach / regain.** A Flanker goes round by a route outside the combat vector; an
  Approacher pushes forward to a post nearer the target; a Regainer moves to a post with a view of the
  last known place of a target that was lost.
- **The melee ring.** Blade fighters that wait their turn take a place on a ring 2.5 to 3.5 m from the
  target, spread out by bearing (nobody takes the attacker's side); the token holder closes to
  `attackRange` 1.6 m and swings (§9).
- **The hunt statuses.** One `TargetStatus` per group of NPCs in contact about a subject: Combat while
  it is fought and for `combatHold` 15 s after the target is lost, then Hunting, then Rest after
  `huntTime` 60 s without a sign. A shout, report, radio or alarm about the subject links the statuses
  of the sender and the receiver; two groups that never spoke keep theirs apart. The last known place
  does not run out while a checker is on its way to look at it: the fight waits for the check to end
  (Checked, or the place found empty), at most `checkMaxTime` 20 s.
- **The share.** An NPC in Combat with a target for more than 1 s passes the target to the friendly
  fighters within 7 m that it has a clear eye-to-eye line to, 0.5 s apart. The receiver joins Combat at
  full detection with the sender's records as they are. Shouts and reports reach friends only
  (`CombatCoordinator::Friends`).
- **The alarms.** A rung bell keeps its area on alert for 180 s (`AlarmTime`); the reserves of a bell
  are called once.
- **The walker claims** (§5) and **the bark spacing** (who may speak when).

### The hunt

While the status is Combat the search **presses on**: claims lean toward where the target really is
by up to `pressBias` 8 (fading over 20 m, never within 3 m of him, never within `claimSpacing` of
another searcher), a searcher moves on after a short look (`pressDwell` 0.5 s), and the press order
(`NpcOrder::press`) makes `SearchSkill` run at chase speed.

When the status drops to Hunting the same search **walks**: walk speed, walk gait, claims leaning less
(`huntBias` 4 over 20 m), looking over what the target could have walked to (`huntRadius` 30 m), the
centre drifting toward the truth each time the map widens (`huntDrift` 20 m). A hunting searcher that
comes no nearer its claim gives it up (`huntStuckTime` 2.5 s). The meter for the subject drops to
yellow (§4): the group is searching, not seeing.

## 7. Civilians

A civilian (`profile.panics`) has one plain state: panic. There is no fear meter, no morale.

- **Panic.** `NpcMind::StartPanic(from)` starts one after a delay that grows with the distance:
  0.25 s + 0.03 s/m + a random up to 0.35 s. One scream at the start (it panics the ones who hear it).
  Friendly gunfire within 25 m panics civilians too — a guard's shots are not what a civilian runs
  from, but a fight near it is.
- **The calm.** The panic ends `CalmAfter` = 20 s after the last danger. The danger stays fresh while
  the one it fears is in view, or a hunt or fight for him is active, or a fight it heard guards fire in
  is active. A civilian panicked only by contagion (no danger it knows of) stands and faces the area.
- **The flee field.** The Panic situation (`Combat/SituationCivilians.cpp`) builds one `FleeField`
  (`Spatial/FleeField.h`) against the danger: a cost field over the nav cells where cells in the
  danger's sight are heavily worse, near cells worse, and distance from the danger is worth something.
  Runners follow it to places far enough away (`farStart` 35 m, +10 m per heard shot), through hidden
  ways; a crowd takes another way round a choke than the first runners did (congestion); a runner that
  is stuck breaks out where it stands; one that arrives cornered keeps out of sight and still. The head
  glances back at the danger now and then while it runs.
- **The report.** A civilian that identified a culprit or found a body is a witness. It never moves
  toward the danger to report: it runs for safety first and tells a guard in person once it
  is safe — 12 m from the danger and out of its sight for 3 s, or a guard comes within 6 m of it, or a
  guard stands on the way it runs anyway (`ReportSkill::SafeToReport`). The report itself is the Mind's:
  face to face, within reach, both stand (§10).

## 8. The dog

`npc_guard_dog` (`NpcDog.cpp`): faction watch, fast (walk 3.0, run 7.0), sharp (acuity 1.5), small
capsule, head turns ±20°, no reports, and it never ragdolls (`knockedDown = false`).

- **Follow.** The map key `owner` names the NPC it follows (a targetname; the id is found lazily in
  `NpcDog::Owner`, since `Entity::Start` is not virtual). The `follow_owner` skill (want 15) keeps it
  close behind the owner while he walks his round.
- **Defend.** There is no special defence code: when the owner is fired on, the fight is shared through
  the existing share (§6) — the dog is a friendly fighter within the share radius with a clear line, so
  it takes the target over at full detection and goes for the shooter with its bite (clip `attack`,
  8 damage, timed from the clip's events like any blade, §9). Shouts and reports reach friends only, so
  a bandit's shout cannot turn the dog against its own owner.

## 9. Pain and melee timing

### The knockdown rule and the one stun

- A bullet does nothing to the body but the ragdoll of a calf hit (`calf_l`, `calf_r`) or more than 50
  damage (`NpcBase::KnocksDown`). Anything else: no reaction (the old code).
- Any other hit of 3+ damage (`PainDamage`), a parried blow, a broken guard: `StartPain` — the action
  is dropped and the stun clip plays whole. One stun clip; there is no pain ladder, no poise.
- A hit while the stun plays does not restart it. `painUntil` is measured from the clip after it starts
  (`MeasurePainClip` reads the animation's remaining time); a 1 s fallback with a dev log when there is
  no stun clip. The guard stun clip is 3.2 s.
- The dog never ragdolls; it takes the stun like everyone else.

### The melee timing

One melee attack (the slash; the kick for gunmen, the bite for the dog), timed from its clip, played at
normal speed — no slowed wind-up. `NpcMelee::TimeTheBlow` reads the clip's events after the clip starts:

- the first event named `attack_*` is the hit frame, or `attack_start`..`attack_end` when the clip
  marks both (the dog's bite);
- the blow commits 0.18 s (`CommitLead`) before the hit — from the commit the NPC no longer turns;
- the blade is live from 0.1 s (`ActiveHalf`) before to 0.1 s after the hit, sweeping an arc in front
  of it each frame;
- the swing ends with the clip.

The `hit` field of the attack stays as the fallback for a clip with no events. A parry stuns the
attacker; a block stops the blow unless it goes through a block (the kick).

## 10. Messages and threading rules

### Messages

An NPC never writes another NPC. It queues messages and requests in its outbox on its own thread; the
`CombatCoordinator` collects them on the main thread and puts what is for the others into their
inboxes. What a message carries is what the sender knew: records keep their own time and the receiver
never gets more (a told record keeps 0.8 of the teller's certainty).

| Kind | Reach | Delay | Notes |
|---|---|---|---|
| Shout | 15 m, walls muffle it like sounds | 0.4 s | a bark plays; at most once per 6 s per subject |
| Report | 2.5 m, face to face | 2 s | both stand and listen; to one named receiver |
| Radio | 100 m, walls do not matter | 1 s | the sender's faction in reach; officers |
| Alarm | the area of its alarm point (60 m default) | instant | the bell; the area goes on alert |
| Share | 7 m, clear eye-to-eye line | — | the fight hand-over, §6 |

The sender must still be able to act when the delay ends, or the message is dropped. Shouts and reports
reach friends only.

### Threading

- A worker (`AsyncUpdate` → `UpdateBrain`) writes only its own NPC.
- Other NPCs and the coordinator are reached through the outbox/inbox queues; the main thread drains
  them in `LateUpdate`, after every NPC's update.
- Hits arrive on the main thread and go into `pendingHits` under `hitMutex`; the Mind takes them on the
  worker thread.
- Physics and stance changes happen on the main thread only.

## 11. Debugging and tests

- **`-ai_test`** runs the automated scenarios headless (`GameStart.cpp` → `AiTest::InitFromArguments`).
  More flags: `-no_map`, `-ai_runs N`, the filter list.
- **`Debug/AiTests/run_ai_tests.ps1`** runs the suite and reports:
  `.\run_ai_tests.ps1 -Filter sense,combat` (tiers or scenario names), `-Runs 5` (repeat each scenario;
  the random generators are not seedable). It fails the run on a new crash dump.
- **Scenarios** live in `Debug/AiTests/Scenarios/`, one file per tier: Sense, Stealth, Social, Body,
  Combat, Civilian, Factions, Infighting, Tasks, Panic. `ScenarioList.cpp` registers every tier.
- **Traces and results** go to `SaveData/ai_tests/`: `summary.log`, `result.json`,
  `last_scenario.log` (the last scenario's log) and `trace_<scenario>.csv` (the probe's per-frame
  trace: meters, skills, positions).
- The coordinator keeps a bark log (`BarkLog`) and the pending message count for the tests to read.

## 12. Changelog

One line per change, from the plan's Update sections and the commit dates.

- 2026-12-13 — Phase 0: tuning, gore profiles, schedules, HUD icons and inventory models are read only
  while the level loads; every entity an NPC spawns is preloaded in LoadAssets (41cd30ce1).
- 2026-12-13 — Phase 1: the vampire layer, reputation, fear and morale, dodges, feints, NPC throws,
  VIP escorts and safe rooms are gone; civilians get the plain panic state (d583b2593).
- 2026-12-13 — Phase 1 (1D): missing squadmates, WatchedObject, area floors and bark priority are gone;
  the coordinator keeps the rung alarms ({centre, radius, until}, 180 s).
- 2026-12-14 — Phase 2A/2B: the archetypes are C++ classes and every tuning number is in code; the json
  tuning and the roles go; `entities.ent` gains the nine classnames above (the dog with `owner`).
- 2026-12-14 — Phase 2C: the guard dog follows its owner (`follow_owner`); its defence comes through
  the existing share — no extra code; shouts and reports now reach friends only (93eeacf2d).
- 2026-12-14 — Phase 3A: the old folder shape is back — one `NpcBase` class, Detection/Skills/Body/
  Combat folders, the director renamed `CombatCoordinator` (312bee6bb).
- 2026-12-14 — Phase 4: hostility by faction (watch and citizen neutral to strangers, bandit hostile);
  `area_zone` gains `factions` owners; the old crimes return (`Detection/NpcCrimes.h`) with
  `in_trouble`; one stun clip and the knockdown rule; melee timed from the clip's events; the pressing
  combat search and the walking hunt (382db6ee8).
- 2026-12-14 — Phase 3B: one `Investigation` class per NPC with the priority reasons, the walker claim
  in the coordinator and the LookAt for the others (ed47d780a).
- 2026-12-14 — Phase 3C/3D decided not done: moving the messages and the panic situation, and an
  ordered decision list, are large structural changes left for the user to decide.
- 2026-12-14 — The fight no longer gives up the last known place on the 5 s unconfirmed time while a
  checker is on its way to it: it waits for the check to end (Checked, or the place found empty) or
  for `checkMaxTime` 20 s, whichever is first.
- 2026-12-17 — The `suspicious` tag: a crouched player is eyed (head on him, meter to `eyeLevel` x
  identify, silently) within `eyeRange`; no crime reaction, and a crime from there identifies faster.
- 2026-12-25 — A stranger seen armed or trespassing who slips away is looked for: the confrontation turns
  into an investigation of the place. The guards who do not go keep watching him, and nobody turns away
  from him to report. A sound of somebody who was being eyed is no longer silent.
  Civilians look into a half-noticed trespasser instead of only noting it for a guard.
- 2026-12-25 — A witness with something to tell knows where every living guard is, seen or not
  (`CombatCoordinator::TellWhereTheGuardsAre`). It runs to the nearest one that is safe to go to, and leaves
  one it cannot get to for another.
- 2026-12-25 — Trespassing uses the whole meter and is no reason to shoot: guards follow, chase and hunt a
  trespasser, civilians ask him to leave and then call a guard, and `noticeTrespass` turns it off for a civilian.
