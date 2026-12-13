"""Motion Adjust core: a layer is three empties plus two Child Of constraints per bone.

    pivot empty  (E)   visible, parented to the armature object; its location is the pivot, its axis-angle
                       rotation is the adjustment, its custom properties (adj_*) hold the time range, blends,
                       strength and move offset
    Out          (hidden) sits at pivot + w*offset, rotated by w * E's rotation (Copy Rotation, influence = w)
    Neg          (hidden) sits at -pivot

    adjusted bone matrix = Out * Neg * original = T(pivot + w*offset) * R(w) * T(-pivot) * original

Everything is in ARMATURE space.  For a pose bone, Child Of computes armature^-1 * target_world * bone_matrix (the
bone matrix is armature space, the target matrix is world space), so all three empties are parented to the armature
object with an identity parent inverse: their world matrix is armature * local, the armature factor cancels, and
the numbers on the empties (pivot, offset, axis) are armature-space values.  Moving or turning the armature
object carries the layer along.

w is computed by a driver on each of Out's location and Copy Rotation influence: a smooth ramp in, a hold, a
smooth ramp out, times strength.  Everything is plain Blender data (constraints, drivers, custom properties), so
the layer keeps working with the add-on disabled and sits on top of whatever the rig already does, which is why
it works for control-rig animation: it only ever looks at the final pose of the bones.
"""
import math
import re

import bpy
from mathutils import Matrix, Vector

COLLECTION = "Motion Adjust"
TWO_PI = 2.0 * math.pi


# ---------------------------------------------------------------------------------------------- lookup

def is_layer(o):
    return o is not None and getattr(o, "type", None) == 'EMPTY' and bool(o.get("adj_layer"))


def helpers(e):
    return e.get("adj_neg"), e.get("adj_out")


def layers_of(arm_obj):
    return sorted((o for o in bpy.data.objects if is_layer(o) and o.get("adj_armature") == arm_obj),
                  key=lambda o: o.name)


def layer_constraints(arm_obj, e):
    """[(pose bone, constraint)] of every constraint that belongs to layer e."""
    neg, out = helpers(e)
    found = []
    for pb in arm_obj.pose.bones:
        for c in pb.constraints:
            if c.type == 'CHILD_OF' and c.target is not None and (c.target == neg or c.target == out):
                found.append((pb, c))
    return found


def layer_bone_names(arm_obj, e):
    return sorted({pb.name for pb, _ in layer_constraints(arm_obj, e)})


def depth(pb):
    n = 0
    while pb.parent:
        pb = pb.parent
        n += 1
    return n


def has_ancestor_in(pb, names):
    p = pb.parent
    while p:
        if p.name in names:
            return True
        p = p.parent
    return False


# ---------------------------------------------------------------------------------------------- animation data

def iter_fcurves(obj):
    adt = obj.animation_data
    act = adt.action if adt else None
    if act is None:
        return
    if hasattr(act, "layers"):                      # Blender 4.4+ layered actions
        for layer in act.layers:
            for strip in layer.strips:
                if strip.type != 'KEYFRAME':
                    continue
                cb = strip.channelbag(adt.action_slot)
                if cb is not None:
                    yield from cb.fcurves
    else:
        yield from act.fcurves


_BONE_PATH = re.compile(r'pose\.bones\["(.+?)"\]\.(\w+)')


def selected_key_range(arm_obj, names=None):
    """(first, last) frame of the selected keyframes on the given bones (all bones when names is None)."""
    lo = hi = None
    for fc in iter_fcurves(arm_obj):
        if names is not None:
            m = _BONE_PATH.match(fc.data_path)
            if not m or m.group(1) not in names:
                continue
        for kp in fc.keyframe_points:
            if kp.select_control_point:
                x = kp.co.x
                lo = x if lo is None else min(lo, x)
                hi = x if hi is None else max(hi, x)
    return None if lo is None else (lo, hi)


def default_range(scene, arm_obj, names):
    r = selected_key_range(arm_obj, names)
    if r and r[1] > r[0]:
        return int(round(r[0])), int(round(r[1]))
    if scene.use_preview_range:
        return scene.frame_preview_start, scene.frame_preview_end
    return scene.frame_start, scene.frame_end


# ---------------------------------------------------------------------------------------------- layer building

def _collection(scene):
    col = bpy.data.collections.get(COLLECTION)
    if col is None:
        col = bpy.data.collections.new(COLLECTION)
    if col.name not in scene.collection.children:
        try:
            scene.collection.children.link(col)
        except RuntimeError:
            pass
    return col


def _prop(e, name, value, **ui):
    e[name] = value
    e.id_properties_ui(name).update(**ui)


def _driver(owner, path, index, expr, variables):
    fc = owner.driver_add(path, index) if index is not None else owner.driver_add(path)
    d = fc.driver
    d.type = 'SCRIPTED'
    d.expression = expr
    for name, idb, dp in variables:
        v = d.variables.new()
        v.name = name
        v.type = 'SINGLE_PROP'
        v.targets[0].id_type = 'OBJECT'
        v.targets[0].id = idb
        v.targets[0].data_path = dp
    return fc


def _weight_expression():
    a = "clamp((frame-t0+0.0001)/max(bi,0.0001),0,1)"
    b = "clamp((t1-frame+0.0001)/max(bo,0.0001),0,1)"
    return ("on*st*lerp({a},smoothstep(0,1,{a}),k)*lerp({b},smoothstep(0,1,{b}),k)"
            .format(a=a, b=b))


def create_layer(context, arm_obj, pivot, start, end, axis=(0.0, 1.0, 0.0)):
    scene = context.scene
    col = _collection(scene)

    e = bpy.data.objects.new("Adjust", None)
    e.empty_display_type = 'ARROWS'
    e.empty_display_size = 0.2
    e.show_in_front = True
    e.rotation_mode = 'AXIS_ANGLE'
    e.rotation_axis_angle = (0.0, axis[0], axis[1], axis[2])
    e.parent = arm_obj                       # identity parent inverse: e.location is armature space (see module doc)
    e.location = pivot
    col.objects.link(e)

    neg = bpy.data.objects.new(e.name + " Neg", None)
    out = bpy.data.objects.new(e.name + " Out", None)
    for o in (neg, out):
        o.parent = arm_obj                   # world = armature * local: cancels the armature factor of Child Of
        o.empty_display_type = 'PLAIN_AXES'
        o.empty_display_size = 0.05
        col.objects.link(o)
        o.hide_select = True
        o.hide_render = True
        o.hide_set(True)

    length = max(1, end - start)
    blend = max(1, min(8, int(length * 0.25)))
    _prop(e, "adj_layer", 1)
    _prop(e, "adj_armature", arm_obj)
    _prop(e, "adj_neg", neg)
    _prop(e, "adj_out", out)
    _prop(e, "adj_on", 1, min=0, max=1, description="Layer enabled")
    _prop(e, "adj_strength", 1.0, min=0.0, max=2.0, soft_max=1.0, description="Overall strength of the adjustment")
    _prop(e, "adj_start", int(start), description="First frame of the adjusted region (weight starts at 0 here)")
    _prop(e, "adj_end", int(end), description="Last frame of the adjusted region (weight is back at 0 here)")
    _prop(e, "adj_in", blend, min=0, description="Frames to fade the adjustment in, from Start")
    _prop(e, "adj_out_frames", blend, min=0, description="Frames to fade the adjustment out, ending at End")
    _prop(e, "adj_ease", 1.0, min=0.0, max=1.0, description="0 = linear fade, 1 = smooth ease in and out")
    _prop(e, "adj_offset", [0.0, 0.0, 0.0], description="Extra move of the bones (armature axes)")
    _prop(e, "adj_open", 1)

    # Every driver that needs the weight computes it itself from E's plain properties.  Chaining them through a
    # driven custom property (Neg["adj_w"]) made Blender evaluate a stale value on a random frame, so adj_w is
    # only a read-out for the panel and nothing reads it.
    _prop(neg, "adj_w", 0.0)
    wvars = [("t0", e, '["adj_start"]'), ("t1", e, '["adj_end"]'), ("bi", e, '["adj_in"]'),
             ("bo", e, '["adj_out_frames"]'), ("k", e, '["adj_ease"]'),
             ("st", e, '["adj_strength"]'), ("on", e, '["adj_on"]')]
    W = _weight_expression()
    _driver(neg, '["adj_w"]', None, W, wvars)

    for i in range(3):
        _driver(neg, "location", i, "-p", [("p", e, "location[%d]" % i)])
        _driver(out, "location", i, "p+(%s)*o" % W,
                wvars + [("p", e, "location[%d]" % i), ("o", e, '["adj_offset"][%d]' % i)])

    rot = out.constraints.new('COPY_ROTATION')
    rot.target = e
    rot.mix_mode = 'REPLACE'
    rot.target_space = 'LOCAL'               # E's own rotation, whatever the armature object does
    rot.owner_space = 'LOCAL'
    _driver(rot, "influence", None, W, wvars)

    add_bones(arm_obj, e, [arm_obj.pose.bones[n] for n in _selected_names(arm_obj)])
    return e


def is_selected(pb):
    return pb.select if hasattr(pb, "select") else pb.bone.select          # 5.1 moved selection to the pose bone


def set_selected(pb, state):
    if hasattr(pb, "select"):
        pb.select = state
    else:
        pb.bone.select = state


def _selected_names(arm_obj):
    return [pb.name for pb in arm_obj.pose.bones if is_selected(pb)]


def _add_constraints(pb, e):
    neg, out = helpers(e)
    for target, tag in ((neg, "A"), (out, "B")):
        c = pb.constraints.new('CHILD_OF')
        c.name = "%s %s" % (e.name, tag)
        c.target = target
        c.set_inverse_pending = False
        c.inverse_matrix = Matrix.Identity(4)


def add_bones(arm_obj, e, pbones):
    """Adds the bones to layer e.  A bone whose ancestor is in the layer is skipped (it follows its parent).
    Returns (added, skipped_names)."""
    existing = set(layer_bone_names(arm_obj, e))
    wanted = existing | {pb.name for pb in pbones}
    keep = {n for n in wanted if not has_ancestor_in(arm_obj.pose.bones[n], wanted)}
    for n in sorted(existing - keep):
        remove_bones(arm_obj, e, [arm_obj.pose.bones[n]])
    added = []
    for n in sorted(keep - existing):
        _add_constraints(arm_obj.pose.bones[n], e)
        added.append(n)
    skipped = sorted((wanted - keep) - existing)
    return added, skipped


def remove_bones(arm_obj, e, pbones):
    names = {pb.name for pb in pbones}
    n = 0
    for pb, c in layer_constraints(arm_obj, e):
        if pb.name in names:
            pb.constraints.remove(c)
            n += 1
    return n


def remove_layer(arm_obj, e):
    for pb, c in layer_constraints(arm_obj, e):
        pb.constraints.remove(c)
    neg, out = helpers(e)
    for o in (neg, out, e):
        if o is not None:
            bpy.data.objects.remove(o, do_unlink=True)


# ---------------------------------------------------------------------------------------------- weight (for UI and tests)

def smooth(x):
    return x * x * (3.0 - 2.0 * x)


def weight_at(e, frame):
    """The same weight the driver computes (for tests)."""
    t0, t1 = e["adj_start"], e["adj_end"]
    bi, bo, k = e["adj_in"], e["adj_out_frames"], e["adj_ease"]

    def clamp(x):
        return max(0.0, min(1.0, x))

    a = clamp((frame - t0 + 0.0001) / max(bi, 0.0001))
    b = clamp((t1 - frame + 0.0001) / max(bo, 0.0001))
    f = lambda x: x + (smooth(x) - x) * k
    return e["adj_on"] * e["adj_strength"] * f(a) * f(b)


# ---------------------------------------------------------------------------------------------- bake

def bake_layer(context, arm_obj, e, step=1):
    """Writes the adjusted pose of the layer's bones into the current action as a key on every frame of the
    region, then deletes the layer.  Returns the number of baked bones."""
    scene = context.scene
    cons = layer_constraints(arm_obj, e)
    names = sorted({pb.name for pb, _ in cons}, key=lambda n: depth(arm_obj.pose.bones[n]))
    if not names:
        remove_layer(arm_obj, e)
        return 0
    f0 = int(math.floor(e["adj_start"]))
    f1 = int(math.ceil(e["adj_end"]))
    frames = list(range(f0, f1 + 1, max(1, int(step))))
    if frames[-1] != f1:
        frames.append(f1)
    keyed_scale = {n for n in names
                   for fc in iter_fcurves(arm_obj)
                   if fc.data_path == 'pose.bones["%s"].scale' % n}
    saved = scene.frame_current

    captured = {}
    for f in frames:                                  # pass 1: final matrices with the layer on
        scene.frame_set(f)
        deps = context.evaluated_depsgraph_get()
        pose = arm_obj.evaluated_get(deps).pose
        captured[f] = {n: pose.bones[n].matrix.copy() for n in names}

    edges = _record_boundary_handles(arm_obj, names, f0, f1)
    remove_layer(arm_obj, e)                          # pass 2: the original animation, rewritten
    for f in frames:
        scene.frame_set(f)
        for n in names:
            pb = arm_obj.pose.bones[n]
            mode = pb.rotation_mode
            ref_q = pb.rotation_quaternion.copy()
            ref_e = pb.rotation_euler.copy()
            pb.matrix = captured[f][n]
            if mode == 'QUATERNION':
                if pb.rotation_quaternion.dot(ref_q) < 0.0:
                    pb.rotation_quaternion = -pb.rotation_quaternion.copy()
            elif mode != 'AXIS_ANGLE':
                eul = pb.rotation_euler.copy()
                for i in range(3):
                    eul[i] += TWO_PI * round((ref_e[i] - eul[i]) / TWO_PI)
                pb.rotation_euler = eul
            pb.keyframe_insert("location", frame=f, group=n)
            pb.keyframe_insert({'QUATERNION': "rotation_quaternion", 'AXIS_ANGLE': "rotation_axis_angle"}
                               .get(mode, "rotation_euler"), frame=f, group=n)
            if n in keyed_scale or (pb.scale - Vector((1, 1, 1))).length > 1e-6:
                pb.keyframe_insert("scale", frame=f, group=n)
    _restore_boundary_handles(arm_obj, edges, f0, f1)
    scene.frame_set(saved)
    return len(names)


def _bone_curves(arm_obj, names):
    for fc in iter_fcurves(arm_obj):
        m = _BONE_PATH.match(fc.data_path)
        if m and m.group(1) in names:
            yield fc


def _key_at(fc, frame):
    for kp in fc.keyframe_points:
        if abs(kp.co.x - frame) < 1e-3:
            return kp
    return None


def _record_boundary_handles(arm_obj, names, f0, f1):
    """Writing a key on every frame of the region recomputes the auto handle of the key at each edge from its
    new neighbour, which would bend the untouched stretch just outside the region.  Remember the outer handles of
    the edge keys that exist now; _restore_boundary_handles puts them back."""
    rec = {}
    for fc in _bone_curves(arm_obj, set(names)):
        k0, k1 = _key_at(fc, f0), _key_at(fc, f1)
        rec[(fc.data_path, fc.array_index)] = (
            tuple(k0.handle_left) if k0 else None, tuple(k1.handle_right) if k1 else None)
    return rec


def _restore_boundary_handles(arm_obj, rec, f0, f1):
    for fc in iter_fcurves(arm_obj):
        r = rec.get((fc.data_path, fc.array_index))
        if r is None:
            continue
        left, right = r
        k0, k1 = _key_at(fc, f0), _key_at(fc, f1)
        if left is not None and k0 is not None:
            k0.handle_left_type = 'FREE'
            k0.handle_left = left
        if right is not None and k1 is not None:
            k1.handle_right_type = 'FREE'
            k1.handle_right = right
        fc.update()
