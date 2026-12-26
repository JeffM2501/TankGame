"""Bake procedural PBR shaders to UV texture maps and export articulated .glb tanks.

Non-destructive: duplicates each target hero tank, joins into the game's
articulated hierarchy (hull -> turret -> barrel), creates a unified non-overlapping
UV atlas, bakes Albedo / Metallic / Roughness / Normal via Cycles CPU, wires a
clean glTF-native Principled BSDF material, and exports .glb files into:
    tools/blender/exports/tanks/

Moving parts are separate nodes, children of the hull, so the game can animate
them (data/models/tanks/<name>.model.json, "treads" and "wheels"):
  - treads_L / treads_R: the tread ribbons, keeping their own tiling
    Mat_TreadStrip material (the game slides their UVs);
  - wheel_<L|R>_<n> and sprocket_<L|R>_<front|rear>: each road wheel, tyre or
    sprocket joined into one mesh with its origin at the wheel's centre, baked
    into the same atlas as the hull (the game spins them about X).
Side -1 (Blender -X) is the tank's left. Each tank's wheel list, with radii,
is written beside its .glb as <name>.wheels.json for the sidecar.

Does NOT overwrite data/models/*.glb or touch any game code.
"""
import os
import re
import json
import math
import bpy
from mathutils import Vector

EXPORT_DIR = r"c:\Users\jeffm\Desktop\TankGame\tools\blender\exports"
TEX_DIR = os.path.join(EXPORT_DIR, "textures")
RES = 1024


def collect_meshes_recursive(root, exclude_roots=()):
    out = []
    if root in exclude_roots:
        return out
    if root.type in ('MESH', 'CURVE'):
        out.append(root)
    for ch in root.children:
        out.extend(collect_meshes_recursive(ch, exclude_roots))
    return out


def duplicate_to_single_mesh(objs, target_name, world_pivot_ref, temp_col):
    """Duplicate objects/curves, convert curves to meshes, apply modifiers, join into 1 mesh."""
    dups = []
    bpy.ops.object.select_all(action='DESELECT')
    for src in objs:
        # Skip alpha decal planes for UV bake (they get joined as opaque surface or kept separate)
        dup = src.copy()
        dup.data = src.data.copy()
        dup.parent = None
        dup.matrix_world = src.matrix_world.copy()
        temp_col.objects.link(dup)
        dups.append(dup)

    if not dups:
        return None

    # Convert any curves to mesh
    mesh_dups = []
    for d in dups:
        bpy.ops.object.select_all(action='DESELECT')
        d.select_set(True)
        bpy.context.view_layer.objects.active = d
        if d.type == 'CURVE':
            bpy.ops.object.convert(target='MESH')
        # Apply modifiers safely
        if d.type == 'MESH':
            for m in list(d.modifiers):
                try:
                    bpy.ops.object.modifier_apply(modifier=m.name)
                except Exception:
                    d.modifiers.remove(m)
            # Ensure UVMap exists
            if len(d.data.uv_layers) == 0:
                d.data.uv_layers.new(name="UVMap")
            mesh_dups.append(d)

    if not mesh_dups:
        return None

    # Join into a single object
    bpy.ops.object.select_all(action='DESELECT')
    for m in mesh_dups:
        m.select_set(True)
    bpy.context.view_layer.objects.active = mesh_dups[0]
    if len(mesh_dups) > 1:
        bpy.ops.object.join()
    joined = bpy.context.view_layer.objects.active
    joined.name = target_name

    # Recenter origin to world_pivot_ref while keeping world geometry exact
    saved_cursor = bpy.context.scene.cursor.location.copy()
    bpy.context.scene.cursor.location = world_pivot_ref
    bpy.ops.object.origin_set(type='ORIGIN_CURSOR')
    bpy.context.scene.cursor.location = saved_cursor
    return joined


# Wheel parts under a hero's "<root>_Treads" object: "W-1_0_Tire", "Tire_1_1_Rim"
# (one wheel, several meshes) and "SprF_-1" (a sprocket, one mesh).
WHEEL_PART = re.compile(r"_Treads_(?:W|Tire_)(-?1)_(\d+)_\w+$")
SPROCKET = re.compile(r"_Treads_Spr([FR])_(-?1)$")
RIBBON = re.compile(r"_Treads_Ribbon_([LR])$")


def side_letter(side):
    return "L" if int(side) < 0 else "R"


def find_movers(hull_srcs):
    """Split a hull's meshes into wheels {node: [objs]}, ribbons {node: obj} and the rest."""
    wheels, ribbons, rest = {}, {}, []
    for o in hull_srcs:
        m = WHEEL_PART.search(o.name)
        s = SPROCKET.search(o.name)
        r = RIBBON.search(o.name)
        if m:
            wheels.setdefault(f"wheel_{side_letter(m.group(1))}_{m.group(2)}", []).append(o)
        elif s:
            end = "front" if s.group(1) == "F" else "rear"
            wheels.setdefault(f"sprocket_{side_letter(s.group(2))}_{end}", []).append(o)
        elif r:
            ribbons[f"treads_{r.group(1)}"] = o
        else:
            rest.append(o)
    return wheels, ribbons, rest


def wheel_centre_and_radius(objs):
    """Centre: the tyre's (or the only part's) origin. Radius: half the largest
    extent across the wheel (Blender Y and Z, X being its axle), lugs included."""
    key = next((o for o in objs if o.name.endswith("_Tire")), objs[0])
    centre = key.matrix_world.translation.copy()
    radius = 0.0
    for o in objs:
        for corner in o.bound_box:
            w = o.matrix_world @ Vector(corner)
            radius = max(radius, abs(w.y - centre.y), abs(w.z - centre.z))
    return centre, radius


def make_bake_image(name, res, colorspace='sRGB', fill=(0, 0, 0, 1)):
    img = bpy.data.images.get(name)
    if img:
        bpy.data.images.remove(img)
    img = bpy.data.images.new(name, width=res, height=res, alpha=False, float_buffer=False)
    img.colorspace_settings.name = colorspace
    img.generated_color = fill
    return img


def wire_temp_emit_for_socket(mat, socket_name):
    """Temporarily route a Principled BSDF socket (Base Color/Metallic/Roughness) to an Emission output for clean bake."""
    if not mat.use_nodes:
        return None
    nt = mat.node_tree
    nodes, links = nt.nodes, nt.links
    out = next((n for n in nodes if n.type == 'OUTPUT_MATERIAL'), None)
    bsdf = next((n for n in nodes if n.type == 'BSDF_PRINCIPLED'), None)
    if not out or not bsdf:
        return None
    orig_surf = out.inputs["Surface"].links[0].from_socket if out.inputs["Surface"].is_linked else None

    emit = nodes.new("ShaderNodeEmission")
    emit.name = "__TEMP_BAKE_EMIT__"
    inp = bsdf.inputs.get(socket_name)
    if inp is not None:
        if inp.is_linked:
            links.new(inp.links[0].from_socket, emit.inputs["Color"])
        else:
            val = inp.default_value
            if isinstance(val, (float, int)):
                emit.inputs["Color"].default_value = (float(val), float(val), float(val), 1.0)
            else:
                emit.inputs["Color"].default_value = (val[0], val[1], val[2], 1.0)
    links.new(emit.outputs["Emission"], out.inputs["Surface"])
    return (orig_surf, emit)


def restore_material_output(mat, backup):
    if not mat.use_nodes or not backup:
        return
    orig_surf, emit = backup
    nt = mat.node_tree
    out = next((n for n in nt.nodes if n.type == 'OUTPUT_MATERIAL'), None)
    if out and orig_surf:
        nt.links.new(orig_surf, out.inputs["Surface"])
    if emit and emit.name in nt.nodes:
        nt.nodes.remove(emit)


def bake_channel(mesh_objs, img, bake_type, temp_nodes_record, socket_name=None):
    """Bake one channel across mesh_objs into img."""
    # Ensure every material has an active image texture node pointing to img
    temp_img_nodes = []
    backups = []
    mats = set()
    for obj in mesh_objs:
        for slot in obj.material_slots:
            if slot.material and slot.material.use_nodes:
                mats.add(slot.material)

    for mat in mats:
        nt = mat.node_tree
        if socket_name is not None:
            bk = wire_temp_emit_for_socket(mat, socket_name)
            backups.append((mat, bk))
        tnode = nt.nodes.new("ShaderNodeTexImage")
        tnode.name = "__TEMP_BAKE_IMG__"
        tnode.image = img
        for n in nt.nodes:
            n.select = False
        tnode.select = True
        nt.nodes.active = tnode
        temp_img_nodes.append((mat, tnode))

    bpy.ops.object.select_all(action='DESELECT')
    for obj in mesh_objs:
        obj.select_set(True)
    bpy.context.view_layer.objects.active = mesh_objs[0]

    bpy.ops.object.bake(
        type=bake_type,
        use_clear=True,
        margin=2,
        margin_type='EXTEND',
    )

    for mat, tnode in temp_img_nodes:
        if tnode.name in mat.node_tree.nodes:
            mat.node_tree.nodes.remove(tnode)
    for mat, bk in backups:
        restore_material_output(mat, bk)


def make_baked_gltf_material(name, img_alb, img_met, img_rgh, img_nrm):
    mat = bpy.data.materials.get(name)
    if mat:
        bpy.data.materials.remove(mat)
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    nt = mat.node_tree
    nodes, links = nt.nodes, nt.links
    nodes.clear()

    out = nodes.new("ShaderNodeOutputMaterial")
    bsdf = nodes.new("ShaderNodeBsdfPrincipled")
    links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    t_alb = nodes.new("ShaderNodeTexImage")
    t_alb.image = img_alb
    links.new(t_alb.outputs["Color"], bsdf.inputs["Base Color"])

    t_met = nodes.new("ShaderNodeTexImage")
    t_met.image = img_met
    links.new(t_met.outputs["Color"], bsdf.inputs["Metallic"])

    t_rgh = nodes.new("ShaderNodeTexImage")
    t_rgh.image = img_rgh
    links.new(t_rgh.outputs["Color"], bsdf.inputs["Roughness"])

    t_nrm = nodes.new("ShaderNodeTexImage")
    t_nrm.image = img_nrm
    nrm_map = nodes.new("ShaderNodeNormalMap")
    nrm_map.inputs["Strength"].default_value = 1.0
    links.new(t_nrm.outputs["Color"], nrm_map.inputs["Color"])
    links.new(nrm_map.outputs["Normal"], bsdf.inputs["Normal"])
    return mat


def bake_and_export_tank(root_name, export_basename, res=RES):
    os.makedirs(TEX_DIR, exist_ok=True)
    root = bpy.data.objects.get(root_name)
    turret_src = bpy.data.objects.get(f"{root_name}_Turret")
    barrel_src = bpy.data.objects.get(f"{root_name}_Barrel")
    if not root or not turret_src or not barrel_src:
        raise RuntimeError(f"Missing hierarchy on {root_name}")

    # Temporary collection
    tcol_name = "__TEMP_EXPORT__"
    tcol = bpy.data.collections.get(tcol_name)
    if tcol:
        for o in list(tcol.objects):
            bpy.data.objects.remove(o, do_unlink=True)
        bpy.data.collections.remove(tcol)
    tcol = bpy.data.collections.new(tcol_name)
    bpy.context.scene.collection.children.link(tcol)

    hull_srcs = collect_meshes_recursive(root, exclude_roots=(turret_src, barrel_src))
    wheel_srcs, ribbon_srcs, hull_srcs = find_movers(hull_srcs)
    turret_srcs = collect_meshes_recursive(turret_src, exclude_roots=(barrel_src,))
    barrel_srcs = collect_meshes_recursive(barrel_src, exclude_roots=())

    hull_pivot = root.matrix_world.translation.copy()
    turret_pivot = turret_src.matrix_world.translation.copy()
    barrel_pivot = barrel_src.matrix_world.translation.copy()

    # Make opaque baked copies (excluding alpha decal planes from material overwrite so decals bake cleanly too)
    hull_obj = duplicate_to_single_mesh([o for o in hull_srcs if "Decal" not in o.name and "PodX" not in o.name], "hull", hull_pivot, tcol)
    turret_obj = duplicate_to_single_mesh([o for o in turret_srcs if "Decal" not in o.name and "PodX" not in o.name], "turret", turret_pivot, tcol)
    barrel_obj = duplicate_to_single_mesh([o for o in barrel_srcs if "Decal" not in o.name and "PodX" not in o.name], "barrel", barrel_pivot, tcol)

    parts = [p for p in (hull_obj, turret_obj, barrel_obj) if p is not None]

    # Wheels: one mesh each, origin at its centre, baked with the rest.
    wheel_list = []
    for node in sorted(wheel_srcs):
        centre, radius = wheel_centre_and_radius(wheel_srcs[node])
        wheel = duplicate_to_single_mesh(wheel_srcs[node], node, centre, tcol)
        if wheel is not None:
            parts.append(wheel)
            wheel_list.append({"node": node, "radius": round(radius, 3)})
    # Tread ribbons: their own material and UVs, not baked.
    ribbons = []
    for node in sorted(ribbon_srcs):
        ribbon = duplicate_to_single_mesh([ribbon_srcs[node]], node, hull_pivot, tcol)
        if ribbon is not None:
            ribbons.append(ribbon)

    # Temporarily move root to world origin for clean exported local coordinates
    root_offset = hull_pivot.copy()
    for p in parts + ribbons:
        p.location -= root_offset

    # Unified Smart UV Project across all 3 articulated meshes with tight packing
    # so large hero armor plates get crisp texel density instead of tiny margin gaps!
    bpy.ops.object.select_all(action='DESELECT')
    for p in parts:
        p.select_set(True)
    bpy.context.view_layer.objects.active = parts[0]
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.uv.smart_project(
        angle_limit=math.radians(66.0),
        island_margin=0.0015,
        area_weight=0.0,
        correct_aspect=True,
        scale_to_bounds=True,
    )
    bpy.ops.uv.pack_islands(margin=0.0015, rotate=True)
    bpy.ops.object.mode_set(mode='OBJECT')

    # Switch to Cycles CPU for fast clean baking
    scene = bpy.context.scene
    prev_engine = scene.render.engine
    prev_samples = getattr(scene.cycles, "samples", 16)
    scene.render.engine = 'CYCLES'
    scene.cycles.device = 'CPU'
    scene.cycles.samples = 12
    if hasattr(scene.cycles, "use_denoising"):
        scene.cycles.use_denoising = False

    img_alb = make_bake_image(f"{export_basename}_albedo", res, 'sRGB', (0.5, 0.5, 0.5, 1.0))
    img_met = make_bake_image(f"{export_basename}_metallic", res, 'Non-Color', (0.0, 0.0, 0.0, 1.0))
    img_rgh = make_bake_image(f"{export_basename}_roughness", res, 'Non-Color', (0.5, 0.5, 0.5, 1.0))
    img_nrm = make_bake_image(f"{export_basename}_normal", res, 'Non-Color', (0.5, 0.5, 1.0, 1.0))

    bake_channel(parts, img_alb, 'EMIT', None, socket_name="Base Color")
    bake_channel(parts, img_met, 'EMIT', None, socket_name="Metallic")
    bake_channel(parts, img_rgh, 'EMIT', None, socket_name="Roughness")
    bake_channel(parts, img_nrm, 'NORMAL', None, socket_name=None)

    # Save PNG textures
    saved_tex = []
    for img in (img_alb, img_met, img_rgh, img_nrm):
        p = os.path.join(TEX_DIR, f"{img.name}.png")
        img.filepath_raw = p
        img.file_format = 'PNG'
        img.save()
        img.pack()
        saved_tex.append(p)

    # Assign clean baked glTF material
    bmat = make_baked_gltf_material(f"Mat_Baked_{export_basename}", img_alb, img_met, img_rgh, img_nrm)
    for p in parts:
        p.data.materials.clear()
        p.data.materials.append(bmat)

    # Wire articulated hierarchy: hull -> turret -> barrel; wheels and treads on the hull
    turret_obj.parent = hull_obj
    turret_obj.matrix_parent_inverse = hull_obj.matrix_world.inverted()
    barrel_obj.parent = turret_obj
    barrel_obj.matrix_parent_inverse = turret_obj.matrix_world.inverted()
    for p in parts[3:] + ribbons:
        p.parent = hull_obj
        p.matrix_parent_inverse = hull_obj.matrix_world.inverted()

    # Select and export GLB (+Y Up)
    bpy.ops.object.select_all(action='DESELECT')
    for p in parts + ribbons:
        p.select_set(True)
    tanks_dir = os.path.join(EXPORT_DIR, "tanks")
    os.makedirs(tanks_dir, exist_ok=True)
    glb_path = os.path.join(tanks_dir, f"{export_basename}.glb")
    with open(os.path.join(tanks_dir, f"{export_basename}.wheels.json"), "w") as f:
        json.dump(wheel_list, f, indent=2)
    bpy.ops.export_scene.gltf(
        filepath=glb_path,
        export_format='GLB',
        use_selection=True,
        export_yup=True,
        export_apply=True,
        export_texcoords=True,
        export_normals=True,
        export_materials='EXPORT',
    )

    tread_names = [r.name for r in ribbons]

    # Restore render engine & clean temp collection
    scene.render.engine = prev_engine
    scene.cycles.samples = prev_samples
    for o in list(tcol.objects):
        bpy.data.objects.remove(o, do_unlink=True)
    bpy.data.collections.remove(tcol)

    return {
        "glb": glb_path,
        "glb_kb": round(os.path.getsize(glb_path) / 1024.0, 1),
        "textures": [os.path.basename(t) for t in saved_tex],
        "wheels": [w["node"] for w in wheel_list],
        "treads": tread_names,
    }


def export_hero_tanks():
    targets = [
        ("Hero_Heavy_B50", "tank_heavy_b50"),
        ("Hero_Medium_Camo", "tank_medium_camo"),
        ("Hero_Light_4x4", "tank_light_4x4"),
    ]
    results = []
    for root_name, base in targets:
        results.append(bake_and_export_tank(root_name, base, res=1024))
    return results
