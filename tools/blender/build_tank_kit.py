"""Build stylized chunky modular tank models (Heavy, Medium, Light) in Blender.

Run inside Blender (e.g. via Blender MCP execute_blender_code or Scripting tab).
Style inspired by chunky toy-military / Advance Wars / Metal Slug references:
- Beveled chamfered armor plates & cast dome turrets
- Bolted/riveted side skirts
- Segmented treads around spoked road wheels & toothed drive sprockets
- Ribbed stepped cannon barrels, muzzle brakes, twin autocannons, missile pods
- Procedural PBR materials (AO crevice grime, roughness variation, camo, metal trim)

Does NOT modify any game code or data/ files.
"""
import math
import bpy
import bmesh
from mathutils import Vector, Matrix


# ---------------------------------------------------------------------------
# Collection & Mesh Helpers
# ---------------------------------------------------------------------------

def get_col(name, parent=None):
    col = bpy.data.collections.get(name)
    if col is None:
        col = bpy.data.collections.new(name)
        (parent or bpy.context.scene.collection).children.link(col)
    return col


def link_obj(obj, col):
    for c in list(obj.users_collection):
        c.objects.unlink(obj)
    col.objects.link(obj)
    return obj


def set_mat(obj, mat_name):
    mat = bpy.data.materials.get(mat_name)
    if mat is None:
        return
    if len(obj.data.materials) == 0:
        obj.data.materials.append(mat)
    else:
        obj.data.materials[0] = mat


def shade_smooth_by_angle(obj, angle_deg=38.0):
    mesh = obj.data
    if hasattr(mesh, "polygons"):
        for p in mesh.polygons:
            p.use_smooth = True
    # Use WeightedNormal or EdgeSplit-free smooth via bevel + auto angle
    mod = obj.modifiers.new("EdgeSplit", 'EDGE_SPLIT')
    mod.split_angle = math.radians(angle_deg)
    mod.use_edge_angle = True
    mod.use_edge_sharp = True


def add_bevel(obj, width=0.04, segments=2, angle_limit_deg=30.0):
    mod = obj.modifiers.new("Bevel", 'BEVEL')
    mod.width = width
    mod.segments = segments
    mod.limit_method = 'ANGLE'
    mod.angle_limit = math.radians(angle_limit_deg)
    mod.use_clamp_overlap = True
    return mod


def make_extruded_profile_x(name, profile_yz, x_half, mat_name, col, bevel=0.035, smooth_angle=35.0):
    """Create a solid extruded along X from a 2D (y, z) closed profile."""
    bm = bmesh.new()
    verts_l = [bm.verts.new((-x_half, y, z)) for (y, z) in profile_yz]
    verts_r = [bm.verts.new((x_half, y, z)) for (y, z) in profile_yz]
    bm.faces.new(verts_l[::-1])
    bm.faces.new(verts_r)
    n = len(profile_yz)
    for i in range(n):
        j = (i + 1) % n
        bm.faces.new([verts_l[i], verts_l[j], verts_r[j], verts_r[i]])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    if bevel > 0:
        add_bevel(obj, bevel, 2)
    shade_smooth_by_angle(obj, smooth_angle)
    return obj


def make_extruded_profile_z(name, profile_xy, z0, z1, mat_name, col, bevel=0.035, smooth_angle=35.0):
    """Create a solid extruded along Z from a 2D (x, y) closed profile."""
    bm = bmesh.new()
    verts_b = [bm.verts.new((x, y, z0)) for (x, y) in profile_xy]
    verts_t = [bm.verts.new((x, y, z1)) for (x, y) in profile_xy]
    bm.faces.new(verts_b[::-1])
    bm.faces.new(verts_t)
    n = len(profile_xy)
    for i in range(n):
        j = (i + 1) % n
        bm.faces.new([verts_b[i], verts_b[j], verts_t[j], verts_t[i]])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    if bevel > 0:
        add_bevel(obj, bevel, 2)
    shade_smooth_by_angle(obj, smooth_angle)
    return obj


def make_box(name, size_xyz, loc, mat_name, col, rot=(0, 0, 0), bevel=0.025, smooth_angle=35.0):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bmesh.ops.scale(bm, vec=size_xyz, verts=bm.verts)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    obj.location = Vector(loc)
    obj.rotation_euler = rot
    link_obj(obj, col)
    set_mat(obj, mat_name)
    if bevel > 0:
        add_bevel(obj, bevel, 2)
    shade_smooth_by_angle(obj, smooth_angle)
    return obj


def make_cyl(name, radius, depth, loc, mat_name, col, rot=(0, 0, 0), segs=24, bevel=0.015, r2=None, smooth_angle=42.0):
    bm = bmesh.new()
    radius2 = radius if r2 is None else r2
    bmesh.ops.create_cone(bm, cap_ends=True, cap_tris=False, segments=segs, radius1=radius, radius2=radius2, depth=depth)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    obj.location = Vector(loc)
    obj.rotation_euler = rot
    link_obj(obj, col)
    set_mat(obj, mat_name)
    if bevel > 0:
        add_bevel(obj, bevel, 2)
    shade_smooth_by_angle(obj, smooth_angle)
    return obj


def make_dome(name, rx, ry, rz, loc, mat_name, col, segs=32, rings=14, clip_z=0.0):
    """Smooth cast-armor dome hemisphere scaled to (rx, ry, rz)."""
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=segs, v_segments=rings * 2, radius=1.0)
    del_verts = [v for v in bm.verts if v.co.z < clip_z - 1e-4]
    if del_verts:
        bmesh.ops.delete(bm, geom=del_verts, context='VERTS')
    # Cap bottom ring
    bottom_edges = [e for e in bm.edges if e.is_boundary]
    if bottom_edges:
        bmesh.ops.contextual_create(bm, geom=bottom_edges)
    for v in bm.verts:
        v.co.x *= rx
        v.co.y *= ry
        v.co.z = max(clip_z, v.co.z) * rz
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    obj.location = Vector(loc)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    shade_smooth_by_angle(obj, 50.0)
    return obj


def make_rivet_batch(name, positions, radius, depth, normal_dir, mat_name, col):
    """Combine many small bolt/rivet caps into one mesh for clean outliner & speed."""
    bm = bmesh.new()
    rot_q = Vector((0, 0, 1)).rotation_difference(Vector(normal_dir).normalized())
    rot_m = rot_q.to_matrix().to_4x4()
    for p in positions:
        ret = bmesh.ops.create_cone(
            bm, cap_ends=True, cap_tris=False, segments=8,
            radius1=radius, radius2=radius * 0.85, depth=depth
        )
        m = Matrix.Translation(Vector(p)) @ rot_m
        bmesh.ops.transform(bm, matrix=m, verts=ret["verts"])
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    shade_smooth_by_angle(obj, 45.0)
    return obj


def make_gear_wheel(name, radius, width, teeth, loc, mat_name, col, axis='X', hub_r=None):
    """Chunky toothed drive sprocket or gear-rimmed hatch."""
    bm = bmesh.new()
    inner_r = radius * 0.82
    outer_r = radius * 1.03
    steps = teeth * 4
    ring_l, ring_r = [], []
    for i in range(steps):
        ang = 2.0 * math.pi * i / steps
        phase = i % 4
        r = outer_r if phase in (1, 2) else inner_r
        u, v = math.cos(ang) * r, math.sin(ang) * r
        if axis == 'X':
            ring_l.append(bm.verts.new((-width * 0.5, u, v)))
            ring_r.append(bm.verts.new((width * 0.5, u, v)))
        else:
            ring_l.append(bm.verts.new((u, v, -width * 0.5)))
            ring_r.append(bm.verts.new((u, v, width * 0.5)))
    bm.faces.new(ring_l[::-1])
    bm.faces.new(ring_r)
    for i in range(steps):
        j = (i + 1) % steps
        bm.faces.new([ring_l[i], ring_l[j], ring_r[j], ring_r[i]])
    if hub_r:
        ret = bmesh.ops.create_cone(
            bm, cap_ends=True, cap_tris=False, segments=16,
            radius1=hub_r, radius2=hub_r * 0.92, depth=width * 1.25
        )
        if axis == 'X':
            bmesh.ops.transform(bm, matrix=Matrix.Rotation(math.pi * 0.5, 4, 'Y'), verts=ret["verts"])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    obj.location = Vector(loc)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    add_bevel(obj, 0.012, 1)
    shade_smooth_by_angle(obj, 35.0)
    return obj


def make_road_wheel(name, radius, width, loc, rim_mat, tire_mat, hub_mat, col, bolts=6):
    """Chunky stylized spoked tank road wheel with tire, painted rim, hub, and bolts."""
    grp = []
    rot = (0, math.pi * 0.5, 0)
    grp.append(make_cyl(f"{name}_Tire", radius, width, loc, tire_mat, col, rot=rot, segs=24, bevel=0.018))
    grp.append(make_cyl(f"{name}_Rim", radius * 0.80, width * 1.08, loc, rim_mat, col, rot=rot, segs=24, bevel=0.016))
    grp.append(make_cyl(f"{name}_Recess", radius * 0.56, width * 1.12, loc, "Mat_DarkSteel", col, rot=rot, segs=20, bevel=0.008))
    grp.append(make_cyl(f"{name}_Hub", radius * 0.30, width * 1.22, loc, hub_mat, col, rot=rot, segs=16, bevel=0.012))
    side = 1.0 if loc[0] >= 0 else -1.0
    bpos = []
    for i in range(bolts):
        a = 2.0 * math.pi * i / bolts
        bpos.append((loc[0] + side * width * 0.62, loc[1] + math.cos(a) * radius * 0.42, loc[2] + math.sin(a) * radius * 0.42))
    grp.append(make_rivet_batch(f"{name}_Bolts", bpos, radius * 0.075, width * 0.14, (side, 0, 0), "Mat_Gunmetal", col))
    return grp


def make_offroad_wheel(name, radius, width, loc, rim_mat, tire_mat, hub_mat, col, lugs=16, bolts=6):
    """Oversized chunky off-road combat tire with protruding tread lugs, deep dish rim, and bolts."""
    grp = make_road_wheel(name, radius * 0.96, width, loc, rim_mat, tire_mat, hub_mat, col, bolts=bolts)
    # Chunky radial tread lugs combined into one mesh
    bm = bmesh.new()
    lug_w = width * 0.94
    lug_len = (2.0 * math.pi * radius / lugs) * 0.52
    lug_h = radius * 0.11
    for i in range(lugs):
        a = 2.0 * math.pi * i / lugs
        rot_m = Matrix.Rotation(a, 4, 'X')
        ret = bmesh.ops.create_cube(bm, size=1.0)
        bmesh.ops.scale(bm, vec=(lug_w, lug_len, lug_h), verts=ret["verts"])
        pos = Vector((loc[0], loc[1] - math.sin(a) * radius * 0.95, loc[2] + math.cos(a) * radius * 0.95))
        bmesh.ops.transform(bm, matrix=Matrix.Translation(pos) @ rot_m, verts=ret["verts"])
    mesh = bpy.data.meshes.new(f"{name}_Lugs")
    bm.to_mesh(mesh)
    bm.free()
    lug_obj = bpy.data.objects.new(f"{name}_Lugs", mesh)
    link_obj(lug_obj, col)
    set_mat(lug_obj, tire_mat)
    add_bevel(lug_obj, 0.008, 1)
    shade_smooth_by_angle(lug_obj, 32.0)
    grp.append(lug_obj)
    return grp


def make_track_belt(name, pts_yz, width, thickness, x_center, mat_name, col, lug_step=0.22):
    """Segmented chunky tank track loop wrapping around (y, z) perimeter points."""
    # Compute cumulative length
    segs = []
    total = 0.0
    n = len(pts_yz)
    for i in range(n):
        p0 = Vector((0, pts_yz[i][0], pts_yz[i][1]))
        p1 = Vector((0, pts_yz[(i + 1) % n][0], pts_yz[(i + 1) % n][1]))
        d = (p1 - p0).length
        segs.append((p0, p1, d, total))
        total += d

    def sample(s):
        s = s % total
        for p0, p1, d, start in segs:
            if start <= s <= start + d:
                t = (s - start) / max(d, 1e-6)
                pos = p0.lerp(p1, t)
                tangent = (p1 - p0).normalized()
                return pos, tangent
        return segs[0][0], (segs[0][1] - segs[0][0]).normalized()

    count = max(16, int(total / lug_step))
    step = total / count
    bm = bmesh.new()
    for i in range(count):
        pos, tan = sample(i * step)
        # Outward normal assuming CW loop in YZ plane -> check cross with +X
        nrm = Vector((1, 0, 0)).cross(tan).normalized()
        # Ensure normal points outward from centroid
        # Use angle in YZ plane
        rot = Matrix((
            (1.0, 0.0, 0.0, 0.0),
            (0.0, tan.y, nrm.y, 0.0),
            (0.0, tan.z, nrm.z, 0.0),
            (0.0, 0.0, 0.0, 1.0),
        ))
        # Main link pad
        ret = bmesh.ops.create_cube(bm, size=1.0)
        bmesh.ops.scale(bm, vec=(width, step * 0.84, thickness), verts=ret["verts"])
        m = Matrix.Translation(Vector((x_center, pos.y, pos.z))) @ rot
        bmesh.ops.transform(bm, matrix=m, verts=ret["verts"])
        # Raised grouser cleat
        ret2 = bmesh.ops.create_cube(bm, size=1.0)
        bmesh.ops.scale(bm, vec=(width * 0.92, step * 0.28, thickness * 0.45), verts=ret2["verts"])
        m2 = Matrix.Translation(Vector((x_center, pos.y, pos.z)) + nrm * (thickness * 0.68)) @ rot
        bmesh.ops.transform(bm, matrix=m2, verts=ret2["verts"])

    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    add_bevel(obj, 0.008, 1)
    shade_smooth_by_angle(obj, 30.0)
    return obj


def make_curved_pipe(name, points, radius, mat_name, col, segs=12):
    curve_data = bpy.data.curves.new(name, type='CURVE')
    curve_data.dimensions = '3D'
    curve_data.bevel_depth = radius
    curve_data.bevel_resolution = 4
    curve_data.resolution_u = 8
    spline = curve_data.splines.new('POLY')
    spline.points.add(len(points) - 1)
    for i, p in enumerate(points):
        spline.points[i].co = (p[0], p[1], p[2], 1.0)
    obj = bpy.data.objects.new(name, curve_data)
    link_obj(obj, col)
    set_mat(obj, mat_name)
    return obj


def make_missile_pod(name, loc, rot, cols_n, rows_n, pod_mat, frame_mat, warhead_mat, col, scale=1.0):
    """Chunky angled rocket/missile launcher pod with visible warhead tips."""
    root = bpy.data.objects.new(name, None)
    root.location = Vector(loc)
    root.rotation_euler = rot
    link_obj(root, col)

    w = (0.18 * cols_n + 0.14) * scale
    h = (0.17 * rows_n + 0.14) * scale
    l = 0.92 * scale
    body = make_box(f"{name}_Housing", (w, l, h), (0, 0, 0), pod_mat, col, bevel=0.025 * scale)
    body.parent = root
    collar = make_box(f"{name}_FrontRim", (w * 1.04, 0.08 * scale, h * 1.04), (0, l * 0.46, 0), frame_mat, col, bevel=0.015 * scale)
    collar.parent = root
    # Side cooling slots
    for s in (-1, 1):
        slot = make_box(f"{name}_Trim_{s}", (0.04 * scale, l * 0.55, h * 0.60), (s * (w * 0.50), -l * 0.06, 0), frame_mat, col, bevel=0.01 * scale)
        slot.parent = root
    # Chunky large-radius flat-nosed warheads poking out front
    for r in range(rows_n):
        for c in range(cols_n):
            ox = (c - (cols_n - 1) * 0.5) * 0.175 * scale
            oz = (r - (rows_n - 1) * 0.5) * 0.165 * scale
            tube = make_cyl(f"{name}_Tube_{r}_{c}", 0.072 * scale, 0.22 * scale, (ox, l * 0.45, oz), "Mat_DarkSteel", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.006)
            tube.parent = root
            tip = make_cyl(f"{name}_Tip_{r}_{c}", 0.068 * scale, 0.19 * scale, (ox, l * 0.58, oz), warhead_mat, col, rot=(-math.pi * 0.5, 0, 0), segs=16, bevel=0.014 * scale, r2=0.060 * scale)
            tip.parent = root
    return root


def make_parent_root(name, col, loc=(0, 0, 0)):
    root = bpy.data.objects.new(name, None)
    root.location = Vector(loc)
    root.empty_display_size = 0.25
    link_obj(root, col)
    return root


def attach(parent, items):
    if isinstance(items, (list, tuple)):
        for it in items:
            if it is not None:
                it.parent = parent
    elif items is not None:
        items.parent = parent


# ---------------------------------------------------------------------------
# Track Loop Perimeter Helper
# ---------------------------------------------------------------------------

def track_oval_pts(y_rear, y_front, z_bot, z_top, r_end, segs_arc=6):
    """Returns clockwise (y, z) perimeter loop for a tank track."""
    pts = []
    # Front semicircle (+Y) going top -> bottom
    z_mid_f = (z_bot + z_top) * 0.5
    for i in range(segs_arc + 1):
        a = math.pi * 0.5 - math.pi * (i / segs_arc)
        pts.append((y_front + math.cos(a) * r_end, z_mid_f + math.sin(a) * r_end))
    # Rear semicircle (-Y) going bottom -> top
    for i in range(segs_arc + 1):
        a = -math.pi * 0.5 - math.pi * (i / segs_arc)
        pts.append((y_rear + math.cos(a) * r_end, z_mid_f + math.sin(a) * r_end))
    return pts


def tank_track_profile_pts(y_rear, y_front, z_low, z_high, r_low, r_high):
    """Classic angled tank track silhouette (elevated front/rear sprockets)."""
    pts = []
    # Top straight
    pts.append((y_rear, z_high + r_high))
    pts.append((y_front, z_high + r_high))
    # Front drop
    pts.append((y_front + r_high * 0.92, z_high + r_high * 0.35))
    pts.append((y_front + r_high * 0.85, z_high - r_high * 0.45))
    pts.append((y_front * 0.72, z_low - r_low))
    # Bottom straight
    pts.append((y_rear * 0.72, z_low - r_low))
    # Rear rise
    pts.append((y_rear - r_high * 0.85, z_high - r_high * 0.45))
    pts.append((y_rear - r_high * 0.92, z_high + r_high * 0.35))
    return pts


# ===========================================================================
# HEAVY CLASS (Ref 1 Cobalt Blue B50 style) — ~3.6w x 5.0l x 1.9h
# ===========================================================================

def build_heavy_tread_armored(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 1.42
        # 5 chunky spoked road wheels
        ys = [-1.72, -0.86, 0.0, 0.86, 1.72]
        for idx, y in enumerate(ys):
            r = 0.44 if idx in (0, 4) else 0.42
            zc = 0.56 if idx in (0, 4) else 0.49
            attach(root, make_road_wheel(f"{name}_W{side}_{idx}", r, 0.60, (xc, y, zc), paint, "Mat_TrackRubber", accent, col, bolts=8))
        # Segmented track loop
        pts = [
            (-1.72, 1.03), (1.72, 1.03),
            (2.14, 0.88), (2.22, 0.52), (1.88, 0.07),
            (-1.88, 0.07),
            (-2.22, 0.52), (-2.14, 0.88),
        ]
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.72, 0.09, xc, "Mat_TrackRubber", col, lug_step=0.22))
        # Ref 1 iconic 3-plate bolted side armor skirts
        sx = side * 1.74
        p_rear = [(-2.05, 0.76), (-0.70, 0.76), (-0.52, 1.18), (-1.92, 1.18)]
        p_mid = [(-0.84, 0.54), (0.62, 0.54), (0.86, 1.16), (-0.52, 1.16)]
        p_front = [(0.52, 0.46), (1.68, 0.46), (1.88, 1.24), (0.82, 1.24)]
        for pn, prof in (("Rear", p_rear), ("Mid", p_mid), ("Front", p_front)):
            skirt = make_extruded_profile_x(f"{name}_Skirt{pn}_{side}", prof, 0.055, paint, col, bevel=0.022)
            skirt.location.x = sx + side * (0.02 if pn == "Front" else 0.0)
            attach(root, skirt)
        # Skirt rivet rows
        rpts = [
            (sx + side * 0.08, 1.55, 1.12), (sx + side * 0.08, 1.05, 1.12), (sx + side * 0.08, 1.35, 0.65),
            (sx + side * 0.06, 0.55, 1.04), (sx + side * 0.06, -0.08, 1.04), (sx + side * 0.06, -0.42, 0.68),
            (sx + side * 0.06, -0.95, 1.06), (sx + side * 0.06, -1.65, 1.06),
        ]
        attach(root, make_rivet_batch(f"{name}_Rivets_{side}", rpts, 0.036, 0.04, (side, 0, 0), "Mat_Gunmetal", col))
    return root


def build_heavy_tread_exposed_gear(name, col, paint="Mat_Armor_Blue", accent="Mat_Brass"):
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 1.44
        # 4 big road wheels
        for idx, y in enumerate([-1.18, -0.39, 0.39, 1.18]):
            attach(root, make_road_wheel(f"{name}_W{side}_{idx}", 0.42, 0.58, (xc, y, 0.49), paint, "Mat_TrackRubber", accent, col, bolts=6))
        # Elevated front & rear toothed drive sprockets
        attach(root, make_gear_wheel(f"{name}_SprF_{side}", 0.43, 0.62, 10, (xc, 1.92, 0.80), accent, col, axis='X', hub_r=0.16))
        attach(root, make_gear_wheel(f"{name}_SprR_{side}", 0.43, 0.62, 10, (xc, -1.92, 0.80), accent, col, axis='X', hub_r=0.16))
        # Segmented track loop
        pts = [
            (-1.92, 1.27), (1.92, 1.27),
            (2.38, 0.96), (2.34, 0.52), (1.58, 0.06),
            (-1.58, 0.06),
            (-2.34, 0.52), (-2.38, 0.96),
        ]
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.76, 0.095, xc, "Mat_TrackRubber", col, lug_step=0.23))
        # High armored mudguard fender
        fprof = [(-2.32, 1.12), (-1.92, 1.42), (1.92, 1.42), (2.32, 1.12), (2.22, 1.04), (1.88, 1.32), (-1.88, 1.32), (-2.22, 1.04)]
        fender = make_extruded_profile_x(f"{name}_Fender_{side}", fprof, 0.44, "Mat_Gunmetal", col, bevel=0.02)
        fender.location.x = xc
        attach(root, fender)
    return root


def build_heavy_hull_assault(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    root = make_parent_root(name, col)
    # Main boat-shaped chamfered armored hull
    prof = [
        (-2.12, 0.52), (1.68, 0.46), (2.25, 0.96), (2.06, 1.32),
        (1.08, 1.56), (-1.85, 1.56), (-2.24, 1.24),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 1.14, "Mat_Gunmetal", col, bevel=0.055))
    # Top blue painted armor deck
    deck = make_extruded_profile_x(
        f"{name}_Deck",
        [(-1.72, 1.48), (1.02, 1.48), (1.92, 1.22), (1.82, 1.34), (1.02, 1.62), (-1.72, 1.62)],
        1.04, paint, col, bevel=0.035
    )
    attach(root, deck)
    # Side chamfered shoulder sponsons
    for side in (-1, 1):
        sp = make_box(f"{name}_Sponson_{side}", (0.58, 3.62, 0.36), (side * 1.38, -0.04, 1.26), "Mat_Gunmetal", col, bevel=0.045)
        attach(root, sp)
        # Engine vent louver grille on front fender
        attach(root, make_box(f"{name}_VentFrame_{side}", (0.44, 0.62, 0.10), (side * 1.38, 1.22, 1.44), paint, col, bevel=0.015))
        for k in range(4):
            attach(root, make_box(f"{name}_Louver_{side}_{k}", (0.34, 0.06, 0.08), (side * 1.38, 1.02 + k * 0.13, 1.48), "Mat_DarkSteel", col, rot=(0.25, 0, 0), bevel=0.005))
        # Curved rear exhaust pipe + muffler
        attach(root, make_cyl(f"{name}_Muffler_{side}", 0.11, 0.72, (side * 1.48, -1.35, 1.46), "Mat_Exhaust", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.015))
        ex_pts = [
            (side * 1.48, -0.96, 1.46), (side * 1.48, -0.68, 1.44), (side * 1.32, -0.45, 1.36),
        ]
        attach(root, make_curved_pipe(f"{name}_ExIn_{side}", ex_pts, 0.048, "Mat_Exhaust", col))
        ex_out = [
            (side * 1.48, -1.70, 1.46), (side * 1.48, -1.96, 1.56), (side * 1.48, -2.08, 1.66),
        ]
        attach(root, make_curved_pipe(f"{name}_ExOut_{side}", ex_out, 0.048, "Mat_Exhaust", col))
        # Side grab rail
        attach(root, make_curved_pipe(f"{name}_Rail_{side}", [
            (side * 1.48, -0.35, 1.44), (side * 1.48, -0.35, 1.55),
            (side * 1.48, 0.35, 1.55), (side * 1.48, 0.35, 1.44)
        ], 0.025, "Mat_DarkSteel", col))
        # Twin front headlights
        hl_housing = make_cyl(f"{name}_HL_{side}", 0.11, 0.16, (side * 1.04, 2.02, 1.34), "Mat_Gunmetal", col, rot=(math.pi * 0.5, 0, 0), segs=14, bevel=0.012)
        hl_lens = make_cyl(f"{name}_HLLens_{side}", 0.082, 0.04, (side * 1.04, 2.10, 1.34), "Mat_Headlight", col, rot=(math.pi * 0.5, 0, 0), segs=14, bevel=0.004)
        attach(root, [hl_housing, hl_lens])
    # Front driver hatch plate
    attach(root, make_box(f"{name}_DriverVisor", (0.72, 0.32, 0.18), (0.0, 1.72, 1.40), accent, col, rot=(-0.38, 0, 0), bevel=0.02))
    attach(root, make_box(f"{name}_DriverSlit", (0.48, 0.08, 0.06), (0.0, 1.88, 1.40), "Mat_OpticBlue", col, rot=(-0.38, 0, 0), bevel=0.005))
    # Turret ring collar
    attach(root, make_cyl(f"{name}_TurretRing", 1.16, 0.16, (0.0, -0.18, 1.62), "Mat_DarkSteel", col, segs=32, bevel=0.02))
    return root


def build_heavy_hull_siege(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    root = make_parent_root(name, col)
    prof = [
        (-2.22, 0.56), (1.92, 0.50), (2.28, 1.10), (1.95, 1.56),
        (-1.95, 1.56), (-2.28, 1.28),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 1.22, paint, col, bevel=0.055))
    # Front heavy ramming / dozer blade
    blade_prof = [(2.12, 0.30), (2.56, 0.34), (2.40, 0.96), (2.15, 0.96)]
    attach(root, make_extruded_profile_x(f"{name}_Dozer", blade_prof, 1.82, "Mat_Gunmetal", col, bevel=0.03))
    attach(root, make_box(f"{name}_DozerStripe", (3.20, 0.12, 0.16), (0.0, 2.46, 0.68), accent, col, rot=(-0.22, 0, 0), bevel=0.015))
    # Side recessed ammo panniers
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Pannier_{side}", (0.48, 2.20, 0.52), (side * 1.44, -0.25, 1.32), "Mat_Gunmetal", col, bevel=0.035))
        # Twin vertical exhaust stacks at rear
        attach(root, make_cyl(f"{name}_Stack_{side}", 0.11, 0.72, (side * 0.92, -2.06, 1.72), "Mat_Exhaust", col, rot=(-0.18, 0, 0), segs=16, bevel=0.015))
        attach(root, make_cyl(f"{name}_StackCap_{side}", 0.13, 0.08, (side * 0.92, -2.12, 2.08), "Mat_DarkSteel", col, rot=(-0.18, 0, 0), segs=16, bevel=0.01))
    # Turret ring collar
    attach(root, make_cyl(f"{name}_TurretRing", 1.18, 0.18, (0.0, -0.18, 1.62), "Mat_DarkSteel", col, segs=32, bevel=0.02))
    return root


def build_heavy_turret_dome(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent", warhead="Mat_Armor_Blue_Accent"):
    """Iconic Ref-1 smooth rounded cast dome turret with gear hatches & twin angled missile pods."""
    root = make_parent_root(name, col)
    # Cast dome body
    attach(root, make_dome(f"{name}_Dome", 1.18, 1.24, 0.96, (0.0, 0.0, 0.0), paint, col, segs=32, rings=14, clip_z=0.0))
    # Base ring trim
    attach(root, make_cyl(f"{name}_BaseTrim", 1.20, 0.12, (0.0, 0.0, 0.05), "Mat_Gunmetal", col, segs=32, bevel=0.015))
    # Dark seam strap bands cleanly inset inside the dome curve
    # (thin recessed ring near base + clean cast-armor dome crest)
    attach(root, make_cyl(f"{name}_MidSeam", 1.15, 0.06, (0.0, 0.0, 0.14), "Mat_DarkSteel", col, segs=32, bevel=0.008))
    for side in (-1, 1):
        # Side mini smoke/launcher box
        attach(root, make_box(f"{name}_SidePod_{side}", (0.28, 0.66, 0.32), (side * 1.12, 0.02, 0.42), "Mat_Gunmetal", col, bevel=0.025))
        for k in range(2):
            attach(root, make_cyl(f"{name}_Smoke_{side}_{k}", 0.055, 0.24, (side * 1.18, 0.36, 0.35 + k * 0.14), "Mat_DarkSteel", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.005))
    # Front mantlet collar hood (crisp chamfered armor block)
    attach(root, make_box(f"{name}_MantletHood", (0.86, 0.58, 0.54), (0.0, 0.96, 0.42), "Mat_Gunmetal", col, rot=(-0.18, 0, 0), bevel=0.022))
    # Side optic spotlight
    attach(root, make_cyl(f"{name}_SpotBody", 0.15, 0.28, (0.68, 0.92, 0.46), "Mat_Gunmetal", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.012))
    attach(root, make_cyl(f"{name}_SpotLens", 0.11, 0.04, (0.68, 1.07, 0.46), "Mat_Headlight", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.004))
    # Dual gear-rimmed commander hatches on top (Ref 1 signature detail!)
    for idx, hy in enumerate((-0.26, 0.26)):
        attach(root, make_gear_wheel(f"{name}_HatchGear_{idx}", 0.30, 0.10, 12, (0.0, hy, 0.95), "Mat_Gunmetal", col, axis='Z', hub_r=0.20))
        attach(root, make_cyl(f"{name}_HatchLid_{idx}", 0.19, 0.09, (0.0, hy, 0.97), paint, col, segs=20, bevel=0.012))
    # Twin rear angled missile pods!
    for side in (-1, 1):
        strut = make_box(f"{name}_PodStrut_{side}", (0.14, 0.34, 0.48), (side * 0.86, -1.06, 0.56), "Mat_DarkSteel", col, rot=(-0.45, 0, 0), bevel=0.015)
        attach(root, strut)
        pod = make_missile_pod(
            f"{name}_MissilePod_{side}",
            (side * 0.88, -1.16, 0.92),
            (0.42, 0.0, 0.0),
            2, 2, "Mat_Armor_Slate", "Mat_Gunmetal", warhead, col, scale=1.08
        )
        attach(root, pod)
    return root


def build_heavy_turret_bastion(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    root = make_parent_root(name, col)
    # Chunky beveled hexagonal turret with long bustle
    hex_xy = [
        (-0.88, 1.12), (0.88, 1.12),
        (1.26, 0.35), (1.16, -1.18),
        (0.84, -1.48), (-0.84, -1.48),
        (-1.16, -1.18), (-1.26, 0.35),
    ]
    attach(root, make_extruded_profile_z(f"{name}_Body", hex_xy, 0.0, 0.84, paint, col, bevel=0.055))
    # Sloped upper cap plate
    cap_xy = [(x * 0.84, y * 0.84) for (x, y) in hex_xy]
    attach(root, make_extruded_profile_z(f"{name}_Cap", cap_xy, 0.78, 0.98, accent, col, bevel=0.04))
    # Front mantlet recess armor block
    attach(root, make_box(f"{name}_Mantlet", (1.28, 0.42, 0.58), (0.0, 1.12, 0.44), "Mat_Gunmetal", col, bevel=0.035))
    # Rear bustle storage rack
    attach(root, make_box(f"{name}_Bustle", (1.72, 0.44, 0.42), (0.0, -1.58, 0.48), "Mat_Gunmetal", col, bevel=0.025))
    # Commander cupola + optic
    attach(root, make_cyl(f"{name}_Cupola", 0.34, 0.24, (-0.38, -0.18, 1.06), "Mat_Gunmetal", col, segs=18, bevel=0.02))
    attach(root, make_cyl(f"{name}_CupolaLid", 0.28, 0.08, (-0.38, -0.18, 1.20), paint, col, segs=18, bevel=0.01))
    attach(root, make_cyl(f"{name}_LoaderHatch", 0.26, 0.12, (0.42, -0.12, 1.02), "Mat_Gunmetal", col, segs=16, bevel=0.015))
    # Whip antenna
    attach(root, make_cyl(f"{name}_AntBase", 0.06, 0.16, (-0.82, -1.16, 1.04), "Mat_DarkSteel", col, segs=10, bevel=0.008))
    attach(root, make_cyl(f"{name}_Ant", 0.014, 1.55, (-0.82, -1.16, 1.82), "Mat_DarkSteel", col, segs=8, bevel=0.0))
    return root


def build_heavy_barrel_ribbed(name, col, paint="Mat_Gunmetal"):
    """Ref-1 iconic stepped chunky B50 cannon barrel with ribbed muzzle brake & coax MG."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_cyl(f"{name}_MantletCollar", 0.27, 0.52, (0, 0.26, 0), "Mat_DarkSteel", col, rot=rot, segs=24, bevel=0.02))
    attach(root, make_cyl(f"{name}_Base", 0.21, 0.92, (0, 0.88, 0), paint, col, rot=rot, segs=24, bevel=0.018))
    attach(root, make_cyl(f"{name}_Collar1", 0.24, 0.14, (0, 1.32, 0), "Mat_DarkSteel", col, rot=rot, segs=24, bevel=0.015))
    attach(root, make_cyl(f"{name}_Mid", 0.165, 1.05, (0, 1.92, 0), paint, col, rot=rot, segs=24, bevel=0.015))
    # Ribbed heavy muzzle brake
    attach(root, make_cyl(f"{name}_MuzzleCore", 0.185, 0.68, (0, 2.74, 0), "Mat_DarkSteel", col, rot=rot, segs=24, bevel=0.012))
    for k in range(4):
        attach(root, make_cyl(f"{name}_Rib_{k}", 0.215, 0.075, (0, 2.48 + k * 0.16, 0), paint, col, rot=rot, segs=24, bevel=0.012))
    # Hollow bore cap
    attach(root, make_cyl(f"{name}_Bore", 0.11, 0.08, (0, 3.06, 0), "Mat_TrackRubber", col, rot=rot, segs=18, bevel=0.005))
    # Coaxial machine gun barrel alongside
    attach(root, make_cyl(f"{name}_Coax", 0.055, 1.48, (0.34, 0.98, 0.06), "Mat_DarkSteel", col, rot=rot, segs=14, bevel=0.008))
    attach(root, make_cyl(f"{name}_CoaxTip", 0.072, 0.14, (0.34, 1.72, 0.06), paint, col, rot=rot, segs=14, bevel=0.006))
    return root


def build_heavy_barrel_twin(name, col, paint="Mat_Gunmetal"):
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_box(f"{name}_Yoke", (0.96, 0.52, 0.44), (0, 0.24, 0), "Mat_DarkSteel", col, bevel=0.03))
    for side in (-1, 1):
        ox = side * 0.26
        attach(root, make_cyl(f"{name}_Sleeve_{side}", 0.155, 0.72, (ox, 0.72, 0), paint, col, rot=rot, segs=20, bevel=0.015))
        attach(root, make_cyl(f"{name}_Tube_{side}", 0.115, 1.25, (ox, 1.68, 0), paint, col, rot=rot, segs=20, bevel=0.012))
        attach(root, make_cyl(f"{name}_Brake_{side}", 0.155, 0.34, (ox, 2.38, 0), "Mat_DarkSteel", col, rot=rot, segs=18, bevel=0.015))
        attach(root, make_cyl(f"{name}_Bore_{side}", 0.075, 0.06, (ox, 2.53, 0), "Mat_TrackRubber", col, rot=rot, segs=14, bevel=0.004))
    return root


# ===========================================================================
# MEDIUM CLASS (Ref 3 Olive Camo style) — ~3.0w x 4.2l x 1.6h
# ===========================================================================

def build_medium_tread_geardrive(name, col, paint="Mat_Armor_Olive", hub="Mat_Brass"):
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 1.18
        for idx, y in enumerate([-0.96, -0.32, 0.32, 0.96]):
            attach(root, make_road_wheel(f"{name}_W{side}_{idx}", 0.36, 0.50, (xc, y, 0.41), hub, "Mat_TrackRubber", "Mat_Gunmetal", col, bolts=6))
        # Iconic Ref-3 toothed brass drive sprockets
        attach(root, make_gear_wheel(f"{name}_SprF_{side}", 0.36, 0.52, 10, (xc, 1.56, 0.68), hub, col, axis='X', hub_r=0.14))
        attach(root, make_gear_wheel(f"{name}_SprR_{side}", 0.36, 0.52, 10, (xc, -1.56, 0.68), hub, col, axis='X', hub_r=0.14))
        pts = [
            (-1.56, 1.07), (1.56, 1.07),
            (1.94, 0.80), (1.90, 0.46), (1.28, 0.06),
            (-1.28, 0.06),
            (-1.90, 0.46), (-1.94, 0.80),
        ]
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.62, 0.08, xc, "Mat_TrackRubber", col, lug_step=0.20))
        # Stylized olive fenders
        fprof = [(-1.96, 0.92), (-1.58, 1.18), (1.58, 1.18), (1.96, 0.92), (1.88, 0.84), (1.52, 1.09), (-1.52, 1.09), (-1.88, 0.84)]
        fender = make_extruded_profile_x(f"{name}_Fender_{side}", fprof, 0.38, paint, col, bevel=0.02)
        fender.location.x = xc
        attach(root, fender)
    return root


def build_medium_tread_rounded_skirt(name, col, paint="Mat_Armor_OliveCamo"):
    """Ref-2 inspired smooth rounded armored pod skirts."""
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 1.18
        pts = track_oval_pts(-1.38, 1.38, 0.06, 0.96, 0.45, segs_arc=7)
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.60, 0.08, xc, "Mat_TrackRubber", col, lug_step=0.20))
        # Smooth rounded pod casing covering outer side
        sprof = [
            (-1.72, 0.24), (1.72, 0.24), (1.86, 0.56), (1.66, 0.98),
            (1.18, 1.12), (-1.18, 1.12), (-1.66, 0.98), (-1.86, 0.56),
        ]
        pod = make_extruded_profile_x(f"{name}_Pod_{side}", sprof, 0.14, paint, col, bevel=0.06)
        pod.location.x = xc + side * 0.26
        attach(root, pod)
        # Inner solid core hub
        for idx, y in enumerate([-1.32, 0.0, 1.32]):
            attach(root, make_cyl(f"{name}_Hub_{side}_{idx}", 0.32, 0.58, (xc, y, 0.51), "Mat_Gunmetal", col, rot=(0, math.pi * 0.5, 0), segs=18, bevel=0.015))
    return root


def build_medium_hull_wedge(name, col, paint="Mat_Armor_OliveCamo"):
    root = make_parent_root(name, col)
    prof = [
        (-1.82, 0.46), (1.58, 0.42), (1.96, 0.86), (1.28, 1.24),
        (-1.62, 1.26), (-1.92, 0.98),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.92, paint, col, bevel=0.048))
    # Lower front chin plate
    attach(root, make_box(f"{name}_Chin", (1.68, 0.42, 0.12), (0.0, 1.72, 0.68), "Mat_Gunmetal", col, rot=(0.68, 0, 0), bevel=0.018))
    # Side armor cheek panels
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Cheek_{side}", (0.36, 2.52, 0.30), (side * 1.02, -0.10, 1.06), paint, col, bevel=0.03))
        attach(root, make_cyl(f"{name}_HL_{side}", 0.085, 0.14, (side * 0.72, 1.70, 1.06), "Mat_Gunmetal", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.01))
        attach(root, make_cyl(f"{name}_HLLens_{side}", 0.064, 0.035, (side * 0.72, 1.77, 1.06), "Mat_Headlight", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.004))
        attach(root, make_cyl(f"{name}_Exhaust_{side}", 0.085, 0.52, (side * 0.76, -1.78, 1.12), "Mat_Exhaust", col, rot=(math.pi * 0.42, 0, 0), segs=14, bevel=0.012))
    # Rear engine deck vent grille
    attach(root, make_box(f"{name}_EngineGrille", (1.18, 0.68, 0.06), (0.0, -1.16, 1.28), "Mat_DarkSteel", col, bevel=0.01))
    # Turret ring
    attach(root, make_cyl(f"{name}_TurretRing", 0.92, 0.14, (0.0, 0.0, 1.32), "Mat_DarkSteel", col, segs=28, bevel=0.018))
    return root


def build_medium_hull_brawler(name, col, paint="Mat_Armor_Olive"):
    root = make_parent_root(name, col)
    prof = [
        (-1.86, 0.48), (1.76, 0.46), (1.92, 0.96), (1.58, 1.30),
        (-1.68, 1.30), (-1.94, 1.02),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.98, paint, col, bevel=0.045))
    # Heavy front bull bumper
    attach(root, make_box(f"{name}_Bumper", (1.96, 0.18, 0.22), (0.0, 1.98, 0.84), "Mat_Gunmetal", col, bevel=0.02))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Toolbox_{side}", (0.34, 1.12, 0.28), (side * 1.12, -0.35, 1.14), "Mat_Armor_Slate", col, bevel=0.02))
        attach(root, make_cyl(f"{name}_Stack_{side}", 0.09, 0.46, (side * 0.62, -1.78, 1.34), "Mat_Exhaust", col, rot=(-0.22, 0, 0), segs=12, bevel=0.01))
    attach(root, make_cyl(f"{name}_TurretRing", 0.92, 0.14, (0.0, 0.0, 1.35), "Mat_DarkSteel", col, segs=28, bevel=0.018))
    return root


def build_medium_turret_bustle(name, col, paint="Mat_Armor_OliveCamo"):
    """Ref-3 inspired sloped angled turret with bustle, cupola, optic & antenna."""
    root = make_parent_root(name, col)
    poly = [
        (-0.56, 0.98), (0.56, 0.98),
        (1.02, 0.22), (0.86, -1.28),
        (-0.86, -1.28), (-1.02, 0.22),
    ]
    attach(root, make_extruded_profile_z(f"{name}_Body", poly, 0.0, 0.72, paint, col, bevel=0.055))
    # Mantlet cheek collar
    attach(root, make_box(f"{name}_Mantlet", (0.88, 0.36, 0.44), (0.0, 0.98, 0.38), "Mat_Gunmetal", col, bevel=0.03))
    # Rear bustle ammo rack
    attach(root, make_box(f"{name}_Bustle", (1.28, 0.34, 0.36), (0.0, -1.36, 0.42), "Mat_Gunmetal", col, bevel=0.02))
    # Commander cupola & optic pod
    attach(root, make_cyl(f"{name}_Cupola", 0.28, 0.22, (-0.30, -0.10, 0.80), "Mat_Armor_Olive", col, segs=18, bevel=0.018))
    attach(root, make_box(f"{name}_OpticPod", (0.28, 0.26, 0.20), (0.36, 0.24, 0.80), "Mat_StencilWhite", col, bevel=0.02))
    attach(root, make_cyl(f"{name}_OpticLens", 0.07, 0.04, (0.36, 0.38, 0.80), "Mat_OpticBlue", col, rot=(math.pi * 0.5, 0, 0), segs=14, bevel=0.004))
    # Antenna
    attach(root, make_cyl(f"{name}_Ant", 0.012, 1.45, (-0.64, -1.02, 1.42), "Mat_DarkSteel", col, segs=8, bevel=0.0))
    return root


def build_medium_turret_missilepod(name, col, paint="Mat_Armor_Olive"):
    """Ref-2 inspired elevated 9-tube rocket launcher turret."""
    root = make_parent_root(name, col)
    # Swivel base pedestal
    attach(root, make_cyl(f"{name}_Base", 0.72, 0.24, (0.0, 0.0, 0.12), "Mat_Gunmetal", col, segs=24, bevel=0.02))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Arm_{side}", (0.18, 0.42, 0.68), (side * 0.58, -0.06, 0.48), paint, col, bevel=0.025))
    pod = make_missile_pod(
        f"{name}_Rack", (0.0, -0.04, 0.78), (0.32, 0.0, 0.0),
        3, 3, paint, "Mat_Gunmetal", "Mat_MissileRed", col, scale=1.35
    )
    attach(root, pod)
    return root


def build_medium_barrel_stepped(name, col, paint="Mat_Armor_Olive"):
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_cyl(f"{name}_Collar", 0.20, 0.44, (0, 0.22, 0), "Mat_Gunmetal", col, rot=rot, segs=20, bevel=0.018))
    attach(root, make_cyl(f"{name}_Rear", 0.13, 0.88, (0, 0.82, 0), paint, col, rot=rot, segs=20, bevel=0.012))
    attach(root, make_cyl(f"{name}_FumeExt", 0.165, 0.42, (0, 1.38, 0), "Mat_StencilWhite", col, rot=rot, segs=20, bevel=0.016))
    attach(root, make_cyl(f"{name}_Front", 0.105, 0.84, (0, 1.96, 0), paint, col, rot=rot, segs=20, bevel=0.01))
    attach(root, make_cyl(f"{name}_Brake", 0.145, 0.30, (0, 2.45, 0), "Mat_Gunmetal", col, rot=rot, segs=18, bevel=0.012))
    attach(root, make_cyl(f"{name}_Bore", 0.072, 0.06, (0, 2.58, 0), "Mat_TrackRubber", col, rot=rot, segs=14, bevel=0.004))
    return root


def build_medium_barrel_sniper(name, col, paint="Mat_Armor_Slate"):
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_box(f"{name}_Shroud", (0.34, 0.82, 0.28), (0, 0.40, 0), "Mat_Gunmetal", col, bevel=0.02))
    attach(root, make_cyl(f"{name}_Core", 0.078, 2.48, (0, 1.66, 0), paint, col, rot=rot, segs=18, bevel=0.008))
    # Twin rail guides
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Rail_{side}", (0.048, 2.25, 0.13), (side * 0.13, 1.72, 0), "Mat_Gunmetal", col, bevel=0.008))
    # Glowing rail strip
    attach(root, make_box(f"{name}_CoreGlow", (0.06, 1.78, 0.05), (0, 1.75, 0.095), "Mat_OpticBlue", col, bevel=0.004))
    return root


# ===========================================================================
# LIGHT CLASS (Tactical Ochre & Slate Scout style) — ~2.4w x 3.4l x 1.3h
# ===========================================================================

def build_light_tread_compact(name, col, paint="Mat_Armor_Ochre"):
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 0.96
        for idx, y in enumerate([-0.74, 0.0, 0.74]):
            attach(root, make_road_wheel(f"{name}_W{side}_{idx}", 0.30, 0.42, (xc, y, 0.34), paint, "Mat_TrackRubber", "Mat_Gunmetal", col, bolts=5))
        attach(root, make_gear_wheel(f"{name}_SprF_{side}", 0.30, 0.44, 8, (xc, 1.24, 0.56), "Mat_Gunmetal", col, axis='X', hub_r=0.11))
        attach(root, make_gear_wheel(f"{name}_SprR_{side}", 0.30, 0.44, 8, (xc, -1.24, 0.56), "Mat_Gunmetal", col, axis='X', hub_r=0.11))
        pts = [
            (-1.24, 0.89), (1.24, 0.89),
            (1.56, 0.66), (1.52, 0.38), (0.98, 0.06),
            (-0.98, 0.06),
            (-1.52, 0.38), (-1.56, 0.66),
        ]
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.50, 0.072, xc, "Mat_TrackRubber", col, lug_step=0.18))
        # Tapered fender
        fprof = [(-1.56, 0.76), (-1.22, 0.98), (1.22, 0.98), (1.56, 0.76), (1.50, 0.69), (1.18, 0.90), (-1.18, 0.90), (-1.50, 0.69)]
        fender = make_extruded_profile_x(f"{name}_Fender_{side}", fprof, 0.30, paint, col, bevel=0.018)
        fender.location.x = xc
        attach(root, fender)
    return root


def build_light_tread_pods(name, col, paint="Mat_Armor_Ochre"):
    """Ref-2 inspired chunky dual-drum armored track pods."""
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 0.98
        pts = track_oval_pts(-0.92, 0.92, 0.06, 0.84, 0.39, segs_arc=6)
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.52, 0.075, xc, "Mat_TrackRubber", col, lug_step=0.18))
        for idx, y in enumerate([-0.92, 0.92]):
            attach(root, make_road_wheel(f"{name}_Drum_{side}_{idx}", 0.35, 0.48, (xc, y, 0.45), "Mat_Gunmetal", "Mat_TrackRubber", paint, col, bolts=6))
        # Sleek side armor bridge
        bprof = [(-1.12, 0.30), (1.12, 0.30), (1.24, 0.56), (0.98, 0.82), (-0.98, 0.82), (-1.24, 0.56)]
        bridge = make_extruded_profile_x(f"{name}_Bridge_{side}", bprof, 0.08, paint, col, bevel=0.028)
        bridge.location.x = xc + side * 0.25
        attach(root, bridge)
    return root


def build_light_hull_recon(name, col, paint="Mat_Armor_Ochre"):
    root = make_parent_root(name, col)
    prof = [
        (-1.44, 0.40), (1.28, 0.38), (1.58, 0.78), (0.98, 1.06),
        (-1.32, 1.08), (-1.54, 0.84),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.76, paint, col, bevel=0.045))
    # Armored headlight brow
    attach(root, make_box(f"{name}_Brow", (1.28, 0.22, 0.14), (0.0, 1.38, 0.90), "Mat_Gunmetal", col, rot=(0.3, 0, 0), bevel=0.015))
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_HL_{side}", 0.072, 0.05, (side * 0.46, 1.48, 0.90), "Mat_Headlight", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.004))
        attach(root, make_box(f"{name}_FuelCan_{side}", (0.18, 0.38, 0.26), (side * 0.84, -0.82, 0.92), "Mat_Armor_Slate", col, bevel=0.018))
        attach(root, make_cyl(f"{name}_Exhaust_{side}", 0.068, 0.36, (side * 0.52, -1.46, 0.92), "Mat_Exhaust", col, rot=(math.pi * 0.40, 0, 0), segs=12, bevel=0.01))
    attach(root, make_cyl(f"{name}_TurretRing", 0.70, 0.12, (0.0, -0.05, 1.12), "Mat_DarkSteel", col, segs=24, bevel=0.015))
    return root


def build_light_hull_buggy(name, col, paint="Mat_Armor_Slate"):
    root = make_parent_root(name, col)
    prof = [
        (-1.46, 0.42), (1.38, 0.42), (1.60, 0.72), (1.16, 1.06),
        (-1.26, 1.08), (-1.52, 0.78),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.78, paint, col, bevel=0.042))
    # Front roll-bar / bull-bar
    attach(root, make_curved_pipe(f"{name}_BullBar", [
        (-0.62, 1.54, 0.52), (-0.62, 1.66, 0.82), (0.62, 1.66, 0.82), (0.62, 1.54, 0.52)
    ], 0.036, "Mat_Armor_Ochre", col))
    # Driver optic slit
    attach(root, make_box(f"{name}_Visor", (0.72, 0.12, 0.10), (0.0, 1.36, 0.92), "Mat_OpticBlue", col, rot=(-0.45, 0, 0), bevel=0.008))
    attach(root, make_cyl(f"{name}_TurretRing", 0.68, 0.12, (0.0, -0.05, 1.12), "Mat_DarkSteel", col, segs=24, bevel=0.015))
    return root


def build_light_turret_lowprofile(name, col, paint="Mat_Armor_Ochre"):
    root = make_parent_root(name, col)
    poly = [
        (-0.42, 0.82), (0.42, 0.82),
        (0.78, 0.16), (0.62, -0.92),
        (-0.62, -0.92), (-0.78, 0.16),
    ]
    attach(root, make_extruded_profile_z(f"{name}_Body", poly, 0.0, 0.54, paint, col, bevel=0.048))
    attach(root, make_box(f"{name}_Mantlet", (0.64, 0.28, 0.34), (0.0, 0.78, 0.28), "Mat_Gunmetal", col, bevel=0.025))
    attach(root, make_cyl(f"{name}_Hatch", 0.24, 0.10, (-0.18, -0.14, 0.58), "Mat_Gunmetal", col, segs=16, bevel=0.012))
    # Glowing recon optic pod
    attach(root, make_box(f"{name}_Sensor", (0.22, 0.24, 0.22), (0.38, 0.12, 0.62), "Mat_StencilWhite", col, bevel=0.018))
    attach(root, make_cyl(f"{name}_SensorLens", 0.068, 0.04, (0.38, 0.25, 0.62), "Mat_OpticBlue", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.004))
    # Whip antenna
    attach(root, make_cyl(f"{name}_Ant", 0.011, 1.28, (-0.48, -0.74, 1.18), "Mat_DarkSteel", col, segs=8, bevel=0.0))
    return root


def build_light_turret_casemate(name, col, paint="Mat_Armor_Ochre"):
    """Ref-2 inspired compact turret with dual side red-tipped wing missiles."""
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Pod", (1.06, 1.26, 0.56), (0.0, -0.04, 0.28), paint, col, bevel=0.05))
    attach(root, make_box(f"{name}_WingBar", (2.06, 0.34, 0.10), (0.0, -0.10, 0.56), "Mat_Gunmetal", col, bevel=0.018))
    for side in (-1, 1):
        ox = side * 0.96
        attach(root, make_cyl(f"{name}_MisBody_{side}", 0.155, 1.02, (ox, -0.06, 0.44), "Mat_StencilWhite", col, rot=(math.pi * 0.5, 0, 0), segs=18, bevel=0.012))
        attach(root, make_cyl(f"{name}_MisTip_{side}", 0.155, 0.30, (ox, 0.59, 0.44), "Mat_MissileRed", col, rot=(-math.pi * 0.5, 0, 0), segs=18, bevel=0.024, r2=0.140))
        attach(root, make_box(f"{name}_FinV_{side}", (0.032, 0.28, 0.42), (ox, -0.46, 0.44), "Mat_Gunmetal", col, bevel=0.005))
    return root


def build_light_barrel_auto(name, col, paint="Mat_Gunmetal"):
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_cyl(f"{name}_Jacket", 0.125, 0.72, (0, 0.36, 0), paint, col, rot=rot, segs=16, bevel=0.014))
    attach(root, make_cyl(f"{name}_Tube", 0.068, 1.15, (0, 1.24, 0), "Mat_DarkSteel", col, rot=rot, segs=16, bevel=0.008))
    attach(root, make_cyl(f"{name}_Flash", 0.095, 0.22, (0, 1.88, 0), "Mat_Armor_Ochre", col, rot=rot, segs=14, bevel=0.01))
    return root


def build_light_barrel_twin(name, col, paint="Mat_Gunmetal"):
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_box(f"{name}_Yoke", (0.58, 0.32, 0.24), (0, 0.16, 0), "Mat_DarkSteel", col, bevel=0.02))
    for side in (-1, 1):
        ox = side * 0.16
        attach(root, make_cyl(f"{name}_Tube_{side}", 0.065, 1.56, (ox, 0.98, 0), paint, col, rot=rot, segs=14, bevel=0.008))
        attach(root, make_cyl(f"{name}_Muzzle_{side}", 0.092, 0.20, (ox, 1.78, 0), "Mat_Armor_Ochre", col, rot=rot, segs=14, bevel=0.01))
    return root


# ---------------------------------------------------------------------------
# EXTRA MOBILITY VARIATIONS (Wheels, 6x6, 8x8, Half-Track, Quad-Pod)
# ---------------------------------------------------------------------------

def build_heavy_tread_quadpods(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    """Heavy sci-fi quad-track chassis: 4 independent short chunky armored track pods."""
    root = make_parent_root(name, col)
    for side in (-1, 1):
        xc = side * 1.48
        # Cross suspension beam
        attach(root, make_box(f"{name}_Beam_{side}", (0.36, 3.0, 0.34), (side * 1.12, 0.0, 0.68), "Mat_Gunmetal", col, bevel=0.03))
        for fy, tag in ((-1.38, "R"), (1.38, "F")):
            pts = track_oval_pts(fy - 0.56, fy + 0.56, 0.06, 0.94, 0.44, segs_arc=6)
            attach(root, make_track_belt(f"{name}_Belt_{side}_{tag}", pts, 0.78, 0.09, xc, "Mat_TrackRubber", col, lug_step=0.20))
            attach(root, make_road_wheel(f"{name}_WF_{side}_{tag}", 0.36, 0.64, (xc, fy + 0.52, 0.50), paint, "Mat_TrackRubber", accent, col, bolts=6))
            attach(root, make_road_wheel(f"{name}_WR_{side}_{tag}", 0.36, 0.64, (xc, fy - 0.52, 0.50), paint, "Mat_TrackRubber", accent, col, bolts=6))
            # Chunky armored fender cap over each pod
            fprof = [(fy - 0.98, 0.76), (fy - 0.64, 1.08), (fy + 0.64, 1.08), (fy + 0.98, 0.76), (fy + 0.88, 0.70), (fy + 0.58, 0.98), (fy - 0.58, 0.98), (fy - 0.88, 0.70)]
            fender = make_extruded_profile_x(f"{name}_Cap_{side}_{tag}", fprof, 0.46, paint, col, bevel=0.025)
            fender.location.x = xc
            attach(root, fender)
    return root


def build_heavy_wheels_6x6(name, col, paint="Mat_Armor_Blue", accent="Mat_Brass"):
    """Massive 6x6 heavy wheeled juggernaut with oversized lugged combat tires & arched fenders."""
    root = make_parent_root(name, col)
    # Heavy solid axles
    for idx, y in enumerate((-1.58, 0.0, 1.58)):
        attach(root, make_cyl(f"{name}_Axle_{idx}", 0.16, 2.72, (0.0, y, 0.62), "Mat_DarkSteel", col, rot=(0, math.pi * 0.5, 0), segs=16, bevel=0.015))
    for side in (-1, 1):
        xc = side * 1.54
        for idx, y in enumerate((-1.58, 0.0, 1.58)):
            attach(root, make_offroad_wheel(f"{name}_Tire_{side}_{idx}", 0.62, 0.68, (xc, y, 0.62), paint, "Mat_TrackRubber", accent, col, lugs=18, bolts=8))
            # Arched armored mudguard over each wheel
            arch = [(y - 0.72, 1.02), (y - 0.46, 1.32), (y + 0.46, 1.32), (y + 0.72, 1.02), (y + 0.64, 0.95), (y + 0.40, 1.22), (y - 0.40, 1.22), (y - 0.64, 0.95)]
            fender = make_extruded_profile_x(f"{name}_Arch_{side}_{idx}", arch, 0.40, "Mat_Gunmetal", col, bevel=0.02)
            fender.location.x = xc
            attach(root, fender)
    return root


def build_medium_wheels_8x8(name, col, paint="Mat_Armor_Olive", hub="Mat_Brass"):
    """Chunky 8x8 armored combat IFV wheels with flared fenders & exposed coil struts."""
    root = make_parent_root(name, col)
    ys = [-1.52, -0.52, 0.52, 1.52]
    for idx, y in enumerate(ys):
        attach(root, make_cyl(f"{name}_Axle_{idx}", 0.12, 2.28, (0.0, y, 0.48), "Mat_DarkSteel", col, rot=(0, math.pi * 0.5, 0), segs=14, bevel=0.012))
    for side in (-1, 1):
        xc = side * 1.26
        for idx, y in enumerate(ys):
            attach(root, make_offroad_wheel(f"{name}_Tire_{side}_{idx}", 0.48, 0.46, (xc, y, 0.48), paint, "Mat_TrackRubber", hub, col, lugs=16, bolts=6))
            # Suspension coil strut above axle
            attach(root, make_cyl(f"{name}_Strut_{side}_{idx}", 0.08, 0.44, (side * 0.96, y, 0.72), "Mat_Gunmetal", col, segs=12, bevel=0.008))
        # Continuous angled armored fender rail
        fprof = [(-2.02, 0.78), (-1.68, 1.08), (1.68, 1.08), (2.02, 0.78), (1.94, 0.72), (1.62, 0.99), (-1.62, 0.99), (-1.94, 0.72)]
        fender = make_extruded_profile_x(f"{name}_Fender_{side}", fprof, 0.30, paint, col, bevel=0.022)
        fender.location.x = xc
        attach(root, fender)
    return root


def build_medium_halftrack(name, col, paint="Mat_Armor_Olive", hub="Mat_Brass"):
    """Stylized chunky half-track: big off-road steerable front wheels + rear toothed tank tracks."""
    root = make_parent_root(name, col)
    # Front heavy axle
    attach(root, make_cyl(f"{name}_AxleF", 0.12, 2.34, (0.0, 1.38, 0.50), "Mat_DarkSteel", col, rot=(0, math.pi * 0.5, 0), segs=14, bevel=0.012))
    for side in (-1, 1):
        xc = side * 1.22
        # Big front off-road steering wheel
        attach(root, make_offroad_wheel(f"{name}_FrontTire_{side}", 0.52, 0.50, (xc + side * 0.04, 1.38, 0.52), paint, "Mat_TrackRubber", hub, col, lugs=16, bolts=6))
        arch = [(0.82, 0.88), (1.06, 1.12), (1.70, 1.12), (1.94, 0.88), (1.86, 0.81), (1.64, 1.03), (1.12, 1.03), (0.90, 0.81)]
        fender = make_extruded_profile_x(f"{name}_FrontArch_{side}", arch, 0.34, paint, col, bevel=0.02)
        fender.location.x = xc + side * 0.04
        attach(root, fender)
        # Short aggressive rear track pod
        for idx, y in enumerate((-1.28, -0.58)):
            attach(root, make_road_wheel(f"{name}_RW_{side}_{idx}", 0.34, 0.50, (xc, y, 0.40), hub, "Mat_TrackRubber", "Mat_Gunmetal", col, bolts=6))
        attach(root, make_gear_wheel(f"{name}_Spr_{side}", 0.34, 0.52, 9, (xc, 0.08, 0.62), hub, col, axis='X', hub_r=0.13))
        pts = [(-1.58, 0.82), (0.08, 0.99), (0.44, 0.72), (0.36, 0.40), (-0.42, 0.06), (-1.42, 0.06), (-1.70, 0.42)]
        attach(root, make_track_belt(f"{name}_Belt_{side}", pts, 0.60, 0.08, xc, "Mat_TrackRubber", col, lug_step=0.19))
    return root


def build_light_wheels_4x4(name, col, paint="Mat_Armor_Ochre", hub="Mat_Gunmetal"):
    """Fast agile 4x4 scout buggy wheels: oversized chunky off-road tires & flared mudguards."""
    root = make_parent_root(name, col)
    for idx, y in enumerate((-1.08, 1.08)):
        attach(root, make_cyl(f"{name}_Axle_{idx}", 0.10, 1.98, (0.0, y, 0.48), "Mat_DarkSteel", col, rot=(0, math.pi * 0.5, 0), segs=12, bevel=0.01))
    for side in (-1, 1):
        xc = side * 1.10
        for idx, y in enumerate((-1.08, 1.08)):
            r = 0.50 if idx == 0 else 0.46  # Slightly raked muscle-buggy stance!
            attach(root, make_offroad_wheel(f"{name}_Tire_{side}_{idx}", r, 0.48, (xc, y, r), paint, "Mat_TrackRubber", hub, col, lugs=16, bolts=5))
            # Angled suspension wishbone arm
            attach(root, make_box(f"{name}_Arm_{side}_{idx}", (0.34, 0.24, 0.10), (side * 0.82, y, r * 0.95), "Mat_Gunmetal", col, rot=(0, side * 0.12, 0), bevel=0.012))
            # Short high-clearance mudguard
            arch = [(y - 0.52, r * 1.65), (y - 0.28, r * 2.08), (y + 0.28, r * 2.08), (y + 0.52, r * 1.65), (y + 0.46, r * 1.56), (y + 0.24, r * 1.96), (y - 0.24, r * 1.96), (y - 0.46, r * 1.56)]
            fender = make_extruded_profile_x(f"{name}_Guard_{side}_{idx}", arch, 0.30, paint, col, bevel=0.018)
            fender.location.x = xc
            attach(root, fender)
    return root


def build_light_wheels_6x6(name, col, paint="Mat_Armor_Ochre", hub="Mat_Armor_Slate"):
    """Fast 6x6 recon striker wheeled chassis with angled fender skirts."""
    root = make_parent_root(name, col)
    ys = [-1.18, 0.0, 1.18]
    for idx, y in enumerate(ys):
        attach(root, make_cyl(f"{name}_Axle_{idx}", 0.09, 1.96, (0.0, y, 0.42), "Mat_DarkSteel", col, rot=(0, math.pi * 0.5, 0), segs=12, bevel=0.01))
    for side in (-1, 1):
        xc = side * 1.04
        for idx, y in enumerate(ys):
            attach(root, make_offroad_wheel(f"{name}_Tire_{side}_{idx}", 0.42, 0.40, (xc, y, 0.42), paint, "Mat_TrackRubber", hub, col, lugs=14, bolts=5))
        fprof = [(-1.62, 0.72), (-1.34, 0.94), (1.34, 0.94), (1.62, 0.72), (1.54, 0.66), (1.28, 0.86), (-1.28, 0.86), (-1.54, 0.66)]
        fender = make_extruded_profile_x(f"{name}_Fender_{side}", fprof, 0.26, "Mat_Gunmetal", col, bevel=0.018)
        fender.location.x = xc
        attach(root, fender)
    return root


# ---------------------------------------------------------------------------
# EXTRA HULL / BODY VARIATIONS
# ---------------------------------------------------------------------------

def build_heavy_hull_citadel(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    """Tiered fortress hull with sloped cheek armor, recessed side bays, and rear turbine housings."""
    root = make_parent_root(name, col)
    prof = [
        (-2.22, 0.56), (1.76, 0.52), (2.22, 1.02), (1.68, 1.48),
        (0.75, 1.66), (-1.75, 1.66), (-2.24, 1.38),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 1.18, paint, col, bevel=0.055))
    # Upper stepped fortress deck
    attach(root, make_box(f"{name}_Tier", (2.10, 2.65, 0.28), (0.0, -0.35, 1.62), "Mat_Gunmetal", col, bevel=0.035))
    # Glowing front armored viewport bank
    for ox in (-0.42, 0.0, 0.42):
        attach(root, make_box(f"{name}_Port_{ox}", (0.28, 0.12, 0.10), (ox, 1.98, 1.24), "Mat_OpticBlue", col, rot=(-0.38, 0, 0), bevel=0.008))
    # Twin rear heavy turbine engine housings
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_Turbine_{side}", 0.34, 1.05, (side * 0.88, -1.96, 1.42), "Mat_Armor_Slate", col, rot=(math.pi * 0.5, 0, 0), segs=18, bevel=0.02))
        attach(root, make_cyl(f"{name}_Nozzle_{side}", 0.24, 0.24, (side * 0.88, -2.50, 1.42), "Mat_Exhaust", col, rot=(math.pi * 0.5, 0, 0), segs=18, bevel=0.012))
    attach(root, make_cyl(f"{name}_TurretRing", 1.16, 0.16, (0.0, -0.18, 1.76), "Mat_DarkSteel", col, segs=32, bevel=0.02))
    return root


def build_heavy_hull_battering(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    """Brutalist heavy hull with V-shaped angled ramming prow & triple rear exhaust pipes."""
    root = make_parent_root(name, col)
    prof = [
        (-2.18, 0.58), (1.58, 0.54), (2.48, 0.96), (1.92, 1.50),
        (-1.90, 1.54), (-2.26, 1.22),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 1.18, "Mat_Gunmetal", col, bevel=0.045))
    # Angled V-prow painted cheek plates
    for side in (-1, 1):
        attach(root, make_box(f"{name}_ProwCheek_{side}", (0.96, 1.12, 0.42), (side * 0.72, 1.82, 1.16), paint, col, rot=(-0.22, 0, side * 0.42), bevel=0.03))
        attach(root, make_box(f"{name}_SideCollar_{side}", (0.36, 2.75, 0.44), (side * 1.32, -0.22, 1.32), paint, col, bevel=0.03))
    # Triple rear exhaust pipes
    for ox in (-0.62, 0.0, 0.62):
        attach(root, make_cyl(f"{name}_Ex_{ox}", 0.095, 0.64, (ox, -2.14, 1.52), "Mat_Exhaust", col, rot=(-0.30, 0, 0), segs=14, bevel=0.012))
    attach(root, make_cyl(f"{name}_TurretRing", 1.16, 0.16, (0.0, -0.18, 1.62), "Mat_DarkSteel", col, segs=32, bevel=0.02))
    return root


def build_medium_hull_casemate(name, col, paint="Mat_Armor_OliveCamo"):
    """Sloped modern hull with side ERA armor bricks & rear cargo rack."""
    root = make_parent_root(name, col)
    prof = [
        (-1.86, 0.46), (1.70, 0.44), (2.06, 0.88), (1.42, 1.24),
        (-1.68, 1.28), (-1.94, 0.96),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.94, paint, col, bevel=0.045))
    # Side ERA reactive armor brick strips
    for side in (-1, 1):
        for k in range(4):
            attach(root, make_box(f"{name}_ERA_{side}_{k}", (0.20, 0.46, 0.24), (side * 1.04, -0.85 + k * 0.56, 1.02), "Mat_Armor_Slate", col, rot=(0, side * 0.18, 0), bevel=0.018))
        attach(root, make_cyl(f"{name}_HL_{side}", 0.08, 0.12, (side * 0.68, 1.88, 1.07), "Mat_Headlight", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.006))
    # Rear rack & twin vents
    attach(root, make_box(f"{name}_Rack", (1.44, 0.56, 0.24), (0.0, -1.68, 1.32), "Mat_Gunmetal", col, bevel=0.02))
    attach(root, make_cyl(f"{name}_TurretRing", 0.92, 0.14, (0.0, 0.0, 1.34), "Mat_DarkSteel", col, segs=28, bevel=0.018))
    return root


def build_medium_hull_amphib(name, col, paint="Mat_Armor_Olive"):
    """Chunky boat-nosed amphibious hull with front trim vane & flared pontoon sides."""
    root = make_parent_root(name, col)
    prof = [
        (-1.90, 0.50), (1.48, 0.46), (2.18, 1.02), (1.76, 1.28),
        (-1.72, 1.30), (-1.98, 0.98),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.96, paint, col, bevel=0.055))
    # Front folding wave-deflector trim vane
    attach(root, make_box(f"{name}_TrimVane", (1.92, 0.09, 0.44), (0.0, 2.02, 1.08), "Mat_Gunmetal", col, rot=(0.52, 0, 0), bevel=0.015))
    # Flared pontoon side skirts + twin raised snorkels
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Pontoon_{side}", (0.34, 3.12, 0.36), (side * 1.10, -0.04, 1.04), "Mat_Armor_Slate", col, bevel=0.04))
        attach(root, make_cyl(f"{name}_Snorkel_{side}", 0.09, 0.62, (side * 0.72, -1.62, 1.54), "Mat_Exhaust", col, segs=12, bevel=0.01))
    attach(root, make_cyl(f"{name}_TurretRing", 0.92, 0.14, (0.0, 0.0, 1.35), "Mat_DarkSteel", col, segs=28, bevel=0.018))
    return root


def build_light_hull_interceptor(name, col, paint="Mat_Armor_Ochre"):
    """Sleek fast-attack wedge hull built for 4x4 / 6x6 wheeled scout rigs!"""
    root = make_parent_root(name, col)
    prof = [
        (-1.52, 0.48), (1.36, 0.44), (1.84, 0.78), (1.06, 1.08),
        (-1.18, 1.12), (-1.62, 0.88),
    ]
    attach(root, make_extruded_profile_x(f"{name}_Core", prof, 0.76, paint, col, bevel=0.048))
    # Swept dark side air intakes
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Intake_{side}", (0.28, 1.48, 0.30), (side * 0.82, -0.18, 0.88), "Mat_Armor_Slate", col, bevel=0.025))
        attach(root, make_cyl(f"{name}_HL_{side}", 0.068, 0.09, (side * 0.42, 1.72, 0.87), "Mat_Headlight", col, rot=(math.pi * 0.5, 0, 0), segs=12, bevel=0.004))
        attach(root, make_cyl(f"{name}_Exhaust_{side}", 0.072, 0.44, (side * 0.46, -1.56, 0.92), "Mat_Exhaust", col, rot=(math.pi * 0.46, 0, 0), segs=12, bevel=0.01))
    # Sporty rear armored spoiler / roll bar
    attach(root, make_box(f"{name}_Spoiler", (1.42, 0.24, 0.07), (0.0, -1.42, 1.24), "Mat_Gunmetal", col, rot=(-0.22, 0, 0), bevel=0.01))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_SpStrut_{side}", (0.08, 0.16, 0.22), (side * 0.52, -1.38, 1.12), "Mat_DarkSteel", col, bevel=0.008))
    attach(root, make_cyl(f"{name}_TurretRing", 0.68, 0.12, (0.0, -0.08, 1.16), "Mat_DarkSteel", col, segs=24, bevel=0.015))
    return root


def build_light_hull_hoverpod(name, col, paint="Mat_Armor_Slate"):
    """Rounded cockpit capsule hull with chamfered rear thruster nacelles."""
    root = make_parent_root(name, col)
    attach(root, make_dome(f"{name}_Capsule", 0.92, 1.56, 0.68, (0.0, 0.0, 0.48), paint, col, segs=28, rings=10, clip_z=0.0))
    # Front wraparound optic visor
    attach(root, make_box(f"{name}_Visor", (0.88, 0.24, 0.14), (0.0, 1.28, 0.84), "Mat_OpticBlue", col, rot=(-0.38, 0, 0), bevel=0.015))
    # Twin rear thruster nacelles
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_Nacelle_{side}", 0.22, 0.88, (side * 0.66, -1.16, 0.82), "Mat_Armor_Ochre", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.018))
        attach(root, make_cyl(f"{name}_Nozzle_{side}", 0.16, 0.14, (side * 0.66, -1.62, 0.82), "Mat_OpticBlue", col, rot=(math.pi * 0.5, 0, 0), segs=14, bevel=0.006))
    attach(root, make_cyl(f"{name}_TurretRing", 0.68, 0.12, (0.0, -0.08, 1.14), "Mat_DarkSteel", col, segs=24, bevel=0.015))
    return root


# ---------------------------------------------------------------------------
# EXTRA TURRET VARIATIONS (+6, now 4 per class!)
# ---------------------------------------------------------------------------

def build_heavy_turret_artillery(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    """Massive siege howitzer casemate turret with heavy gun shield & recoil bustle."""
    root = make_parent_root(name, col)
    # Chunky boxy-sloped casemate shell
    prof = [(-1.58, 0.0), (1.02, 0.0), (0.82, 0.96), (-1.42, 1.04)]
    attach(root, make_extruded_profile_x(f"{name}_Shell", prof, 1.16, paint, col, bevel=0.055))
    # Heavy front armored gun shield
    attach(root, make_box(f"{name}_Shield", (1.68, 0.36, 0.78), (0.0, 0.98, 0.50), "Mat_Gunmetal", col, rot=(-0.18, 0, 0), bevel=0.032))
    # Side hydraulic recoil cylinders
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_Damper_{side}", 0.14, 0.92, (side * 0.66, 0.92, 0.68), "Mat_Exhaust", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.015))
        attach(root, make_box(f"{name}_SideArmor_{side}", (0.22, 1.56, 0.62), (side * 1.24, -0.36, 0.48), accent, col, bevel=0.03))
    # Rear ammo bustle hatch
    attach(root, make_box(f"{name}_AmmoBox", (1.64, 0.54, 0.68), (0.0, -1.68, 0.56), "Mat_Gunmetal", col, bevel=0.03))
    attach(root, make_cyl(f"{name}_Hatch", 0.32, 0.14, (0.0, -0.25, 1.06), "Mat_DarkSteel", col, segs=18, bevel=0.015))
    return root


def build_heavy_turret_command(name, col, paint="Mat_Armor_Blue", accent="Mat_Armor_Blue_Accent"):
    """Wide command dome turret with rotating radar dish mast & armored cheek sponsons."""
    root = make_parent_root(name, col)
    attach(root, make_dome(f"{name}_Dome", 1.24, 1.18, 0.88, (0.0, 0.0, 0.0), paint, col, segs=32, rings=12, clip_z=0.0))
    attach(root, make_cyl(f"{name}_BaseTrim", 1.26, 0.14, (0.0, 0.0, 0.06), "Mat_Gunmetal", col, segs=32, bevel=0.016))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Sponson_{side}", (0.38, 0.96, 0.44), (side * 1.14, -0.04, 0.38), "Mat_Armor_Slate", col, bevel=0.03))
    # Radar mast + angled parabolic dish
    attach(root, make_cyl(f"{name}_Mast", 0.14, 0.68, (-0.36, -0.58, 1.04), "Mat_Gunmetal", col, segs=14, bevel=0.012))
    attach(root, make_cyl(f"{name}_DishBack", 0.54, 0.14, (-0.36, -0.52, 1.48), "Mat_StencilWhite", col, rot=(1.18, 0, 0), segs=22, bevel=0.02))
    attach(root, make_cyl(f"{name}_DishFeed", 0.08, 0.32, (-0.36, -0.34, 1.56), "Mat_OpticBlue", col, rot=(1.18, 0, 0), segs=12, bevel=0.008))
    attach(root, make_cyl(f"{name}_Cupola", 0.28, 0.20, (0.44, -0.06, 0.86), "Mat_Gunmetal", col, segs=18, bevel=0.016))
    attach(root, make_box(f"{name}_Mantlet", (0.88, 0.46, 0.48), (0.0, 1.02, 0.38), "Mat_Gunmetal", col, bevel=0.028))
    return root


def build_medium_turret_flak(name, col, paint="Mat_Armor_Olive"):
    """Ref-2 inspired chunky cylindrical drum flak/AA turret with dual hatches & side ammo drums."""
    root = make_parent_root(name, col)
    attach(root, make_cyl(f"{name}_Drum", 0.96, 0.62, (0.0, 0.0, 0.31), paint, col, segs=28, bevel=0.042))
    attach(root, make_cyl(f"{name}_Ring", 0.98, 0.10, (0.0, 0.0, 0.05), "Mat_Gunmetal", col, segs=28, bevel=0.012))
    # Dual side ammo drums
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_AmmoDrum_{side}", 0.28, 0.34, (side * 1.02, -0.10, 0.32), "Mat_Armor_Slate", col, rot=(0, math.pi * 0.5, 0), segs=18, bevel=0.018))
    # Twin top hatches
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_Hatch_{side}", 0.24, 0.10, (side * 0.30, -0.14, 0.64), "Mat_Gunmetal", col, segs=16, bevel=0.012))
    attach(root, make_box(f"{name}_Mantlet", (0.78, 0.32, 0.38), (0.0, 0.92, 0.32), "Mat_Gunmetal", col, bevel=0.025))
    return root


def build_medium_turret_sniperpod(name, col, paint="Mat_Armor_OliveCamo"):
    """Low sleek wedge turret with oversized top rangefinder optic bar & smoke launchers."""
    root = make_parent_root(name, col)
    poly = [
        (-0.46, 1.18), (0.46, 1.18),
        (0.96, 0.28), (0.76, -1.36),
        (-0.76, -1.36), (-0.96, 0.28),
    ]
    attach(root, make_extruded_profile_z(f"{name}_Wedge", poly, 0.0, 0.54, paint, col, bevel=0.048))
    # Wide rangefinder optic bar on roof
    attach(root, make_box(f"{name}_RangeBar", (1.28, 0.34, 0.22), (0.0, 0.08, 0.62), "Mat_Gunmetal", col, bevel=0.022))
    for ox in (-0.42, 0.42):
        attach(root, make_cyl(f"{name}_Optic_{ox}", 0.08, 0.06, (ox, 0.26, 0.62), "Mat_OpticBlue", col, rot=(math.pi * 0.5, 0, 0), segs=14, bevel=0.005))
    attach(root, make_box(f"{name}_Mantlet", (0.68, 0.36, 0.34), (0.0, 1.12, 0.28), "Mat_Gunmetal", col, bevel=0.024))
    return root


def build_light_turret_radar(name, col, paint="Mat_Armor_Ochre"):
    """Compact scout AWACS/radar turret with angled dish & glowing sensor dome."""
    root = make_parent_root(name, col)
    attach(root, make_cyl(f"{name}_Pod", 0.68, 0.42, (0.0, 0.0, 0.21), paint, col, segs=20, bevel=0.036))
    attach(root, make_cyl(f"{name}_Mast", 0.10, 0.48, (0.0, -0.10, 0.62), "Mat_Gunmetal", col, segs=12, bevel=0.01))
    # Rotating sensor bar
    attach(root, make_box(f"{name}_RadarBar", (1.38, 0.18, 0.22), (0.0, -0.10, 0.90), "Mat_StencilWhite", col, bevel=0.02))
    attach(root, make_box(f"{name}_RadarTrim", (1.10, 0.08, 0.10), (0.0, 0.01, 0.90), "Mat_OpticBlue", col, bevel=0.006))
    attach(root, make_cyl(f"{name}_Antenna", 0.011, 1.10, (-0.42, -0.46, 0.92), "Mat_DarkSteel", col, segs=8, bevel=0.0))
    return root


def build_light_turret_opengunner(name, col, paint="Mat_Armor_Ochre"):
    """Chunky armored open-top scout cupola with angled gun shield wings & roll bar."""
    root = make_parent_root(name, col)
    attach(root, make_cyl(f"{name}_Ring", 0.68, 0.22, (0.0, 0.0, 0.11), "Mat_Gunmetal", col, segs=20, bevel=0.02))
    # Side angled shield plates
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Wing_{side}", (0.12, 0.72, 0.52), (side * 0.52, 0.12, 0.42), paint, col, rot=(0, 0, side * -0.22), bevel=0.02))
    # Front armored gun shield
    attach(root, make_box(f"{name}_Shield", (0.96, 0.14, 0.52), (0.0, 0.48, 0.42), paint, col, rot=(-0.22, 0, 0), bevel=0.022))
    # Rear roll bar
    attach(root, make_curved_pipe(f"{name}_RollBar", [
        (-0.48, -0.22, 0.20), (-0.48, -0.34, 0.72), (0.48, -0.34, 0.72), (0.48, -0.22, 0.20)
    ], 0.036, "Mat_DarkSteel", col))
    return root


# ---------------------------------------------------------------------------
# EXTRA BARREL / WEAPON VARIATIONS (+6, now 4 per class!)
# ---------------------------------------------------------------------------

def build_heavy_barrel_howitzer(name, col, paint="Mat_Gunmetal"):
    """Ultra-fat stubby siege howitzer mortar with twin hydraulic recoil cylinders."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_cyl(f"{name}_Breech", 0.36, 0.68, (0, 0.34, 0), "Mat_DarkSteel", col, rot=rot, segs=24, bevel=0.025))
    attach(root, make_cyl(f"{name}_Tube", 0.30, 1.38, (0, 1.32, 0), paint, col, rot=rot, segs=24, bevel=0.02))
    attach(root, make_cyl(f"{name}_MuzzleRing", 0.38, 0.28, (0, 2.02, 0), "Mat_DarkSteel", col, rot=rot, segs=24, bevel=0.022))
    attach(root, make_cyl(f"{name}_Bore", 0.23, 0.08, (0, 2.15, 0), "Mat_TrackRubber", col, rot=rot, segs=20, bevel=0.006))
    for side in (-1, 1):
        attach(root, make_cyl(f"{name}_Recoil_{side}", 0.09, 1.05, (side * 0.38, 0.78, -0.06), "Mat_Exhaust", col, rot=rot, segs=14, bevel=0.01))
    return root


def build_heavy_barrel_plasma(name, col, paint="Mat_Armor_Slate"):
    """Chunky sci-fi heavy coil/plasma cannon with glowing blue heatsink rings."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_box(f"{name}_Housing", (0.64, 0.92, 0.54), (0, 0.46, 0), "Mat_Gunmetal", col, bevel=0.032))
    attach(root, make_cyl(f"{name}_Core", 0.16, 2.18, (0, 1.78, 0), "Mat_OpticBlue", col, rot=rot, segs=18, bevel=0.008))
    for k in range(5):
        attach(root, make_cyl(f"{name}_Coil_{k}", 0.24, 0.18, (0, 1.12 + k * 0.36, 0), paint, col, rot=rot, segs=18, bevel=0.016))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_SideRail_{side}", (0.09, 2.12, 0.18), (side * 0.27, 1.80, 0), "Mat_DarkSteel", col, bevel=0.012))
    return root


def build_medium_barrel_twinflak(name, col, paint="Mat_Gunmetal"):
    """Ref-2 inspired twin rapid flak cannons with flared conical flash hiders."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_box(f"{name}_Yoke", (0.72, 0.42, 0.32), (0, 0.21, 0), "Mat_DarkSteel", col, bevel=0.024))
    for side in (-1, 1):
        ox = side * 0.20
        attach(root, make_cyl(f"{name}_Sleeve_{side}", 0.11, 0.58, (ox, 0.62, 0), paint, col, rot=rot, segs=16, bevel=0.01))
        attach(root, make_cyl(f"{name}_Tube_{side}", 0.072, 1.24, (ox, 1.44, 0), paint, col, rot=rot, segs=16, bevel=0.008))
        attach(root, make_cyl(f"{name}_Cone_{side}", 0.08, 0.28, (ox, 2.16, 0), "Mat_Armor_Olive", col, rot=(-math.pi * 0.5, 0, 0), segs=16, bevel=0.006, r2=0.125))
    return root


def build_medium_barrel_flamer(name, col, paint="Mat_Armor_Slate"):
    """Industrial heavy flamethrower barrel with underside tank & perforated shroud."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_cyl(f"{name}_Shroud", 0.17, 1.48, (0, 0.78, 0.04), paint, col, rot=rot, segs=18, bevel=0.018))
    attach(root, make_cyl(f"{name}_Tank", 0.15, 0.92, (0, 0.62, -0.22), "Mat_MissileRed", col, rot=rot, segs=16, bevel=0.016))
    attach(root, make_cyl(f"{name}_Nozzle", 0.12, 0.42, (0, 1.68, 0.04), "Mat_Exhaust", col, rot=rot, segs=16, bevel=0.012))
    attach(root, make_cyl(f"{name}_Pilot", 0.048, 0.14, (0, 1.92, -0.06), "Mat_Headlight", col, rot=rot, segs=12, bevel=0.004))
    return root


def build_light_barrel_minigun(name, col, paint="Mat_Gunmetal"):
    """Chunky 4-barrel rotary gatling cannon with clamp rings & ammo chute."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_cyl(f"{name}_Motor", 0.18, 0.48, (0, 0.24, 0), "Mat_DarkSteel", col, rot=rot, segs=18, bevel=0.016))
    for i in range(4):
        a = i * math.pi * 0.5 + math.pi * 0.25
        ox, oz = math.cos(a) * 0.085, math.sin(a) * 0.085
        attach(root, make_cyl(f"{name}_Bar_{i}", 0.042, 1.38, (ox, 1.12, oz), paint, col, rot=rot, segs=12, bevel=0.004))
    for ry in (0.95, 1.58):
        attach(root, make_cyl(f"{name}_Clamp_{ry}", 0.155, 0.09, (0, ry, 0), "Mat_Armor_Ochre", col, rot=rot, segs=16, bevel=0.01))
    attach(root, make_box(f"{name}_Chute", (0.24, 0.28, 0.20), (-0.24, 0.28, -0.04), "Mat_Armor_Slate", col, bevel=0.015))
    return root


def build_light_barrel_lance(name, col, paint="Mat_Armor_Slate"):
    """Sleek light recon pulse lance with twin radiator fins & glowing cyan emitter."""
    root = make_parent_root(name, col)
    rot = (math.pi * 0.5, 0, 0)
    attach(root, make_box(f"{name}_Receiver", (0.28, 0.56, 0.24), (0, 0.28, 0), "Mat_Gunmetal", col, bevel=0.02))
    attach(root, make_cyl(f"{name}_Shaft", 0.068, 1.62, (0, 1.24, 0), paint, col, rot=rot, segs=14, bevel=0.008))
    attach(root, make_cyl(f"{name}_Emitter", 0.085, 0.28, (0, 2.08, 0), "Mat_OpticBlue", col, rot=rot, segs=14, bevel=0.008))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Fin_{side}", (0.12, 0.72, 0.04), (side * 0.11, 1.12, 0.0), "Mat_Armor_Ochre", col, bevel=0.005))
    return root


# ---------------------------------------------------------------------------
# MODULAR TACTICAL ACCESSORIES KIT (12 parts — snap onto any hull/turret!)
# ---------------------------------------------------------------------------

def build_acc_spare_wheel(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Bracket", (0.28, 0.24, 0.56), (0.0, -0.18, 0.42), "Mat_Gunmetal", col, bevel=0.018))
    wheel_pivot = make_parent_root(f"{name}_WheelPivot", col, loc=(0.0, 0.04, 0.48))
    wheel_pivot.rotation_euler = (0, 0, math.pi * 0.5)
    wheel_pivot.parent = root
    for it in make_offroad_wheel(f"{name}_Tire", 0.42, 0.34, (0.0, 0.0, 0.0), "Mat_Armor_Ochre", "Mat_TrackRubber", "Mat_Gunmetal", col, lugs=14, bolts=5):
        it.parent = wheel_pivot
    return root


def build_acc_fuel_drums(name, col):
    root = make_parent_root(name, col)
    for side in (-1, 1):
        ox = side * 0.46
        attach(root, make_cyl(f"{name}_Drum_{side}", 0.26, 0.72, (ox, 0.0, 0.30), "Mat_MissileRed", col, rot=(0, math.pi * 0.5, 0), segs=20, bevel=0.022))
        for rx in (-0.20, 0.20):
            attach(root, make_cyl(f"{name}_Strap_{side}_{rx}", 0.275, 0.06, (ox + rx, 0.0, 0.30), "Mat_Gunmetal", col, rot=(0, math.pi * 0.5, 0), segs=20, bevel=0.008))
        attach(root, make_cyl(f"{name}_Cap_{side}", 0.055, 0.08, (ox + 0.18, 0.0, 0.58), "Mat_Brass", col, segs=12, bevel=0.006))
        attach(root, make_box(f"{name}_Cradle_{side}", (0.64, 0.36, 0.08), (ox, 0.0, 0.06), "Mat_DarkSteel", col, bevel=0.01))
    return root


def build_acc_smoke_bank(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Mount", (0.58, 0.26, 0.16), (0.0, 0.0, 0.10), "Mat_Gunmetal", col, bevel=0.015))
    for i in range(4):
        ox = (i - 1.5) * 0.14
        yaw = (i - 1.5) * 0.16
        attach(root, make_cyl(f"{name}_Tube_{i}", 0.062, 0.38, (ox, 0.10, 0.24), "Mat_DarkSteel", col, rot=(0.82, 0, yaw), segs=12, bevel=0.008))
        attach(root, make_cyl(f"{name}_Cap_{i}", 0.066, 0.045, (ox + math.sin(yaw) * 0.14, 0.25, 0.38), "Mat_Armor_Olive", col, rot=(0.82, 0, yaw), segs=12, bevel=0.005))
    return root


def build_acc_cargo_rack(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Tray", (1.36, 0.72, 0.08), (0.0, 0.0, 0.06), "Mat_Gunmetal", col, bevel=0.012))
    # Perimeter rail bars
    for ry in (-0.34, 0.34):
        attach(root, make_box(f"{name}_RailY_{ry}", (1.36, 0.05, 0.22), (0.0, ry, 0.18), "Mat_DarkSteel", col, bevel=0.008))
    for rx in (-0.66, 0.66):
        attach(root, make_box(f"{name}_RailX_{rx}", (0.05, 0.72, 0.22), (rx, 0.0, 0.18), "Mat_DarkSteel", col, bevel=0.008))
    # Chunky ammo crates + rolled tarp
    attach(root, make_box(f"{name}_Crate1", (0.52, 0.44, 0.34), (-0.32, 0.02, 0.26), "Mat_Armor_Olive", col, bevel=0.022))
    attach(root, make_box(f"{name}_Crate2", (0.38, 0.40, 0.26), (0.28, -0.06, 0.22), "Mat_Armor_Ochre", col, bevel=0.018))
    attach(root, make_cyl(f"{name}_Tarp", 0.14, 0.62, (0.26, 0.18, 0.38), "Mat_StencilWhite", col, rot=(0, math.pi * 0.5, 0), segs=14, bevel=0.015))
    return root


def build_acc_shield_gen(name, col):
    root = make_parent_root(name, col)
    attach(root, make_cyl(f"{name}_Base", 0.46, 0.18, (0.0, 0.0, 0.09), "Mat_Gunmetal", col, segs=20, bevel=0.02))
    attach(root, make_dome(f"{name}_Core", 0.28, 0.28, 0.36, (0.0, 0.0, 0.16), "Mat_OpticBlue", col, segs=20, rings=10, clip_z=0.0))
    for i in range(4):
        a = i * math.pi * 0.5
        ox, oy = math.cos(a) * 0.34, math.sin(a) * 0.34
        attach(root, make_box(f"{name}_Fin_{i}", (0.10, 0.22, 0.42), (ox, oy, 0.34), "Mat_Armor_Slate", col, rot=(0, 0, a), bevel=0.015))
    return root


def build_acc_dozer_light(name, col):
    root = make_parent_root(name, col)
    prof = [(-0.18, 0.04), (0.28, 0.02), (0.14, 0.54), (-0.08, 0.54)]
    attach(root, make_extruded_profile_x(f"{name}_Blade", prof, 1.05, "Mat_Gunmetal", col, bevel=0.025))
    attach(root, make_box(f"{name}_Stripe", (1.92, 0.06, 0.12), (0.0, 0.20, 0.28), "Mat_Armor_Ochre", col, rot=(-0.25, 0, 0), bevel=0.01))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Arm_{side}", (0.16, 0.42, 0.16), (side * 0.62, -0.26, 0.24), "Mat_DarkSteel", col, bevel=0.012))
    return root


def build_acc_radar_mast(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Base", (0.36, 0.36, 0.20), (0.0, 0.0, 0.10), "Mat_Gunmetal", col, bevel=0.02))
    attach(root, make_cyl(f"{name}_Pole", 0.07, 1.12, (0.0, 0.0, 0.68), "Mat_DarkSteel", col, segs=12, bevel=0.008))
    attach(root, make_box(f"{name}_Head", (0.42, 0.30, 0.24), (0.0, 0.04, 1.28), "Mat_StencilWhite", col, bevel=0.02))
    attach(root, make_cyl(f"{name}_Lens", 0.10, 0.08, (0.0, 0.20, 1.28), "Mat_OpticBlue", col, rot=(math.pi * 0.5, 0, 0), segs=14, bevel=0.006))
    attach(root, make_cyl(f"{name}_Whip", 0.012, 0.72, (-0.14, -0.06, 1.66), "Mat_DarkSteel", col, segs=8, bevel=0.0))
    return root


def build_acc_jerry_rack(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Frame", (0.98, 0.28, 0.14), (0.0, 0.0, 0.08), "Mat_DarkSteel", col, bevel=0.012))
    for i, ox in enumerate((-0.30, 0.0, 0.30)):
        cmat = "Mat_Armor_Olive" if i != 1 else "Mat_MissileRed"
        attach(root, make_box(f"{name}_Can_{i}", (0.24, 0.22, 0.44), (ox, 0.0, 0.32), cmat, col, bevel=0.024))
        attach(root, make_box(f"{name}_Handle_{i}", (0.14, 0.06, 0.08), (ox, 0.0, 0.56), "Mat_Gunmetal", col, bevel=0.008))
    return root


def build_acc_aux_missile(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Mount", (0.22, 0.34, 0.18), (0.0, 0.0, 0.10), "Mat_DarkSteel", col, bevel=0.014))
    pod = make_missile_pod(f"{name}_Pod", (0.0, 0.0, 0.38), (0.24, 0.0, 0.0), 2, 1, "Mat_Armor_Slate", "Mat_Gunmetal", "Mat_MissileRed", col, scale=1.08)
    pod.parent = root
    return root


def build_acc_exhaust_quad(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Manifold", (0.92, 0.34, 0.28), (0.0, 0.0, 0.16), "Mat_Gunmetal", col, bevel=0.022))
    for i in range(4):
        ox = (i - 1.5) * 0.21
        attach(root, make_cyl(f"{name}_Pipe_{i}", 0.075, 0.78, (ox, -0.06, 0.56), "Mat_Exhaust", col, rot=(-0.18, 0, 0), segs=14, bevel=0.01))
        attach(root, make_cyl(f"{name}_Cap_{i}", 0.092, 0.07, (ox, -0.13, 0.94), "Mat_DarkSteel", col, rot=(-0.18, 0, 0), segs=14, bevel=0.008))
    return root


def build_acc_aps_turret(name, col):
    root = make_parent_root(name, col)
    attach(root, make_cyl(f"{name}_Base", 0.34, 0.16, (0.0, 0.0, 0.08), "Mat_Gunmetal", col, segs=18, bevel=0.015))
    attach(root, make_dome(f"{name}_Dome", 0.28, 0.28, 0.22, (0.0, 0.0, 0.14), "Mat_Armor_Slate", col, segs=18, rings=8, clip_z=0.0))
    for side in (-1, 1):
        attach(root, make_box(f"{name}_Pod_{side}", (0.16, 0.28, 0.18), (side * 0.30, 0.04, 0.26), "Mat_Gunmetal", col, rot=(0.24, 0, 0), bevel=0.016))
        attach(root, make_cyl(f"{name}_Tip_{side}", 0.055, 0.12, (side * 0.30, 0.20, 0.30), "Mat_OpticBlue", col, rot=(math.pi * 0.5 - 0.24, 0, 0), segs=12, bevel=0.006))
    return root


def build_acc_boost_thruster(name, col):
    root = make_parent_root(name, col)
    attach(root, make_box(f"{name}_Casing", (1.16, 0.56, 0.42), (0.0, 0.0, 0.26), "Mat_Armor_Blue", col, bevel=0.036))
    for side in (-1, 1):
        ox = side * 0.34
        attach(root, make_cyl(f"{name}_Bell_{side}", 0.22, 0.34, (ox, -0.36, 0.26), "Mat_Gunmetal", col, rot=(math.pi * 0.5, 0, 0), segs=18, bevel=0.015, r2=0.16))
        attach(root, make_cyl(f"{name}_Glow_{side}", 0.14, 0.08, (ox, -0.52, 0.26), "Mat_OpticBlue", col, rot=(math.pi * 0.5, 0, 0), segs=16, bevel=0.004))
    return root


# ---------------------------------------------------------------------------
# Assemble Hero Tank Helper
# ---------------------------------------------------------------------------

def assemble_tank(name, col, loc, treads_fn, hull_fn, turret_fn, barrel_fn, turret_pivot, barrel_offset, turret_yaw=0.0):
    root = make_parent_root(name, col, loc=loc)
    treads = treads_fn(f"{name}_Treads", col)
    hull = hull_fn(f"{name}_Hull", col)
    turret = turret_fn(f"{name}_Turret", col)
    turret.location = Vector(turret_pivot)
    turret.rotation_euler = (0, 0, turret_yaw)
    barrel = barrel_fn(f"{name}_Barrel", col)
    barrel.location = Vector(barrel_offset)
    treads.parent = root
    hull.parent = root
    turret.parent = root
    barrel.parent = turret
    return root


# ---------------------------------------------------------------------------
# Main Scene Build
# ---------------------------------------------------------------------------

def build_all():
    # Remove any previous tank collections cleanly
    for cname in ("Hero_Lineup", "Parts_Heavy", "Parts_Medium", "Parts_Light", "Accessories"):
        c = bpy.data.collections.get(cname)
        if c:
            for obj in list(c.objects):
                bpy.data.objects.remove(obj, do_unlink=True)
            bpy.data.collections.remove(c)

    hero_col = get_col("Hero_Lineup")
    heavy_col = get_col("Parts_Heavy")
    med_col = get_col("Parts_Medium")
    light_col = get_col("Parts_Light")
    acc_col = get_col("Accessories")

    # ---- Front Row: 5 Assembled Hero Tanks (tracked + wheeled + quad-track!) ----
    assemble_tank(
        "Hero_Heavy_B50", hero_col, (-10.2, 0.0, 0.0),
        build_heavy_tread_armored, build_heavy_hull_assault,
        build_heavy_turret_dome, build_heavy_barrel_ribbed,
        turret_pivot=(0.0, -0.18, 1.66), barrel_offset=(0.0, 0.96, 0.42), turret_yaw=-0.18
    )
    assemble_tank(
        "Hero_Heavy_Quad", hero_col, (-5.0, 0.0, 0.0),
        build_heavy_tread_quadpods, build_heavy_hull_battering,
        build_heavy_turret_bastion, build_heavy_barrel_twin,
        turret_pivot=(0.0, -0.18, 1.64), barrel_offset=(0.0, 1.12, 0.44), turret_yaw=-0.08
    )
    assemble_tank(
        "Hero_Medium_Camo", hero_col, (0.0, 0.0, 0.0),
        build_medium_tread_geardrive, build_medium_hull_wedge,
        build_medium_turret_bustle, build_medium_barrel_stepped,
        turret_pivot=(0.0, 0.0, 1.34), barrel_offset=(0.0, 0.96, 0.36), turret_yaw=0.10
    )
    assemble_tank(
        "Hero_Medium_8x8", hero_col, (4.8, 0.0, 0.0),
        build_medium_wheels_8x8, build_medium_hull_casemate,
        build_medium_turret_missilepod, build_medium_barrel_sniper,
        turret_pivot=(0.0, 0.0, 1.36), barrel_offset=(0.82, -0.05, 0.52), turret_yaw=0.18
    )
    assemble_tank(
        "Hero_Light_4x4", hero_col, (9.2, 0.0, 0.0),
        build_light_wheels_4x4, build_light_hull_interceptor,
        build_light_turret_lowprofile, build_light_barrel_auto,
        turret_pivot=(0.0, -0.08, 1.18), barrel_offset=(0.0, 0.78, 0.28), turret_yaw=0.26
    )

    # ---- Back Rows: Full Alternate Mobility, Hull, Turret & Barrel Kit ----
    # Heavy Alternates (Y = -7.5)
    build_heavy_tread_exposed_gear("Heavy_VarB_Treads", heavy_col).location = Vector((-14.0, -7.5, 0.0))
    build_heavy_wheels_6x6("Heavy_VarC_Wheels6x6", heavy_col).location = Vector((-9.0, -7.5, 0.0))
    build_heavy_hull_siege("Heavy_VarB_Hull", heavy_col).location = Vector((-3.8, -7.5, 0.0))
    build_heavy_hull_citadel("Heavy_VarC_HullCitadel", heavy_col).location = Vector((1.4, -7.5, 0.0))
    build_heavy_turret_artillery("Heavy_VarC_TurretArtillery", heavy_col).location = Vector((6.2, -7.5, 0.0))
    build_heavy_turret_command("Heavy_VarD_TurretCommand", heavy_col).location = Vector((10.4, -7.5, 0.0))
    build_heavy_barrel_howitzer("Heavy_VarC_BarrelHowitzer", heavy_col).location = Vector((14.2, -7.5, 0.7))
    build_heavy_barrel_plasma("Heavy_VarD_BarrelPlasma", heavy_col).location = Vector((16.8, -7.5, 0.7))

    # Medium Alternates (Y = -13.5)
    build_medium_tread_rounded_skirt("Medium_VarB_Treads", med_col).location = Vector((-14.0, -13.5, 0.0))
    build_medium_halftrack("Medium_VarC_HalfTrack", med_col).location = Vector((-9.0, -13.5, 0.0))
    build_medium_hull_brawler("Medium_VarB_Hull", med_col).location = Vector((-3.8, -13.5, 0.0))
    build_medium_hull_amphib("Medium_VarC_HullAmphib", med_col).location = Vector((1.4, -13.5, 0.0))
    build_medium_turret_flak("Medium_VarC_TurretFlak", med_col).location = Vector((6.2, -13.5, 0.0))
    build_medium_turret_sniperpod("Medium_VarD_TurretSniper", med_col).location = Vector((10.4, -13.5, 0.0))
    build_medium_barrel_twinflak("Medium_VarC_BarrelTwinFlak", med_col).location = Vector((14.2, -13.5, 0.7))
    build_medium_barrel_flamer("Medium_VarD_BarrelFlamer", med_col).location = Vector((16.8, -13.5, 0.7))

    # Light Alternates (Y = -19.0)
    build_light_tread_compact("Light_VarA_Treads", light_col).location = Vector((-15.0, -19.0, 0.0))
    build_light_tread_pods("Light_VarB_Treads", light_col).location = Vector((-11.2, -19.0, 0.0))
    build_light_wheels_6x6("Light_VarC_Wheels6x6", light_col).location = Vector((-7.4, -19.0, 0.0))
    build_light_hull_recon("Light_VarA_Hull", light_col).location = Vector((-3.6, -19.0, 0.0))
    build_light_hull_buggy("Light_VarB_Hull", light_col).location = Vector((0.2, -19.0, 0.0))
    build_light_hull_hoverpod("Light_VarC_HullHover", light_col).location = Vector((3.8, -19.0, 0.0))
    build_light_turret_casemate("Light_VarB_Turret", light_col).location = Vector((7.4, -19.0, 0.0))
    build_light_turret_radar("Light_VarC_TurretRadar", light_col).location = Vector((10.6, -19.0, 0.0))
    build_light_turret_opengunner("Light_VarD_TurretOpen", light_col).location = Vector((13.4, -19.0, 0.0))
    build_light_barrel_twin("Light_VarB_Barrel", light_col).location = Vector((15.8, -19.0, 0.7))
    build_light_barrel_minigun("Light_VarC_BarrelMinigun", light_col).location = Vector((17.8, -19.0, 0.7))
    build_light_barrel_lance("Light_VarD_BarrelLance", light_col).location = Vector((19.8, -19.0, 0.7))

    # ---- Modular Accessories Row (Y = -24.2) ----
    acc_builders = [
        ("Acc_SpareWheel", build_acc_spare_wheel),
        ("Acc_FuelDrums", build_acc_fuel_drums),
        ("Acc_SmokeBank", build_acc_smoke_bank),
        ("Acc_CargoRack", build_acc_cargo_rack),
        ("Acc_ShieldGen", build_acc_shield_gen),
        ("Acc_DozerLight", build_acc_dozer_light),
        ("Acc_RadarMast", build_acc_radar_mast),
        ("Acc_JerryRack", build_acc_jerry_rack),
        ("Acc_AuxMissile", build_acc_aux_missile),
        ("Acc_ExhaustQuad", build_acc_exhaust_quad),
        ("Acc_APSTurret", build_acc_aps_turret),
        ("Acc_BoostThruster", build_acc_boost_thruster),
    ]
    for idx, (aname, afn) in enumerate(acc_builders):
        afn(aname, acc_col).location = Vector((-14.0 + idx * 2.55, -24.2, 0.0))

    return {
        "hero_tanks": 5,
        "mobility_variants_total": 12,
        "hull_variants_total": 12,
        "turret_variants_total": 12,
        "barrel_variants_total": 12,
        "accessories_total": 12,
        "total_modular_parts": 60,
        "total_objects": len(bpy.data.objects),
        "collections": [c.name for c in bpy.data.collections],
    }


if __name__ == "__main__":
    info = build_all()
    print("Tank kit built:", info)
