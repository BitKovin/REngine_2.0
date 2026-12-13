"""Motion Adjust: rotate (or move) the motion of selected bones around a pivot over a time region, with blends.
A live, non-destructive layer on top of any animation (control rigs included); bake it when it looks right."""
bl_info = {
    "name": "Motion Adjust",
    "author": "BitKovin",
    "version": (0, 1, 0),
    "blender": (5, 1, 0),
    "location": "3D View > Sidebar > Adjust",
    "description": "Additive adjustment layer for finished animation: rotate motion around a pivot with blend in/out",
    "category": "Animation",
}

import bpy

from . import ops, ui


def register():
    for c in ops.CLASSES + ui.CLASSES:
        bpy.utils.register_class(c)


def unregister():
    for c in reversed(ops.CLASSES + ui.CLASSES):
        bpy.utils.unregister_class(c)
