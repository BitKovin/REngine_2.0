# StealthAction: mechanics for level design

Draft, worked out from the game's code on 2026-12-24. Please correct it. "(?)" marks what I guessed; everything else stands in the code.

## Player
- First person, vertical field of view 65 degrees.
- 1.8 m high, eyes at 1.6 m, crouched 1.1 m, radius 0.4 m.
- **Levels are built for 6-7 m/s** (your decision of 2026-12-25; the code of 2026-12-24 has 7 walking, 7.5 running), crouched 2.5 m/s. That is fast: distances feel half as long as they are.
- People are 1.75 m high. Space is built 1.5 times, doors 1.3 times bigger than life; steps, rails and furniture stay real (`scale` in profile.json).
- Steps up 0.4 m. Jumps 1.33 m high and 4.7 m far. Pulls up onto edges between 0.3 and 2.5 m above the feet.
- Climbs ladders and pipes (`trigger_ladder`), 4 m/s. Crouches through low openings. Can jump off walls, but no way may depend on that.
- Falling does no damage, but landing is heard 6 m away.

## Being seen
- A calm guard sees 25 m far, 30 degrees to each side; 8 m far to the side (100 degrees), weakly. Alarmed 30 m, in a fight 40 m. Civilians notice more slowly, officers faster.
- Up to 6 m a guard sees fully, further away less and less: at 25 m only a fifth. Running is noticed most, crouching still least. In the dark guards notice at 0.6 of the speed.
- A guard first looks up, then walks to the place, and only then knows who it is.
- Heard: footsteps 8 m, landing 6 m, scream and blades 15 m, breaking glass 20 m, the shot of the player 20 m (the silenced pistol too, for now), the shot of a guard 40 m, explosion 60 m. The table also has a thrown thing (10 m), a quiet shot (10 m) and a door (6 m), but nothing makes these sounds yet.
- Each wall on the straight line takes 6 m off, three walls at most.
- **Alarm spreads by shooting:** a guard who hears a friend shoot runs to him and joins in. A shout carries 15 m, an officer's radio 100 m through everything, a bell 60 m unless its `radius` says otherwise. So the guards of two places need more than 40 m of sound between them.
- A body in the dark is found only from 4 m; in the light from afar.
- After a fight guards search; they are calm again after about a minute without news.
- No disguises.

## Places
- `area_zone` with `type`:
  - `public`: strangers are fine.
  - `restricted`: a stranger is warned, led out, then attacked if they stay.
  - `hostile`: a stranger is attacked when recognised.
- `factions`: whose place it is. `access`: who may be there. `allow`: what is no crime there (`brandish`, `assault`, `bodyCarry`).

## People
- `npc_guard` (gun), `npc_guard_melee`, `npc_guard_hybrid`, `npc_officer` (radio): the watch. They leave strangers alone in public places.
- `npc_bandit`, `npc_bandit_melee`, `npc_bandit_hybrid`: the mob. **They attack every stranger they recognise, also on a public street.** So a level with legal places may have them only where they cannot see legal ground; bouncers and staff the player meets in legal places have to be `npc_guard`. (?) Is that how it should be, or will the mob get a peaceful side?
- `npc_civilian`: panics, runs, and tells a guard later. `npc_guard_dog`: follows its `owner`.
- Patrols: a chain of `nav_point`, each with `waitTime`. Other things to do: `task_smoke`, `task_chair`, `task_chat` (two of them, partners).
- `alarm_point`: a bell a guard runs to; it alarms everybody within its `radius`.
- **People do not open doors.** Only the player does, for now: a `func_door` blocks their way. A round must not need a door. Between open and private ground the door stays all the same, or somebody stands in the opening; the round is changed instead.

## Doors, keys, objects
- `func_door`, opened by a `trigger` when the player comes near, closed when they leave. It will be replaced by a proper brush door later. No `env_door`.
- Locked: `trigger_key_multi` with `requiredKeys`. Keys lie in the level: `item_key_red`, `_blue`, `_green`, `_secret`, `_special`. Five different locks per level at most.
- Guards understand carried and knocked out bodies (they wake after 45 s), but the player has no move yet to knock out, to carry or to throw. There are no lockers or boxes to hide bodies in: rooms behind a `func_door` and dark corners do that job.

## Planned (decided on 2026-12-24, not in the game yet)
- **Lockpicks and explosives open doors** (2026-12-25). In the level: a door with a lock plate takes the key, a pick or an explosive; an iron one the key or an explosive; a bolted one (no handle on that side) an explosive, or it is opened from its own side. (?) A pick takes about 8 s; the explosion is heard 60 m away.
- **Vampires have to be finished.** Killing one is not enough: afterwards the player has to finish them at the body. Everywhere a vampire can fall, the level needs a way to the body, time beside it, or an empty place next door to take it to. (?) It takes a few seconds, an unfinished one gets up again, the body can be moved first. No dismemberment.
- **Pass** (badge, invitation): an inventory item that lets the player into one staffed part. One or two in a level at most, only where it has a purpose, with several ways to get it. Every place it opens can also be reached without it.
- **Pushing people over an edge** (railing, roof, ledge). One tool among others: a level uses edges it has anyway and never depends on them. (?) How high it must be, and whether a vampire still has to be finished below; I assume yes.
- **Moving a body.** A place for a kill then needs an empty private place next door that is reached on foot. (?) Not over ladders, climbs or crawl ways.
- **Guards who follow a target.** His round needs rooms where they wait outside, with a second way in for the player.
- **More quiet ways to kill**, such as a knife. The silenced pistol exists; its shot is still heard 20 m away.

## The end of a level
- `logic_level_end` when it is triggered. (?) There is no entity yet for "target" and "object to take": the target is a named person, the object a thing at a named place, until the game has them.
