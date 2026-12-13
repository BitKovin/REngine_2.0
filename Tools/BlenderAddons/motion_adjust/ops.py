"""Operators.  Every operator that touches a layer takes its name in `layer` (the pivot empty's name)."""
import bpy
from bpy.props import EnumProperty, IntProperty, StringProperty
from mathutils import Vector

from . import core


def _arm(context):
    o = context.active_object
    return o if o is not None and o.type == 'ARMATURE' else None


def _layer(self, context):
    arm = _arm(context)
    e = bpy.data.objects.get(self.layer)
    if arm is None or not core.is_layer(e):
        self.report({'ERROR'}, "Adjustment layer not found")
        return None, None
    return arm, e


def _to_arm_point(arm, world_point):
    return arm.matrix_world.inverted() @ world_point


def _to_arm_dir(arm, world_dir):
    return (arm.matrix_world.to_3x3().inverted() @ world_dir).normalized()


def _selected(context):
    return list(context.selected_pose_bones or [])


def _active_pb(context):
    return context.active_pose_bone


def _live(context, arm, pb):
    """The evaluated twin of a pose bone: what is on screen now, not the possibly older stored pose."""
    return arm.evaluated_get(context.evaluated_depsgraph_get()).pose.bones[pb.name]


class ADJ_OT_add(bpy.types.Operator):
    bl_idname = "motion_adjust.add"
    bl_label = "Adjust Selected Bones"
    bl_description = ("Start an adjustment layer on the selected bones. Set the angle, then scrub the timeline: "
                      "the region is your selected keys, the preview range, or the scene range")
    bl_options = {'REGISTER', 'UNDO'}

    pivot: EnumProperty(name="Pivot", items=[
        ('ACTIVE', "Active Bone Head", ""), ('TAIL', "Active Bone Tail", ""),
        ('SELECTION', "Selection Center", ""), ('CURSOR', "3D Cursor", "")], default='ACTIVE')

    @classmethod
    def poll(cls, context):
        return _arm(context) is not None and context.mode == 'POSE' and bool(context.selected_pose_bones)

    def execute(self, context):
        arm = _arm(context)
        sel = _selected(context)
        pivot = pivot_point(context, arm, self.pivot, sel)
        start, end = core.default_range(context.scene, arm, {pb.name for pb in sel})
        axis = view_axis(context, arm) or (0.0, 1.0, 0.0)
        e = core.create_layer(context, arm, pivot, start, end, axis)
        n = len(core.layer_bone_names(arm, e))
        self.report({'INFO'}, "%s: %d bones, frames %d-%d. Set the angle, then scrub." % (e.name, n, start, end))
        return {'FINISHED'}


def pivot_point(context, arm, source, sel):
    """The pivot in ARMATURE space (see core: the whole layer lives there)."""
    if source == 'CURSOR':
        return _to_arm_point(arm, context.scene.cursor.location)
    pb = _active_pb(context)
    if source == 'TAIL' and pb is not None:
        return _live(context, arm, pb).tail.copy()
    if source == 'ACTIVE' and pb is not None:
        return _live(context, arm, pb).head.copy()
    pts = [_live(context, arm, p).head.copy() for p in sel] or [Vector()]
    return sum(pts, Vector()) / len(pts)


def view_axis(context, arm):
    """The direction towards the viewer in ARMATURE space: +angle turns counter-clockwise on screen."""
    rv3d = getattr(context.space_data, "region_3d", None)
    if rv3d is None:
        return None
    return tuple(_to_arm_dir(arm, rv3d.view_rotation @ Vector((0.0, 0.0, 1.0))))


class ADJ_OT_remove(bpy.types.Operator):
    bl_idname = "motion_adjust.remove"
    bl_label = "Delete Layer"
    bl_description = "Delete this adjustment layer; the animation goes back to the original"
    bl_options = {'REGISTER', 'UNDO'}
    layer: StringProperty()

    def execute(self, context):
        arm, e = _layer(self, context)
        if e is None:
            return {'CANCELLED'}
        core.remove_layer(arm, e)
        return {'FINISHED'}


class ADJ_OT_bake(bpy.types.Operator):
    bl_idname = "motion_adjust.bake"
    bl_label = "Bake Into Animation"
    bl_description = ("Write the adjusted motion into the keys of the region (a key on every frame) and delete "
                      "the layer. Undo (Ctrl+Z) brings the layer back")
    bl_options = {'REGISTER', 'UNDO'}
    layer: StringProperty()
    step: IntProperty(name="Key every N frames", default=1, min=1, max=10)

    def execute(self, context):
        arm, e = _layer(self, context)
        if e is None:
            return {'CANCELLED'}
        n = core.bake_layer(context, arm, e, self.step)
        self.report({'INFO'}, "Baked %d bones" % n)
        return {'FINISHED'}


class ADJ_OT_bones(bpy.types.Operator):
    bl_idname = "motion_adjust.bones"
    bl_label = "Bones"
    bl_options = {'REGISTER', 'UNDO'}
    layer: StringProperty()
    action: EnumProperty(items=[('ADD', "Add Selected", "Add the selected bones to this layer"),
                                ('REMOVE', "Remove Selected", "Take the selected bones out of this layer"),
                                ('SELECT', "Select Layer Bones", "Select the bones this layer moves")])

    @classmethod
    def description(cls, context, properties):
        return {'ADD': "Add the selected bones to this layer (a bone under a bone already in the layer follows it)",
                'REMOVE': "Take the selected bones out of this layer",
                'SELECT': "Select the bones this layer moves"}[properties.action]

    def execute(self, context):
        arm, e = _layer(self, context)
        if e is None:
            return {'CANCELLED'}
        if self.action == 'ADD':
            added, skipped = core.add_bones(arm, e, _selected(context))
            msg = "added %d bones" % len(added)
            if skipped:
                msg += "; %d follow a parent already in the layer" % len(skipped)
            self.report({'INFO'}, msg)
        elif self.action == 'REMOVE':
            core.remove_bones(arm, e, _selected(context))
        else:
            names = set(core.layer_bone_names(arm, e))
            for pb in arm.pose.bones:
                core.set_selected(pb, pb.name in names)
            if names:
                arm.data.bones.active = arm.data.bones[sorted(names)[0]]
        return {'FINISHED'}


class ADJ_OT_pivot(bpy.types.Operator):
    bl_idname = "motion_adjust.pivot"
    bl_label = "Set Pivot"
    bl_options = {'REGISTER', 'UNDO'}
    layer: StringProperty()
    source: EnumProperty(items=[('ACTIVE', "Active Bone", "Pivot at the head of the active bone"),
                                ('TAIL', "Bone Tail", "Pivot at the tail of the active bone"),
                                ('SELECTION', "Selection", "Pivot at the center of the selected bones"),
                                ('CURSOR', "3D Cursor", "Pivot at the 3D cursor")])

    @classmethod
    def description(cls, context, properties):
        return {'ACTIVE': "Pivot at the head of the active bone", 'TAIL': "Pivot at the tail of the active bone",
                'SELECTION': "Pivot at the center of the selected bones",
                'CURSOR': "Pivot at the 3D cursor"}[properties.source]

    def execute(self, context):
        arm, e = _layer(self, context)
        if e is None:
            return {'CANCELLED'}
        e.location = pivot_point(context, arm, self.source, _selected(context))
        return {'FINISHED'}


class ADJ_OT_axis(bpy.types.Operator):
    bl_idname = "motion_adjust.axis"
    bl_label = "Set Axis"
    bl_options = {'REGISTER', 'UNDO'}
    layer: StringProperty()
    source: EnumProperty(items=[('X', "X", "Rotate around the armature X axis"), ('Y', "Y", "Rotate around the armature Y axis"),
                                ('Z', "Z", "Rotate around the armature Z axis"),
                                ('VIEW', "View", "Rotate around the line you are looking along (+angle turns "
                                                 "counter-clockwise on screen)"),
                                ('BONE', "Bone", "Rotate around the active bone's own direction")])

    @classmethod
    def description(cls, context, properties):
        return {'X': "Rotate around the armature X axis", 'Y': "Rotate around the armature Y axis",
                'Z': "Rotate around the armature Z axis",
                'VIEW': "Rotate around the line you are looking along (+angle turns counter-clockwise on screen)",
                'BONE': "Rotate around the active bone's own direction"}[properties.source]

    def execute(self, context):
        arm, e = _layer(self, context)
        if e is None:
            return {'CANCELLED'}
        if self.source in 'XYZ':
            v = Vector({'X': (1, 0, 0), 'Y': (0, 1, 0), 'Z': (0, 0, 1)}[self.source])
        elif self.source == 'VIEW':
            v = Vector(view_axis(context, arm) or (0, 1, 0))
        else:
            pb = _active_pb(context)
            if pb is None:
                self.report({'WARNING'}, "No active bone")
                return {'CANCELLED'}
            v = (_live(context, arm, pb).matrix.to_3x3() @ Vector((0, 1, 0))).normalized()
        e.rotation_mode = 'AXIS_ANGLE'
        a = e.rotation_axis_angle
        e.rotation_axis_angle = (a[0], v.x, v.y, v.z)
        return {'FINISHED'}


class ADJ_OT_range(bpy.types.Operator):
    bl_idname = "motion_adjust.range"
    bl_label = "Set Region"
    bl_options = {'REGISTER', 'UNDO'}
    layer: StringProperty()
    source: EnumProperty(items=[('KEYS', "Selected Keys", "Region = first to last selected keyframe of the layer's bones"),
                                ('PREVIEW', "Preview Range", "Region = the timeline preview range"),
                                ('SCENE', "Scene Range", "Region = the whole scene frame range"),
                                ('START_NOW', "Start = Now", "Region starts at the current frame"),
                                ('END_NOW', "End = Now", "Region ends at the current frame")])

    @classmethod
    def description(cls, context, properties):
        return {'KEYS': "Region = first to last selected keyframe of the layer's bones",
                'PREVIEW': "Region = the timeline preview range", 'SCENE': "Region = the whole scene frame range",
                'START_NOW': "Region starts at the current frame",
                'END_NOW': "Region ends at the current frame"}[properties.source]

    def execute(self, context):
        arm, e = _layer(self, context)
        if e is None:
            return {'CANCELLED'}
        sc = context.scene
        if self.source == 'KEYS':
            r = core.selected_key_range(arm, set(core.layer_bone_names(arm, e)))
            if not r or r[1] <= r[0]:
                self.report({'WARNING'}, "Select two or more keyframes of the layer's bones in the Dope Sheet")
                return {'CANCELLED'}
            e["adj_start"], e["adj_end"] = int(round(r[0])), int(round(r[1]))
        elif self.source == 'PREVIEW':
            e["adj_start"], e["adj_end"] = sc.frame_preview_start, sc.frame_preview_end
        elif self.source == 'SCENE':
            e["adj_start"], e["adj_end"] = sc.frame_start, sc.frame_end
        elif self.source == 'START_NOW':
            e["adj_start"] = sc.frame_current
            e["adj_end"] = max(e["adj_end"], sc.frame_current + 1)
        else:
            e["adj_end"] = sc.frame_current
            e["adj_start"] = min(e["adj_start"], sc.frame_current - 1)
        e.update_tag()                       # custom properties written from code do not wake the drivers by themselves
        return {'FINISHED'}


CLASSES = [ADJ_OT_add, ADJ_OT_remove, ADJ_OT_bake, ADJ_OT_bones, ADJ_OT_pivot, ADJ_OT_axis, ADJ_OT_range]
