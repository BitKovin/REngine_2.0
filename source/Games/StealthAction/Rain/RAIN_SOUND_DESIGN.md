# Rain sound: what the rain system tells FMOD

Status: design draft (2026-12-19), not implemented. Companion to `RAIN_DESIGN.md`. The rain system computes a few
numbers every frame and hands them to two FMOD events; all sound content and curves live in FMOD.

## 1. What rain sounds are made of

| Source | Where it is | Character |
|---|---|---|
| Impacts on surfaces (the bulk) | every exposed surface around the listener | depends on the material: stone hiss, metal/glass ping and drumming, soft patter on dirt and wood, rustle on foliage, bubbly plops on water |
| Distant wash | everything beyond ~15 m | broadband hiss: thousands of impacts blurred together |
| Close detail | the first few metres | single drops you can tell apart |
| Roof above | the roof over a sheltered listener | drumming on the roof's material, louder the closer the roof is |
| Muffled outside | rain behind walls | low-passed and quieter, loudest through doors and windows |
| Drips and runoff | eaves, gutters, edges | local, out of scope here (later: emitters at edge cells) |
| Falling drops | the air | practically silent |

So rain sound is "how much exposed surface can I hear, how far away, made of what, and from where".

## 2. The two events

* **2D bed** (`Rain/Bed`): the space the listener stands in. Open rain when outdoors, roof drumming and muffled outside
  when sheltered. Never positioned.
* **3D direction** (`Rain/Direction`): only when the audible rain comes from **one distinct direction** (a doorway, a
  window, the open side of a porch). Placed at a **constant distance** from the camera along that direction, so FMOD's
  distance attenuation plays no part (min distance above that constant); its loudness comes from the game. Its
  spatializer width is automated from 180° down to 30° as the direction gets more distinct.

`RainIntensity` (0..1) is an FMOD **global parameter**, so it drives the timbre (drizzle to downpour) of both events
without using an event parameter slot.

Event parameters (all 0..1 unless noted):

| Event | Parameter | Meaning |
|---|---|---|
| Bed | `Exposure` | audible, non-directional rain power (section 4) |
| Bed | `Muffled` | rain power behind walls nearby: drives the low-passed outside layer |
| Bed | `Roof` | roof drumming level: roof exists over the listener, closer = louder |
| Bed | `RoofMaterial` | labeled: Stone, Ping (metal/glass), Soft (wood), Grate |
| Direction | `Volume` | directional rain power (section 4) |
| Direction | `Softness` | share of soft/foliage impacts in that direction (0 = hard) |
| Direction | `Water` | share of water impacts in that direction |

That is four parameters on the bed, three on the direction event. If the sound designer prefers three, the roof moves
into its own 2D event (`Rain/Roof`: `Roof`, `RoofMaterial`). The bed's own surface mix (soft/water) can be added later
the same way as the direction event's; start without it.

## 3. Probes: where the listener can hear rain

### 3.1 The rays
From the listener (the camera, where the FMOD listener is) a fixed fan of directions in **world space**:
32 azimuth sectors × 2 tiers (0° and +40° elevation) + 1 straight up = 65 rays, each up to `R = 30 m`.
World space, so turning the camera needs no new probes (FMOD pans the 3D event).

Each ray is one physics line trace (world and dynamic bodies, so a closed door blocks it; no characters). It stores
the **free distance** `d_i` (to the first hit, or R) and the **listener position `P_i` it was traced from**.

### 3.2 Spread over frames, but the answer is instant
* **Budget:** about 7 traces per frame, so the whole fan refreshes every 10 frames.
* **Order:** each frame trace the rays with the largest `|P_now - P_i| + age_i` first, so after a move the rays that went
  stale fastest refresh first.
* **Burst:** trace the whole fan within 2 frames when (a) the listener's own cover cell flips between sheltered and open,
  or (b) the listener moved more than 0.75 m since the last full sweep. 65 traces in a frame are still cheap.
* **Stale correction every frame:** a ray traced from `P_i` and used from `P_now` gets
  `d_i' = clamp(d_i - dot(P_now - P_i, dir_i), 0, R)`. Walking toward a wall shortens it at once; walking away
  lengthens it. Exact for walls facing the ray, approximate at door edges until that ray is re-traced (≤ 10 frames).
* **Everything else is evaluated every frame from the cover cache** (section 3.3), which costs no traces. So exposure,
  surface mix and direction react on the frame the listener moves; only occlusion detail lags, by at most 10 frames.

### 3.3 Marching a ray through the cover cache (CPU only, every frame)
Step along each ray from the listener, `Δr = max(0.5 m, 0.1 r)` (fine cover cells near, mid cells beyond ~24 m).
At each sample point `S`:
* Look up the rain column under `S` (`RainCover`, rain space). It is a **source** when the cell is a known hit, not a
  ceiling, and rain reaches the height of the ray there (`landY ≤ S.y + 0.5`): the air at `S` is in the rain, so the
  impacts below it are in the same open volume as the ray. Otherwise (unknown, ceiling, roof above S) it is silent for
  this ray.
* The source is the impact point `Q = (S.x, landY, S.z)`; its distance from the listener is `r_q = |Q - P_now|`.
* Its power: `w = Ω_t · Δr / max(r_q, 1 m) · q(surface)`, where `Ω_t` is the ray's share of the sphere (azimuth sector ×
  tier band) and `q` the loudness of the surface kind:

  | RainSurface | q |
  |---|---|
  | RS_DRY (stone, tile) | 1.0 |
  | RS_PING (metal, glass) | 1.6 |
  | RS_WATER | 1.2 |
  | RS_SOFT (dirt, wood) | 0.6 |
  | RS_FOLIAGE | 0.8 |
  | RS_GRATE | 1.3 |
  | RS_NONE | 0.3 |

  The `Δr / r` form is an infinite plane of impact sources with 1/r² spreading: each ring of ground adds equal power per
  doubling of distance, so near ground dominates but the far field still counts (the wash).
* Samples **before** `d_i'` add to the ray's audible power `A_i` (and to its per-kind sums); samples **after** it (behind
  the wall) add to its occluded power `O_i`.

### 3.4 Roof
From the listener's own cover cell and its 3×3 neighbours (no traces): when the cell is sheltered by a hit above the
head (`landY > headY`), the roof top is at `landY`, its material is the cell's surface kind.
`Roof = coverage × 1 / (1 + h / 2 m)`, with `h = landY - headY` and `coverage` the fraction of the 3×3 cells sheltered at
a similar height (±0.5 m). Under several floors the rain lands on the top roof far above, so `h` is large and the
drumming quiet, with no special case.

## 4. Loudness and direction

### 4.1 Totals and normalisation
`A = Σ A_i` (audible), `O = Σ O_i` (occluded). `A_ref` is `A` for an open field (every sample a stone source), computed
once by the same marcher. Fractions sent to FMOD are **power fractions** (`A / A_ref` and so on, clamped to 0..1); the
FMOD volume curves should be shaped like `dB = 10 · log10(max(x, 0.0001))` (0 dB at 1, -40 dB floor), so a doorway
that lets in a quarter of the open field's power sounds about 6 dB quieter, as it should.

### 4.2 One distinct direction
Sum the audible power per azimuth sector (both tiers): `a_k`, 32 values. Slide a 90° window (8 sectors) round the
circle and take the window with the most power, `A_win`. **Peakiness** `Pk = A_win / A` (0..1):
* open field: `Pk ≈ 0.25`; beside a wall outdoors (half-space): `≈ 0.5`; doorway or window: `0.8-1.0`;
  corridor open at both ends or two windows 90° apart: `≈ 0.5` (two lobes are not one direction, so no 3D).
* This is used instead of the length of the summed vector, because two openings 90° apart give a long vector that
  points at the wall between them; the window test calls that "not one direction".

Direction: the power-weighted sum of the window's sector vectors, plus the up-tier and straight-up rays' contribution
inside that azimuth (rain heard through a skylight comes from above). Normalised, world space.

### 4.3 Splitting the power between the two events
* `g = smoothstep(0.7, 0.9, Pk)`; directional power `A_dir = A_win · g`.
* `Volume = A_dir / A_ref`; `Exposure = (A - A_dir) / A_ref`. The power the 3D event takes is taken out of the bed, so
  stepping from the street into a doorway moves the rain to one side instead of making it louder.
* `Muffled = min(1, O / A_ref)`; FMOD applies the wall loss (low-pass, about -15 to -25 dB) in the event.
* Direction-event `Softness` = `(soft + foliage power) / A_win`, `Water` = `water power / A_win`, both from the window.
* Width: automate the spatializer width from `Volume` (or from `g`): 180° as it fades in, 30° at full.

### 4.4 Smoothing (sent values only; the probes are not smoothed)
* `Exposure`, `Muffled`, `Volume`, `Roof`: attack 40 ms, release 200 ms (opening up is heard at once, closing off does
  not flutter).
* Direction: exponential slerp toward the target, 60 ms time constant; frozen while `Volume` is near 0.
* The 3D event instance starts when `g` rises above 0.05 and stops after it has been below 0.02 for 1 s (hysteresis,
  no restarts).
* `RoofMaterial` switches only while `Roof` is below 0.1, or after it has held for 0.5 s.

## 5. Where it lives

* `RainSoundProbe` (Rain/): owns the ray fan, the per-frame march and the outputs; updated by `RainSystem` after the
  cover. Output struct `RainSoundState { exposure, muffled, roof, roofMaterial, dirVolume, dirVector, dirSoftness,
  dirWater }` plus `RainSystem::Intensity()` for the global parameter.
* FMOD binding (event instances, parameters, the 3D attributes at `camera + dirVector · 4 m`) is a thin layer on top,
  using the engine's existing FMOD wrapper; no engine change expected.
* Debug: a section in the rain settings menu drawing the rays (exposed segments, occluded segments, the winning window)
  and the parameter values; look-test fields so the numbers can be checked headless.
* Gameplay hook (later): rain masks noise for NPC hearing in proportion to `RainIntensity × (Exposure + Volume)` at the
  listener; for an NPC, the same march from the NPC's position (cheap: cover cache only, no probes).

## 6. Checks when implemented

| Scene | Expected |
|---|---|
| testgraph, open floor | `Exposure` high, `Pk` < 0.4, no 3D, `Roof` 0 |
| testgraph hut, standing in its open side, facing in | 3D on, direction toward the opening, `Exposure` lower than outside |
| testgraph hut, deep inside | `Exposure` near 0, `Muffled` > 0, `Roof` > 0, no 3D |
| test_interior rooms | everything near 0 (no rain nearby) |
| night.bsp covered structure | `Roof` > 0, 3D toward its open side |
| walking through a doorway at run speed | no gap and no jump: `Volume` and `Exposure` cross-fade within ~0.1 s |
| turning the camera in place | no probe refresh, values unchanged (only FMOD panning moves) |

Costs to measure: traces per frame (~7, bursts ~33), march time (65 rays × ~40 samples of cover lookups, expected
well under 0.05 ms).
