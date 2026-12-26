"""Shared tank-matched matte PBR procedural materials & 512px Cycles baker for props and pickups.

Matches the updated TankGame tank art style:
- Matte / eggshell finish (no clearcoat, low specular, high roughness)
- Subtle Ambient Occlusion crevice grime
- Restrained convex edge wear (small organic chips right on sharp corners, never over-peeled)
- Material-specific grain (wood streaks, pitted concrete, forged metal, matte painted steel)
"""
import math
import bpy


def make_styled_material(
    name,
    rgb,
    kind="paint",
    metallic=None,
    rough_min=None,
    rough_max=None,
    glow=0.0,
    wear_dist=0.10,
    noise_scale=18.0,
    bump_strength=0.08,
):
    """Create a rich procedural Principled BSDF material matching the tank style."""
    m = bpy.data.materials.get(name) or bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    nodes, links = nt.nodes, nt.links
    nodes.clear()

    out = nodes.new("ShaderNodeOutputMaterial")
    bsdf = nodes.new("ShaderNodeBsdfPrincipled")
    if "Coat Weight" in bsdf.inputs:
        bsdf.inputs["Coat Weight"].default_value = 0.0
    if "Specular IOR Level" in bsdf.inputs:
        bsdf.inputs["Specular IOR Level"].default_value = 0.28
    links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    # Defaults per material kind (matched to matte tank style!)
    if kind == "wood":
        met_def, rmin_def, rmax_def = 0.0, 0.80, 0.94
        edge_rgb = (min(1.0, rgb[0] * 1.18), min(1.0, rgb[1] * 1.14), min(1.0, rgb[2] * 1.08))
    elif kind == "concrete":
        met_def, rmin_def, rmax_def = 0.0, 0.84, 0.96
        edge_rgb = (min(1.0, rgb[0] * 1.12), min(1.0, rgb[1] * 1.12), min(1.0, rgb[2] * 1.10))
    elif kind == "metal":
        met_def, rmin_def, rmax_def = 0.65, 0.62, 0.76
        edge_rgb = (min(1.0, rgb[0] + 0.14), min(1.0, rgb[1] + 0.14), min(1.0, rgb[2] + 0.15))
    elif kind == "brass":
        met_def, rmin_def, rmax_def = 0.82, 0.42, 0.56
        edge_rgb = (min(1.0, rgb[0] + 0.10), min(1.0, rgb[1] + 0.09), min(1.0, rgb[2] + 0.06))
    elif kind == "glow":
        met_def, rmin_def, rmax_def = 0.0, 0.30, 0.38
        edge_rgb = rgb
    else:  # painted metal / industrial paint (stripe, roof, armor case, ammo crate)
        met_def, rmin_def, rmax_def = 0.04, 0.72, 0.86
        edge_rgb = (0.28, 0.30, 0.33)  # subtle worn gunmetal chip

    met = met_def if metallic is None else metallic
    r_min = rmin_def if rough_min is None else rough_min
    r_max = rmax_def if rough_max is None else rough_max

    if kind == "glow" or glow > 0.0:
        bsdf.inputs["Base Color"].default_value = (*rgb, 1.0)
        bsdf.inputs["Metallic"].default_value = met
        bsdf.inputs["Roughness"].default_value = r_min
        if "Emission Color" in bsdf.inputs:
            bsdf.inputs["Emission Color"].default_value = (*rgb, 1.0)
            bsdf.inputs["Emission Strength"].default_value = glow if glow > 0.0 else 3.0
        return m

    tc = nodes.new("ShaderNodeTexCoord")

    # Material-specific surface noise
    mapping = nodes.new("ShaderNodeMapping")
    if kind == "wood":
        mapping.inputs["Scale"].default_value = (1.0, 6.0, 1.0)
    links.new(tc.outputs["Object"], mapping.inputs["Vector"])

    noise_fine = nodes.new("ShaderNodeTexNoise")
    noise_fine.inputs["Scale"].default_value = noise_scale
    noise_fine.inputs["Detail"].default_value = 7.0
    noise_fine.inputs["Roughness"].default_value = 0.65
    links.new(mapping.outputs["Vector"], noise_fine.inputs["Vector"])

    # Mottled color variation
    dark_rgb = (rgb[0] * 0.78, rgb[1] * 0.78, rgb[2] * 0.78)
    mix_var = nodes.new("ShaderNodeMix")
    mix_var.data_type = "RGBA"
    mix_var.inputs[6].default_value = (*rgb, 1.0)
    mix_var.inputs[7].default_value = (*dark_rgb, 1.0)
    links.new(noise_fine.outputs["Fac"], mix_var.inputs["Factor"])

    # Outside AO crevice grime
    ao_crev = nodes.new("ShaderNodeAmbientOcclusion")
    ao_crev.samples = 8
    ao_crev.inputs["Distance"].default_value = 0.45
    ao_ramp = nodes.new("ShaderNodeValToRGB")
    ao_ramp.color_ramp.elements[0].position = 0.16
    ao_ramp.color_ramp.elements[0].color = (0.38, 0.38, 0.40, 1.0)
    ao_ramp.color_ramp.elements[1].position = 0.86
    ao_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    links.new(ao_crev.outputs["AO"], ao_ramp.inputs["Fac"])

    ao_mix = nodes.new("ShaderNodeMix")
    ao_mix.data_type = "RGBA"
    ao_mix.blend_type = "MULTIPLY"
    ao_mix.inputs["Factor"].default_value = 0.60
    links.new(mix_var.outputs[2], ao_mix.inputs[6])
    links.new(ao_ramp.outputs["Color"], ao_mix.inputs[7])

    # Subtle convex edge wear (matches updated tanks: tight distance, high threshold)
    ao_edge = nodes.new("ShaderNodeAmbientOcclusion")
    ao_edge.inside = True
    ao_edge.only_local = True
    ao_edge.samples = 8
    ao_edge.inputs["Distance"].default_value = wear_dist

    inv = nodes.new("ShaderNodeMath")
    inv.operation = "SUBTRACT"
    inv.inputs[0].default_value = 1.0
    links.new(ao_edge.outputs["AO"], inv.inputs[1])

    chip_noise = nodes.new("ShaderNodeTexNoise")
    chip_noise.inputs["Scale"].default_value = 12.0 if kind == "paint" else 9.0
    chip_noise.inputs["Detail"].default_value = 8.0
    chip_noise.inputs["Roughness"].default_value = 0.66
    links.new(tc.outputs["Object"], chip_noise.inputs["Vector"])

    edge_mul = nodes.new("ShaderNodeMath")
    edge_mul.operation = "MULTIPLY"
    links.new(inv.outputs["Value"], edge_mul.inputs[0])
    links.new(chip_noise.outputs["Fac"], edge_mul.inputs[1])

    wear_ramp = nodes.new("ShaderNodeValToRGB")
    wear_ramp.color_ramp.elements[0].position = 0.25
    wear_ramp.color_ramp.elements[0].color = (0.0, 0.0, 0.0, 1.0)
    wear_ramp.color_ramp.elements[1].position = 0.36
    wear_ramp.color_ramp.elements[1].color = (1.0, 1.0, 1.0, 1.0)
    links.new(edge_mul.outputs["Value"], wear_ramp.inputs["Fac"])

    final_col = nodes.new("ShaderNodeMix")
    final_col.data_type = "RGBA"
    final_col.inputs[7].default_value = (*edge_rgb, 1.0)
    links.new(wear_ramp.outputs["Color"], final_col.inputs["Factor"])
    links.new(ao_mix.outputs[2], final_col.inputs[6])
    links.new(final_col.outputs[2], bsdf.inputs["Base Color"])

    # Metallic (bare metal on paint edge chips)
    if kind == "paint":
        met_map = nodes.new("ShaderNodeMapRange")
        met_map.inputs["To Min"].default_value = met
        met_map.inputs["To Max"].default_value = 0.68
        links.new(wear_ramp.outputs["Color"], met_map.inputs["Value"])
        links.new(met_map.outputs["Result"], bsdf.inputs["Metallic"])
    else:
        bsdf.inputs["Metallic"].default_value = met

    # Roughness variation (matte!)
    rmap = nodes.new("ShaderNodeMapRange")
    rmap.inputs["From Min"].default_value = 0.25
    rmap.inputs["From Max"].default_value = 0.78
    rmap.inputs["To Min"].default_value = r_min
    rmap.inputs["To Max"].default_value = r_max
    links.new(noise_fine.outputs["Fac"], rmap.inputs["Value"])
    links.new(rmap.outputs["Result"], bsdf.inputs["Roughness"])

    # Surface micro-bump
    bump = nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = bump_strength
    bump.inputs["Distance"].default_value = 0.015
    links.new(noise_fine.outputs["Fac"], bump.inputs["Height"])
    links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])

    return m


def _wire_temp_emit(mat, socket_name):
    nt = mat.node_tree
    out = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL"), None)
    bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
    if not out or not bsdf:
        return None
    orig = out.inputs["Surface"].links[0].from_socket if out.inputs["Surface"].is_linked else None
    emit = nt.nodes.new("ShaderNodeEmission")
    emit.name = "__TEMP_EMIT__"
    inp = bsdf.inputs.get(socket_name)
    if inp is not None:
        if inp.is_linked:
            nt.links.new(inp.links[0].from_socket, emit.inputs["Color"])
        else:
            v = inp.default_value
            if isinstance(v, (float, int)):
                emit.inputs["Color"].default_value = (float(v), float(v), float(v), 1.0)
            else:
                emit.inputs["Color"].default_value = (v[0], v[1], v[2], 1.0)
    nt.links.new(emit.outputs["Emission"], out.inputs["Surface"])
    return (orig, emit)


def _restore_emit(mat, bk):
    if not bk:
        return
    orig, emit = bk
    nt = mat.node_tree
    out = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL"), None)
    if out and orig:
        nt.links.new(orig, out.inputs["Surface"])
    if emit and emit.name in nt.nodes:
        nt.nodes.remove(emit)


def _bake_channel(mesh_objs, img, bake_type, socket_name=None):
    mats = {
        slot.material for obj in mesh_objs for slot in obj.material_slots
        if slot.material and slot.material.use_nodes
    }
    tnodes, backups = [], []
    for mat in mats:
        if socket_name is not None:
            backups.append((mat, _wire_temp_emit(mat, socket_name)))
        tn = mat.node_tree.nodes.new("ShaderNodeTexImage")
        tn.name = "__TEMP_IMG__"
        tn.image = img
        for n in mat.node_tree.nodes:
            n.select = False
        tn.select = True
        mat.node_tree.nodes.active = tn
        tnodes.append((mat, tn))

    bpy.ops.object.select_all(action="DESELECT")
    for o in mesh_objs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = mesh_objs[0]
    bpy.ops.object.bake(type=bake_type, use_clear=True, margin=3, margin_type="EXTEND")

    for mat, tn in tnodes:
        if tn.name in mat.node_tree.nodes:
            mat.node_tree.nodes.remove(tn)
    for mat, bk in backups:
        _restore_emit(mat, bk)


def _make_img(name, res, colorspace, fill):
    img = bpy.data.images.get(name)
    if img:
        bpy.data.images.remove(img)
    img = bpy.data.images.new(name, width=res, height=res, alpha=False, float_buffer=False)
    img.colorspace_settings.name = colorspace
    img.generated_color = fill
    return img


def bake_scene_meshes(asset_name, res=512, exclude_glow=True):
    """Unwrap and bake all non-glow meshes in the current scene into a single 512px PBR atlas.

    Preserves all Empty collider objects (col_*) and keeps glowing meshes on their
    emissive material so pickups' glowing crosses and shell tips stay bright!
    """
    meshes = [o for o in bpy.data.objects if o.type == "MESH"]
    bake_objs = []
    for o in meshes:
        # Apply modifiers (e.g. bevel) before unwrapping
        bpy.ops.object.select_all(action="DESELECT")
        o.select_set(True)
        bpy.context.view_layer.objects.active = o
        for m in list(o.modifiers):
            try:
                bpy.ops.object.modifier_apply(modifier=m.name)
            except Exception:
                o.modifiers.remove(m)
        is_glow = False
        if exclude_glow:
            for s in o.material_slots:
                if s.material and s.material.use_nodes:
                    bsdf = next((n for n in s.material.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
                    if bsdf and "Emission Strength" in bsdf.inputs and bsdf.inputs["Emission Strength"].default_value > 0.0:
                        is_glow = True
        if not is_glow:
            if len(o.data.uv_layers) == 0:
                o.data.uv_layers.new(name="UVMap")
            bake_objs.append(o)

    if not bake_objs:
        return

    # Shared non-overlapping Smart UV atlas across all baked meshes
    bpy.ops.object.select_all(action="DESELECT")
    for o in bake_objs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = bake_objs[0]
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(
        angle_limit=math.radians(66.0),
        island_margin=0.004,
        area_weight=0.0,
        correct_aspect=True,
        scale_to_bounds=True,
    )
    bpy.ops.uv.pack_islands(margin=0.004, rotate=True)
    bpy.ops.object.mode_set(mode="OBJECT")

    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 12
    if hasattr(scene.cycles, "use_denoising"):
        scene.cycles.use_denoising = False

    img_alb = _make_img(f"{asset_name}_albedo", res, "sRGB", (0.5, 0.5, 0.5, 1.0))
    img_met = _make_img(f"{asset_name}_metallic", res, "Non-Color", (0.0, 0.0, 0.0, 1.0))
    img_rgh = _make_img(f"{asset_name}_roughness", res, "Non-Color", (0.8, 0.8, 0.8, 1.0))
    img_nrm = _make_img(f"{asset_name}_normal", res, "Non-Color", (0.5, 0.5, 1.0, 1.0))

    _bake_channel(bake_objs, img_alb, "EMIT", "Base Color")
    _bake_channel(bake_objs, img_met, "EMIT", "Metallic")
    _bake_channel(bake_objs, img_rgh, "EMIT", "Roughness")
    _bake_channel(bake_objs, img_nrm, "NORMAL", None)

    for img in (img_alb, img_met, img_rgh, img_nrm):
        img.pack()

    # Wire clean glTF-native Principled BSDF material
    bmat = bpy.data.materials.new(f"Mat_PBR_{asset_name}")
    bmat.use_nodes = True
    nt = bmat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    ta = nt.nodes.new("ShaderNodeTexImage"); ta.image = img_alb
    tm = nt.nodes.new("ShaderNodeTexImage"); tm.image = img_met
    tr = nt.nodes.new("ShaderNodeTexImage"); tr.image = img_rgh
    tn = nt.nodes.new("ShaderNodeTexImage"); tn.image = img_nrm
    nm = nt.nodes.new("ShaderNodeNormalMap"); nm.inputs["Strength"].default_value = 1.0

    nt.links.new(ta.outputs["Color"], bsdf.inputs["Base Color"])
    nt.links.new(tm.outputs["Color"], bsdf.inputs["Metallic"])
    nt.links.new(tr.outputs["Color"], bsdf.inputs["Roughness"])
    nt.links.new(tn.outputs["Color"], nm.inputs["Color"])
    nt.links.new(nm.outputs["Normal"], bsdf.inputs["Normal"])

    for o in bake_objs:
        o.data.materials.clear()
        o.data.materials.append(bmat)
