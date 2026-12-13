"""Sidebar panel: 3D View > N panel > Adjust."""
import bpy

from . import core


def _op(layout, idname, layer, text="", icon='NONE', **kw):
    op = layout.operator(idname, text=text, icon=icon)
    op.layer = layer
    for k, v in kw.items():
        setattr(op, k, v)
    return op


def draw_layer(layout, arm, e):
    box = layout.box()
    head = box.row(align=True)
    head.prop(e, '["adj_open"]', text="", icon='TRIA_DOWN' if e["adj_open"] else 'TRIA_RIGHT', emboss=False)
    head.prop(e, "name", text="")
    head.prop(e, '["adj_on"]', text="", icon='HIDE_OFF' if e["adj_on"] else 'HIDE_ON')
    _op(head, "motion_adjust.bake", e.name, icon='KEY_HLT', text="Bake")
    _op(head, "motion_adjust.remove", e.name, icon='X', text="")
    if not e["adj_open"]:
        return

    col = box.column(align=True)
    col.label(text="Rotate")
    col.prop(e, "rotation_axis_angle", index=0, text="Angle")
    row = col.row(align=True)
    for s in ('X', 'Y', 'Z', 'VIEW', 'BONE'):
        _op(row, "motion_adjust.axis", e.name, text=s.title() if len(s) > 1 else s, source=s)
    row = col.row(align=True)
    for i in (1, 2, 3):
        row.prop(e, "rotation_axis_angle", index=i, text="XYZ"[i - 1])

    col = box.column(align=True)
    col.label(text="Move")
    col.prop(e, '["adj_offset"]', text="")

    col = box.column(align=True)
    col.label(text="Pivot")
    row = col.row(align=True)
    for s, t in (('ACTIVE', "Bone"), ('TAIL', "Tail"), ('SELECTION', "Selection"), ('CURSOR', "Cursor")):
        _op(row, "motion_adjust.pivot", e.name, text=t, source=s)
    col.prop(e, "location", text="")

    col = box.column(align=True)
    col.label(text="Region")
    row = col.row(align=True)
    row.prop(e, '["adj_start"]', text="Start")
    row.prop(e, '["adj_end"]', text="End")
    row = col.row(align=True)
    row.prop(e, '["adj_in"]', text="Blend In")
    row.prop(e, '["adj_out_frames"]', text="Blend Out")
    col.prop(e, '["adj_ease"]', text="Ease", slider=True)
    row = col.row(align=True)
    for s, t in (('KEYS', "Keys"), ('PREVIEW', "Preview"), ('SCENE', "Scene"),
                 ('START_NOW', "|< Now"), ('END_NOW', "Now >|")):
        _op(row, "motion_adjust.range", e.name, text=t, source=s)

    out = e.get("adj_neg")
    col = box.column(align=True)
    col.prop(e, '["adj_strength"]', text="Strength", slider=True)
    if out is not None:
        sub = col.row()
        sub.enabled = False
        sub.prop(out, '["adj_w"]', text="Weight now", slider=True)

    names = core.layer_bone_names(arm, e)
    col = box.column(align=True)
    col.label(text="Bones: %d" % len(names) + (" (%s%s)" % (", ".join(names[:3]), ", ..." if len(names) > 3 else "")
                                                if names else ""))
    row = col.row(align=True)
    _op(row, "motion_adjust.bones", e.name, text="Add", icon='ADD', action='ADD')
    _op(row, "motion_adjust.bones", e.name, text="Remove", icon='REMOVE', action='REMOVE')
    _op(row, "motion_adjust.bones", e.name, text="Select", icon='RESTRICT_SELECT_OFF', action='SELECT')


class ADJ_PT_main(bpy.types.Panel):
    bl_label = "Motion Adjust"
    bl_idname = "ADJ_PT_main"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "Adjust"

    @classmethod
    def poll(cls, context):
        o = context.active_object
        return o is not None and o.type == 'ARMATURE'

    def draw(self, context):
        layout = self.layout
        arm = context.active_object
        if context.mode != 'POSE':
            layout.label(text="Enter Pose Mode to add layers", icon='INFO')
        col = layout.column()
        col.scale_y = 1.4
        col.operator("motion_adjust.add", icon='ADD')
        for e in core.layers_of(arm):
            draw_layer(layout, arm, e)


CLASSES = [ADJ_PT_main]
