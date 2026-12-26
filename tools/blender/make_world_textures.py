"""Generate seamless 1024x1024 PBR texture sets for TankGame world surfaces.

Run headless with Blender:
    blender -b --factory-startup --python tools/blender/make_world_textures.py

Outputs to data/textures/:
  - ground_grass_{albedo,normal,roughness,metallic,height}.png
  - wall_stone_{albedo,normal,roughness,metallic,height}.png
  - wall_brick_{albedo,normal,roughness,metallic,height}.png
  - box_explosive_{albedo,normal,roughness,metallic,height}.png
  - manifest.json

Style matches the updated matte chunky tanks:
- High roughness (0.80-0.96 on stone/brick/grass, low metallic)
- Bold, readable stylized shapes with subtle wear & crevice darkening
- Crisp tangent-space normal maps & grayscale height/bump maps
- Seamless wrap in both U and V for ground/stone/brick
"""
import json
import math
from pathlib import Path

import bpy
import numpy as np

ROOT = Path(__file__).resolve().parent.parent.parent
OUT = ROOT / "data" / "textures"
SIZE = 1024


# ---------------------------------------------------------------------------
# Seamless Tileable Noise & Helper Functions
# ---------------------------------------------------------------------------

def tileable_value_noise(res, freq, seed=0):
    """Smooth periodic 2D value noise in [0, 1], seamless in both axes."""
    rng = np.random.default_rng(seed)
    grid = rng.random((freq, freq)).astype(np.float32)
    y = np.linspace(0, freq, res, endpoint=False)
    x = np.linspace(0, freq, res, endpoint=False)
    y0 = np.floor(y).astype(np.int32) % freq
    x0 = np.floor(x).astype(np.int32) % freq
    y1 = (y0 + 1) % freq
    x1 = (x0 + 1) % freq
    fy = (y - np.floor(y)).astype(np.float32)
    fx = (x - np.floor(x)).astype(np.float32)
    # Smoothstep
    sy = fy * fy * (3.0 - 2.0 * fy)
    sx = fx * fx * (3.0 - 2.0 * fx)

    v00 = grid[y0[:, None], x0[None, :]]
    v10 = grid[y0[:, None], x1[None, :]]
    v01 = grid[y1[:, None], x0[None, :]]
    v11 = grid[y1[:, None], x1[None, :]]
    vx0 = v00 + (v10 - v00) * sx[None, :]
    vx1 = v01 + (v11 - v01) * sx[None, :]
    return vx0 + (vx1 - vx0) * sy[:, None]


def tileable_fbm(res, base_freq=8, octaves=4, seed=0):
    out = np.zeros((res, res), dtype=np.float32)
    amp = 1.0
    total = 0.0
    freq = base_freq
    for i in range(octaves):
        out += tileable_value_noise(res, min(freq, res // 2), seed=seed + i * 31) * amp
        total += amp
        amp *= 0.5
        freq *= 2
    return out / total


def height_to_normal(height, strength=4.0):
    """Seamless tangent-space OpenGL normal map from height [0..1]."""
    dh_dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * strength
    dh_dy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * strength
    nx = -dh_dx
    ny = dh_dy
    nz = np.ones_like(nx)
    nlen = np.sqrt(nx * nx + ny * ny + nz * nz)
    rgb = np.stack([(nx / nlen) * 0.5 + 0.5, (ny / nlen) * 0.5 + 0.5, (nz / nlen) * 0.5 + 0.5], axis=-1)
    return np.clip(rgb, 0.0, 1.0)


def save_rgb(path, rgb, colorspace="sRGB"):
    h, w, _ = rgb.shape
    rgba = np.ones((h, w, 4), dtype=np.float32)
    rgba[..., :3] = np.clip(rgb, 0.0, 1.0)
    img = bpy.data.images.new(path.stem, width=w, height=h, alpha=False, float_buffer=False)
    img.colorspace_settings.name = colorspace
    img.pixels.foreach_set(np.flipud(rgba).reshape(-1))
    img.filepath_raw = str(path)
    img.file_format = "PNG"
    img.save()
    bpy.data.images.remove(img)


def save_gray(path, gray, colorspace="Non-Color"):
    g = np.clip(gray, 0.0, 1.0)
    save_rgb(path, np.stack([g, g, g], axis=-1), colorspace=colorspace)


def save_set(name, albedo, height, roughness, metallic, normal_strength=4.5):
    OUT.mkdir(parents=True, exist_ok=True)
    save_rgb(OUT / f"{name}_albedo.png", albedo, "sRGB")
    save_gray(OUT / f"{name}_height.png", height, "Non-Color")
    save_gray(OUT / f"{name}_roughness.png", roughness, "Non-Color")
    save_gray(OUT / f"{name}_metallic.png", metallic, "Non-Color")
    save_rgb(OUT / f"{name}_normal.png", height_to_normal(height, normal_strength), "Non-Color")
    print(f"make_world_textures: wrote {name}_*.png")


# ---------------------------------------------------------------------------
# 1. Ground Grass (Stylized meadow olive grass + crisp tuft bump/normal)
# ---------------------------------------------------------------------------

def make_ground_grass():
    n = SIZE
    broad = tileable_fbm(n, base_freq=6, octaves=4, seed=101)
    patch = tileable_fbm(n, base_freq=16, octaves=3, seed=202)
    tuft = tileable_fbm(n, base_freq=48, octaves=3, seed=303)
    blade = tileable_value_noise(n, 160, seed=404)

    # Stylized grass blade tuft heightfield
    rng = np.random.default_rng(505)
    # Scatter directional stylized blade clusters seamlessly
    blades_h = np.zeros((n, n), dtype=np.float32)
    yy, xx = np.mgrid[0:n, 0:n]
    for _ in range(900):
        cx = int(rng.integers(0, n))
        cy = int(rng.integers(0, n))
        ang = float(rng.uniform(0, 2 * math.pi))
        blen = float(rng.uniform(10, 26))
        bw = float(rng.uniform(2.2, 4.5))
        # Wrapped local patch
        r = int(blen) + 4
        dx = ((xx[cy - r:cy + r, cx - r:cx + r] if (cy - r >= 0 and cy + r <= n and cx - r >= 0 and cx + r <= n) else None))
        if dx is None:
            continue
        ly = yy[cy - r:cy + r, cx - r:cx + r] - cy
        lx = xx[cy - r:cy + r, cx - r:cx + r] - cx
        ca, sa = math.cos(ang), math.sin(ang)
        u = lx * ca + ly * sa
        v = -lx * sa + ly * ca
        in_b = (u >= 0) & (u <= blen) & (np.abs(v) <= bw * (1.0 - u / blen * 0.85))
        prof = np.clip((u / blen) * (1.0 - np.abs(v) / (bw + 1e-4)), 0.0, 1.0)
        sub = blades_h[cy - r:cy + r, cx - r:cx + r]
        sub[in_b] = np.maximum(sub[in_b], prof[in_b] * 0.85)

    height = np.clip(0.28 + broad * 0.18 + tuft * 0.24 + blades_h * 0.45 + blade * 0.08, 0.0, 1.0)

    # Matte olive-meadow grass palette (harmonizes with Cobalt Blue, Olive Camo & Ochre tanks!)
    c_deep = np.array([0.16, 0.27, 0.10], dtype=np.float32)
    c_mid = np.array([0.24, 0.38, 0.14], dtype=np.float32)
    c_tip = np.array([0.36, 0.48, 0.18], dtype=np.float32)
    c_dry = np.array([0.46, 0.44, 0.22], dtype=np.float32)

    albedo = c_deep * (1.0 - broad[..., None]) + c_mid * broad[..., None]
    tip_mask = np.clip((height - 0.56) * 2.4, 0.0, 1.0)[..., None]
    albedo = albedo * (1.0 - tip_mask * 0.72) + c_tip * (tip_mask * 0.72)
    dry_mask = np.clip((patch - 0.68) * 3.0, 0.0, 1.0)[..., None] * 0.38
    albedo = albedo * (1.0 - dry_mask) + c_dry * dry_mask

    roughness = np.clip(0.94 - tip_mask[..., 0] * 0.08 + tuft * 0.05, 0.82, 0.98)
    metallic = np.zeros((n, n), dtype=np.float32)
    save_set("ground_grass", albedo, height, roughness, metallic, normal_strength=6.0)


# ---------------------------------------------------------------------------
# 2. Outer Walls — Dressed Chunky Stone Blocks
# ---------------------------------------------------------------------------

def make_wall_stone():
    n = SIZE
    rows = 6
    row_h = n // rows
    mortar_px = 14
    rng = np.random.default_rng(707)

    height = np.zeros((n, n), dtype=np.float32)
    block_tone = np.zeros((n, n), dtype=np.float32)
    block_warm = np.zeros((n, n), dtype=np.float32)

    y_idx = np.arange(n)
    x_idx = np.arange(n)
    grain = tileable_fbm(n, base_freq=18, octaves=4, seed=711)
    moss_n = tileable_fbm(n, base_freq=10, octaves=3, seed=722)

    for r in range(rows):
        y0 = r * row_h
        y1 = (r + 1) * row_h
        cols = int(rng.choice([3, 4, 4]))
        offset = int((r % 2) * (n / (cols * 2)) + rng.integers(-28, 28))
        # Split row into varied-width stone blocks wrapping seamlessly
        widths = rng.uniform(0.82, 1.18, size=cols)
        widths = (widths / widths.sum() * n).astype(np.int32)
        widths[-1] += n - widths.sum()
        cx = offset
        for c in range(cols):
            bw = int(widths[c])
            tone = float(rng.uniform(-0.10, 0.11))
            warm = float(rng.uniform(-0.04, 0.05))
            # Local coords inside block (wrapped in X)
            xs = (x_idx - cx) % n
            in_x = xs < bw
            dy_top = np.minimum(np.maximum(y_idx - y0, 0), np.maximum(y1 - y_idx, 0))[:, None]
            dx_edge = np.minimum(xs, bw - xs)[None, :]
            d_edge = np.minimum(dy_top, dx_edge)
            # Soft chamfered stone block bevel!
            bevel = np.clip((d_edge - mortar_px * 0.5) / 22.0, 0.0, 1.0)
            in_blk = (y_idx[:, None] >= y0) & (y_idx[:, None] < y1) & in_x[None, :]
            height[in_blk] = bevel[in_blk] * 0.85
            block_tone[in_blk] = tone
            block_warm[in_blk] = warm
            cx += bw

    # Surface pitting & weathering
    stone_h = np.clip(height + (grain - 0.5) * 0.16 * (height > 0.1), 0.0, 1.0)
    mortar_mask = np.clip(1.0 - height / 0.18, 0.0, 1.0)

    # Stylized cool-warm slate limestone palette
    base = np.array([0.46, 0.47, 0.45], dtype=np.float32)
    albedo = (
        base[None, None, :]
        + block_tone[..., None]
        + np.stack([block_warm, block_warm * 0.4, -block_warm * 0.6], axis=-1)
        + (grain[..., None] - 0.5) * 0.09
    )
    # Recessed dark mortar
    mortar_col = np.array([0.20, 0.21, 0.20], dtype=np.float32)
    albedo = albedo * (1.0 - mortar_mask[..., None]) + mortar_col * mortar_mask[..., None]

    # Subtle green moss creeping along lower mortar joints
    moss_mask = np.clip((mortar_mask * 0.8 + (moss_n - 0.58) * 1.8), 0.0, 1.0) * (moss_n > 0.56) * 0.42
    moss_col = np.array([0.20, 0.29, 0.12], dtype=np.float32)
    albedo = albedo * (1.0 - moss_mask[..., None]) + moss_col * moss_mask[..., None]

    roughness = np.clip(0.84 + mortar_mask * 0.12 + (grain - 0.5) * 0.10, 0.76, 0.98)
    metallic = np.zeros((n, n), dtype=np.float32)
    save_set("wall_stone", albedo, stone_h, roughness, metallic, normal_strength=7.0)


# ---------------------------------------------------------------------------
# 3. Inner Walls — Chunky Running-Bond Terracotta Brick
# ---------------------------------------------------------------------------

def make_wall_brick():
    n = SIZE
    rows = 10
    cols = 5
    row_h = n / rows
    col_w = n / cols
    mortar_y = 10.0
    mortar_x = 12.0
    rng = np.random.default_rng(808)

    yy, xx = np.mgrid[0:n, 0:n]
    r_idx = np.floor(yy / row_h).astype(np.int32)
    shift = (r_idx % 2) * (col_w * 0.5)
    x_s = (xx + shift) % n
    c_idx = np.floor(x_s / col_w).astype(np.int32) % cols

    fy = yy - r_idx * row_h
    fx = x_s - c_idx * col_w

    dy = np.minimum(fy, row_h - fy)
    dx = np.minimum(fx, col_w - fx)
    bevel_y = np.clip((dy - mortar_y * 0.5) / 10.0, 0.0, 1.0)
    bevel_x = np.clip((dx - mortar_x * 0.5) / 10.0, 0.0, 1.0)
    height = np.minimum(bevel_y, bevel_x) * 0.88

    # Per-brick tone/warmth variation
    tone_lut = rng.uniform(-0.10, 0.10, size=(rows, cols)).astype(np.float32)
    warm_lut = rng.uniform(-0.04, 0.06, size=(rows, cols)).astype(np.float32)
    tone = tone_lut[r_idx % rows, c_idx]
    warm = warm_lut[r_idx % rows, c_idx]

    grain = tileable_fbm(n, base_freq=22, octaves=4, seed=811)
    brick_h = np.clip(height + (grain - 0.5) * 0.12 * (height > 0.1), 0.0, 1.0)
    mortar_mask = np.clip(1.0 - height / 0.18, 0.0, 1.0)

    base = np.array([0.52, 0.21, 0.15], dtype=np.float32)
    albedo = (
        base[None, None, :]
        + np.stack([tone + warm, tone * 0.65, tone * 0.45 - warm * 0.3], axis=-1)
        + (grain[..., None] - 0.5) * 0.08
    )
    mortar_col = np.array([0.50, 0.48, 0.44], dtype=np.float32)
    albedo = albedo * (1.0 - mortar_mask[..., None]) + mortar_col * mortar_mask[..., None]

    # Subtle soot/grime speckle matching tank wear
    soot = np.clip((tileable_fbm(n, 8, 3, seed=822) - 0.62) * 2.2, 0.0, 1.0) * 0.22
    albedo = albedo * (1.0 - soot[..., None])

    roughness = np.clip(0.82 + mortar_mask * 0.14 + (grain - 0.5) * 0.09, 0.75, 0.98)
    metallic = np.zeros((n, n), dtype=np.float32)
    save_set("wall_brick", albedo, brick_h, roughness, metallic, normal_strength=6.5)


# ---------------------------------------------------------------------------
# 4. Destructible / Explodable Crate Face (Slatted wood + steel straps + hazard stripes + blast icon!)
# ---------------------------------------------------------------------------

def make_box_explosive():
    n = SIZE
    yy, xx = np.mgrid[0:n, 0:n]
    grain = tileable_fbm(n, base_freq=18, octaves=4, seed=909)
    streak = tileable_fbm(n, base_freq=6, octaves=3, seed=919)

    # Wood plank slats (horizontal)
    plank_n = 6
    plank_h = n / plank_n
    py = yy % plank_h
    seam = np.clip(np.minimum(py, plank_h - py) / 9.0, 0.0, 1.0)
    plank_idx = (yy // int(plank_h)).clip(0, plank_n - 1)
    rng = np.random.default_rng(929)
    ptone = rng.uniform(-0.07, 0.07, size=plank_n).astype(np.float32)[plank_idx]

    # Anisotropic horizontal wood grain
    wg = tileable_value_noise(n, 64, seed=939)
    wg_stretch = np.roll(wg, 0, axis=1) * 0.4 + grain * 0.6
    wood_col = np.array([0.44, 0.26, 0.13], dtype=np.float32) + ptone[..., None] + (wg_stretch[..., None] - 0.5) * 0.10
    wood_col = wood_col * (0.45 + 0.55 * seam[..., None])
    height = 0.25 + seam * 0.28 + (grain - 0.5) * 0.06
    rough = np.full((n, n), 0.86, dtype=np.float32)
    metal = np.zeros((n, n), dtype=np.float32)
    albedo = wood_col

    # Bold yellow/black hazard diagonal border band inside outer frame!
    frame_w = 104
    inner_w = 176
    in_outer = (xx < frame_w) | (xx >= n - frame_w) | (yy < frame_w) | (yy >= n - frame_w)
    in_hazard = (~in_outer) & ((xx < inner_w) | (xx >= n - inner_w) | (yy < inner_w) | (yy >= n - inner_w))
    stripe = (((xx + yy) // 48) % 2 == 0)
    haz_yellow = np.array([0.84, 0.60, 0.10], dtype=np.float32)
    haz_dark = np.array([0.11, 0.11, 0.12], dtype=np.float32)
    haz_col = np.where(stripe[..., None], haz_yellow, haz_dark)
    albedo = np.where(in_hazard[..., None], haz_col, albedo)
    height = np.where(in_hazard, 0.58, height)
    rough = np.where(in_hazard, 0.74, rough)

    # Reinforced dark forged-steel outer frame straps + corner bolts!
    steel_col = np.array([0.14, 0.15, 0.17], dtype=np.float32) + (grain[..., None] - 0.5) * 0.06
    albedo = np.where(in_outer[..., None], steel_col, albedo)
    height = np.where(in_outer, 0.80, height)
    rough = np.where(in_outer, 0.66, rough)
    metal = np.where(in_outer, 0.68, metal)

    # Rivet bolts along outer frame
    rivet_pos = []
    for k in (52, n // 2, n - 52):
        rivet_pos.extend([(k, 52), (k, n - 52), (52, k), (n - 52, k)])
    for (rx, ry) in set(rivet_pos):
        dist = np.sqrt((xx - rx) ** 2 + (yy - ry) ** 2)
        rm = dist < 18
        albedo[rm] = np.array([0.30, 0.32, 0.35], dtype=np.float32)
        height[rm] = 0.98
        rough[rm] = 0.54
        metal[rm] = 0.78

    # Bold center red/black explosive diamond + blast burst icon!
    cx, cy = n * 0.5, n * 0.5
    manhattan = np.abs(xx - cx) + np.abs(yy - cy)
    in_diam_bg = manhattan < 210
    in_diam_border = (manhattan >= 186) & (manhattan < 210)
    in_diam_inner = manhattan < 186

    red_col = np.array([0.74, 0.12, 0.09], dtype=np.float32)
    albedo = np.where(in_diam_inner[..., None], red_col, albedo)
    albedo = np.where(in_diam_border[..., None], haz_dark, albedo)
    height = np.where(in_diam_bg, np.maximum(height, 0.66), height)
    rough = np.where(in_diam_bg, 0.72, rough)

    # Sharp jagged explosive starburst inside diamond (unmistakable BOOM icon!)
    ang = np.arctan2(yy - cy, xx - cx)
    rad = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2)
    # Sharp triangular spikes (alternating long/short rays)
    ray_a = np.abs(np.cos(ang * 5.0)) ** 3.2
    ray_b = np.abs(np.sin(ang * 5.0)) ** 5.0
    star_r = 46.0 + 96.0 * ray_a + 52.0 * ray_b
    in_star = (rad < star_r) & (rad > 0)
    in_mid = rad < (34.0 + 48.0 * ray_a)
    in_core = rad < 28.0
    offwhite = np.array([0.94, 0.90, 0.76], dtype=np.float32)
    orange_col = np.array([0.94, 0.44, 0.08], dtype=np.float32)
    albedo = np.where(in_star[..., None], orange_col, albedo)
    albedo = np.where(in_mid[..., None], haz_yellow, albedo)
    albedo = np.where(in_core[..., None], offwhite, albedo)

    # Subtle grime & edge chip scuffing matching tanks
    scuff = np.clip((streak - 0.58) * 1.6, 0.0, 1.0) * 0.25
    albedo = np.clip(albedo * (1.0 - scuff[..., None]), 0.0, 1.0)

    save_set("box_explosive", albedo, np.clip(height, 0, 1), rough, metal, normal_strength=6.0)


def main():
    make_ground_grass()
    make_wall_stone()
    make_wall_brick()
    make_box_explosive()

    manifest = {
        "generator": "tools/blender/make_world_textures.py",
        "resolution": SIZE,
        "style": "matte stylized chunky TankGame PBR (matched to tanks)",
        "sets": [
            {"name": "ground_grass", "usage": "Ground plane (repeat U/V)", "tileable": True, "normal_map": True},
            {"name": "wall_stone", "usage": "Outer boundary walls (repeat U/V)", "tileable": True, "normal_map": True},
            {"name": "wall_brick", "usage": "Inner walls / cover (repeat U/V)", "tileable": True, "normal_map": True},
            {"name": "box_explosive", "usage": "Destructible / explodable crates (per-face 0..1)", "tileable": False, "normal_map": True},
        ],
    }
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"make_world_textures: wrote manifest to {OUT / 'manifest.json'}")


if __name__ == "__main__":
    main()
