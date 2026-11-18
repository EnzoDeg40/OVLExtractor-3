"""Render a place_guests.py / place_people.py scene, each person in its own animation.

    blender -b --python scripts/blender_render_guests.py -- scene.glb out.png \\
        [--frame 10] [--az -55] [--el 25] [--size 900] [--zoom 1.0] [--focus NODE]

The glTF importer gives every object the first animation that drives it; a
scene with several people has one animation per person, so this binds every
object (meshes' shape keys and armatures) to the action whose slot targets it,
then poses everything at --frame and renders with Workbench, texture colours.
"""
import math
import sys

import bpy
from mathutils import Vector

a = sys.argv[sys.argv.index("--") + 1:]
path, out = a[0], a[1]
opt = lambda k, d: type(d)(a[a.index(k) + 1]) if k in a else d
frame, az, el, size, zoom = opt("--frame", 10), opt("--az", -55.0), opt("--el", 25.0), opt("--size", 900), opt("--zoom", 1.0)
focus = opt("--focus", "")

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=path)
sc = bpy.context.scene

# Bind each slot of each action to the id it was made for (Blender >= 4.4 slotted actions).
ids = {}
for o in sc.objects:
    ids[o.name] = o
    if o.type == "MESH" and o.data.shape_keys:
        ids[o.data.shape_keys.name] = o.data.shape_keys
        ids["key:" + o.name] = o.data.shape_keys
bound = 0
for act in bpy.data.actions:
    for slot in getattr(act, "slots", []):
        name = slot.name_display
        target = None
        if slot.target_id_type == "KEY":
            target = next((o.data.shape_keys for o in sc.objects
                           if o.type == "MESH" and o.data.shape_keys and o.data.shape_keys.user == o.data
                           and (o.data.shape_keys.name == name or o.name == name or o.data.name == name)), None)
        else:
            target = sc.objects.get(name)
        if target is None:
            continue
        ad = target.animation_data or target.animation_data_create()
        if ad.action is None or ad.action.name != act.name:
            ad.action = act
        ad.action_slot = slot
        bound += 1
print(f"bound {bound} slots of {len(bpy.data.actions)} actions")
sc.frame_set(frame)
bpy.context.view_layer.update()

deps = bpy.context.evaluated_depsgraph_get()
lo, hi = Vector((1e9,) * 3), Vector((-1e9,) * 3)
objs = [o for o in sc.objects if o.type == "MESH"]
if focus:
    root = sc.objects.get(focus)
    objs = [o for o in objs if root and (o == root or root in o.parent_recursive)] or objs
for o in objs:
    ev = o.evaluated_get(deps)
    m = ev.to_mesh()
    for v in m.vertices:
        w = o.matrix_world @ v.co
        lo, hi = Vector(map(min, lo, w)), Vector(map(max, hi, w))
    ev.to_mesh_clear()
center, radius = (lo + hi) / 2, max((hi - lo).length / 2, 0.01)
cam = bpy.data.objects.new("cam", bpy.data.cameras.new("cam"))
sc.collection.objects.link(cam)
sc.camera = cam
dist = radius / math.tan(cam.data.angle / 2) * 1.05 / zoom
if "--look" in a:  # Blender coordinates (glTF x, -z, y) of the point to frame, and the distance
    center = Vector(float(x) for x in opt("--look", "0,0,1").split(","))
    dist = opt("--dist", 6.0)
r_az, r_el = math.radians(az), math.radians(el)
cam.location = center + Vector((math.cos(r_az) * math.cos(r_el), math.sin(r_az) * math.cos(r_el), math.sin(r_el))) * dist
cam.rotation_euler = (center - cam.location).to_track_quat("-Z", "Y").to_euler()
sc.render.engine = "BLENDER_WORKBENCH"
sh = sc.display.shading
sh.light, sh.color_type = "STUDIO", "TEXTURE"
sh.show_shadows = True
sc.render.resolution_x, sc.render.resolution_y = size, int(size * 0.75)
sc.render.film_transparent = False
w = bpy.data.worlds.new("w")
sc.world = w
sc.render.filepath = out
bpy.ops.render.render(write_still=True)
print("wrote", out)
