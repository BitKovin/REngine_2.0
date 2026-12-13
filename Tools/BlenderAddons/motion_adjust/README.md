# Motion Adjust

Turn a finished animation into a different one without re-animating it: rotate (or move) the motion of the
selected bones around a pivot over a time region, with a smooth blend in and out. It is a live layer on top of
the animation, so you tune it while scrubbing and bake it when it looks right. Works on anything that ends up in
the pose, control-rig animation included (it only looks at the final pose of the bones you select).

Example: a horizontal sword swing becomes a vertical one. Select the hand/arm controls, make a layer with the
pivot on the shoulder, set the angle to 70 degrees around the axis you look along.

## Install

Blender 5.1+. Zip the `motion_adjust` folder (or point Blender at it) and use
Edit > Preferences > Add-ons > Install from Disk. The panel is in the 3D View sidebar (N), tab **Adjust**.

## Use

1. Pose mode. Select the bones whose motion you want to change (hand IK control, FK arm chain, ...).
2. Optional: select the keyframes of the stretch you want to change in the Dope Sheet, or set the timeline
   preview range. That becomes the region (otherwise the scene range is used).
3. Click **Adjust Selected Bones**. The pivot starts at the active bone's head.
4. In the new layer box set **Angle** and the **Axis** (X / Y / Z, **View** = the line you are looking along,
   **Bone** = the active bone's direction). Scrub the timeline: the effect is live.
5. Fix the pivot (**Bone** / **Tail** / **Selection** / **Cursor** buttons: click a bone or move the 3D cursor
   first), the region (**Keys** / **Preview** / **Scene** / **|< Now** / **Now >|**), **Blend In/Out** and **Ease**.
   **Move** shifts the motion as well. **Strength** and the eye icon fade or switch the layer off.
6. **Bake** writes the adjusted motion into the keys of the region (a key on every frame) and deletes the layer.
   Ctrl+Z brings the layer back. **X** deletes the layer and leaves the animation as it was.

Several layers can sit on one armature; they apply in the order they were made.

## How it works

A layer is three empties (`Adjust`, `Adjust Neg`, `Adjust Out`, in the collection *Motion Adjust*) and two
Child Of constraints per bone, all driven by custom properties on the `Adjust` empty. The bone's matrix becomes
`T(pivot + w*move) * R(w*angle) * T(-pivot) * original`, where `w` is a smooth ramp in, a hold and a ramp out.
Constraints and drivers are plain Blender data, so layers keep working if the add-on is switched off. Everything
is in armature space, so moving or turning the armature object carries the layer along.

## Things to know

- Only the top bones of a selection get a constraint; a bone under a selected bone follows it. This also means a
  child with *Inherit Rotation* switched off will not be adjusted unless you add it to a layer of its own.
- The pivot is a fixed point in armature space. If the character travels a lot inside the region (root motion in a
  bone) the pivot does not travel with it.
- Setting the pivot from a bone that the layer itself moves reads that bone as it looks right now, so it jumps
  if you do it mid-region; pick the pivot bone at a frame outside the region.
- Bake writes the pose bone's channels from its final matrix; for a bone that has other constraints of its own
  (IK, Copy ...) on the same bone, bake the adjustment on the control that drives it instead.
- Bake rewrites the region with a key on every frame; use Clean Channels in the Dope Sheet afterwards to thin them.

## Tests

`blender -b --factory-startup --python tests/test_layer.py` builds a rig under a moved and rotated armature object
and checks the live layer against the exact formula on every frame, strength, hard edges, the buttons, the bake
(pose after bake equals the live layer, nothing outside the region changes) and the panel's property paths.
