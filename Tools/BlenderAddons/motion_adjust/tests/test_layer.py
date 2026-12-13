"""Run:  blender -b --factory-startup --python tests/test_layer.py     (exit code 1 when a check fails)"""
import math
import os
import sys

import bpy
from mathutils import Euler, Matrix, Quaternion, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))
import motion_adjust                                   # noqa: E402
from motion_adjust import core                         # noqa: E402

FAILS = []


def check(cond, msg):
    print(("ok   " if cond else "FAIL ") + msg)
    if not cond:
        FAILS.append(msg)


def mat_err(a, b):
    return max(abs(a[i][j] - b[i][j]) for i in range(4) for j in range(4))


bpy.ops.wm.read_factory_settings(use_empty=True)
motion_adjust.register()
sc = bpy.context.scene
sc.frame_start, sc.frame_end = 1, 80

# --- rig: armature object itself is moved and turned, so any local/world mix-up shows
arm_data = bpy.data.armatures.new("Rig")
arm = bpy.data.objects.new("Rig", arm_data)
sc.collection.objects.link(arm)
arm.location = (2.0, -1.0, 0.5)
arm.rotation_euler = (0.0, 0.0, math.radians(35))
bpy.context.view_layer.objects.active = arm
arm.select_set(True)
bpy.ops.object.mode_set(mode='EDIT')
eb = arm_data.edit_bones
spine = eb.new("spine"); spine.head, spine.tail = (0, 0, 1.0), (0, 0, 1.5)
upper = eb.new("upper"); upper.head, upper.tail = (0, 0, 1.5), (0.4, 0, 1.5); upper.parent = spine
fore = eb.new("fore"); fore.head, fore.tail = (0.4, 0, 1.5), (0.8, 0, 1.5); fore.parent = upper
hand = eb.new("hand_ik"); hand.head, hand.tail = (0.8, 0, 1.5), (0.9, 0, 1.5)
bpy.ops.object.mode_set(mode='POSE')
pb = arm.pose.bones
pb["upper"].rotation_mode = 'QUATERNION'
pb["fore"].rotation_mode = 'QUATERNION'
pb["hand_ik"].rotation_mode = 'XYZ'

# horizontal swing: FK upper arm turns around Z, IK hand control travels along an arc and rolls
for f, ang in ((1, -60), (20, -20), (40, 40), (60, 70), (80, 70)):
    pb["upper"].rotation_quaternion = Euler((0, 0, math.radians(ang)), 'XYZ').to_quaternion()
    pb["upper"].keyframe_insert("rotation_quaternion", frame=f)
    pb["fore"].rotation_quaternion = Euler((0, 0, math.radians(ang * 0.3)), 'XYZ').to_quaternion()
    pb["fore"].keyframe_insert("rotation_quaternion", frame=f)
    r = 0.8
    pb["hand_ik"].location = (r * math.sin(math.radians(ang)) - 0.0, -r * (1 - math.cos(math.radians(ang))), 0.0)
    pb["hand_ik"].keyframe_insert("location", frame=f)
    pb["hand_ik"].rotation_euler = (math.radians(ang), 0, math.radians(ang * 0.5))
    pb["hand_ik"].keyframe_insert("rotation_euler", frame=f)

NAMES = ["spine", "upper", "fore", "hand_ik"]


def _tag():
    try:
        e.update_tag()
    except ReferenceError:
        pass


def world_mats(frame):
    _tag()
    sc.frame_set(frame)
    ev = arm.evaluated_get(bpy.context.evaluated_depsgraph_get())
    return {n: ev.pose.bones[n].matrix.copy() for n in NAMES}          # armature space


# --- add through the operator, as the button does (selected hand + upper + fore -> fore must be skipped)
def select(*names):
    for pb_ in arm.pose.bones:
        core.set_selected(pb_, pb_.name in names)


select("upper", "fore", "hand_ik")
arm_data.bones.active = arm_data.bones["upper"]
sc.cursor.location = (0.3, 0.2, 1.4)
sc.frame_current = 1
r = bpy.ops.motion_adjust.add(pivot='CURSOR')
check(r == {'FINISHED'}, "add operator runs")
layers = core.layers_of(arm)
check(len(layers) == 1, "one layer exists")
e = layers[0]
check(core.layer_bone_names(arm, e) == ["hand_ik", "upper"], "child 'fore' skipped, got %s" % core.layer_bone_names(arm, e))
check(len(core.layer_constraints(arm, e)) == 4, "two Child Of per top bone")
check(all(c.set_inverse_pending is False for _, c in core.layer_constraints(arm, e)), "inverse is not pending")

e["adj_start"], e["adj_end"], e["adj_in"], e["adj_out_frames"], e["adj_ease"] = 20, 60, 10, 8, 1.0
ANGLE, AXIS, OFF = math.radians(70), Vector((0.2, 0.3, 0.9)).normalized(), Vector((0.1, -0.05, 0.2))
e.rotation_axis_angle = (ANGLE, AXIS.x, AXIS.y, AXIS.z)
e["adj_offset"] = list(OFF)
PIVOT = Vector(e.location)
check((PIVOT - arm.matrix_world.inverted() @ Vector((0.3, 0.2, 1.4))).length < 1e-5, "pivot = 3D cursor, stored in armature space")
bpy.context.view_layer.update()
check((e.matrix_world.translation - Vector((0.3, 0.2, 1.4))).length < 1e-5, "pivot empty is drawn at the cursor in the world")

# --- live layer equals T(p + w*o) R(w*angle) T(-p) * original, at every frame
orig = {}
e["adj_on"] = 0
for f in range(1, 81):
    orig[f] = world_mats(f)
e["adj_on"] = 1
worst = 0.0
for f in range(1, 81):
    w = core.weight_at(e, f)
    got = world_mats(f)
    adj = Matrix.Translation(PIVOT + w * OFF) @ Matrix.Rotation(w * ANGLE, 4, AXIS) @ Matrix.Translation(-PIVOT)
    for n in NAMES:
        expect = orig[f][n] if n in ("spine",) else adj @ orig[f][n]
        worst = max(worst, mat_err(got[n], expect))
    if f in (19, 20, 30, 40, 52, 60, 70):
        out_w = e["adj_neg"]["adj_w"]
        check(abs(out_w - w) < 1e-5, "driver weight at frame %d: %.4f vs %.4f" % (f, out_w, w))
check(worst < 1e-4, "live pose matches the exact math on all 80 frames (worst error %.2e)" % worst)
check(core.weight_at(e, 19) == 0 and abs(core.weight_at(e, 35) - 1) < 1e-9 and core.weight_at(e, 61) == 0,
      "weight is 0 before the region, 1 inside, 0 after")
check(mat_err(world_mats(10)["hand_ik"], orig[10]["hand_ik"]) < 1e-6, "no change outside the region")

# --- strength and enable
e["adj_strength"] = 0.5
w = core.weight_at(e, 40)
got = world_mats(40)["hand_ik"]
adj = Matrix.Translation(PIVOT + w * OFF) @ Matrix.Rotation(w * ANGLE, 4, AXIS) @ Matrix.Translation(-PIVOT)
check(abs(w - 0.5) < 1e-9 and mat_err(got, adj @ orig[40]["hand_ik"]) < 1e-4, "strength 0.5 = half the adjustment")
e["adj_strength"] = 1.0

# --- hard edges (no blends)
e["adj_in"], e["adj_out_frames"] = 0, 0
check(core.weight_at(e, 20) > 0.999 and core.weight_at(e, 60) > 0.999 and core.weight_at(e, 19) == 0
      and core.weight_at(e, 61) == 0, "zero blends give a hard region")
e.update_tag(); sc.frame_set(20); check(abs(e["adj_neg"]["adj_w"] - 1.0) < 1e-3, "driver agrees on the hard start frame")
e["adj_in"], e["adj_out_frames"] = 10, 8

# --- add / remove bones keeps parents-only rule
select("spine")
bpy.ops.motion_adjust.bones(layer=e.name, action='ADD')
check(core.layer_bone_names(arm, e) == ["hand_ik", "spine"], "adding the root removes its descendants from the layer: %s"
      % core.layer_bone_names(arm, e))
bpy.ops.motion_adjust.bones(layer=e.name, action='REMOVE')
select("upper", "hand_ik")
bpy.ops.motion_adjust.bones(layer=e.name, action='ADD')
check(core.layer_bone_names(arm, e) == ["hand_ik", "upper"], "bones back")

# --- axis / pivot / range buttons
arm_data.bones.active = arm_data.bones["fore"]
def _fore():
    _tag(); sc.frame_set(sc.frame_current)
    return arm.evaluated_get(bpy.context.evaluated_depsgraph_get()).pose.bones["fore"]


expect_ax = (_fore().matrix.to_3x3() @ Vector((0, 1, 0))).normalized()
bpy.ops.motion_adjust.axis(layer=e.name, source="BONE")
ax = Vector(e.rotation_axis_angle[1:])
check((ax - expect_ax).length < 1e-5, "axis from bone")
bpy.ops.motion_adjust.axis(layer=e.name, source='Z')
check(tuple(round(x, 5) for x in e.rotation_axis_angle[1:]) == (0.0, 0.0, 1.0), "axis Z")
_exp = _fore().head.copy()
bpy.ops.motion_adjust.pivot(layer=e.name, source="ACTIVE")
check((Vector(e.location) - _exp).length < 1e-5, "pivot from active bone head: %s vs %s" % (tuple(e.location), tuple(_exp)))
sc.use_preview_range = True
sc.frame_preview_start, sc.frame_preview_end = 5, 45
bpy.ops.motion_adjust.range(layer=e.name, source='PREVIEW')
check((e["adj_start"], e["adj_end"]) == (5, 45), "region from preview range")
# selected keys: select keys 20 and 40 of hand_ik only
for fc in core.iter_fcurves(arm):
    for kp in fc.keyframe_points:
        kp.select_control_point = fc.data_path.startswith('pose.bones["hand_ik"]') and kp.co.x in (20.0, 40.0)
bpy.ops.motion_adjust.range(layer=e.name, source='KEYS')
check((e["adj_start"], e["adj_end"]) == (20, 40), "region from selected keys: %s" % ((e["adj_start"], e["adj_end"]),))
sc.frame_set(33)
bpy.ops.motion_adjust.range(layer=e.name, source='END_NOW')
check(e["adj_end"] == 33, "End = Now")

# --- bake: pose after bake equals pose of the live layer, layer is gone
e["adj_start"], e["adj_end"], e["adj_in"], e["adj_out_frames"] = 20, 60, 10, 8
e["adj_ease"] = 1.0
e.rotation_axis_angle = (ANGLE, AXIS.x, AXIS.y, AXIS.z)
e.location = PIVOT
live = {f: world_mats(f) for f in range(1, 81)}
bpy.ops.motion_adjust.bake(layer=e.name)
check(core.layers_of(arm) == [], "layer deleted after bake")
check(not any(pb_.constraints for pb_ in arm.pose.bones), "constraints removed after bake")
check(not [o for o in bpy.data.objects if o.name.startswith("Adjust")], "helper empties removed")
worst = 0.0
for f in range(1, 81):
    got = world_mats(f)
    for n in NAMES:
        worst = max(worst, mat_err(got[n], live[f][n]))
check(worst < 2e-3, "baked animation reproduces the live layer on all frames (worst error %.2e)" % worst)
# keys keep sign continuity: no quaternion flip between consecutive baked frames
q_prev = None
flips = 0
for f in range(20, 61):
    sc.frame_set(f)
    q = arm.pose.bones["upper"].rotation_quaternion.copy()
    if q_prev is not None and q.dot(q_prev) < 0:
        flips += 1
    q_prev = q
check(flips == 0, "no quaternion sign flips across the baked region")


# --- the panel: draw it into a recording layout that checks every property path and operator it uses
from motion_adjust import ui as adj_ui                 # noqa: E402


class Rec:
    def __init__(self, log):
        self.log = log
        self.enabled = True
        self.scale_y = 1.0

    def _sub(self, **kw):
        return Rec(self.log)

    box = column = row = split = _sub

    def label(self, **kw):
        pass

    def prop(self, data, name, index=-1, **kw):
        try:
            if name.startswith("["):
                data.path_resolve(name)
            else:
                getattr(data, name)
        except Exception as ex:                        # noqa: BLE001
            self.log.append("bad property %r on %s: %s" % (name, getattr(data, "name", data), ex))

    def operator(self, idname, **kw):
        grp, op = idname.split(".")
        if not hasattr(getattr(bpy.ops, grp), op):
            self.log.append("no operator " + idname)
        return types_ns()


class types_ns:
    pass


# make a fresh layer to draw
select("upper", "hand_ik")
bpy.ops.motion_adjust.add(pivot='SELECTION')
log = []
for layer in core.layers_of(arm):
    adj_ui.draw_layer(Rec(log), arm, layer)
check(not log, "panel draws with valid property paths and operators %s" % log)
print("\nFAILED: %d" % len(FAILS) if FAILS else "\nALL PASSED")
sys.exit(1 if FAILS else 0)
