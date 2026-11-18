"""Open a .glb in Blender's UI and loop one animation.

    Blender --python scripts/blender_open_anim.py -- file.glb Vendor_TakeMoney [focus_node]
"""
import bpy, sys, mathutils
args = sys.argv[sys.argv.index('--') + 1:]
path, anim = args[0], args[1]
focus = args[2] if len(args) > 2 else 'person'

for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
bpy.ops.import_scene.gltf(filepath=path)
sc = bpy.context.scene

# Every object (armatures and shape keys) takes the action named `anim`.
lo, hi = None, None
def assign(idb, owner_name):
    global lo, hi
    act = next((a for a in bpy.data.actions if a.name == anim or a.name.startswith(anim + '_') and owner_name in a.name), None)
    if act is None:
        act = next((a for a in bpy.data.actions if a.name.split('.')[0] == anim), None)
    if act is None:
        return
    ad = idb.animation_data or idb.animation_data_create()
    ad.action = act
    if hasattr(ad, 'action_slot') and getattr(act, 'slots', None):
        slot = next((s for s in act.slots if owner_name in s.name_display), None)
        if slot: ad.action_slot = slot
    r = act.frame_range
    lo = r[0] if lo is None else min(lo, r[0]); hi = r[1] if hi is None else max(hi, r[1])

for o in sc.objects:
    if o.type == 'MESH' and o.data.shape_keys:
        assign(o.data.shape_keys, o.name)
    elif o.animation_data or o.type == 'ARMATURE':
        assign(o, o.name)
if lo is not None:
    sc.frame_start, sc.frame_end = int(lo), int(hi)
sc.frame_set(sc.frame_start)

# Look at the person from the front, textured viewport, then play in a loop.
target = bpy.data.objects.get(focus)
def setup():
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == 'VIEW_3D':
                sp = area.spaces.active
                sp.shading.type = 'MATERIAL'
                r3d = sp.region_3d
                if target:
                    t = target.matrix_world.translation + mathutils.Vector((0, 0, 1.0))
                    fwd = target.matrix_world.to_3x3() @ mathutils.Vector((0, -1, 0))
                    r3d.view_location = t
                    r3d.view_distance = 3.0
                    eye = -(fwd.normalized() + mathutils.Vector((0.3, 0, -0.35)))
                    r3d.view_rotation = eye.to_track_quat('Z', 'Y')
                with bpy.context.temp_override(window=win, area=area):
                    bpy.ops.screen.animation_play()
                return None
    return 0.5
bpy.app.timers.register(setup, first_interval=1.0)
