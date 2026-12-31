# Anim Graph: node-based character animation

The engine's equivalent of Unreal's Animation Blueprint, designed 2026-12-22. It is an engine module
(`source/Engine/AnimGraph/`), a separate Qt editor, and the animation of the StealthAction NPCs, its first real
user. The hand-written C++ animators stay and keep working beside it.

**Status (2026-12-23):** built in the worktree `F:/Git/SdlWasmEngine-animgraph` and merged into main: the engine side of phase
6 and the Clips and Body screens of the app (section 12.1), and of the graph what the guard of 7.7 needs, in the engine
and as the Graph screen of the app (section 12.2). Since 2026-12-31 all NPCs of StealthAction are animated by the guard's
graph (section 12.3). The node API was first tried out in a throwaway prototype (section 14).

This document is the contract. When something here does not match the code, or cannot be done as written, stop and
ask; do not guess a design decision.

| Section | What is in it |
|---|---|
| 0 | Rules for whoever implements this |
| 1 | What the user decided, and defaults nobody has objected to |
| 2 | Facts about today's code and models |
| 3 | How one frame runs |
| 4 | Writing a node |
| 5 | The character's side: variables, montages, notifies |
| 6 | What the graph can do |
| 7 | Values, math, rules and the event graph |
| 8 | Files, clip sets, child graphs, linked layers |
| 9 | Saving |
| 10 | Runtime |
| 11 | The editor: Anim Studio |
| 12 | Phases and their checks |
| 13 | Not in the first version |
| 14 | What was tried out, and what was not |
| A, B, C | Code of the prototype nodes, code of `PoseSmoother` and `FootLock`, list of the prototype checks |
| D | Everything Unreal's anim graph has, and what it is here |
| E | The details panel of every node, row by row |

---

## 0. Rules for whoever implements this

1. The API is made for people to use by hand. When a shorter engine implementation and a simpler node or call compete,
   the simpler use wins. A value is declared once; the editor, the files, the saves and the checks all work from that
   line.
2. Work phase by phase (section 12). A phase is done when its checks pass.
3. Work in a separate worktree (`F:/Git/SdlWasmEngine-animgraph`, branch `anim-graph`). Do not touch the StealthAction
   NPC before the `body-reaction` branch is merged.
4. Search the engine before writing a helper: `MathHelper.hpp`, `AnimationPose::` in `SkeletalMesh.hpp`, `Physics.h`.
5. Behaviour of every existing game stays as it is. A character uses a graph only when its code asks for one.
6. All file access goes through `FileSystemEngine::`. Files are loaded at loading time, never in the middle of play.
7. Unreal's source may be read to learn how a problem is solved. Never copy its code: it is under Unreal's own
   license.
8. Style: tabs, the existing braces, comments as plain sentences. `glm` vectors are not zero-initialised: write
   `vec3(0.0f)`.
9. New `.cpp` files also go into `source/Engine/Engine.vcxproj`. CMake finds them by glob.
10. Commit only when asked, never push.

---

## 1. Decisions

### 1.1 What the user decided (do not change these)

1. **Works like Unreal's Anim Blueprint**, with its main features, and an API that is easy for people.
2. **Editor:** a separate Qt app. It reuses the map editor's graph canvas and shows the real engine as its preview.
3. **Logic:** the graph has variables of its own, made in the editor, and code sets them by name. It is not attached to a
   character or a C++ class (changed by the user on 2026-12-23; it was a C++ class per character type). An event graph in
   rscript comes on top. Simple rules run natively, without a script.
4. **First user:** StealthAction NPCs. Development starts on a sandbox character; the NPCs switch after
   `body-reaction` is merged.
5. **Features of the first version:** state machines, blend trees, blend spaces, aim offsets, layered and additive
   blends, making a pose additive inside the graph, montages with slots, notifies, root motion, cached poses, mirror,
   look-at and IK (foot IK included), switches that keep the motion's inertia, linked graphs and layers.
6. **Variants:** clip sets and child graphs, both.
7. **Foot sync between clips is the job of blend spaces.** There are no sync groups elsewhere in the graph.
8. **The animation is updated inside the NPC's own code, like today.** No separate animation threading is built.
9. **Saves restore everything** (states, times, montages, variables), **except a blend that is running.** It does not
   need saving in most cases.
10. **Scale:** 100+ full NPCs, on desktop and web. The user expects no cost problem, the NPCs are built for many more.
    There is no separate crowd path and no measuring phase up front.
11. **Montage timing:** chosen per montage. The animation leads by default, or gameplay sets the clock.
12. **Old animators:** stay. Characters move over one at a time, only when the user decides.
13. **Motion matching:** only in the far future. The API must not block it.
14. **Debugging:** a live view of a running character. No recording and no scrubbing back.
15. **Foot locking is in the first version.** It takes the place of start, stop and turn-in-place clips; none are
    made.
16. **Anim Studio is also the tool for the models themselves:** animation events, hitboxes and the rest of the
    `.skmm`. It replaces the old `source/SkeletalEditor`.
17. **Float curves** on clips are in the first version.
18. **Look and handling of the editor:** on a par with Unreal's editors, but without walls of text and buttons. To the
    person using it, those are clutter (rules in 11.1).
19. **The hitbox and ragdoll editor becomes much easier to use** than the old one, and can test physically driven
    animation: a ragdoll that follows a clip, and hit reactions (11.3).
20. **Typed pins, like in Unreal's anim graph.** Poses and values are different pins and wires in the same graph, and
    math is done right there (section 7). The values are the existing visual scripting (rgraph); pose pins come on
    top of it.
21. **The rule of a transition is an expression** (7.5). No wire starts from nothing: the first state of a machine
    carries a mark (6.3).
22. **Checked against Unreal's full list** of nodes and features, so that nothing is forgotten (appendix D).
23. **Working before looking good.** Nothing is on a screen because it looks impressive, and examples use what the games
    really have, not invented variables and states (7.7).
24. **Every node has a details panel** with more properties than fit on the node (11.7, appendix E).
25. **Clips can be from other models** than the character's own (5.1).
26. **Comments in the graph and headings in the list of nodes**, as in Unreal. A node with a name of its own still shows
    what it is, so that one sees what it does (11.1).
27. **Enter ends the typing** in every field of the app.
28. **A blend space is an abstract thing: a space of playing animations.** It is not made for walking. Its axes mean whatever the
    author calls them (2026-12-23; before, one kind of three was built around moving right and forward).
29. **A graph is a file of its own**, opened, made and chosen like a model; the model is only what it is shown on (11.2).
30. **Additive in local and in mesh space**, with the base from a frame of the same clip or of another one, in the clip's file
    and as nodes: Make Additive with a pose and a base pose, Apply Additive (6.5). **Evaluate Clip** shows a moment of a clip.

### 1.2 Defaults that were proposed (no objection so far)

The user has read these and not commented on them. They may still change.

* Fields of a node are declared with a macro on the field, not in a separate describe function.
* The NPC writes the animation variables, as it does today. The graph does not read its owner.
* Graphs are made in files only. There is no C++ graph builder.
* Nodes that touch bones are written in C++, never in rscript.
* Root motion comes from montages only (6.8).
* Body reaction stays a layer after the graph, not a node in it.

---

## 2. Facts about today's code and models

| Fact | Consequence |
|---|---|
| `NpcBase::AsyncUpdate` runs on worker threads, several NPCs at the same time (`Level`, `ParallelFor`) | An anim instance may touch only its own data and shared data that never changes after loading |
| `UpdateAnimations()` runs before `PlaceTheMesh()` | Foot IK would use last frame's place. The two swap places (phase 8) |
| The NPC's animator is not updated at all while the mesh is not rendered | With a graph, `Update` runs every frame and only the pose is skipped (section 3) |
| The clip sampler gives root motion only when it also makes a pose (`roj::Animator::update`) | The graph's clip player reads the root track itself, in `Update` |
| `AnimationPose` is a hash map of bone name to `mat4`; every blend splits and rebuilds matrices | The graph has its own flat `Pose` (section 10) and converts at the edges |
| Clips already store flat tracks per bone (`EvaluatableClip`, `BoneTrack`), skeletons are flat and parent-first (`FlatSkeleton`) | The graph samples these directly |
| Clip events (`AnimationEvent`: name, time, three strings) live in the model's `.skmm` | They are the graph's notifies. No new place for them |
| Tasks play clips by name (`TaskPoint::PlayTaskAnimation`), melee and stuns by `NpcBase::PlayActionAnimation` | Playing a plain clip without making a montage must stay one line (`PlayClip`) |
| `npc/base.glb`: 21 bones; left and right bones have axes turned by exactly 180 degrees | Copying left to right gives broken poses. Mirroring goes through the bind pose (6.7) |
| Mirrored `walk_r` equals `walk_l` within 1.7 degrees on average, but half a cycle later. The same holds for `run_r` / `run_l` (4.0) | Mirrored clips must swap left and right foot contacts, or a blend space blends opposite feet |
| `crouch_l` is not a mirrored `crouch_r` (67 degrees apart) | Mirroring is chosen per clip, never assumed |
| The `weapon` bone hangs under `hand_r`; plain mirroring turns it by 101 degrees in the hand | The mirror table has a "keep in parent" list |
| Left foot is lowest at 0.18-0.20 of `walk` and 0.08-0.10 of `run` | Walk and run need foot sync, equal phase is not enough |
| NPC clips always play at normal speed (`PickLocomotionAnimation` only picks the clip). The feet of `walk` move at 1.5 m/s and of `run` at 3.5 m/s, but NPCs walk at 1.9 and run at 5.0 | The feet slide today. A blend space with speeds on its axes mixes the clips for the real speed (6.4); the rest is for foot locking |
| Measured from the foot contacts, m/s: `walk` 1.52, `walk_b` 1.18, `walk_l` 1.12, `walk_r` 1.16; `run` 3.51, `run_b` 2.56, `run_l` 2.81, `run_r` 2.79; `crouch_f` 1.18, `crouch_b` 1.16, `crouch_l` 1.04, `crouch_r` 1.12 | The points of a blend space are placed by measuring, not by hand (6.4). There are no diagonal clips; at 5 m/s only running forward keeps up |
| The NPC has no clips for aiming up, down or sideways, only `pistol_aim` | Its aim turns the spine (Turn Chain), as the game does today. An aim offset needs clips first |
| 30 models have hitboxes, but there are only 7 different setups. In 21 of them an arm or leg part is heavier than the part it hangs on by more than half; in 10 the left and right side differ | They were typed in by hand and copied. The editor builds, mirrors, copies and checks them (11.3) |
| `SkeletalMesh::CreateHitbox` does not use the mass of a hitbox, every part weighs 10 kg. `body-reaction` changes that | Until that merge, editing masses has no effect |
| The NPC skeleton has feet but no toe bones | The foot tilts as a whole |
| The dog has four legs of one bone each and no paw bones (`leg_fl`, `leg_br`, ...) | Foot IK cannot work on it. Its mirror pairs must be listed by hand |
| `body-reaction` adds `AnimationPose::ApplyTwoBoneIKInPlace` and foot plant detection (`StumbleClips`) | Reuse both after the merge instead of writing them again |
| Many rscript instances can be updated at the same time from several threads, each instance by one thread | The event graph can run inside `AsyncUpdate`. 200 instances on 8 threads gave the same values as on one, at about 0.3 microseconds per call |

---

## 3. How one frame runs

```
NpcBase::AsyncUpdate                              (worker thread, as today)
  TickTheController, UpdateBrain, movement
  PlaceTheMesh()                                  now before the animation
  UpdateAnimations()
    anim.speed = ...; anim.crouched = ...         the NPC writes the variables
    anim.Update(dt, mesh->GetWorldMatrix())       every frame, also off screen
        1. BeforeUpdate: a derived class writes its variables
        2. event graph (rscript)
        3. nodes: rules, states, clip times, weights, root motion
        4. listeners: notifies and montage ends
    if (rendered or forced)
        pose = anim.GetPose()                     nodes make the pose, only now
        body reaction, or paste it on the mesh
```

* **`Update`** is cheap and always runs. Off screen, clips, montages, notifies and root motion go on as if the NPC was
  seen.
* **`GetPose`** does the bone work. Whoever does not need a pose does not call it.
* Listeners run at the end of `Update`, on the thread that called it, so they can freely call `Play` or `Stop`. The
  same rules apply to them as to other `AsyncUpdate` code.

---

## 4. Writing a node

### 4.1 Three ways, from easy to powerful

1. **A sub-graph** made in the editor. No code. This covers most reusable pieces.
2. **A value function**: a free C++ function with `RS_PURE_FUNCTION` (it exists already). For math on numbers and
   vectors.
3. **A C++ node**, for anything that touches a pose.

### 4.2 A complete node

```cpp
class BlendByBoolNode : public AnimNode
{
	ANIM_NODE(BlendByBoolNode, "Blend By Bool", "Blends", "Switches between two poses", PoseKind::Any);

	ANIM_POSE_IN(whenTrue, "Pose when true", PoseKind::Any);
	ANIM_POSE_IN(whenFalse, "Pose when false", PoseKind::Any);
	ANIM_PIN(bool, value, "Which pose to show") = false;
	ANIM_SETTING(float, blendTime, "Seconds") = 0.2f;
	ANIM_STATE(bool, shown) = false;
	PoseSmoother smoother;

	void Update(const AnimUpdate& u) override
	{
		if (value != shown) { shown = value; smoother.Start(blendTime); }
		(shown ? whenTrue : whenFalse).Update(u);
	}
	Pose Evaluate(const AnimFrame& frame) override { return smoother.Apply((shown ? whenTrue : whenFalse).Evaluate(frame), frame); }
};
```

That is the whole node. Nothing else is edited or registered by hand. The editor lists it because the game executable
reports its nodes (`--dump-anim-api`, like `--dump-script-api` does for scripts).

### 4.3 The fields

| Macro | Meaning | In the editor | Saved with the game |
|---|---|---|---|
| `ANIM_POSE_IN(name, doc)` | a pose input | pin | no |
| `ANIM_POSE_LIST(name, doc)` | any number of pose inputs | pins with "add" | no |
| `ANIM_PIN(type, name, doc)` | a value: wired (7.1) or typed in on the pin. The node just reads the field | pin with the colour of its type | no |
| `ANIM_SETTING(type, name, doc)` | a value set once in the editor | side panel | no |
| `ANIM_STATE(type, name)` | what the character is doing: which pose is shown, how far a clip is | live view | **yes** |
| a plain member | a working value | not shown | no |

* The default is written after the macro, like for any member: `ANIM_PIN(float, weight, "0 = off") = 1.0f;`
* Extra options follow the text: `Range{ 0, 1 }`, `PoseKind::Additive`, `Was{ "oldName" }` for a renamed field.
* A setting can be a list of structs. The struct declares its own fields the same way (`FootLeg` in appendix A).
* Options for the details panel (11.7): `Group{ "Limits" }` puts the field under that heading. `InPanel{}` on an
  `ANIM_PIN`: it starts as a row of the panel only, and the user can put it on the node. `ShowIf{ kind, CrossFade }`: the row
  is there only when it means something.
* Rows that many nodes share come as ready-made structs, so they are called and behave the same everywhere:
  `ANIM_SETTING(BlendSettings, blend)` (time, inertia or cross-fade, curve, bone speeds) and
  `ANIM_SETTING(EventSettings, events)`. `BoneControlNode` brings the group Weight.
* Field types: `bool`, `int`, `float`, `vec2`, `vec3`, `quat`, `std::string`, enums, `BoneRef`, `BoneMask`,
  `AssetRef<T>`, and structs and lists of these.

### 4.4 The two functions

```cpp
void Update(const AnimUpdate& u) override;            // every frame, also off screen: time, choices, weights
Pose Evaluate(const AnimFrame& frame) override;       // only when a pose is needed: bones
```

**`Update` goes down the graph.** A node passes it on to the inputs it shows. An input that gets no `Update` costs
nothing. The node can change what it passes on:

| Call | Effect on everything below |
|---|---|
| `u.Weighted(w)` | shown with this share. At zero the branch is skipped |
| `u.Mirrored()` | clips swap left and right: foot contacts, notifies, root motion |

A node author never handles notifies or mirroring directly, nor root motion (6.8). The clip players do, from what `u` says.

**`Evaluate` brings the pose back up.** `AnimFrame` is all a node may know about the world:

| Member | What it gives |
|---|---|
| `deltaTime` | seconds since the last frame |
| `restarted` | this node gave no pose last frame: it was off screen, its branch was off, or the game was just loaded |
| `ToWorld(p)`, `ToModel(p)` | between the character and the world |
| `FloorHeight()` | the height the character stands at |
| `FindGround(point, reach)` | the ground under a point. A small sphere is swept, not a ray, so feet do not fall into gaps |

Nodes reach the world only through `AnimFrame`. The editor's preview can then give them a flat floor or a test ramp.

### 4.5 When values go back to their defaults

There are two cases, and node code rarely has to think about either:

* **A branch was off and is shown again** (a state is entered). Its `ANIM_STATE` fields go back to their defaults, so
  clips start from the beginning. A clip or blend space node has a setting to go on where it stopped instead.
* **Only the pose was skipped** (off screen, teleport, loading). `ANIM_STATE` is kept, because `Update` went on.
  `frame.restarted` is true once. `Anim::Smooth` and `PoseSmoother` see it and go to the right value at once, so
  nothing slides in from an old place.

### 4.6 Ready-made parts

A node owns these as members instead of doing the work again:

| Part | Does |
|---|---|
| `ClipPlayer` | plays a clip: time, looping, notifies, root motion, mirroring. Used as `ANIM_STATE` |
| `BlendSpacePlayer` | plays a blend space with foot sync. Used as `ANIM_STATE` |
| `PoseSmoother` | makes a switch smooth and keeps the motion's inertia. A plain member (appendix B) |
| `FootLock` | keeps a planted foot where it stands, and lets it step. A plain member (appendix B) |
| `Anim::Blend`, `MakeAdditive`, `Add`, `Mirror`, `Smooth`, `SolveLeg` | work on poses and values |

A pose is read and changed by bone: `pose.GetModel(bone)`, `pose.SetModel(bone, transform)`, `pose.MoveModel(bone,
by)`. The bones below follow. `pose.local` is the plain array for nodes that go through every bone.

### 4.7 Nodes that change a few bones

They derive from `BoneControlNode`, which brings the pose input, a `weight` pin with its fade and distance, and blending
by that weight. A weight also takes a `bool`, so there is no second pin "On". The node
only writes `Solve(Pose& pose, const AnimFrame& frame)`. At weight 0 the pose passes through untouched and `Solve` is
not called. `FootIkNode` in appendix A is an example.

### 4.8 Full and additive poses

An additive pose is the difference between two poses. It has the same C++ type, `Pose`, but its pins have another
kind. A plain `ANIM_POSE_IN` takes both, so one Blend By Bool works for both, and all such pins of a node must agree;
`Whole{}` and `Additive{}` among its extras ask for one kind. What a node gives out follows from its inputs; a node that is
different says so with `Gives`. A wire that does not fit is explained where it ends ("needs an additive pose").

A pose knows what it is: `Pose::kind` is `Whole`, `Local` or `Mesh`. So Apply Additive has no setting for
the space, and the two can never disagree.

---

## 5. The character's side

### 5.1 The variables, the model and the clips

**Variables** are made in the graph: a name, a type (`bool`, `int`, `float`, `vec2`, `vec3`, `enum`, `clip`, `blend space`), a
default, and if wanted a range, a unit and a text. They are in the file:

```json
"variables": [
	{ "name": "speed", "type": "float", "unit": "m/s", "range": [0, 6], "doc": "Horizontal speed" },
	{ "name": "weapon", "type": "enum", "entries": ["Holstered", "Held", "Ready", "Aimed", "Sword"] }
]
```

**The model.** `"model"` in the file is only the one the graph was made with. The graph runs on every model whose bones have
the names it uses. The clips the character does not have itself come from that first model.

**Clips of other models:** `"clipsFrom": ["GameData/models/npc/mobster.glb"]`. They are matched by the names of the bones
and keep the proportions of the character: bones keep their own length, and what a clip moves is scaled to its size. Where
the feet land is measured on the model the clip is from: on legs of another length they end above or below the ground. When a
name is there twice, the character's own clip has it, and the other one is `idle_mobster`.

### 5.2 Using it

```cpp
AnimInstance anim;

// once
anim.Load("GameData/animations/npc/graph/guard.animgraph.json", "GameData/models/npc/base.glb");   // without a model: the graph's own

// every frame
anim.Set("speed", length(velocity));
anim.Set("scared", isScared);
anim.Set("weapon", WeaponPose::Aimed);     // an enum made with ANIM_ENUM, or the name of the entry as text
anim.Update(Time::DeltaTimeF, mesh->GetWorldMatrix());
if (mesh->WasRended) mesh->PasteAnimationPose(anim.GetPose().ToAnimationPose());
```

`Get<float>("speed")` reads one back, `Has("speed")` asks whether the graph has it. A name or a type the graph does not
know is written to the log once and changes nothing. Values that were set stay when the file is loaded again while the game
runs.

`Update` takes the mesh's place of this frame as a parameter, so it cannot be forgotten. After moving a character by
force, call `anim.Teleported()`: the next pose then starts fresh instead of easing over from the old place.

`SavePose("ragdoll", pose)` keeps a pose for the Pose Snapshot node, `SavePose("before")` the one that shows now.

Montages and notifies are in 5.3 and 5.4. Still to come: `Trigger("dodge")` (6.3).

### 5.3 Montages

```cpp
MontageHandle parry = anim.Play("parry", { .speed = 1.2f });
anim.Play("heavy_attack", { .section = "release", .mirrored = true });
anim.PlayClip("sit_down", { .slot = "Task", .blendIn = 0.3f });      // a plain clip, no montage needed

if (parry.IsPlaying()) wait = parry.RemainingTime();
parry.JumpTo("end");
parry.GoOnWith("release");          // when the section that plays is over, e.g. to leave one that loops
parry.FollowClock(blowTime);        // gameplay owns the time and sets it every frame
parry.Pause();  parry.Resume();
float hit = parry.TimeOf("attack_start");           // when an event of it comes, asked in advance; -1 = it has none
float length = anim.ClipLength("sword_attack_main"); // without playing it
anim.Stop("parry", 0.2f);
```

* A handle is a small number that can be saved in the NPC. A handle of a montage that is over answers "not playing",
  it is never dangling.
* `TimeOf` is what `NpcMelee::TimeTheBlow` needs: the blow is planned from the clip's events before they come.
* `Play` takes no callback on purpose. A callback cannot be written into a save. Listeners set once at the start keep
  working after loading.
* `OnMontageEnd(listener)` always comes, once per `Play`, also when the montage was interrupted, replaced or could not start.
  It says why (`Finished`, `Stopped`, `Replaced`, `NotStarted`) and comes after the last notify of the montage.
* A new montage in the same slot replaces the old one, with inertia.
* A montage that runs out is over when its blend out begins: `IsPlaying` turns false and `OnMontageEnd` comes then. The
  notifies that lie in the blend out are told at that moment, so none is lost. The blend out is at most half of the montage.
* The notifies of a montage that is stopped or replaced do not come any more. Its open ranges end.

### 5.4 Notifies

* They come from the clip events in `.skmm`, and from the timeline of a montage.
* `OnNotify(name, listener)` for a moment. `OnNotifyRange(name, onBegin, onEnd)` for a span, for example a damage
  window. The end always comes, also when the clip is cut off.
* A long frame does not lose any: everything between the old and the new time is reported, in order.
* A blend space reports only its heaviest clip. Otherwise every footstep would come several times. The foot events have to
  lie where the feet land in each clip, else a step can come twice while one clip hands over to the next.
* Below `u.Mirrored()`, left and right in the names are swapped (`footstep_l` becomes `footstep_r`).
* **From weight** (Play Clip, Random Clips, Blend Space; 0.5): a clip that shows less than this tells nothing. What a slot
  covers counts as not shown. The notifies of a montage always come. Evaluate nodes show a moment and send nothing.
* A range over the whole of a clip that loops stays open. It ends when the clip is left.
* `Came()` has all notifies of the last `Update`, `InRange("damage")` says whether a range is open, for code that would rather look
  than listen.

### 5.5 Mistakes are explained

Everything named in a graph is checked when it loads: bones, clips, variables, slots, sections, wires. All mistakes of
a file are listed at once, with the place and a guess:

```
guard.animgraph.json, node "Head aim" (Look At): bone "hed" is not in base.glb. Did you mean "head"?
```

A broken node gives the bind pose or passes its input through; the game keeps running. Names used from code
(`Play("pary")`) are reported the same way at the call, once per name.

---

## 6. What the graph can do

### 6.1 Blend trees

Nodes wired into nodes. One output may feed several inputs; it is updated once (with the largest weight asked for) and
evaluated once.

**Cached poses**, as in Unreal, for where a wire does not reach: **Cache Pose** gives the pose that goes through it a name,
**Use Cached Pose** has it by that name. What is cached in the main graph can be used in all its states and functions; what is
cached in a function or a state, there and in the states inside of it. The loader puts the node that caches the pose in the place
of each use, so a cached pose is the same as an output with several wires: updated once, evaluated once, additive when the pose
is. A name that is not there, two of one name and a pose made of itself are mistakes.

**What plays:**

| Node | Does |
|---|---|
| Play Clip | plays a clip of the model, or of another one (5.1) |
| Evaluate Clip | shows one moment of a clip; the time is a value, in seconds, frames or as a share of the length: a door handle, a wound-up arm, the base of an additive pose |
| Random Clips | a list of clips with chances and loop counts, never the same twice in a row unless allowed: idle variety |
| Blend Space, Evaluate Blend Space | 6.4; the second shows one moment of it |
| Pose Snapshot | a pose the game has kept with `anim.SavePose("ragdoll", pose)`: standing up starts from how the body lies |
| Rest Pose | the model as it was made; also as a base for Make Additive |

**What blends:** Blend By Bool, By Int (its poses count from 0) and By Enum (switches, 6.2), Blend (two poses by a weight),
Blend Multi (any number, each with a weight), Layered Blend.

What does not play at the moment is dimmed in the graph, node and wire, so the running branch can be seen at once.

**Layered Blend** is Unreal's Layered Blend Per Bone: it puts any number of layers over a base. Each has branches of the
skeleton's tree, a named mask, or both, and a weight. A branch is a bone with everything below it. Its depth is the soft
edge: with a depth of 3 the bone itself takes a third, the next one two thirds. A later branch with a depth below 0
takes its bones out again, like the hand out of an arm. The skeleton travels with the pose (`Pose::skeleton`), so a node
never asks for it elsewhere. A layer can keep its rotation toward the character instead of toward its parent bone, so that a gun
stays level while the hips sway. **Masks** give every bone a weight, are edited on the body and live in the file of the
skeleton (section 8). The mask is a pin: the guard covers the right arm while it carries the gun low and the whole upper
body once the gun is up.

### 6.2 Switches and inertia

A switch shows the new pose's branch only. The old motion runs on from its last speed and dies out while the new pose
takes over (`PoseSmoother`). Compared with a cross-fade this evaluates one branch instead of two, and a swinging arm
does not stop dead.

* The node that switches owns the smoother. Nothing else has to be placed in the graph. (In Unreal a separate node is
  needed.)
* Only the difference in motion is carried over, so bones that move the same in both poses are left alone.
* Switching back and forth quickly stays stable.
* A transition can ask for a plain cross-fade instead, for long blends between slow poses, with the shape of the curve.
* A mask can be given to a switch or a transition: its weights then say how fast each bone changes over, for example
  the arms first.

### 6.3 State machines

* A state holds a sub-graph. A transition has a rule and a blend time, both expressions (7.5), a priority, and inertia
  or cross-fade.
* **The first state carries the mark "Start".** It is a property of the machine, not a node with a wire. Right-click on
  a state moves it.
* Rules are tried in priority order. Up to 3 transitions may follow each other in one frame, so passing through a
  state in between does not cost a frame. In the very first frame rules are tried too, without a blend, so a character
  that appears crouched does not stand up first.
* **Any state** and **several states** (a list) are places an arrow can start from, so that the same arrow is not drawn
  many times. Conduits (a shared condition between several states) and nested machines are supported.
* The arrow carries its rule as text, on the line itself. A name can be given instead. Long rules are shortened, the
  whole text is in the tooltip and in the panel. Arrows there and back run side by side.
* A state starts from the beginning when it is entered, or goes on where it was (setting; the default is to start).
* A state can send notifies when it is entered, fully blended in and left (`onEnter`, `onShown`, `onLeave`), and an arrow when it
  is taken (`onTaken`). They are names in the panel.
* A transition can be switched off while trying things out.

**A state or a slot?** What follows from values (moving, crouched, scared) is a state. What the game starts at a moment
(a shot, a blow, a stun, sitting down to a task) is played from code into a slot (6.6). In StealthAction smoking and
stuns are slots; making them states would mean a flag and a rule for each clip the game can play.

**What a rule can ask**, besides variables and math:

| Function | Is |
|---|---|
| `ClipEnds()` | true one blend time before the end of the state's clip. The arrow says "clip ends" |
| `TimeInState()`, `TimeLeft()`, `ClipFraction()` | about the state the arrow comes from |
| `TimeSince("Smoke")` | seconds since that state was left; `TimeSince("Smoke") > 20` keeps it from coming back at once |
| `StateWeight("Crouch")` | how far that state is blended in |
| `Fired("weapon_down")` | a notify came, as of the last update: one frame late |
| `InRange("can_combo")` | a range is open, as of the last update |
| `Playing("Action")` | a montage plays in that slot |
| `Curve("can_leave")` | a float curve of the pose (6.11), one frame late |

**Triggers:** a variable of the type trigger is a `bool` the game sets once, with `anim.Trigger("dodge")`. It stays true until a
transition that asks for it is taken, or for a time that can be set. Without it, a press that lasts one frame gets
lost while another blend is running.

### 6.4 Blend spaces and foot sync

A blend space is a file of its own: clips that play, placed along one axis or on a field of two. The graph asks for a place, and
the clips around it are mixed. It knows nothing about walking: speed, how tired somebody is, the two angles of an aim, a lean or
a wound are all the same to it.

**Axes.** One or two. Each has a name, a unit, a range, a time to follow what is asked, and can go round (an angle that turns
from 180 to -180 takes the short way). The inputs of the node are called like the axes. A graph does not need a Smooth node in
front of a blend space.

**Points.** A point is a clip at a place that the author chose, with a rate of its own. Later also: mirrored, a single frame, or a
pose input of the node, so that whole branches are mixed.

**Weights.** The points are connected to triangles that are as little stretched as possible (Delaunay, as in Unreal), after the
field is scaled to its ranges. The three corners round the place are mixed, on an edge two of them, on a point one. With one
axis, or with all points on a line, it is the two neighbours. The weights always make 1 and never jump.

**Past the outermost clips** the nearest place on the edge is played: **Hold** leaves it at that, **Faster** also plays it faster, by
as much as the asked place is farther from the middle than the edge, up to a limit. That is for axes that are speeds.

**Keep step** (on by default). Clips in which the feet land one after the other are kept at the same step: the heaviest clip leads,
the others are moved to the same place between the same two landings. It does not matter what the axes are. All other clips
are kept at the same share of their length, as in Unreal. Landings are found from the clip and can be corrected by hand (`.skmm`).
Off: every clip is at the same share of its length. That is better for clips that were already made in step.

What follows for graph authors: **everything that must keep step belongs in one blend space.** A change between two states, such
as standing to crouching, is smoothed by inertia but does not match the feet.

**Walking is one use of it.** The guard's three blend spaces have the axes Right and Forward in m/s, and each clip sits at the speed
at which its feet really move. The app can put a clip there: "Place at its walking speed" in the menu of a point. This is help with
placing, nothing that the blend space does while it plays.

**What was measured with the guard**, slide of a planted foot in m/s:

| | Old animator | `walk_run`, Keep step on | `walk_run`, Keep step off (used) |
|---|---|---|---|
| routine walk, 1.9 | 0.37 | 0.27 | 0.19 |
| between walk and run, 2.6 | 1.05 | 0.29 | 0.22 |
| run, 5.0 | 1.37 | 0.59 | 0.60 |
| aside, 1.8 | 0.61 | 0.21 | 0.10 |
| backs off, 2.2 | 0.93 | 0.26 | 0.25 |
| to a post, 2.8 at 60 degrees | 1.86 | 0.94 | 0.85 |
| back and aside, 2.2 at 135 degrees | 1.61 | 1.60 | 1.23 |
| average of 11 ways to walk | 1.04 | 0.54 | 0.46 |

Back and aside slides however the clips are connected (1.2 to 1.7 in six arrangements): the steps backwards and to the side do not
go together. A diagonal clip would solve it, or foot locking would hide it.

**The node.** Pins: the axes, Rate, and later Start and Time (wired: shows that moment instead of playing). The blend space itself
is a pin too, so that a rule can choose one by weapon; the change is smoothed. When the blend spaces to choose from call an
axis differently, the pin shows both names.

**What it hands on.** Notifies come from the heaviest clip only, otherwise every footstep would come several times.
Curves and root motion are mixed by weight. Saved are the phase and the smoothed axes.

**Mistakes that are marked:** two points in the same place, a point without a place, an axis that ends before it begins, a clip that
does not exist, no clips at all.

**In the app:** the field, or a strip for one axis, with the clips as points and faint lines between those that are mixed, the asked
place as a cross, and the weights beside the clips. A click or a drag sets the variables that the node reads. Clips are dragged in
from the list; a double click opens a clip in Clips mode.

### 6.5 Additive

Additive means: how far a pose is from a base pose, to be put on top of another pose. There are two ways to get it.

**A clip is marked as additive**, on the Clips screen, in the model's `.skmm` (section 8). It has a space and a base:

| Base | What the clip is compared with |
|---|---|
| Frame of this clip | one moment of the clip itself, usually its first frame |
| Frame of another clip | one moment of another clip: a shot compared with aiming |
| Another clip, in step | another clip at the same share of its length: a limping walk compared with a walk |
| Rest pose | the model as it was made |

From then on every node that plays it gives an additive pose: Play Clip, Evaluate Clip, a blend space of such clips. A Slot
adds an additive clip onto its input instead of replacing it.

**Or it is made in the graph:** Make Additive takes a pose and a base pose, by wires, and has the space as its setting. An
Evaluate Clip as the base gives a certain frame of any clip.

**The space.** *Local*: every turn is counted from the parent bone; right for breathing, a recoil, a flinch. *Mesh*: from the
character, so an aim points where it should whatever the hips and the spine below it do.

**Apply Additive** adds it onto a pose, with a weight, a mask and branches as in Layered Blend. It takes the space from the
additive pose.

The difference of a bone is `pose * inverse(base)` for the rotation, a difference for the position and a ratio for the
scale. Adding all of it onto its own base gives the pose back (checked: at most 0.06 degrees).

**An aim offset** is a blend space of additive clips on the axes yaw and pitch. Its output is additive. `Angles To`
(7.2) gives the two angles for a point in the world. Characters without such clips use Turn Chain (6.9).

### 6.6 Montages and slots

A Slot node in the graph passes its input through, and shows the montage while one plays in that slot. Where the slot
sits decides what the montage covers: at the end it takes the whole body, inside a Layered Blend only the upper body.

A montage is one timeline: clips end to end, each cut (`from`, `to`) and with its own rate; sections that lie over it; events and
ranges. The events of its clips come along. A section goes on with the next one, with one that is chosen, with itself (it
loops), or the montage ends after it. A montage has a slot, blend times and a speed; `change` is how long the motion takes over a cut
from one clip or section to another. It plays in one slot. Whether it moves the character comes with root motion. For the NPC two slots replace today's two extra animations: `Task` (sitting, smoking)
and `Action` (attacks, stuns).

Playing the clip that already plays in the slot starts it again (a second shot). A slot in the graph has a clip and a
play button in its panel, to try shots and blows without the game.

**Slots and montages belong to the model**, in its `.skmm`, not to a graph (user, 2026-12-24): every graph made for the model has the
same ones. A graph also has those of the models it takes clips from; the nearest model that has the name counts, as with clips. The
list of slots says what names there are; a Slot node and a montage pick one of it, any other name is a mistake. A graph does
not need a node for every slot. A montage for a slot that a graph has no node for just cannot play there, and `OnMontageEnd` says
`NotStarted`.

A montage can be paused, and can stay on its last frame until it is stopped (a held pose). The graph can ask how far a
slot is blended in (`SlotWeight("Action")`), for example to let go of the weapon meanwhile.

### 6.7 Mirror

As a node for a whole branch, as an option of `Play`, and as a flag in the clip set (`walk_l` = mirrored `walk_r`).

**The rotation of a bone** `b` with partner `p` (its other side, or itself for the spine), in model space, where `F`
mirrors the X axis, `B` is the bind rotation and `R` the pose:

```
R'(b) = F * (R(p) * inverse(B(p))) * F * B(b)
```

This works whatever way the bones are oriented, and mirroring twice gives the pose back. Positions: the root and the
pelvis are mirrored across the axis, every other bone keeps its own offset from its parent.

**Built so far:** the node, with an optional list of bones that keep their place in their parent. The sides are found by names.

**The mirror table** is in the file of the skeleton. Pairs are found by name (`_l` / `_r`) and can be listed by hand. It also
has renames for notifies, and `keepInParent`: bones that keep their place in their parent, such as `weapon`.

### 6.8 Root motion

**Built.** Only montages move the character (and clips played with `PlayClip`, which are montages of one clip). What the
bone `root` does in their clips is taken out of the pose and goes along with it as `Pose::rootMotion`, the way of one frame.
No clip that the graph plays has that bone away from its place, montage or not, so a walk with a moving root plays in place.

```cpp
anim.Update(deltaTime, mesh->GetWorldMatrix());
const MathHelper::Transform moved = anim.PullRootMotion();   // all since the last call, in the world
Position += moved.Position;
Rotation += moved.Rotation;
```

**The rule of every blend: the motion is mixed by the share the root bone is mixed by.**

| Where | What comes out |
|---|---|
| Blend, Blend Multi, blend spaces | by the weights |
| Layered Blend | by how much of `root` a layer covers: an upper body layer changes nothing, a layer with no branches and no mask takes all of it |
| Apply Additive, additive montages | that of the pose they are added to |
| Mirror, `mirrored` | left and right swapped |
| Slot | a montage covers the input, so it replaces its motion by its weight, also with none of its own. One after another in a slot: from the one to the other. A slot behind a slot covers the one before |
| State machine, Blend By ... | from the old input to the new one over the blend time. With Inertia too, where the pose is not mixed: the old motion's pace gives way to the new one |

A montage that blends out goes on moving while it fades, so it counts by its weight: the end of its way is about half
taken when the blend out covers it. `"rootMotion": false` in a montage, or `PlaySettings::rootMotion`, keeps it in place.
`JumpTo`, a cut from one clip to the next and `Teleported` move nothing; `FollowClock` moves by how far the time went.

The way is worked out in `Update`; how much of it shows is known only from the blends of the pose. So while the root moves,
`Update` evaluates the pose also off screen. A character without such a montage costs nothing more.

### 6.9 Bone control

| Node | Does |
|---|---|
| Look At | turns a chain of bones toward a point, each with its share (today's gaze: `spine_03` 0.2, `neck_01` 0.3, `head` 0.5) |
| Turn Chain | the same by yaw and pitch instead of a point |
| Two Bone IK | puts a hand or foot on a target |
| Modify Bone | moves, turns or scales one bone: adds to it or replaces it, in the space of the character, the parent or the world |
| Make Virtual Bone | adds a bone that starts where one is and moves with another one |
| Copy Bone | puts a bone where another one is, or lays it on its parent like the other one: position, rotation and scale each by choice |
| FABRIK | bends a chain of any length so that its tip reaches a bone or a point |
| Foot IK | puts the feet on slopes and stairs |

**Built:** Look At, Turn Chain, Two Bone IK (with a target counted from the character, the world or another bone, and an
elbow or knee that bends as it is or toward a point), Modify Bone, Make Virtual Bone, Copy Bone and FABRIK. Foot IK and "Only when
near" are not.

**Virtual bones**, as in Unreal, keep how one bone lies relative to another. The left hand on the weapon in the right one:

```
Play Clip pistol_aim -> Make Virtual Bone "left_grip"  -> Apply Additive (breathing)  -> FABRIK or Two Bone IK
                        starts at hand_l, moves with       moves both hands, each         hand_l to left_grip
                        hand_r                             its own way
```

- They stand behind the bones of the model in the skeleton that the poses of this graph have. So blends, masks, smoothing and
  layers carry them like any bone, every node that takes a bone takes them, and a mask that covers `hand_r` covers what hangs on it.
  The model, the game and other graphs do not see them.
- Every clip has them already, put where the first bone is in that clip. A pose without the node, a reload in a slot say, blends
  with one that has it, and the hand then goes to where that clip has it. The node puts it there anew: behind Modify Bone or a blend.
- An additive pose does not move them against the bone they hang on.
- After Mirror they are placed anew, like by a clip.
- The same one can be made in several places, with the same "moves with". It can hang on another virtual bone.

Every node here has a Weight, and "Only when near": beyond a distance to the camera it fades out and costs nothing.

**Foot IK:** finds the ground under each foot, lowers the pelvis so that the lower foot can reach, moves the feet,
bends the legs. The tilt to the ground fades out as the animation lifts the foot. Its weight goes to 0 in the air, in
a ragdoll, and in montages that are not made for uneven ground. The graph turns it off for NPCs that are far away. For
the dog a node that tilts the body to the slope is the better tool; it is not in the first version.

### 6.10 Foot locking

Part of the Foot IK node, on by default. A foot that the clip says is on the ground stays on its spot in the world
until the clip lifts it. Only its place on the ground and its heading are held; height and tilt stay the animation's,
so the heel still rolls.

* **Turning on the spot:** both feet stay until one is more than 35 degrees or 20 cm off. It then takes a small step
  to where the animation wants it, and the other one follows. One foot is always on the ground.
* **A leg that is too short** lets the held foot give way by just as much as is missing.
* **On something that moves** (a lift, a train) the foot is held relative to it. `FindGround` therefore also tells
  what was hit.
* It only changes the picture. The capsule moves as before, nothing is saved, and off screen it does not run.
* While the body reaction plays a stumble, its own foot planting comes after the graph and wins.

Tried on the real foot paths of the NPC's `idle`, `walk` and `run`, at NPC speeds and 60 frames per second:

| Movement | Slide without | Slide with |
|---|---|---|
| walk 5 s, speed matched | 1.06 m | 0 |
| walk 5 s, speed not matched | 1.16 m | 0.92 m |
| run 5 s, speed matched | 1.30 m | 0 |
| walk in a circle 5 s | 1.24 m | 0 |
| turn 90 degrees on the spot | 0.50 m | 0.02 m, 2 steps |
| turn 180 degrees on the spot | 1.00 m | 0.05 m, 4 steps |
| stand, walk, stop | 0.73 m | 0.25 m, 2 steps |

Starting and stopping is not finished: some slide is left, and one foot moves too abruptly at the stop. The first
thing to try in phase 4 is lowering the pelvis when a leg is too short. The step sizes and times are first guesses, to
be judged in the game.

### 6.11 Float curves

A curve is a named value that changes over the time of a clip, drawn in Anim Studio: the weight of an IK, the glow of
a blade, how far a hand is closed.

* Curves travel with the pose. Blends, layers, switches and additive nodes mix them like bones, so no node needs code
  for them. A clip without the curve counts as 0.
* The game reads `anim.GetCurve("blade_glow")`. A node reads `pose.GetCurve(...)`. In the graph, Read Curve
  gives it to pins and rules (7.2, 7.3).
* **Modify Curve** sets, scales or blends a curve of a pose in the graph.
* Foot contacts use the same channel, one per foot, so they blend correctly too.
* Without a pose there are no new values, so off screen a curve stands still. Anything the game depends on, such as a
  damage window, is a notify range (5.4), which always comes.

---

## 7. Values, math, rules and the event graph

Everything here is the visual scripting the engine already has: rgraph (`F:/Git/rscript/rgraph`, edited in the map
editor), translated to rscript. The anim graph adds pose pins and pose nodes to it. It does not get a second system
for values.

### 7.1 Two kinds of wires in one graph

| Pin | Looks like | Carries |
|---|---|---|
| pose | white figure, thick wire | all bones and curves |
| additive pose | lilac figure with a plus | a difference between two poses (4.8) |
| `bool`, `int`, `float`, `vec2`, `vec3`, `quat`, transform | round pin in rgraph's colour of the type | a value |
| enum, clip, blend space, name | the same, own colours | a choice: which weapon, which clip |

* A wire only goes where its type fits. While it is dragged, pins that do not fit fade. rgraph's automatic casts
  between numbers stay; `bool` to `float` (0 or 1) is new. A pose never becomes an additive pose by itself.
* There is one pose type. Unreal's split into local and component space does not exist: `Pose` gives both (4.6).
* A value pin holds one of three things: a **constant**, an **expression** (7.5) or a **wire**. Constants and expressions
  are typed right on the node. A `vec3` pin can be split into X, Y and Z.
* While the preview runs, wired pins of pose nodes show their value in grey. Math nodes do not, that would be clutter.

### 7.2 Nodes for values

Already in rgraph: variables, `+ - * / %`, comparisons, And, Or, Not, Select, Abs, Min, Max, Clamp, Lerp, Saturate,
Sqrt, Pow, Sin, Cos, Atan2, Floor, Ceil, Round, Dot, Cross, Length, Normalize, Distance, make and break of vectors.
Every `RS_PURE_FUNCTION` of the engine and the game is a node as well.

To be added:

| Node | Does |
|---|---|
| Map Range | from one range to another, clamped |
| Smooth, Spring | follow a value: calmly, or with overshoot (recoil, heavy things) |
| Change Per Second | how fast a value changes: speed to acceleration |
| True For | true once a condition has held for some seconds |
| Random Per Character | one random number that stays, so that characters do not move in step |
| Angle Difference, Angle To, Angles To | the short way between two angles; how far a point is off the character's facing, as one angle or as yaw and pitch |
| Direction | a velocity as speed and angle to the facing |
| Noise | calm random movement over time: breathing, a shaking hand |
| Make, Break, Offset, Inverse for transforms; Rotate for `quat` | grips, attachments |
| Select by enum | one value per enum entry, also clips: weapon to clip |
| Read Bone, Read Curve | a value out of a pose: the grip of the weapon, a reload curve |

Smooth, Spring, True For and the like remember something. They keep it the way rgraph's Do Once does today, in a
hidden variable per character, which is saved like `ANIM_STATE`.

### 7.3 When a value is worked out

* **Per pose node, just before the node needs it.** The loader collects the value nodes behind a pose node's pins into
  one script function. A branch that is not shown costs nothing, neither its poses nor its math.
* **Once per frame.** If several nodes use a value it is worked out once. A Smooth never advances twice.
* **Simple cases without a script:** a variable or its opposite straight into a pin, a comparison of a variable with a
  number or another variable, time in the state, time left in the clip.
* **Values out of a pose** exist only once that pose is made, in `Evaluate`. Pins of `BoneControlNode` are read right
  before `Solve`, so a Read Bone further up the same pose line is of this frame. Everywhere else (a pin that decides
  what plays, or a pose further down) it is the value of the last pose, and the wire is dashed to show that. Loops
  through such a wire are allowed; all other loops are refused.
* Off screen no pose is made, so values out of a pose stand still, like curves (6.11).
* Cost, estimated from the 0.3 microseconds per call measured in the test: 10 to 20 pose nodes with math are 3 to 6
  microseconds per character and frame, before native compilation. To be measured in phase 1.

### 7.4 Functions

A piece of graph with its own inputs and outputs, poses and values alike: Aim (pose, on, yaw, pitch), Hold Weapon
(pose, recoil). It is used as one node, several times if needed, also from other graph files (8.3). Selected nodes can
be turned into one. Groups and reroute knots come from rgraph.

**Built: poses (2026-12-23) and values (2026-12-24).** A node `{ "type": "Input", "name": "Pose" }` in the function is a pose
that goes in. With a type it is a value: bool, int, float, vec2, vec3, enum, clip or blend space. An enum has the entries of
a variable.

```json
{ "type": "Input", "name": "yaw", "valueType": "float", "default": 0, "doc": "How far it turns" }
{ "type": "Input", "name": "held", "valueType": "enum", "enum": "weapon", "default": "Pistol" }
```

A call has a pin for each. A value is given like in any other pin: written, worked out or wired.

```json
{ "type": "Function", "function": "Aim", "inputs": { "Pose": "n_action", "yaw": "look * 0.5", "held": { "node": "n_pick" } } }
```

* In the function a value is read by a wire from its node or by its name, `yaw * 2`, also in rules and in the states of a
  machine. Both are the same. The name goes before a variable that is called the same; Anim Studio lets no two have one name.
* What a call does not give has the default. The default is read where the graph is, not where the call is.
* A call is put in place of the node while loading, so it costs nothing. A value that is worked out is worked out once for a
  call, however often it is read in there. A function still reads all variables of the graph.
* The output is one pose. Values as outputs are not there yet.

### 7.5 Expressions and rules

An expression is one line of rscript: `scared and speed < 1`. It can stand in every value pin, and **every rule of a
transition is one.** A transition has two: When (`bool`) and Blend (seconds).

**A rule has no node version.** It is typed in the panel, with names and functions offered while typing. A second view of
the same line as nodes was drawn, tried out (section 14) and dropped: it doubles the screen and the work, and three lines
of text say it better. The same goes for turning pins into nodes and back. A pin holds a constant, an expression or a
wire, and the person chooses by typing or by wiring. Math as nodes stays for the pose graph (7.2), above all for what text
cannot say: values out of a pose, such as Read Bone.

What an expression may contain: variables, constants, enum entries, `and or not`, comparisons, `+ - * / %`, `a ? b : c`,
`v.x`, pure functions, the nodes of 7.2 that remember something, and the questions of 6.3. No assignments and no calls that
do something.

* **"Why does it not switch?"** Under the rule the panel shows its parts, each with its value now: `scared` false,
  `speed < 1` true. Clicking an arrow is enough, there is no debugging mode.
* **The same part twice** is worked out once (7.3). Two equal calls that remember something, such as two
  `Smooth(speed, 0.2)`, count as equal too, because they always have the same value. Random Per Character and Noise have
  a Seed for those who want two different ones.
* **A mistake in the text** is underlined with a message: `no "sped". Did you mean "speed"?`, `cannot compare bool with
  float`. The running preview keeps the last text that was right. A file with a wrong text is reported at loading (5.5),
  and that transition is never taken.
* **Renaming a variable** changes it in all expressions of the graph.
* **Parts that remember something** (`TrueFor`, `Smooth`) are saved by pin and by their order in the text. When the text
  changes, they start again.
* Reading uses rscript's own parser: `detail::ParseExpressionText`, which is in the engine's `rscript.h` already.

### 7.6 The event graph

The same canvas with execution wires, and one event, `AnimUpdate(dt)`. It runs at the start of `Update`. It is for
logic with steps: counters, things that happen once, values that many places use, such as `stillTime`.

* It reads the variables that code sets, and writes those that are marked as the graph's own.
* It may use math and `RS_PURE_FUNCTION` functions only. No entity, no events, no `await`: it runs on a worker thread
  next to other NPCs. The editor does not offer the rest, and loading refuses it. The same holds for value nodes.
* Copying the variables in and out and one call cost about 0.3 microseconds per character in the test, without native
  compilation.
* The generated script goes to `GameData/scripts/anim/<graph>.g.rscript`, so the native bake (`Docs/BAKE.md`) includes
  it like any other script. It holds the functions of 7.3 as well.

### 7.7 The reference: the guard of StealthAction

Every screen and every phase is measured on this character, as `NpcAnimatorBase` and `NpcHybridAnimator` animated it
until 2026-12-31. The first drawings used an invented one, with variables and states the game does not have.

**Its variables**, all set by the game today: `speed`, `moveForward`, `moveRight`, `crouched`, `scared`, `weapon` (Holstered,
Held, Ready, Aimed, SwordHeld, Sword), `blocking`, `aimYaw`, `aimPitch`, `gazeYaw`, `gazePitch`. The graph needs none of its own.

This is how it was in C++, and what became of it:

| Until 2026-12-31, in C++ | In the graph |
|---|---|
| `PickLocomotionAnimation`, `UpdateMoveSector`: 17 clip names, four sectors with stickiness | state Stand with the blend space `walk_run`, state Crouch with `crouch_walk` |
| sword idle and walk when the sword is out | Blend Space pin in Stand: `weapon == Sword ? sword_move : walk_run` |
| `scared` while standing still | state Scared, rule `scared and speed < 1` |
| pistol clip by three flags | Blend By Enum on `weapon` in the function Arms |
| block layer, cross-fade between sword and gun | the same Blend By Enum; under Sword a Blend By Bool on `blocking` |
| `weapon_pendingAttack`, `pistol_fire` | `anim.PlayClip("pistol_fire", { .slot = "Arms" })` |
| aim: `spine_02` turned by yaw and pitch | Turn Chain on `spine_02` behind `pistol_aim` |
| layer starts at `clavicle_r` or `spine_01` | mask pin: `weapon == Held ? right_arm : upper` |
| `taskAnimation`, `actionAnimation` with their blending | slots Task and Action |
| `ApplyGaze` on three bones, off during an action | Turn Chain with shares 0.2, 0.3, 0.5, Weight: `not Playing("Action")` |
| getting up: a second animation mixed by hand in `NpcBase` | not in the graph: `NpcBase` does it after the graph, together with the body reaction |
| nothing | Foot IK with foot locking |

That is three states, one function and seven nodes in the main line. The aim's shares per axis (0.75 and 0.3 in the
code) become settings of Turn Chain.

Not covered by this character, and therefore to be tried on a sandbox one: additive nodes, Read Bone with Two Bone IK (left
hand on a rifle), curves, Random Clips.

---

## 8. Files

Readable JSON with sorted keys, so that changes can be reviewed. Editor positions are in the same file.

**A graph is always a file of its own** (user, 2026-12-24). It is never part of a mesh or of its `.skmm`; it only names the model it was
made for. What several graphs share goes to the model: clips, their events, slots and montages.

| File | Contents |
|---|---|
| `*.animgraph.json` | nodes, wires, states, variables, settings; or a child graph |
| `*.blendspace.json` | `x` and, with two axes, `y`: name, unit, min, max, smooth, wrap; `points`: clip, `at`, rate; `past`: Hold or Faster, `fastest`; `steps` |
| `*.clipset.json` | role to clip |
| `*.skeleton.json` | what belongs to a skeleton: mirror table, masks |
| `*.reaction.json` | body reaction settings of a character (11.3) |
| `*.skmm` (exists) | hitboxes, cloth and clip events as today; new per clip: event ranges, float curves, foot contacts, `additive`; new for the model: `slots`, a list of names, and `montages`: `name`, `slot`, `clips` (clip, from, to, rate), `sections` (name, at, next; left out: the one that follows, `null`: ends), `animationEvents` and `ranges` as those of a clip, `blendIn`, `blendOut`, `change`, `speed`, `hold` |

The new parts of a `.skmm` are optional, so the 41 existing files load unchanged and all games keep working. Whoever
writes the file keeps fields it does not know. Today's `SaveMetaToFile` drops them, except for slots and montages; only the old
editor calls it, and it goes away together with that editor.

An additive clip has `"additive": { "space": "Mesh", "base": "OtherFrame", "clip": "pistol_aim", "time": 0.2 }`. The space is
`Local` or `Mesh`; the base is `OwnFrame`, `OtherFrame`, `OtherClip` (in step) or `RestPose`.

An expression is kept as its text, so a changed rule is one changed line: `"when": "speed > 0.1 or armed"`.

Every node has a permanent id that never changes, like in rgraph (`n_29fe7261`). Saves, child graphs and error
messages use it.

### 8.1 Clip sets

A graph never names a clip file. It names a **role**, and the character's clip set says what plays:

```json
{
	"parent": "human.clipset.json",
	"clips": {
		"idle":      { "file": "GameData/models/npc/base.glb", "clip": "idle" },
		"walk_r":    { "file": "GameData/models/npc/base.glb", "clip": "walk_r" },
		"walk_l":    { "same": "walk_r", "mirrored": true },
		"aim_idle":  { "file": "GameData/models/npc/base.glb", "clip": "pistol_aim" }
	}
}
```

A role that is missing is looked up in the parent set. A role that is missing everywhere is an error at loading.

### 8.2 Child graphs

A child names its parent and only what differs: defaults of variables, settings of single nodes (by node id), later also
the clip set and which graphs fill the layers. It has no nodes, wires or states of its own, except in functions that it
overrides. A change in the parent reaches all children. The game loads a child like any other graph.

```json
{
	"parent": "guard.animgraph.json",
	"variables": { "gazeYaw": 15 },
	"nodes": {
		"n_gaze": { "fade": 0.1 },
		"n_aim": { "inputs.yaw": "look * 0.8" },
		"n_move": { "arrows.Stand+Scared>Crouch.time": 0.15 },
		"n_move/Stand/n_walk": { "y": "moveForward * 0.9" }
	},
	"functions": {
		"Arms": { "n_hold": { "clip": "pistol_idle" } },
		"Legs": { "nodes": [ ... ], "output": "n_a" }
	}
}
```

* A function is either values in that of the parent (`Arms`) or a whole one instead of it (`Legs`): an override. It has the
  form of any function, with the inputs (with their types and defaults) and the output of the parent's: they cannot be renamed or taken out, and one that the
  parent gets later is there as well. A node `{ "type": "Parent", "inputs": { ... } }` in it calls the parent's version, any number
  of times or not at all. That one is always as the parent has it: values that the child had changed in it are gone when it
  overrides the function. A child of this child has the override, can change values in it, or override it again and call it.
  It can only be a function that the parent has; a child has no new functions or variables.
* `parent` is a file in the same folder, or a path from `GameData/`. It can be a child itself. A circle or a missing file
  is an error that says so.
* `model`, `clipsFrom`, `skeleton` and `ground` replace those of the parent. `null` anywhere is: as if it were not set.
* A node inside of a state is named by the way to it. An entry of a list is named by what it is (`Stand+Scared>Crouch`, the
  value of an enum, the bone), so a new entry before it moves nothing. A list that got longer or shorter is there as a whole.
* A value equal to the parent's is no difference and is not written.
* A change that fits nothing in the parent any more is a mistake with its name. The rest works, and the change stays in the
  file until it is taken out.
* Masks and blend spaces of the parent's folder can be used. A file of the same name beside the child comes first.
* Slots and montages come with the parent's model. There are none of the child alone.

`ChildGraph.h/.cpp` puts both together and finds the differences. It knows only JSON, and the game and the app both use it.

### 8.3 Linked graphs and layers

* **Linked Graph** node: puts another graph file in this place. Its inputs and outputs become pins.
* **Layer** node: a named place that is filled while the game runs. Without a graph it passes its input through.

```cpp
anim.LinkLayer("Weapon", "GameData/animations/npc/pistol.animgraph.json");
anim.UnlinkLayer("Weapon");
```

A linked graph sees the variables of the character it is linked into. All graphs a character may link are listed in
its graph or child graph and loaded with it. Linking one that is not on the list is an error, because nothing is
loaded during play.

---

## 9. Saving

`anim.Save()` returns JSON, `anim.Load(...)` followed by `anim.Restore(json)` brings it back. **Built**, for everything that is
there today; `Engine/AnimStudio/SaveTest.cpp` has the checks. After `Restore` the owner sets its variables and goes on with `Update`.

| Saved | Not saved |
|---|---|
| current state of every state machine and the time in it | a running blend: after loading the new pose shows at once |
| all `ANIM_STATE` fields, by node id and field name | plain members: foot heights, smoothing |
| playing montages: name, section, time, speed, paused, handle | listeners: the owner sets them at the start, as always |
| the variables the graph writes itself | the variables that code sets: the NPC writes them every frame |
| linked layers | |
| saved poses (6.1), waiting triggers, phase and smoothed axes of blend spaces | how long ago an arrow was taken ("Not again for") |

If the graph was changed since the save, unknown nodes and fields are skipped, and a state machine whose state no
longer exists starts at its first state. A montage that was running out counts as over.

The type of an `ANIM_STATE` needs `to_json` and `from_json`; the compiler says so when it has none.

---

## 10. Runtime

* **`AnimGraphAsset`** is a loaded graph: nodes, wires, order, rules, and everything found by name turned into an
  index. It is shared by all characters and never changes after loading.
* **`AnimInstance`** belongs to one character: its copies of the nodes, its variables, montages and script instance.
  It never touches another instance.
* **`Pose`** is an array of position, rotation and scale per bone, in the order of `FlatSkeleton` (parents first).
  Poses are handed from node to node without copying, from a pool per thread, so a frame allocates nothing.
* **Clips** are sampled straight from `EvaluatableClip` into a `Pose`. Which bone of the clip belongs to which bone of
  the character is found by name once, at loading. Bones the clip lacks keep the bind pose.
* **The edges:** `SkeletalMesh::PastePose(const Pose&)` is new. `ToAnimationPose(pose)` serves code that still works
  with `AnimationPose` (body reaction, cloth, gore).
* **Bones with the same name:** the npc model has two nodes called "head", a mesh node and the bone. The deeper one counts.
* **Registration:** the field macros fill a registry before `main`. All built-in nodes must be referenced from
  `AnimGraphAsset.cpp`, otherwise the linker may leave them out.
* The first character of a kind does the work for the skeleton (mirror pairs, masks, bone indices); the others share
  it.

Details of the field macros that the prototype settled:

* The macros reach a field through a small static function of the class, `static T& Ref(Self&)`. This also works for
  classes that are not complete yet.
* Fields of base classes (`BoneControlNode`) are found by asking a created node which registered classes it derives
  from, once per node type.
* The default values come from a freshly made node of the finished type. The base classes cannot be created on their
  own.

### Files of the module

| File | Contents |
|---|---|
| `AnimNode.h` | field macros, `AnimNode`, `BoneControlNode`, `AnimUpdate`, `AnimFrame`: all a node author includes |
| `Pose.h/.cpp` | `Pose`, `Anim::` functions, conversion |
| `PoseSmoother.h/.cpp`, `FootLock.h/.cpp` | appendix B |
| `ClipPlayer.h/.cpp`, `BlendSpace.h/.cpp` | players, contacts, foot sync |
| `StateMachine.h/.cpp`, `Montage.h/.cpp`, `Mirror.h/.cpp` | |
| `Notifies.h/.cpp` | what was gone over in a frame, open ranges, telling it in order |
| `AnimGraphAsset.h/.cpp` | loading, checks, messages |
| `ChildGraph.h/.cpp` | a child graph and its parent put together, and their differences (8.2); also built into the app |
| `AnimInstance.h/.cpp` | all the game includes |
| `Nodes/*.h` | the built-in nodes |

---

## 11. The editor: Anim Studio

`source/AnimStudio/`, Qt 6, built on its own like `source/UiStudio/`. It contains no engine code. One app for
everything about an animated model: its clips, its body and its graphs.

### 11.1 How it looks and handles

What Unreal's editors can do, with much less on the screen. These rules are binding:

1. **The work takes the space:** the viewport, the graph, the timeline. Beside it there is one panel, and it shows the
   selected thing only.
2. **No explanations on the screen.** They are tooltips, taken from the text in the code. No hint lines, no
   empty-state essays, no labels that repeat the heading.
3. **At most six icons in a toolbar.** Everything else is in the right-click menu, in the command search (Ctrl+P) and
   on a shortcut. Shortcuts are Unreal's where there is one.
4. **Do it on the thing itself.** Drag handles in the viewport, drag events and keys on the timeline, drag a clip into
   a graph or a blend space, drag a wire into empty space to get the list of nodes that fit.
5. **Names are picked, not typed:** bones, clips, variables, slots, with search.
6. **The node is short, its panel is complete** (11.7). Groups can be folded, and the app remembers which. A value that
   differs from its default has a white name and can be reset with a right-click.
7. **A mistake shows where it is:** the node, the clip or the bone is marked, with the message as its tooltip. The
   top bar has a red number; a click on it opens the list.
8. Undo works for everything, everywhere.
   **Back and forward** (the side buttons of the mouse, Alt+Left, Alt+Right, two arrows at the top) go through the places
   that were open, over all three modes, like in a browser. A double click opens what is inside a node; on a clip that is the Clips
   mode. Search (Ctrl+P) finds the nodes of the graph too. The panel of a variable lists where it is used, a click goes there.
   Double click or Tab on empty paper opens the list of nodes.
   A node with a name of its own shows its kind under it ("Aim", then "Turn Chain"). Comments (C) are boxes with a
   heading that take what is inside along when they are moved. The list of nodes has a heading for each kind of node until something is typed.
9. **Every element does a job.** Before something is drawn or built, one sentence says what the person does with it. What
   only shows that the program is clever is left out.

The user judges every screen, first as a picture and then in the app, before the next one is built.

### 11.2 Three modes

| Mode | In the middle | For |
|---|---|---|
| **Clips** | viewport, timeline below | events, event ranges, float curves, foot contacts, montages |
| **Body** | viewport | hitboxes, ragdoll, cloth |
| **Graph** | graph, viewport beside it | graphs, state machines, event graph, blend spaces |

**The file button at the top** is that of the screen: on Clips and Body it shows the model and opens models, on Graph it shows
the graph and lists the graphs of the game, "New graph..." and "Browse...". A graph and a model are two documents: each is
saved for itself, and the app remembers the last one of both. **The model under the picture** of the Graph screen is only what
the graph is shown on; another one can be chosen there without touching the graph. An empty Graph screen offers "New graph" and
"Open a graph". A new graph asks for its place and is a file from the start.

**Additive poses are orange**, pins and wires, and a node that gives one says so under its name ("Additive, mesh").

Clip sets and the mirror table open as tables.

**Clips:** the timeline has one row each for events, ranges, contacts and every curve. Playing, scrubbing and slow
motion work as in any video editor. Foot contacts are found by the engine and can be dragged. A montage uses the same
timeline with its sections on top.

**Body:** section 11.3. Cloth settings are in the same files and could not be edited in an app until now.

**Everything the old editor does stays possible:** hitboxes with parent, joint limits, mass and damage multiplier;
ragdoll with pose follow; rest pose; clip time and speed; events with their three data texts. When the user agrees
that nothing is missing, `source/SkeletalEditor` is removed.

### 11.3 Body mode: hitboxes, ragdoll, physical animation

The goal: a complete body for a new character without typing a number, and a change that can be felt a second later.

**Making a body**

* **Build from the model.** One command makes the boxes from the skinned vertices, the joints from the skeleton, and
  the masses from a total weight. Small bones (fingers) go into their parent. The result is a start to correct, not a
  black box.
* **Copy from another model** with the same bone names, or apply this body to several models at once.
* **Both sides together.** A change on the left also changes the right, through the mirror table. One switch turns
  that off.

**Changing it in the viewport**

* Drag one face of a box and the opposite face stays where it is. Move and turn as usual. "Fit" puts a box around its
  vertices again.
* Several parts can be selected and changed together. A part can be shown alone; the model can be made see-through.
* **Joints have a kind:** hinge (knee, elbow), ball (shoulder, hip) or stiff (spine). The kind sets the axes. Nobody
  has to find out that a hip is `-20, 90, 90`; the three angles are still there under Advanced.
* **Limits are drawn as the space the limb can move in** and are changed by dragging their edge. Dragging the limb itself moves it
  within its limits, so they can be felt.
* **Limits from the clips:** the editor plays all clips and shows for each joint how far they really turn it. One
  click takes that range plus a margin. This matters for physical animation: a raised gun arm outside its limits
  cannot be reached.
* Damage multipliers can be shown as colours on the body.

**Mistakes are marked on the part:** much heavier than its parent, left and right differ, no parent, boxes that push
each other apart at rest, clips that go beyond a limit, and places of the model no box covers.

**Testing.** Play in Body mode starts the physics on the character, while its clip or its graph goes on:

| Mode | What happens |
|---|---|
| Animation | the boxes follow the animation. For checking hits |
| Limp | a plain ragdoll |
| Following | a ragdoll that tries to hold the animated pose, with one slider for the strength |
| Reactions | the body reaction of the game: powered parts, stumbling, falling, getting up |

* **The mouse is the tool:** grab and pull a part, push it, or shoot it. Shooting shows the part, the damage and the
  impulse at the place of the hit.
* **Animation and result together:** the animated pose is shown as a see-through ghost, and each part is coloured by
  how far it is from it.
* **Repeat:** one key does the last hit again, on the same spot and at the same moment of the clip. It can also repeat
  by itself while a value is changed. Pause, single steps and slow motion work here too.
* **Compare:** the values from before a change are one key away, to switch back and forth.
* **Places:** flat floor, stairs, slope, wall, table, ledge. The character can stand, walk or run there.
* **Warnings from the test:** joints that come apart, parts that shake at rest, and a ragdoll that does not come to
  rest.

**What this needs from the engine**

* Limp and Following work with today's code (`StartRagdoll`, `RagdollPoseFollowStrength`).
* Reactions need `body-reaction` to be merged. Its settings (`BodyReactionTuning`) are fixed in C++ today. They move
  to a file per character (`*.reaction.json`), with the C++ values as defaults, and are declared with the same field
  macros as nodes, so that the editor shows them by itself and a change works at once.
* Boxes stay the only shape in the first version, as today.

### 11.4 Preview

The preview is the real game: the game's program, started in a preview mode, with its window inside the app
(`EmbeddedGameView` and `GameSession` of UiStudio show how). It has the test places of 11.3, and can put
things in the character's hand.

* The app owns the files and the undo steps. The game only draws and reports what was clicked or dragged.
* The game draws hitboxes, limits and handles itself, as a flat layer over the scene (`PreviewOverlay`,
  `PreviewHandles`). The layer has its own font and does not depend on the game's debug UI.

**How the picture looks**

* **Scene:** neutral dark grey, a floor with a grid that fades out, soft shadows under the body. No colour effects of
  the game. The model is lit from the camera's side, so it is readable from everywhere; a model without textures is
  light grey.
* **Colours have one meaning each.** Pale blue: hitboxes. Strong blue: the selected part. Orange: joint limits.
  Yellow: what the mouse is on, or what is being pulled or hit. Red: outside the limits.
* **One tool at a time** (size, move, turn, limits), and only the selected part has handles. The other boxes step back;
  with the limits tool they are gone.
* **Limits:** a knee or elbow is one sector. A shoulder or hip shows the part of a sphere that the limb can reach; when
  it can also turn about itself, a small sector at its end shows how far. The white line is the limb as it is now.
* **Words** only at the mouse: the name of a part, or the value of the handle ("Swing 70°").
* **Tests:** no boxes, and the model in plain clay, so that the colours can be read on dark clothes too. The clip's pose stands behind the body as a blue ghost and never covers it. Parts go from neutral over orange to red
  with their distance from it; a hit is a yellow ring with an arrow.
* **One node's pose:** right-click on a pose pin, "Show in preview": the preview shows the pose at that place of the graph
  instead of the result. For finding the node that breaks an arm.
* **Live:** the app can watch any character of a running game: active states, weights, values, curves. Saving a graph
  or a `.skmm` updates it in the running game.

### 11.5 While programming

* **A build is never blocked.** Windows does not let a linker replace a program that is running. The preview therefore
  runs from a copy beside the original (`StealthAction.preview.exe`, so that it finds its DLLs).
* **Which program:** the one built last, by Visual Studio (`source/Release/<Game>.exe`) or CMake (`Build/<Game>/windows/bin`).
* **After a build** the app sees the new program, copies it and starts it in the background. When it is ready it takes
  the place of the old one, with the same file, character, camera, time and variable values.
* **If the new program crashes at the start,** the old preview stays.
* New and changed nodes come from `--dump-anim-api`, which runs again after every build. No change in the editor is
  needed. A wire to a pin that is gone stays visible as a mistake; `Was{ "oldName" }` keeps it connected after
  renaming.
* **Breakpoints:** attach the debugger to the preview, or start the game from Visual Studio and let the app connect to
  it. The second way needs a local connection, because today's console link (`-console_stdin`) only works with a
  program the app started itself.

### 11.6 What is reused

* **Graph canvas and nodes** from the map editor (`F:/Git/mapeditor/native/src/graph`, QtNodes): canvas, painting,
  layout, palette, minimap, groups, knots, undo. Nodes look the same in both editors: same sizes, pin colours and
  operator nodes. New are the pose pins, the headers of pose nodes, and the live values.
* **The document, pin types, casts and the translation to script** from rgraph (`F:/Git/rscript/rgraph`). New there:
  the pin types of 7.1, the nodes of 7.2, functions with several outputs, operators with more than two inputs,
  and script functions per pose node instead of per event. Both are other repositories, and the map editor must keep working unchanged.
* **Game session, embedded window and theme** from UiStudio.
* The timeline is new. No existing app has one.

### 11.7 The details panel

Selecting a node, a state, an arrow, a point of a blend space or a variable shows everything about it on the right, below
the preview. With nothing selected it is the graph itself. The border between preview and panel can be dragged; long
panels scroll. Appendix E lists every row and what it is for.

* **The dot at the end of a row is its pin.** Filled: it is on the node too. Hollow: only here; a click puts it on the node, so
  that it can be wired. Nodes stay small, and nothing is out of reach. Rows without a dot are fixed while the game
  runs, such as bone names.
* **Every value with a dot takes a number or an expression** (7.5), whether it is on the node or not. When it is
  wired, the row shows the value that comes in.
* **Rows that do not apply are not there:** the curve of a blend only for a cross-fade, the elbow's point only when it bends to a
  point.
* **The same things have the same rows everywhere:** Blend (time, kind, bone speeds), Weight (weight, fade, only
  within), Events (from weight, root motion), Shown again.
* **Now,** at the bottom, is what the node does at this moment in the preview or in the watched game: the clip and its time, the
  state, the weights. The clip's time can be dragged.
* **The eye** at the top switches the node off while trying things out: its first pose passes through. It is marked in the
  graph and is not used by the game.
* **Several nodes of one kind** can be selected and changed together. Different values are shown as "several".
* Names are short. The explanation of a row is its tooltip, taken from the text in the code.
* **Nothing of this is written for a single node in the app.** The rows come from the fields (4.3), so a node written
  tomorrow has its panel at once.

---

## 12. Phases

Every phase ends with automated checks (`--anim-selftest`, headless, exit code 0) and something to look at in a
sandbox level. How it looks is judged by the user in the game.

| Phase | Contents | Done when |
|---|---|---|
| 1 Core | field macros and registry, `Pose`, `PoseSmoother`, clip sampling, loading with checks, variables, **typed value wires, math and expressions (7.1 to 7.3, 7.5)**, Play Clip, Random Clips, Saved Pose, Rest Pose, the blend nodes, Layered Blend with masks, `PastePose` | the checks of appendix C for inertia, branches, layers and Blend By Int pass in the engine on Windows and web; a clip through the graph gives the same bones as `SkeletalMesh::PlayAnimation` |
| 2 Playing | state machines with rules, triggers and the questions of 6.3, montages and slots, `PlayClip`, notifies, root motion, saving | no notify is lost or doubled at 10 and at 200 frames per second; save and load in every state continues it; root motion is the same on and off screen |
| 3 Mixing | blend spaces with one or two free axes and foot sync, contacts, float curves with Modify Curve, aim offset, additive nodes, mirror | a blend space on any axes mixes without jumps; walking to running keeps the feet in step, measured on bones; `walk_l` made by mirroring matches the real one within 3 degrees; the weapon stays in the hand |
| 4 Bones | Look At, Turn Chain, Two Bone IK, Modify Bone, Foot IK, foot locking, shared outputs | feet stand on stairs and slopes within 1 cm; a planted foot slides less than 2 cm when walking, running, turning, starting and stopping; no slide when the character comes back on screen |
| 5 Logic and variants | functions, event graph, clip sets, child graphs, linked layers | one graph drives two characters with different clip sets; a graph with a forbidden script call is refused with a clear message |
| 6 Studio: models | the app, preview, Clips mode without montages, Body mode with Animation, Limp and Following (11.3) | an existing `.skmm` opened and saved unchanged is the same file; events and cloth of `mobster.glb` can be edited; the user makes a working ragdoll for a model without one, without typing a number; a build runs through while the preview is open; the user agrees that the old editor can go |
| 6b Studio: reactions | after `body-reaction` is merged: `*.reaction.json`, the Reactions test | the user tunes a hit in the app and sees the same reaction in the game |
| 7 Studio: graphs | Graph mode, montages, live view | the sandbox character's graph is built from nothing in the app, without touching a file by hand |
| 8 StealthAction NPCs | after `body-reaction` is merged: setting the variables, the graphs, `PlaceTheMesh` before `UpdateAnimations`, task and action animations through slots | `run_ai_tests.ps1 -Filter combat,bodies` gives the same results as before; the animation time in `NpcPerf` is not higher than with the old animator; the user is happy with the look |

**Proposed order, not decided yet: the guard first.** Instead of finishing phase after phase, build what 7.7 needs of
phases 1 to 3: Play Clip, the switches, Layered Blend with masks, slots, Turn Chain, the machine with rules as text, the
`walk_run` blend space. Without montage files, event graph, math nodes, saving and Foot IK. The graph is a file written by hand; the preview runs
it beside the old animator, both fed the same values. It is done when the two can be compared side by side and the user
sees no loss except the sliding feet. It needs no change in the rscript and mapeditor repositories. The Graph screen is
then built on something that runs, and judged by using it.

Phase 6 needs nothing from the graph and can start at any time, also first. Contacts and curves can be drawn before
phase 3 uses them. Phase 7 can start once phases 2 and 6 are done.

### 12.1 Phase 6: where it stands

Done, in `source/Engine/AnimStudio/`: the new `.skmm` fields (`MetaDocument`, `ClipData`), contacts and clip speed
(`FootContacts`), building, mirroring, fitting and copying bodies (`BodyBuilder`), limits from clips (`JointLimits`),
mistakes (`BodyMistakes`), and the preview driven by console commands (`PreviewSession`, `-anim_preview`). Checks:
`-anim_selftest` and `source/Engine/AnimStudio/Tests/preview_test.py`.

The app, `source/AnimStudio/`: the window, Body mode with the tests Animation, Limp and Following, and Clips mode with
its timeline. The user approved the drawings of both screens on 2026-12-23 and likes the built Body screen; the built
Clips screen is the user's to judge. `Workspace` holds what is open and talks to the preview, the
screens only show it. `Tests/app_test.cpp` drives the window with a mouse of its own.

* **The mouse stays with the app.** The game's window inside the app is disabled, so Windows gives the mouse to the
  widget around it, and the app tells the preview what was dragged, picked or turned.
* **The preview changes the body, the app keeps the result.** The app sends a change (`anim change`), the preview does it
  with the body tools, on both sides when they are linked, and answers with all hitboxes. The app makes an undo step of
  them and writes the file, as JSON, so that everything it does not know stays in it.
* **What a clip has is changed in the app alone** (`ClipEdit`): events, ranges, contacts and curves. The preview only
  plays the clip and finds the foot contacts (`anim contacts`). Contacts that were found are shown and not written; the
  first one that is moved writes them all into the file, and "Find contacts again" takes them out.
* **There is one picture.** The screen that is open has the game's window; Clips mode shows no boxes and tests nothing.
* **Following lets the character fall,** as the physics of the games does: nothing holds the hips up. The user decided
  this on 2026-12-23.
* **Weights count in the preview already.** The games ignore the mass of a hitbox until `body-reaction` is merged.

Missing in Body mode: selecting several parts, showing one part alone, damage as colours, cloth, things in the hand,
watching a running game, walking and running through the scene. Missing in Clips mode: an event
that can be heard in the preview when it fires.

**Ragdoll joints jump apart** for a moment, by up to 28 cm (22 of 256 test runs over 15 cm), in the hand-made bodies
too. When a thin part has sunk into the floor, Jolt may move it by up to 20 cm in one correction
(`mMaxPenetrationDistance`), and the joint cannot follow. With 2 cm, no run is over 15 cm and the worst is 8.7 cm.
With it, though, a body that follows its animation can bend over at once: on 2026-12-23 `shoot`, `repeat` and `grab` of
`AnimStudioTest --only test` failed with it every time and passed without it.
That value is for every game and none was played with it yet, so it is not in main: there four `ragdoll` checks of
`-anim_selftest` fail (dog, humanGun, base, mobster).
The user allowed the change in the worktree: one line in `Physics::Init`. It changes every contact in every game:
whatever is stuck in something comes out more slowly. Before it reaches the other games, someone has to play them with it.

With the change all checks of the self-test pass but the one for coming to rest: one or two of the bodies built by the
tool still creep at 0.03 to 0.11 m/s after 5 seconds. Which ones it is changes with the compiler's settings (zombie before, knight and base later on
2026-12-23); some hand-made bodies never rest either. All 186 AI scenarios of StealthAction were run: the
only one that fails repeatedly is `combat_status_timeline`, in about half of its runs, with and without the change.

The user found the first preview pictures bare and hard to read. The picture was drawn anew as 11.4 says, and the user
approved that look on 2026-12-23. The rest of the app follows it.

### 12.2 The guard first: where it stands

The user said to go ahead with it on 2026-12-23. **In the engine**, `source/Engine/AnimGraph/`: Play Clip, Blend Space with foot sync, Blend By Bool, Blend
By Enum, Layered Blend, Slot, Turn Chain, State Machine, functions, the value nodes, expressions, inertia
(`PoseSmoother`), loading with explained mistakes. The preview runs a graph and, beside it, the old animator with the
same values (`PreviewGraph`, `PreviewRival`; the game gives its own in `Debug/NpcAnimRival.cpp`).

**The guard's files:** `GameData/animations/npc/graph/guard.animgraph.json`, three blend spaces, `npc.skeleton.json`.

**How values are stored.** A number or `true` is a constant, a text is always an expression, `{ "node": "n_add" }` is a
wire from a value node, with `"out"` when the node has several outputs. A pose input holds the id of a node, or a whole
graph (the states of a machine). `"at"` is the left edge of a node and the height of its first pin. `"pins"` names the values
whose place, on the node or only in the panel, was changed by hand.

**Different from what is written above:**

* **A value node is a piece of an expression.** A wire puts the pieces together, so a pose node always gets one
  expression, and a wired value cannot differ from the same value typed (7.1 asked for that). The parser is that of
  rscript, the values are worked out by the module itself, not by script functions as 7.3 says. Measured on
  the guard (2026-12-23, PC): its values take 0.14 us of the 20 us a frame; as native rscript 0.11 us with one call a
  frame and 0.29 us with one per node. A node with 30 steps of math gains, 0.21 to 0.05 us. Not decided yet. Nodes that
  remember something (Smooth, Spring, True For) are not there yet and will need more than that.
* **Yaw:** more is to the left, as in the rest of the engine.
* **Masks** are written by hand in `npc.skeleton.json`; the app only chooses among them.

**Measured against the old animator** (`-anim_selftest -anim_graph_only`, 49 checks, 2026-12-23):

| | Graph | Old animator |
|---|---|---|
| nine still poses (idle, crouch, every weapon pose) | at most 0.3 degrees apart | |
| aiming 30 degrees up or down | 30.0 | 22.4 |
| a planted foot slides, average of 11 ways to walk | 0.46 m/s | 1.04 m/s |
| the most sudden change between two frames, in 23 seconds | 43.1 degrees | 91.3 degrees |
| one walking, aiming guard per frame | about 24 microseconds | about 43 |

The run clip alone slides at 0.58 m/s on its own, so what is left has to come from foot locking (6.10), above all backwards and
aside (1.23 m/s). The old animator's sampler goes on past the first and last key of a clip instead of holding them;
`run` is 22.7 degrees off at its very start because of that. The graph holds the key.

**The ground of the preview** moves under the character by two variables that are chosen in the panel of the graph ("Preview
ground", Forward and Right; `"ground"` in the graph file). Without them it stands still. It has nothing to do with blend spaces,
and the game does not read it.

**Checks of the app:** `AnimStudioTest --only graph` works on a copy of the guard's files and of the model: wires, math,
undo, typed values, mistakes, arrows, the blend space, saving, and a graph from nothing.

**The Graph screen** has the pose graph, the state machine, the blend space, the variables with fields to try them, the
clips, and the details panel of appendix E for the nodes that exist. The panel is made from what the engine says about
its nodes (`anim api`): a new C++ node has its place in the menu and its panel without any work in the app.

The game a file belongs to is the folder it is in (`source/Games/<game>/GameData`); its name stands beside that of the file at the top,
and its build runs the preview.

**Added after the guard** (2026-12-23): additive clips and poses in both spaces, Make and Apply Additive, Evaluate Clip, Evaluate
Blend Space, Random Clips, Rest Pose, Pose Snapshot, Blend, Blend Multi, Blend By Int, Mirror, Look At, Two Bone IK, Modify Bone;
graphs as files of their own. `-anim_selftest -anim_graph_only` has 66 checks now (`Engine/AnimStudio/PoseTest.cpp` has those of the
additive poses, compared with the engine's own math in both spaces).

**Montages and notifies** (2026-12-23): as in 5.3, 5.4 and 6.6. `Engine/AnimStudio/NotifyTest.cpp` plays the same stretch in frames of
5 ms to 3 s and compares what was told: nothing is lost, nothing comes twice, the order is the same. `-anim_graph_only` has 77 checks.

In the app the montages of the model stand in the list of the graph, and its slots in a list of their own below the variables:
the plus adds one, a click shows its node, a slot without a node in this graph says so. Another name for a slot goes to its nodes,
its montages and the expressions of the open graph, and other graphs that still use the old one are named; a slot is only deleted
when nothing uses it. Both can be undone with the graph and are written with it, into the `.skmm` and without touching anything else
there. New ones go to the model the graph was made for; the panel of a montage says which model has it. A montage opens as a timeline below the picture: sections,
clips, events, ranges, and the events that come from the clips. What lies on a clip moves with it when it is cut, sped up, moved
or removed. A clip that is not found leaves everything in its place and is marked. The picture shows the montage in the graph, in its slot, or
alone. The panel of the graph lists the last notifies that came. `guard` has `sword_combo` as an example.
`AnimStudioTest --only montage`, and `montage` in `preview_test.py`.

**Child graphs** (2026-12-23): as in 8.2. `Engine/AnimStudio/ChildTest.cpp` changes 200 graphs at random and compares what comes
back from the differences. `-anim_graph_only` has 89 checks.

In the app a child is made from the panel of its parent ("Child graphs"), the list of graphs or the search. It looks and runs like the
parent; every value can be changed, nothing can be moved, wired, added or removed, and trying it says whose nodes they are. **Override**, beside the plus over the list on the left, has the functions of the parent that can be made another way. The
new one has the same inputs and output with a call of the parent's between them ("Parent: Arms"), so it moves as before, and is then
edited like in any graph. The call can be placed again from the list of nodes; a double click on it opens the function in the parent.
The list on the left has only the functions that are overridden, marked "override"; the others are opened from where they are used.
The menu in the list or the list of changes takes an override back. Without a parent ("None") a version that is called becomes a function
of its own, "Arms base". A yellow
dot marks what differs, also on the machine or function it is in. The panel of the graph lists all changes: a click goes there, the
arrow takes it back. There the parent can be opened, replaced by another, or left ("None": a graph of its own with everything in
it). A blend space of a parent in another folder gets a file of its own beside the child only when it is changed.
`guard_alert` is an example. `AnimStudioTest --only child`.

**Values as inputs of functions** (2026-12-24): a wire from a pin onto nothing offers "New input", which has the type and the name
of the pin, and the inputs there are. "Input" in the list of nodes is a pose until its panel says another type; there are also its
default and a note. The call has a pin and a row for each value. While typing, inputs are offered and coloured like variables.
Renaming one renames it in every expression of the function and where it is called; one that is still read by its name cannot be
deleted. Another type takes away what the calls gave. A child can give other values to a call; in an override the inputs are
those of the parent's.

**Not there yet:** a montage in several slots at once, the event graph, float curves in the graph (Read and Modify Curve), Foot IK
and foot locking, "Only when near", linked graphs and layers, clip sets,
triggers, values with a memory (Smooth, Spring, True For), Read Bone, blend space points that are pose graphs, a mirrored clip without the
node, masks painted on the body, watching a running game.

### 12.3 The NPCs of StealthAction: where it stands

Since 2026-12-31 every `NpcBase` has an `AnimInstance anim` with `guard.animgraph.json`: guards with a gun, a sword or both,
bandits and civilians. `NpcBase::UpdateAnimations` is the one place that sets the variables; `SelectWeaponPose` says what the
hands do. All of them move with the clips of `base.glb`, whatever model they have, as before.

* **Slots:** a shot is `pistol_fire` in Arms, tasks play in Task, stuns, kicks and swings in Action (`PlayTaskAnimation`,
  `PlayActionAnimation`). A task clip that does not loop holds its last frame until the task stops it.
* **How long a blow or a stun takes** is `ClipLength`, not `RemainingTime`: that one ends where the blend out begins.
* **`SwordHeld`** came to the entries of `weapon`: the sword is in the hand, the legs walk as without it.
* **Off screen** the graph is updated and only the pose is left out, so the events of clips come there too. Before, the
  animator stood still while nobody saw the NPC.
* **Saving:** `anim.Save()` replaces the state of the task clip. That an NPC is stunned, kicks or swings is not saved by the
  game, so what plays in Action is stopped after loading.
* **Getting up** from a ragdoll stays in `NpcBase` (`UpdateReturnFromRagdoll`), and the body reaction stays a layer after the graph.
* **The stun fades out over 0.8 s** instead of 1.2: a fade of the graph takes at most half of its clip.
* **Cost** of a walking guard that aims, from the self test: 16.5 us a frame (1.9 the update, 12.8 the pose, 1.8 handing it
  over); the old animator took 29.1.
* The old animators are only used by the comparison in the preview (`Debug/NpcAnimRival.cpp`).

---

## 13. Not in the first version

| Left out | What keeps the way open |
|---|---|
| Motion matching | It is a node with a `ClipPlayer`, a `PoseSmoother`, a database file and a path as inputs; a stub of it fit the API without changes. It needs the poses of the last frames, which are recorded only when a node asks for them |
| Retargeting | Clips are bound to the skeleton by name in one place, at loading |
| Orientation, stride and slope warping, steering | Orientation warping is the first to come after this version: it turns the hips toward the movement, for characters that move faster than their sideways and diagonal clips (6.4). It is a `BoneControlNode` with the movement as a pin. Root motion passes through one place in `Update` |
| Chains with many bones: CCD, Spline IK (FABRIK is there) | Each is a `BoneControlNode` |
| Swinging parts: springs, tails, small ropes | A `BoneControlNode` with `ANIM_STATE`. Cloth exists already |
| Own graphs for a transition's blend | A transition has a blend kind; "graph" would be a third |
| Morph targets | They would be driven by float curves |
| Recording and scrubbing back in the editor | Not wanted, the live view is enough |
| Tilting a four-legged body to the slope | A `BoneControlNode` with `FindGround` |

---

## 14. What was tried out

A throwaway prototype (ten nodes, a small runtime) was built with MSVC (`/W4`) and Emscripten (`-Wall -Wextra`)
without warnings, and its checks pass on both.

**It shows that:** the macros work, also for base classes, lists of structs and poses of any kind; wrong wires are
reported; making and applying an additive pose gives the original back; the smoother keeps the motion, ends exactly on
the new pose, leaves other bones alone (within 0.5 degrees) and survives a switch every 3 frames; a save in the middle
of a blend holds only the chosen pose; clips go on off screen; Foot IK puts both feet on a step and into a drop within
2 mm.

**Tried separately:** the mirror formula on the NPC's real clips (rotations only), and rscript instances on several
threads.

**Foot locking** was added to the prototype and tried on the foot paths of the NPC's real clips (6.10), with flat
ground and straight-ahead clips.

**Expressions** (7.5), in a try-out script on 2026-12-23: 14 written texts became nodes and the same text again. 5000
random trees of nodes became text and nodes again, and every value was the same. The nodes of the drawn rule were made
and placed by this script. Six wrong texts gave the messages they should. The node version was dropped afterwards (7.5).

**Blend space weights and playback of an earlier design** (by direction and speed, replaced by 6.4), in a try-out script with the measured contacts and speeds of the NPC's real clips, in
72 directions at several speeds. This is arithmetic on speeds; no bones were blended.

**Not tried yet:** the character side of section 5 (variables, montages, listeners), state machines,
montages, foot sync, float curves, shared outputs, loading from files, linked layers, the editor, and everything on real characters.

---

## Appendix A: nodes of the prototype

They compile and pass their checks against the prototype's small runtime. They show the intended style; the engine
versions get the remaining options from section 6.

```cpp
class LayerNode : public AnimNode
{
	ANIM_NODE(LayerNode, "Layered Blend", "Blends", "Puts part of one pose over another");

	ANIM_POSE_IN(base, "Whole body");
	ANIM_POSE_IN(layer, "Shown on the masked bones");
	ANIM_PIN(float, weight, "0 = base only", Range{ 0, 1 }) = 1.0f;
	ANIM_SETTING(BoneMask, mask, "Bones the layer covers");

	void Update(const AnimUpdate& u) override
	{
		base.Update(u);
		layer.Update(u.Weighted(weight));
	}
	Pose Evaluate(const AnimFrame& frame) override
	{
		if (weight <= 0.0f) return base.Evaluate(frame);
		return Anim::Blend(base.Evaluate(frame), layer.Evaluate(frame), weight, mask);
	}
};

class BlendSpaceNode : public AnimNode
{
	ANIM_NODE(BlendSpaceNode, "Blend Space", "Clips", "Mixes clips by one or two values");

	ANIM_SETTING(AssetRef<BlendSpace>, space, "The blend space");
	ANIM_PIN(float, x, "Horizontal axis") = 0.0f;
	ANIM_PIN(float, y, "Vertical axis") = 0.0f;
	ANIM_STATE(BlendSpacePlayer, player);

	void Update(const AnimUpdate& u) override { player.Update(u, *space, vec2(x, y)); }
	Pose Evaluate(const AnimFrame&) override { return player.Evaluate(); }
};

class MakeAdditiveNode : public AnimNode
{
	ANIM_NODE(MakeAdditiveNode, "Make Additive", "Additive", "The difference between two poses", PoseKind::Additive);

	ANIM_POSE_IN(pose, "The pose");
	ANIM_POSE_IN(reference, "What it is compared with");

	void Update(const AnimUpdate& u) override { pose.Update(u); reference.Update(u); }
	Pose Evaluate(const AnimFrame& frame) override { return Anim::MakeAdditive(pose.Evaluate(frame), reference.Evaluate(frame)); }
};

class ApplyAdditiveNode : public AnimNode
{
	ANIM_NODE(ApplyAdditiveNode, "Apply Additive", "Additive", "Adds a difference onto a pose");

	ANIM_POSE_IN(base, "Pose to add to");
	ANIM_POSE_IN(additive, "The difference", PoseKind::Additive);
	ANIM_PIN(float, weight, "0 = nothing, 1 = all") = 1.0f;
	ANIM_SETTING(BoneMask, mask, "Bones it touches");

	void Update(const AnimUpdate& u) override { base.Update(u); additive.Update(u.Weighted(weight)); }
	Pose Evaluate(const AnimFrame& frame) override
	{
		if (weight <= 0.0f) return base.Evaluate(frame);
		return Anim::Add(base.Evaluate(frame), additive.Evaluate(frame), weight, mask);
	}
};

class MirrorNode : public AnimNode
{
	ANIM_NODE(MirrorNode, "Mirror", "Pose", "Swaps left and right");

	ANIM_POSE_IN(pose, "The pose to mirror");
	ANIM_PIN(bool, on, "Off passes the pose through") = true;
	ANIM_SETTING(MirrorTable, table, "Bone pairs; empty = by name");
	ANIM_SETTING(float, blendTime, "Seconds") = 0.2f;
	ANIM_STATE(bool, shown) = false;
	PoseSmoother smoother;

	void Update(const AnimUpdate& u) override
	{
		if (on != shown) { shown = on; smoother.Start(blendTime); }
		pose.Update(shown ? u.Mirrored() : u);
	}
	Pose Evaluate(const AnimFrame& frame) override { return smoother.Apply(shown ? Anim::Mirror(pose.Evaluate(frame), table) : pose.Evaluate(frame), frame); }
};

struct FootLeg
{
	ANIM_STRUCT(FootLeg);
	ANIM_SETTING(BoneRef, foot, "Foot bone; knee and hip are its parents");

	// Plain members: working values, never saved.
	float lift = 0.0f;
	vec3 normal = vec3(0, 1, 0);
	BoneTransform target;
	FootLock lock;
};

class FootIkNode : public BoneControlNode
{
	ANIM_NODE(FootIkNode, "Foot IK", "Bone control", "Puts the feet on uneven ground and keeps them from sliding");

	ANIM_SETTING(std::vector<FootLeg>, legs, "One entry per leg");
	ANIM_SETTING(BoneRef, pelvis, "Lowered so that every foot can reach") = "pelvis";
	ANIM_SETTING(float, reach, "Metres up or down", Range{ 0, 1 }) = 0.4f;
	ANIM_SETTING(float, speed, "How fast feet follow the ground") = 12.0f;
	ANIM_SETTING(bool, holdFeet, "A planted foot stays where it stands") = true;

	void Solve(Pose& pose, const AnimFrame& frame) override
	{
		bool stepping = false;
		for (FootLeg& leg : legs) stepping |= leg.lock.IsStepping();

		float lowest = 0.0f;
		for (FootLeg& leg : legs)
		{
			leg.target = pose.GetModel(leg.foot);
			if (holdFeet)
			{
				const bool planted = pose.GetContact(leg.foot) > 0.5f;
				leg.target = frame.ToModel(leg.lock.Apply(frame.ToWorld(leg.target), planted, !stepping, frame));
				leg.target.position = Anim::WithinReach(pose, leg.foot, leg.target.position);
				stepping |= leg.lock.IsStepping();
			}

			GroundHit ground = frame.FindGround(frame.ToWorld(leg.target.position), reach);

			leg.lift   = Anim::Smooth(leg.lift, ground ? ground.height - frame.FloorHeight() : 0.0f, speed, frame);
			leg.normal = Anim::Smooth(leg.normal, ground ? ground.normal : vec3(0, 1, 0), speed, frame);

			leg.target.position.y += leg.lift;
			leg.target.rotation = Anim::AlignUp(leg.normal) * leg.target.rotation;
			lowest = std::min(lowest, leg.lift);
		}

		pose.MoveModel(pelvis, vec3(0, lowest, 0));
		for (FootLeg& leg : legs) Anim::SolveLeg(pose, leg.foot, leg.target);
	}
};
```

## Appendix B: `PoseSmoother` and `FootLock`

```cpp
// Owned by a node that switches poses. Start() on the switch, Apply() on every result: the old motion runs on and dies
// out like a damped spring while the new pose takes over. Only the new pose has to be evaluated.
class PoseSmoother
{
public:
	void Start(float blendTime)
	{
		if (last.empty() || before.empty() || blendTime <= 0.0f) return;   // nothing shown yet: the new pose appears at once
		seconds = blendTime;
		time = 0.0f;
		step = Step::Switched;
	}

	Pose Apply(Pose pose, const AnimFrame& frame)
	{
		if (frame.restarted) { last.clear(); before.clear(); step = Step::Idle; }

		if (step == Step::Switched) ContinueOldMotion(pose, frame.deltaTime);
		else if (step != Step::Idle) CloseGap(pose, frame.deltaTime);

		before.swap(last);
		last = pose.local;
		return pose;
	}

private:
	enum class Step { Idle, Switched, FirstBlend, Blending };

	struct Gap { vec3 turn{ 0 }, turnSpeed{ 0 }, move{ 0 }, moveSpeed{ 0 }; };   // turns are rotation vectors (radians)

	// The first frame after the switch: the old motion goes on for one more frame, and the gap to the new pose is taken.
	void ContinueOldMotion(Pose& pose, float dt)
	{
		firstNew = pose.local;
		gaps.assign(pose.local.size(), Gap{});
		for (size_t i = 0; i < gaps.size(); ++i)
		{
			Gap& gap = gaps[i];
			gap.turnSpeed = Turn(before[i].rotation, last[i].rotation) / dt;
			gap.moveSpeed = (last[i].position - before[i].position) / dt;

			const BoneTransform goesOn{ last[i].position + gap.moveSpeed * dt, FromTurn(gap.turnSpeed * dt) * last[i].rotation };
			gap.turn = Turn(pose.local[i].rotation, goesOn.rotation);
			gap.move = goesOn.position - pose.local[i].position;
			pose.local[i] = goesOn;
		}
		step = Step::FirstBlend;
	}

	void CloseGap(Pose& pose, float dt)
	{
		if (step == Step::FirstBlend)
		{
			// Now the new pose's own speed is known. Only the difference is carried over: a bone that moves the same in
			// both poses is left alone.
			for (size_t i = 0; i < gaps.size(); ++i)
			{
				gaps[i].turnSpeed -= Turn(firstNew[i].rotation, pose.local[i].rotation) / dt;
				gaps[i].moveSpeed -= (pose.local[i].position - firstNew[i].position) / dt;
			}
			step = Step::Blending;
		}

		time += dt;
		if (time >= seconds) { step = Step::Idle; return; }

		const float stiffness = 6.6f / seconds;   // about 1 % of the gap is left at the end; the fade takes that away
		const float fade = std::exp(-stiffness * time) * (1.0f - glm::smoothstep(0.6f * seconds, seconds, time));
		for (size_t i = 0; i < gaps.size(); ++i)
		{
			const Gap& gap = gaps[i];
			pose.local[i].rotation = FromTurn((gap.turn + (gap.turnSpeed + stiffness * gap.turn) * time) * fade) * pose.local[i].rotation;
			pose.local[i].position += (gap.move + (gap.moveSpeed + stiffness * gap.move) * time) * fade;
		}
	}

	// The turn that takes `from` to `to`, as a rotation vector, the short way round.
	static vec3 Turn(const quat& from, const quat& to)
	{
		quat q = to * glm::inverse(from);
		if (q.w < 0.0f) q = -q;
		const vec3 axis(q.x, q.y, q.z);
		const float length = glm::length(axis);
		return length < 1e-7f ? vec3(0.0f) : axis / length * (2.0f * std::atan2(length, q.w));
	}

	static quat FromTurn(const vec3& turn)
	{
		const float angle = glm::length(turn);
		return angle < 1e-7f ? quat(1, 0, 0, 0) : glm::angleAxis(angle, turn / angle);
	}

	std::vector<BoneTransform> last, before, firstNew;
	std::vector<Gap> gaps;
	float seconds = 0.0f, time = 0.0f;
	Step step = Step::Idle;
};
```

```cpp
// Owned by a node as a plain member. A planted foot stays where it stands. When the body has moved or turned too far
// away from it, the foot takes a step to the place the animation wants. In and out: world space.
class FootLock
{
public:
	float maxDistance = 0.2f;    // metres off its animated place before it takes a step
	float maxTurn = 35.0f;       // the same in degrees
	float stepTime = 0.18f;      // seconds
	float stepHeight = 0.05f;    // metres

	bool IsStepping() const { return state == State::Step; }

	BoneTransform Apply(const BoneTransform& animated, bool planted, bool mayStep, const AnimFrame& frame)
	{
		if (frame.restarted) { state = State::Free; share = 0.0f; }
		if (state != State::Held) share = std::max(0.0f, share - frame.deltaTime / stepTime);

		if (!planted) state = State::Free;
		else if (state == State::Free || (state == State::Step && share == 0.0f)) { held = Place(animated); share = 1.0f; state = State::Held; }
		else if (state == State::Held && mayStep && TooFar(animated, 1.0f)) state = State::Step;

		if (state == State::Held && TooFar(animated, 2.0f)) Drag(animated);

		BoneTransform foot = Place(animated);
		if (state == State::Step) foot.position.y += stepHeight * std::sin(share * glm::pi<float>());
		return foot;
	}

private:
	enum class State { Free, Held, Step };

	vec3 Shift(const BoneTransform& animated) const { return (held.position - animated.position) * vec3(1, 0, 1); }
	float Turn(const BoneTransform& animated) const { return Anim::YawBetween(animated.rotation, held.rotation); }

	bool TooFar(const BoneTransform& animated, float times) const
	{
		return glm::length(Shift(animated)) > maxDistance * times || std::abs(Turn(animated)) > maxTurn * times;
	}

	// Only the place on the ground and the heading are held. Height and tilt stay the animation's, so the heel still rolls.
	BoneTransform Place(const BoneTransform& animated) const
	{
		if (share <= 0.0f) return animated;
		const float ease = share * share * (3.0f - 2.0f * share);
		return { animated.position + Shift(animated) * ease, Anim::Yaw(Turn(animated) * ease) * animated.rotation };
	}

	// The other foot is in the air, so this one cannot step yet: it gives way, but no further than twice the limits.
	void Drag(const BoneTransform& animated)
	{
		const vec3 shift = Shift(animated);
		const float turn = glm::clamp(Turn(animated), -2.0f * maxTurn, 2.0f * maxTurn);
		held.position = animated.position + shift * std::min(1.0f, 2.0f * maxDistance / std::max(glm::length(shift), 0.001f));
		held.rotation = Anim::Yaw(turn) * animated.rotation;
	}

	State state = State::Free;
	float share = 0.0f;          // 1 = at the held place, 0 = where the animation wants the foot
	BoneTransform held;
};
```

## Appendix C: the checks of the prototype

Phases 1 to 4 bring these into `--anim-selftest`, each check with the phase that builds its node.

* Additive: idle + (lean - idle) = lean
* Additive: the same lean on another pose (-20 + 25 = 5 deg)
* Additive: half weight
* Additive: correct wires pass
* Additive: both wrong wirings are reported
* Additive: the same Blend By Bool works on additive poses
* Inertia: no jump and the spine keeps its motion
* Inertia: ends exactly on the new pose
* Inertia: bones that did not switch are left alone
* Inertia: repeated interruptions stay sane
* Saving and branches: the blend itself is not saved
* Saving and branches: a loaded node shows the new pose at once
* Saving and branches: off screen: the clip plays on, no pose is made
* Saving and branches: back on screen after a switch: new pose at once, no late blend
* Saving and branches: a branch that comes back on starts from its defaults
* Foot IK: step under the left foot: both feet on target
* Foot IK: on screen a new height is eased in
* Foot IK: drop under the right foot: pelvis lowers, both feet on target
* Foot IK: back on screen: feet are right in the first frame
* Foot IK: it has nothing to save
* Foot IK: weight 0 leaves the pose untouched, bit for bit
* Layers: layer covers the spine only
* Motion matching stub: it picks the closer clip
* Blend By Index: any number of inputs

## Appendix D: everything Unreal's anim graph has

Compared with the node lists of 4.25 and 5.8 on 2026-12-23. **Bold** was missing here until then. "Later" is section 13.

**Playing**

| Unreal | Here |
|---|---|
| Sequence Player | Play Clip |
| Sequence Evaluator | **Evaluate Clip** |
| Random Sequence Player | **Random Clips** |
| Blend Space Player, Evaluator | Blend Space, **Evaluate Blend Space** |
| Blend Space Graph | **Blend Space with pose inputs as points** |
| Aim Offset, Rotation Offset Blend Space | blend space of additive clips |
| Aim Offset LookAt | the same with **Angles To** |
| Pose Snapshot | Pose Snapshot |
| Local and Mesh Space Ref Pose | **Rest Pose** |
| Montage: sections, slots, slot groups, blend times, branching points | montages, slots, notifies. A slot is its own group |
| Montage pause, no automatic blend out, position by gameplay | **Pause, stay on the last frame**, `FollowClock` |
| Sync groups, sync markers | foot contacts inside blend spaces only (decision 7) |
| Anim notify, notify state | notify, range |

**Blending**

| Unreal | Here |
|---|---|
| Blend Poses by Bool, Int, Enum | Blend By Bool, Int, Enum |
| Blend, Blend Multi | Blend, **Blend Multi** |
| Layered Blend per Bone, with mesh space rotation | Layered Blend, **several layers, own rotation space** |
| Blend Mask, Blend Profile | **masks**, for layers and for the speed of a switch |
| Blend Bone by Channel | Read Bone and Modify Bone |
| Make Dynamic Additive, Apply Additive, Apply Mesh Space Additive | Make Additive with a space, Apply Additive; additive settings of a clip |
| Inertialization, Dead Blending | built into every switch |
| Mirror | Mirror |
| Blend Stack, Motion Matching, Pose History, Chooser | later |

**State machines**

| Unreal | Here |
|---|---|
| Entry | mark "Start" on a state |
| State, conduit, nested machine | the same |
| State alias | Any state, **several states** |
| Transition rule | expression |
| Shared rules | a function (7.4) or a variable |
| Automatic rule at the end of the clip | `ClipEnds()` |
| Time remaining, current time, state weight and other getters | **questions of 6.3** |
| Triggers (not in Unreal; Unity has them) | **`ANIM_TRIGGER`** |
| Blend curve, blend profile, priority, inertia | the same, **blend curve, mask** |
| Always reset on entry, transitions in the first frame, transitions per frame | **the first two**, 3 per frame |
| State and transition events | notifies, **also "fully blended in"** |
| Custom transition graph | later |

**Values and structure**

| Unreal | Here |
|---|---|
| Event graph, thread-safe update, functions | event graph, functions |
| Property Access, fast path | variables of the graph, set by name; simple cases without a script (7.3) |
| Get Curve Value, Modify Curve | Read Curve and `Curve()`, **Modify Curve** |
| Calculate Direction | **Direction** |
| FInterp, Spring Interp, Perlin noise | Smooth, Spring, **Noise** |
| Save and Use Cached Pose | Cache Pose and Use Cached Pose; within one graph also an output with several wires |
| Local to Component and back | not needed, there is one pose type |
| Linked Anim Graph, Linked Anim Layer, layer interface | Linked Graph, Layer |
| Child blueprint, template blueprint, asset override | child graph, clip set |
| Pose watch | **"Show in preview"** |
| Functions bound to a node's start and update | `ANIM_STATE` in own nodes; notifies |

**Bones**

| Unreal | Here |
|---|---|
| Transform (Modify) Bone | Modify Bone |
| Copy Bone | Copy Bone |
| Virtual bones of the skeleton | Make Virtual Bone, in the graph |
| Observe Bone, Bone Driven Controller | Read Bone, math, Modify Bone |
| Rotation Multiplier, Twist Corrective, Apply Limits | Read Bone, math (Clamp), Modify Bone |
| Look At, Two Bone IK | Look At, Turn Chain, Two Bone IK |
| Hand IK Retargeting | Make Virtual Bone, Two Bone IK |
| Leg IK, Foot Placement | Foot IK with foot locking |
| LOD threshold | **"Only when near"** |
| FABRIK | FABRIK |
| CCD IK, Spline IK | later |
| Spring Controller, Trail, AnimDynamics, Rigid Body, Constraint | later; cloth and the ragdoll exist outside the graph |
| Orientation, Stride and Slope Warping, Steering, Offset Root Bone | later, orientation first |
| Physical animation, Rigid Body With Control | body reaction, a layer after the graph (1.2) |

**Not planned:** Control Rig, IK Rig and retargeting nodes, Pose Assets and Pose Driver, RigLogic, ML Deformer, Copy
Pose From Mesh, Live Link, wheels and VR hands. They serve film, faces, or sharing clips between unlike bodies. A
character that needs one gets a node written for it (section 4).

## Appendix E: the details panel of every node

Pin: **node** = on the node from the start, *panel* = in the panel, can be put on the node, - = fixed while the game runs. The
values are those of the drawings: the guard's where it has the node, otherwise defaults. In a choice the bold one is chosen.
Pose pins are left out. For the nodes that exist the app makes the panel from the code, so the code is right where the two differ.

The groups Blend, Weight and Events are the same everywhere and listed once:

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Blend | Time | 0.30 s | *panel* | how long the change takes |
| Blend | Kind | **Inertia** / Cross-fade | - | keep the motion going, or mix both poses; a cross-fade also has a curve |
| Blend | Bone speeds | All the same | - | a mask: which bones change over faster |
| Weight | Weight | 1.00 | **node** | how much of it shows; takes a yes/no too |
| Weight | Fade | 0.20 s | - | how fast the weight follows |
| Weight | Only within | not set | - | fades out farther from the camera and then costs nothing |
| Events | From weight | 0.50 | - | sends its events only when it is shown at least this much |

**Play Clip**, with Events

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Clip | Clip | pistol_aim | **node** | which clip |
| Clip | Rate | 1.00 x | *panel* | speed; negative plays backwards |
| Clip | Start | 0.00 s | *panel* | where it begins |
| Clip | Loop | on | *panel* | off: stays on the last frame |
| Clip | Mirror | off | *panel* | left and right swapped |
| Clip | Shown again | **Start over** / Go on / Random | - | where the clip starts when its branch is shown again |

**Evaluate Clip**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Clip | Clip | pistol_aim | **node** | which clip |
| Clip | Time | 0.00 | **node** | which moment |
| Clip | Time in | **Seconds** / Frames / Share | - | what the time is counted in |
| Clip | Loop | off | *panel* | past the end: from the beginning again, or the last frame |
| Clip | Change | 0.20 s | - | how long the change to another clip takes |

**Random Clips**, with Blend, Events

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Clips | - | list: clip, chance, loops, rate | - | each clip with its chance, how often it repeats, and its speed |
| Clips | Order | **Chance** / Each once | - | by chance, or every clip once before one comes again |
| Clips | Same twice | off | - | may the same clip follow itself |

**Blend Space**, with Events

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Blend space | File | `weapon == Sword ? sword_move : walk_run` | **node** | which one; changing it keeps the step of the feet |
| Blend space | Right | `moveRight` | **node** | the axes, named by the file |
| Blend space | Forward | `moveForward` | **node** |  |
| Blend space | Rate | 1.00 x | *panel* | how fast all its clips play |
| Blend space | Start | 0.00 s | *panel* | where it begins |
| Blend space | Time | not set | *panel* | if set: shows this moment instead of playing |
| Blend space | Loop | on | *panel* | off: a jump or a hit by direction, played once |
| Blend space | Mirror | off | *panel* | left and right swapped |
| Blend space | Shown again | **Start over** / Go on | - | what happens when its branch is shown again after a while |
| Change | Time | 0.30 s | - | when another file is chosen |

**Blend By Enum**, with Blend without the time

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Value | Value | `weapon` | **node** | which input shows |
| Value | - | list: shows for, blend in | - | an entry for each input, with its own time |
| Value | Others | Keep the last | - | for values without an input: keep the last, or one of them |
| Value | Shown again | **Start over** / Go on | - | what happens when its branch is shown again after a while |

**Blend By Bool**, with Blend without the time

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Value | Value | `blocking` | **node** | which input shows |
| Value | To true | 0.10 s | *panel* | time to change over |
| Value | To false | 0.30 s | *panel* | time to change back |
| Value | Shown again | **Start over** / Go on | - | what happens when its branch is shown again after a while |

**Blend**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Weight | Weight | 0.50 | **node** | 0 = first, 1 = second; Blend Multi has a list |
| Weight | Fade | 0.00 s | - | how fast the weight follows |
| Weight | Hidden input | **Stops** / Runs on | - | at weight 0 |
| Weight | Bones | All | - | a mask |

**Layered Blend**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Layer 1 | Mask | `weapon == Held ? right_arm : upper` | **node** | which bones it covers |
| Layer 1 | Weight | `weapon != Holstered` | **node** | how much of it shows |
| Layer 1 | Fade | 0.30 s | - | how fast weight and mask follow |
| Layer 1 | Rotation | Parent / **Character** | - | Character: the gun stays level while the hips sway |
| Layer 1 | Curves | Layer wins | - | layer, base, or the higher value |
| Layer 1 | Events | on | - | events of the layer count |
| Base | Hidden bones | **Run on** / Stop | - | when a layer covers the whole body |

**Slot**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Slot | Name | Arms | - | what the game calls in Play |
| Slot | Input | **Runs on** / Pauses | - | while a clip covers it |
| Clips without a montage | Blend in | 0.10 s | - | for PlayClip without own values |
| Clips without a montage | Blend out | 0.30 s | - | the same |
| Clips without a montage | Kind | **Inertia** / Cross-fade | - | the same |
| Try | Clip | pistol_fire, play | - | plays it here, without the game |

**Turn Chain**, with Weight = `not Playing("Action")`

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Turn | Yaw | `gazeYaw` | **node** | degrees to the right |
| Turn | Pitch | `gazePitch` | **node** | degrees down |
| Turn | Roll | 0.0 ° | *panel* | degrees to the side |
| Turn | Around | **Character** / Bone | - | whose axes are turned about |
| Bones | - | list: bone, yaw, pitch, roll | - | the share each bone takes |
| Limits | Yaw | not set, not set | - | the most it turns |
| Limits | Pitch | not set, not set | - | the same |
| Limits | Speed | 0 °/s | *panel* | 0 = at once |

**Look At**, with Weight

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Target | Point | `lookPoint` | **node** | what it looks at |
| Target | Given in | World | - | the world, the character, or a bone |
| Bones | - | list: bone, share | - | the share each bone takes |
| Bones | Looks along | Found from the model | - | which way the last bone faces |
| Limits | Sideways | 80 ° | - | the most it turns |
| Limits | Up, down | 50 °, 40 ° | - |  |
| Limits | Beyond | Stays / **Lets go** | - | at the limit: hold it, or look ahead again |
| Limits | Speed | 360 °/s | *panel* | 0 = at once |

**Two Bone IK**, with Weight

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Reach | Bone | hand_l | - | its two parents bend |
| Reach | Target | wired | **node** | where it goes |
| Reach | Given in | Character | - | the world, the character, or a bone |
| Reach | Rotation | Animated / **Target** | - | whether the hand turns like the target |
| Elbow | Bends | **As animated** / To a point | - | which way the middle joint goes; To a point shows the point |
| Too far | Stretch | 0 % | - | the arm may get longer by this |
| Too far | Lets go | 0.10 m | - | missing distance at which the weight reaches 0 |

**Modify Bone**, with Weight

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Bone | Bone | spine_01 | - | which one |
| Move | By | 0, 0, 0 m | *panel* | metres |
| Move | Mode | **Add** / Replace | - | onto the animation, or instead of it |
| Move | Space | Character | - | character, parent, own or world |
| Turn | By | 0, 0, 0 ° | **node** | degrees; can be split into three pins |
| Turn | Mode | **Add** / Replace | - | the same |
| Turn | Space | Character | - | the same |
| Scale | By | 1, 1, 1 x | *panel* | factor |
| Scale | Mode | **Add** / Replace | - | the same |

**Foot IK**, with Weight (in the panel)

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Legs | - | list: foot, sole | - | knee and hip are the parents; height of the ankle over the ground |
| Legs | Pelvis | pelvis | - | lowered so that both feet reach |
| Ground | Up, down | 0.40 m, 0.40 m | - | steps higher or deeper are ignored |
| Ground | Pelvis down | 0.30 m | - | the most it is lowered |
| Ground | Tilt feet | 30 ° | - | the most a foot follows a slope |
| Ground | Follow | 0.10 s | - | how fast feet follow the ground |
| Hold feet | Hold | on | *panel* | a foot on the ground stays where it is |
| Hold feet | Step when | 35 °, 0.20 m | - | turned or moved this far off, it steps |
| Hold feet | Step | 0.25 s, 0.05 m | - | how long and how high |

**State machine**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Machine | Start | Stand | - | the first state |
| Machine | Shown again | From start / **Goes on** | - | when its branch is shown again |
| Machine | Per frame | 3 | - | the most transitions in one frame |
| Machine | First frame | **At once** / Blends | - | a character that appears crouched is crouched at once, or goes down first |

**State**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| State | Name | Crouch | - | also for TimeSince and StateWeight |
| State | Entered | **Starts over** / Goes on | - | whether its clips begin anew |
| Events | Entered | None | - | sent to the game like a clip event |
| Events | Fully in | None | - | the blend into it is over |
| Events | Left | None | - |  |

**Transition**, with Blend

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Rule | When | `scared and speed < 1` | - | takes it when true |
| Rule | Priority | 1 | - | lower is tried first |
| Rule | Not again for | 0.0 s | - | after the state was left |
| Rule | Off | off | - | for trying things out |
| More | Both ways | off | - | the way back uses the opposite rule |
| More | Interrupt | **Any time** / When done | - | whether another transition may cut in |
| More | Name | not set | - | shown on the arrow instead of the rule |
| Events | Started | None | - |  |
| Events | Done | None | - |  |

**Make Additive**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Additive | Space | **Local** / Mesh | - | counted from the parent bone, or from the character |

**Apply Additive**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Additive | Weight | 1.00 | **node** | how much is added |
| Additive | Fade | 0.20 s | - | how fast weight and mask follow |
| Bones | Mask | All bones | *panel* | where it is added |
| Bones | Branches | none | - | bones with all that hangs on them |

**Mirror**, with Blend

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Mirror | On | on | **node** | off passes the pose through |
| Mirror | Swaps | Bones, Curves, Events | - | what changes sides |

**Modify Curve**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Curves | - | list: curve, how, value | - | each value can be a pin |
| Weight | Weight | 1.00 | *panel* | how much of it counts |

**Cache Pose**, **Use Cached Pose**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Pose | Name, Pose | Aim | - | what it is called; Use Cached Pose has a list of those it can see |

**Make Virtual Bone**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Virtual bone | Name | left_grip | - | what other nodes call it |
| Virtual bone | Starts at | hand_l | - | where it is put |
| Virtual bone | Moves with | hand_r | - | what it hangs on from then on |

**Copy Bone**, with Weight

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Copy | From, To | hand_r, hand_l | - | the bone that is copied and the one that changes |
| Copy | Counted from | **Character** / Parent | - | the same place, or the same lie on its own parent |
| Copy | Position, Rotation, Scale | on, on, off | - | what is copied |

**FABRIK**, with Weight

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Chain | Tip, Root | hand_l, upperarm_l | - | the last and the first bone of the chain |
| Chain | Tip rotation | Keeps rotation / Follows limb / **As target** | - | how the tip points in the end |
| Target | Counted from | Character / World / **Bone** | - | |
| Target | Bone | left_grip | - | what it reaches for |
| Target | Offset, Rotation | 0, 0, 0 | *panel* | from the target |
| Solver | Precision, Most steps | 0.001 m, 20 | - | when it stops |

**Pose Snapshot**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Pose | Name | ragdoll | *panel* | what the game calls in SavePose |
| Pose | Missing | Bind pose / **Last pose** | - | when none was saved |

**Linked Graph**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Graph | File | pistol | - | its inputs become pins |
| Graph | Replaceable | on | - | a layer: the game may put another one in |
| Graph | Name | Weapon | - | for LinkLayer |
| Change | Time | 0.30 s | - | when it is replaced |

**Read Bone**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Bone | Bone | weapon | - | which one |
| Bone | Given in | Character | - | world, character, or parent |
| Bone | From | **Pose** / Bind | - | the animation, or the model as made |

**Smooth**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Smooth | Value | `turnSpeed` | **node** | what it follows |
| Smooth | Time | 0.15 s | **node** | to get most of the way |
| Smooth | Falling | not set | *panel* | if set: another time on the way down |
| Smooth | Angle | off | - | goes the short way round |
| Smooth | First value | **At once** / From 0 | - | when it starts |

**Read Curve**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Curve | Curve | hand_open | *panel* | which one |
| Curve | Missing | 0.00 | - | when the clip has no such curve |

**Select**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Select | By | `weapon` | **node** | what decides |
| Select | Gives | Clip | - | type of the values |
| Select | Others | pistol_idle | *panel* | for values without an entry |

**Random Per Character**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Number | From, to | 0.95, 1.05 | - | the range |
| Number | Seed | 1 | - | two nodes with the same seed give the same number |

**Blend space file (walk_run)**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Horizontal, Vertical | Name, Unit | Right, m/s | - | what the axis stands for; the inputs of the node are called like it |
| Horizontal, Vertical | From, to | -5.50, 5.50 | - | its range |
| Horizontal, Vertical | Smooth | 0.20 s | - | how fast the place follows |
| Horizontal, Vertical | Goes round | off | - | an angle: the end is next to the beginning |
| Playback | Keep step | off | - | clips with steps are kept at the same step |
| Playback | Past the edge | Hold / **Faster** | - | what happens beyond the outermost clips |
| Playback | Up to | 1.60 x | - | only with Faster: the fastest |
| | Add, remove the vertical axis | | - | a field or a line |

**Point (run)**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Point | Clip | run | - | which clip |
| Point | Place | 0.00 m/s, 3.51 m/s | - | where it sits |
| Point | Rate | 1.00 x | - | speed of this clip |
| Point | Mirror | off | - | left and right swapped |
| Point | Single frame | off | - | a pose instead of a clip, for aiming |

**Variable (recoil)**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Variable | Name | recoil | - | renamed everywhere |
| Variable | Type | float | - | its colour |
| Variable | Start value | 0.0 | - | when the character appears |
| Variable | Range | 0, 1 | - | the slider in the list |
| Variable | Saved | on | - | kept in a saved game |

**Graph (nothing selected)**

| Group | Row | Value | Pin | For |
|---|---|---|---|---|
| Graph | Model | npc/base | - | skeleton and bones |
| Graph | Clips from other models | mobster.glb | none | models whose clips can be used too |
| Graph | Clip set | human | - | role to clip |
| Graph | Parent | only of a child graph | - | another one, or None: a graph of its own; button to open it |
| | Changes | - | - | of a child graph: what differs from the parent; click goes there, arrow takes it back |
| | Child graphs | - | - | those that have this one as their parent; plus makes one |

Math nodes without a table (Clamp, Map Range, Lerp and the like) have only their pins, and the panel shows those. A
function node shows its inputs, with a name, a type and a start value for each when the function itself is open.
