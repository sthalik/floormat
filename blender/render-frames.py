"""Renders the frames floormat-anim-crop-tool reads, into one directory per direction beside each template.

usage, in blender/: blender --factory-startup -y -b SCENE.blend -P render-frames.py [-- TEMPLATE...]
then: floormat-anim-crop-tool -o OUTPUT-DIR TEMPLATE.tpl.sexp

SCENES maps each template of a scene to the object it shows and, per direction, the degrees added to
that object's rotation about Z.
"""
import math
import os
import sys

import bpy

SCENES = {
    'npc.blend': {
        'npc-walk': ('Empty', {'n': 225, 'ne': 180, 'e': 135, 'se': 90, 's': 45, 'sw': 0, 'w': 315, 'nw': 270}),
    },
    'door.blend': {
        'door-close': ('Empty', {'n': 180, 'e': 90, 's': 0, 'w': 270}),
    },
    'table.blend': {
        'table': ('Empty', {'n': 90}),
    },
    'WoodFurniture_Presentation.blend': {
        'bench1/bench1': ('Furniture_Bench_1', {'n': 180, 's': 0}),
        'bench4/bench4': ('Furniture_Bench_4', {'n': 90, 'w': 180}),
        'chair1/chair1': ('Furniture_Chair_1', {'n': 180, 's': 0}),
        'chair4/chair4': ('Furniture_Chair_4', {'n': 0, 's': 180}),
        'drawers1/drawers1': ('Furniture_DeskDrawers_1', {'n': 270, 'w': 0}),
        'shelf1/shelf1': ('Furniture_Shelf_1', {'n': 270, 'w': 0}),
        'shelf3/shelf3': ('Furniture_Shelf_3', {'n': 270, 'w': 0}),
        'shelf4/shelf4': ('Furniture_Shelf_4', {'n': 270, 'w': 0}),
        'shelf6/shelf6': ('Furniture_Cabinet_6', {'n': 270, 'w': 0}),
        'stool1/stool1': ('Furniture_Stool_1', {'n': 0}),
        'stool2/stool2': ('Furniture_Stool_2', {'n': 0}),
        'table1/table1': ('Furniture_Table_1', {'w': 90, 's': 0}),
        'table4/table4': ('Furniture_Table_2', {'n': 90, 's': 0}),
        'table5/table5': ('Furniture_Table_5', {'n': 0}),
        'table7/table7': ('Furniture_Table_8', {'n': 90, 's': 0}),
    },
}


def use_gpu(scene):
    preferences = bpy.context.preferences.addons['cycles'].preferences
    for kind in ('OPTIX', 'HIP', 'METAL', 'ONEAPI'):
        try:
            preferences.compute_device_type = kind
        except TypeError:
            continue
        preferences.get_devices()
        if any(d.type == kind for d in preferences.devices):
            for d in preferences.devices:
                d.use = d.type == kind
            scene.cycles.device = 'GPU'
            return


def render_templates(wanted):
    scene = bpy.context.scene
    directory, scene_name = os.path.split(bpy.data.filepath)
    scene.render.image_settings.file_format = 'PNG'
    if scene.render.engine == 'CYCLES':
        use_gpu(scene)
        # The Cycles scenes keep Blender's default range of 250 frames, though nothing in them moves.
        scene.frame_end = scene.frame_start
    for template, (name, directions) in SCENES[scene_name].items():
        if wanted and template not in wanted:
            continue
        model = bpy.data.objects[name]
        if name.startswith('Furniture_'):
            for o in scene.objects:
                if o.type == 'MESH':
                    o.hide_render = o != model
        rotation = model.rotation_euler.z
        for direction, degrees in directions.items():
            model.rotation_euler.z = rotation + math.radians(degrees)
            scene.render.filepath = os.path.join(directory, os.path.dirname(template), direction, '')
            bpy.ops.render.render(animation=True)
        model.rotation_euler.z = rotation


render_templates(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else ())
