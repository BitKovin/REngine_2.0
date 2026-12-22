# ShooterGame Combat Redesign — Full Design & Handover Document

**Core Goal:** Transform `ShooterGame` from flat, Quake-style backpedaling into an aggressive, vertical combat system that carries itself even inside wide, simple arenas—without relying on complex level design.

**What Already Works (Keep & Build Around):**
- **Left-hand Crucifix Parry:** Grounded, visceral, readable, and already the standout moment in combat.
- **Heavy Ragdolls & Blood Feedback:** Physical reactions and explosive knockback (already visible with the heavy rifle/dynamite) sell momentum and impact.
- **Gritty Dark-Fantasy / Western Tone:** Matches well with *Iron's Arms & Artifice* weapon silhouettes, arcs, and tactile reload/refund feedback.

---

## 1. Design Pillars & Reference Mapping

Every reference chosen solves one specific weakness from the current build:

| Reference | Specific Problem It Solves | How It Applies to `ShooterGame` |
| :--- | :--- | :--- |
| **Deadlock — Silver's *Boot Kick*** | Wide, flat rooms make wall-jumping and sliding feel useless. | Turn *enemies themselves* into vertical launchpads. Kicking an enemy launches you back and upward (with look-angle influence) so mobility works anywhere. |
| **Deadlock — Paradox's *Kinetic Carbine*** | Fast falling speed makes mid-air shooting frustrating and inconsistent. | Automatically damp downward velocity and gravity for **`1–2s` *after* the heavy kick knockback finishes**—giving a smooth mid-air aiming window with **no extra Alt-Fire button**. |
| **Devil May Cry** | Enemies stay glued to the floor, turning fights into "walk backward and click." | Introduce a universal **`Launched`** low-gravity juggle state where landing shots keeps enemies suspended without requiring complex enemy air AI. |
| **Iron's Arms & Artifice (MC Mod)** | Current weapon bar has overlapping, tweaked-value guns (multiple pistols/revolvers and shotguns). | Give every gun a distinct visual silhouette and **built-in mechanical gimmick**—acceleration (`100% → 200%`), ammo refunds (`"Refunded 1 ammo!"` / `"Reloaded +4"`), glowing cyan/orange reticle arcs, and distinct punchy particle trails. |
| **Doom: The Dark Ages** | Mechanics feel disconnected (parry is cool, but doesn't feed the rest of your kit). | Build a **closed-loop cross-system engine**: parries refill Kick/Orbit charges and bank a **Blessed Round**, weapon buffs **persist across holstering and parries**, and pushing forward earns resources instead of retreating. |

---

## 2. Inputs & Two-Handed Control Layout

There is **no Alt-Fire button** for main weapons because **`RMB` belongs to the off-hand utility slot**.

- **`LMB` (Main Hand):** Primary weapons — **Six-Shooter**, **Lever-Action Shotgun**, **Clockwork Carbine**, **Artifice Arquebus**.
- **`RMB` (Off-Hand Utility):** Swappable between **Crucifix (Parry)**, **Sawed-Off**, and **Concussion Grenade Launcher**. Fires independently so you can chain launches or parries without switching off your main gun.
- **`Kick` (Tap / Hold):** Forward lunge kick (tap), third-person slow-mo orbital launch (hold near enemy), or surface slingshot (hold against floor/wall).
- **`Movement`:** Move, Jump, Slide/Dash, Air Groundslam (`Crouch` in air).

**Cancellation & Responsiveness Rule:**
- **`RMB` Off-Hand actions** cancel weapon recoil, reload, and swap animations cleanly so defense and launchers are always instant (avoiding the frustrating animation-lock queuing seen in some *Doom: The Dark Ages* melee combos).

---

## 3. Structural Combat Loop: Enter → Middlepoint → Exit

Most shooters only design the **Middlepoint** (*"shoot Enemy A until dead"*). In wide, flat arenas, that leaves dead time between targets (*kill A → walk to B → restart*). Every encounter in `ShooterGame` should flow as a continuous 3-beat phrase where the **Exit of Enemy A creates the Enter of Enemy B**:

1. **Enter (Create `Launched`):** Break the flat ground plane by applying **`Launched`** to yourself, Enemy A, or both via **Tap Kick**, **Heavy Surface Kick**, **Off-Hand Sawed-Off**, **Off-Hand Grenade Launcher**, or **Groundslam**.
2. **Middlepoint (Exploit `Launched` + Feed Systems):** Keep Enemy A suspended with **Main-Hand (`LMB`)** fire, weave in **Off-Hand (`RMB`)** launchers or grounded **Crucifix Parries**, preserve weapon buffs across swaps, and bank **Blessed Rounds** / **Kick charges**.
3. **Exit (Slingshot into Enemy B):** Convert finishing or leaving Enemy A directly into momentum or a launch on Enemy B via **Slow-Mo Orbit Bowling**, **Chain-Kick Lunge**, or **Meteor Slam**.

---

## 4. Core States & Physics Rules

### Universal `Launched` State (Player or Enemy)
Instead of separate "Kick-Mark," "Juggled," and "Airborne" debuffs, one unified **`Launched`** state applies to **both the player and enemies** whenever propelled by Kick, Surface Kick, Sawed-Off, Grenade Launcher, Bowling collision, or Meteor Slam:

- **When the enemy is `Launched`:** Lower gravity (~35–50% of normal). Every bullet/pellet hit refreshes their hang timer and clamps downward speed (`vy = max(vy, small_pop)`) so rapid fire pins them cleanly instead of knocking them into the skybox.
- **When the player is `Launched`:** Unlocks fast weapon swaps, triggers aerial gun bonuses, and feeds into the **1–2s post-kick slow-velocity float**.
- **When *both* are `Launched`:** Peak payoff—largest ammo refunds, highest damage bonuses, and float/momentum refresh on kill.

### Kick (Tap vs. Hold)
- **Tap Kick (Snap Opener):** Fast forward lunge on an enemy. Applies **`Launched`** to the target and pops the player slightly back and upward.
- **Hold Kick Near Enemy (Third-Person Slow-Mo Orbit):**
  - Within magnet range, time briefly slows (`~0.25–0.35x`, capped at `~0.6–0.9s` real time).
  - Camera eases in (`~0.08–0.12s`) to a **third-person orbital pivot centered on the enemy's chest** (radius `~2.2–2.5m`, with a wall-collision raycast/sphere-cast so it pulls inward near geometry).
  - Moving the mouse orbits the player around the enemy using standard FPS muscle memory: **whatever is directly behind the enemy under your crosshair is their launch vector.**
  - Pitch clamp (`~-25°` to `+55°`) lets you aim level for horizontal **Bowling Exits** into Enemy B, or downward to angle Enemy A sharply upward into an air juggle.
  - Highlight any **Enemy B** along the center ray so the player immediately reads the lined-up impact.
  - On release, keep the exact camera look direction as Enemy A rockets forward and you recoil back+up into your **1–2s post-kick float** already facing the impact.
- **Hold Kick On Surface (Arena Slingshot):** When no enemy is in magnet range, charging Kick into a **floor or wall** slams the surface and launches *you* into **`Launched`** along the surface normal (biased slightly toward your look direction). Kick the floor to rocket sky-high; kick a flat wall to slingshot diagonally across the room.
- **Post-Kick Float (`1–2s` Slow Velocity):** Once the heavy kick knockback arc finishes (crossing apex or dropping below a speed threshold), damp gravity and downward velocity for `1–2s` automatically. Pressing **Jump**, **Dash**, or **Slide/Crouch** cancels the float immediately.
- **Resource Link:** Regular **Tap Kick** and **Surface Kick** are always free. Gate the **Slow-Mo Orbit** behind 1–2 charges refilled on **Crucifix Parry** or airborne kills so slow-mo feels earned and tactical.

### Persistent Weapon & Resource States (*Doom: The Dark Ages* Style)
- **Blessed Round:** Earned from a grounded **Crucifix Parry (`RMB`)**. Persists across weapon swaps and empowers whichever `LMB` shot you fire next.
- **Clockwork Heat / Acceleration:** Persists when holstered or while parrying so weaving combos never resets your ramp-up.

---

## 5. Off-Hand Utility Tools (`RMB`)

| Off-Hand | Role | Mechanics & Cross-System Synergy |
| :--- | :--- | :--- |
| **Crucifix (Parry)** | Defense → Offense | Stays grounded and weighty (does **not** awkwardly launch enemies upward). Falter-staggers the attacker, breaks Heavy armor/poise so they become launchable, **refills Kick/Orbit charge**, and **banks 1 Blessed Round** for your next `LMB` shot. |
| **Sawed-Off** | Close-Range Launcher | Heavy scatter blast that applies **`Launched`** to grounded enemies, bumps already-`Launched` enemies higher (sets up Grenade Launcher direct hit), and pushes an airborne player back/up. |
| **Concussion Grenade Launcher** | Arena & Combo Launcher | Low direct damage, minimal/no self-damage so it works freely for mobility. Splash applies **`Launched`** to you and nearby enemies. **Direct hit on an already-`Launched` enemy triggers a Super-Launch** (`1.5–2×` upward impulse, extended hang, crisp hitstop ding; give grenades a slightly generous hitbox against `Launched` targets). |

---

## 6. Main-Hand Arsenal (`LMB`, 4 Non-Overlapping Weapons)

Replaces the duplicate pistol/revolver and shotgun slots with 4 distinct *Iron's Arms & Artifice*–inspired weapons:

| Slot | Weapon | Base `LMB` | When Player or Enemy Is `Launched` | With Blessed Round (from Parry) |
| :--- | :--- | :--- | :--- | :--- |
| **1** | **Six-Shooter** | Punchy high-damage single shot (replaces pistol, dual pistols, duplicate revolver). | Bonus damage + **refunds 1–2 bullets** directly into the cylinder (extra refund if *both* are `Launched`). | **Fan-Burst:** Fires 3 rapid rounds in 1 click; auto-reloads on kill. |
| **2** | **Lever-Action Shotgun** | Crisp mid-close pump/lever blast with strong rhythm & knockback (main shotgun). | High-impact juggle pop that **keeps `Launched` enemies suspended** with tighter spread for airborne hits. | **Armor-Shatter Slug:** Breaks Heavy poise & applies **`Launched`** even to **Brutes**. |
| **3** | **Clockwork Carbine** | Ramps fire rate on consecutive hits (`100% → 200%`), **keeps heat when holstered**. | Pins **`Launched`** enemies mid-air and grants slight player hang boost on hit. | **Instant Overclock:** Jumps straight to `200%` RPM + ammo refund for 2s. |
| **4** | **Artifice Arquebus** | Slow, heavy piercing round. | **Air-Rite Crit:** Massive damage when player or target is `Launched`; kills trim Kick cooldown & drop HP/armor. | **Rail-Pierce:** Instant piercing beam through a line of enemies. |

---

## 7. Exit Mechanics (Bridging Target A → Target B)

- **Bowling Exit:** Orbit-kick or direct-hit Grenade Launcher Enemy A into Enemy B. On collision, Enemy A detonates in a concussive pop that damages and applies **`Launched`** to Enemy B and nearby foes.
- **Chain-Kick Lunge:** Killing an enemy while either you or the target is **`Launched`** opens a short window where your next Kick gets extended lunge range and snaps smoothly toward the next enemy in your crosshair cone.
- **Meteor Slam:** Pressing Groundslam (`Crouch`) while **`Launched`** drives you straight down (spiking any nearby airborne enemy with you), releasing a wide shockwave that applies **`Launched`** to nearby grounded enemies.
- **Launch Chaining:** Killing a **`Launched`** enemy while you are also **`Launched`** refreshes your float/momentum window so you can transition directly to the next target without touching the floor.

---

## 8. Enemy Roles (Minimal AI Required)

| Enemy Role | Behavior | Launch & Parry Rules |
| :--- | :--- | :--- |
| **Fodder (Cultists)** | Low weight, rushes in or holds simple positions. | `Launched` immediately by Tap Kick, Sawed-Off, or Grenade Launcher splash. |
| **Heavy (Brutes)** | High poise, forces you to engage instead of backpedaling. | Resists basic launch until staggered by **Crucifix Parry**, **Armor-Shatter Lever-Action**, or **Heavy Kick / Grenade Launcher**. |
| **Ranged** | Fires slow, readable projectiles. | Parryable mid-ground or mid-air to earn **Blessed Rounds** and **Kick/Orbit charges** remotely. |

---

## 9. End-to-End Combo Examples (Inside Flat Box Arenas)

### Example 1 — *The Bowling Alley (Orbit Exit → Super-Launch)*
1. **Enter:** Hold Kick into the floor to launch yourself across the flat room toward **Cultist A**; fire **Off-Hand Sawed-Off (`RMB`)** on approach to pop A into **`Launched`**.
2. **Middlepoint:** Hold Kick near A → snap into **third-person slow-mo orbit** → sweep mouse until **Cultists B & C** line up and highlight behind A.
3. **Exit → Next Enter:** Release Kick → **Cultist A** rockets into **B & C**, detonating them into **`Launched`**, while you recoil into your **1–2s post-kick float**. Swap off-hand to **Grenade Launcher (`RMB`)** and direct-hit **B** for a **Super-Launch**, then finish B & C in mid-air with the **Six-Shooter** while refunding rounds straight into the cylinder.

### Example 2 — *The Brute Breaker (Parry → Armor Shatter → Air Execution)*
1. **Enter:** A **Heavy Brute** pushes straight at you (resists basic Tap Kick or Sawed-Off). Stay close instead of backpedaling.
2. **Middlepoint:** Time **Crucifix Parry (`RMB`)** on his melee swing → grounded falter, strips poise, **refills Kick/Orbit charge**, and **banks 1 Blessed Round**. Immediately fire **Lever-Action (`LMB`)** → consumes the Blessed Round as an **Armor-Shatter Slug**, launching the Brute into **`Launched`**.
3. **Exit:** Follow up with a **Tap Kick** or **Grenade Launcher direct hit (`RMB`)** for extra height, then swap to **Artifice Arquebus (`LMB`)** during your **post-kick float** for an **Air-Rite Crit** kill—trimming Kick cooldown and dropping HP/armor for the next engagement.

### Example 3 — *The Zero-Ground Herd Loop (Carbine State Carryover)*
1. **Enter:** Fire **Concussion Grenade Launcher (`RMB`)** at the floor between 3 cultists → launches you *and* all 3 cultists into **`Launched`**.
2. **Middlepoint:** Shred the nearest cultist with **Clockwork Carbine (`LMB`)**, climbing to **`200%` acceleration** while keeping them pinned in mid-air.
3. **Exit:** Press **Crouch (Meteor Slam)** mid-air → spikes straight down, creating a shockwave that launches nearby grounded enemies. Because **Clockwork Carbine heat persists**, you immediately rise/parry the next swing with **`200%` acceleration** still live.

---

## 10. Diegetic Feedback & First Graybox Prototype

**Visual & Audio Cues (No UI Clutter):**
- **Gold cross flash** near crosshair when a **Blessed Round** is banked.
- **Blue/orange reticle arc** (*Iron's Arms & Artifice* style) for **Clockwork heat** and **ammo refunds** (plus crisp refund audio chime).
- **Red ring / subtle glow** on **`Launched`** enemies so players immediately recognize **Grenade Launcher direct-hit** opportunities.
- **Target outline** on any **Enemy B** sitting behind your locked target during **Slow-Mo Orbit**.
- **Metallic rising pitch** on consecutive airborne juggle hits.

**Recommended First Graybox Test (Single Flat Room):**
1. **Kick Controller:** Tap Kick + Hold Kick slow-mo third-person orbital camera (with wall raycast + pitch clamp) + Surface Kick + `1–2s` post-kick slow-velocity float (cancellable by Jump/Dash/Crouch).
2. **Launcher Combo:** Off-hand **Sawed-Off** (`Launched` starter) → Off-hand **Grenade Launcher** direct-hit **Super-Launch** with generous airborne hitbox.
3. **Juggle & Refund Loop:** Main-hand **Six-Shooter** (ammo refund on `Launched`) and **Lever-Action Shotgun** (juggle pop + poise break on Blessed Round) plus grounded **Crucifix Parry** feeding Kick charge and Blessed Round.