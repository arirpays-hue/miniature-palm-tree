#!/usr/bin/env python3
"""
Metal Slug DS: Operation Iron Storm (v2 - Full 144-Frame Comedy & Boss Edition)
Supports up to 18 4x2 Nano Banana HD Sprite Sheets (144 frames total!) with
automatic white-background removal, crisp DS GL_RGB16 (4bpp) packing (2 KB per
64x64 frame!), full procedural/single-sprite fallbacks, retro arcade audio,
and 32x32 4bpp Nintendo DS ROM icon.

Outputs:
  - nitrofiles/ms_gfx.pak  (Native NDS GPU textures: RGB256, A3I5, GL_RGB16 4bpp)
  - nitrofiles/ms_sfx.pak  (8-bit signed PCM 11025Hz retro arcade SFX + 2 looping BGMs)
  - source/ms_assets.h     (C++ GfxId & SfxId enums)
  - icon.bmp               (32x32 4bpp uncompressed Windows BMP for BlocksDS ndstool)
"""
import os, sys, math, struct, random, zipfile
from collections import deque
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageEnhance

OUT_DIR     = "nitrofiles"
SPRITES_DIR = "sprites"
OUT_GFX     = os.path.join(OUT_DIR, "ms_gfx.pak")
OUT_SFX     = os.path.join(OUT_DIR, "ms_sfx.pak")
OUT_H       = os.path.join("source", "ms_assets.h")

SIZE_ENUM = {8: 0, 16: 1, 32: 2, 64: 3, 128: 4, 256: 5}

def rgb8_to_nds15(r, g, b):
    return 0x8000 | ((int(r) >> 3) & 31) | (((int(g) >> 3) & 31) << 5) | (((int(b) >> 3) & 31) << 10)

def quantize_palette(rgb_im, num_colors):
    q = rgb_im.quantize(colors=num_colors, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    pal_raw = q.getpalette() or []
    pal_u16 = []
    for i in range(num_colors):
        r = pal_raw[i * 3] if (i * 3 + 2) < len(pal_raw) else 0
        g = pal_raw[i * 3 + 1] if (i * 3 + 2) < len(pal_raw) else 0
        b = pal_raw[i * 3 + 2] if (i * 3 + 2) < len(pal_raw) else 0
        pal_u16.append(rgb8_to_nds15(r, g, b))
    return list(q.getdata()), pal_u16

def pack_texture(im, fmt):
    """
    fmt 0 = GL_RGB256 opaque (8bpp, 256 colors)
    fmt 1 = GL_RGB256 color0-transparent (8bpp, 255 colors)
    fmt 2 = GL_RGB32_A3 (8bpp, 32 colors + 8 alpha levels)
    fmt 3 = GL_RGB16 color0-transparent (4bpp, 15 colors -> 2 KB per 64x64 frame!)
    """
    im = im.convert("RGBA")
    w, h = im.size
    rgba = list(im.getdata())
    rgb_im = im.convert("RGB")
    if fmt == 0:
        idxs, pal = quantize_palette(rgb_im, 256)
        return bytes(idxs), struct.pack("<256H", *pal)
    if fmt == 1:
        idxs, pal255 = quantize_palette(rgb_im, 255)
        pal = [0] + pal255
        out = bytearray(w * h)
        for i, (r, g, b, a) in enumerate(rgba):
            out[i] = 0 if a < 96 else (idxs[i] + 1)
        return bytes(out), struct.pack("<256H", *pal)
    if fmt == 3:
        idxs, pal15 = quantize_palette(rgb_im, 15)
        pal = [0] + pal15
        out = bytearray((w * h) // 2)
        oi = 0
        for i in range(0, w * h, 2):
            p0 = 0 if rgba[i][3] < 96 else (idxs[i] + 1)
            p1 = 0 if rgba[i + 1][3] < 96 else (idxs[i + 1] + 1)
            out[oi] = (p0 & 0x0F) | ((p1 & 0x0F) << 4)
            oi += 1
        return bytes(out), struct.pack("<16H", *pal)
    idxs, pal32 = quantize_palette(rgb_im, 32)
    out = bytearray(w * h)
    for i, (r, g, b, a) in enumerate(rgba):
        a3 = max(0, min(7, (a * 7 + 127) // 255))
        out[i] = ((a3 & 7) << 5) | (idxs[i] & 31)
    return bytes(out), struct.pack("<32H", *pal32)

# =========================================================================
# NANO BANANA SPRITE SHEET SLICER & CLEAN WHITE-BG REMOVER (4x2 -> 8 FRAMES)
# =========================================================================
def strip_white_bg(im):
    im = im.convert("RGBA")
    w, h = im.size
    px = im.load()
    if min(px[0, 0][3], px[w - 1, 0][3], px[0, h - 1][3], px[w - 1, h - 1][3]) >= 200:
        visited = bytearray(w * h)
        q = deque()
        def is_bg(r, g, b, a):
            return a < 40 or (r >= 224 and g >= 224 and b >= 224 and (max(r, g, b) - min(r, g, b)) <= 28)
        for x in range(w):
            for y in (0, h - 1):
                if is_bg(*px[x, y]):
                    visited[y * w + x] = 1
                    q.append((x, y))
        for y in range(h):
            for x in (0, w - 1):
                if not visited[y * w + x] and is_bg(*px[x, y]):
                    visited[y * w + x] = 1
                    q.append((x, y))
        while q:
            cx, cy = q.popleft()
            px[cx, cy] = (0, 0, 0, 0)
            for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                nx, ny = cx + dx, cy + dy
                if 0 <= nx < w and 0 <= ny < h:
                    idx = ny * w + nx
                    if not visited[idx] and is_bg(*px[nx, ny]):
                        visited[idx] = 1
                        q.append((nx, ny))
        # 1px anti-halo trim around outlines
        to_clear = []
        for y in range(1, h - 1):
            for x in range(1, w - 1):
                r, g, b, a = px[x, y]
                if a > 0 and r > 195 and g > 195 and b > 195 and (max(r, g, b) - min(r, g, b)) <= 26:
                    if any(px[x + dx, y + dy][3] == 0 for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1))):
                        to_clear.append((x, y))
        for cx, cy in to_clear:
            px[cx, cy] = (0, 0, 0, 0)
    bbox = im.getbbox()
    return im.crop(bbox) if bbox else im

def fit_canvas(im, tw, th, align="bottom", scale=0.94, dx=0, dy=0, sx=1.0, sy=1.0, rot=0.0):
    work = im.copy()
    if rot != 0.0:
        work = work.rotate(rot, resample=Image.Resampling.BICUBIC, expand=True)
    bw, bh = work.size
    ratio = min((tw * scale) / max(1, bw), (th * scale) / max(1, bh))
    nw = max(4, int(round(bw * ratio * sx)))
    nh = max(4, int(round(bh * ratio * sy)))
    work = work.resize((nw, nh), Image.Resampling.LANCZOS)
    canvas = Image.new("RGBA", (tw, th), (0, 0, 0, 0))
    px = (tw - nw) // 2 + dx
    py = (th - nh - 1 + dy) if align == "bottom" else ((th - nh) // 2 + dy)
    canvas.alpha_composite(work, (px, py))
    return canvas

def tint_sprite(im, r_mul, g_mul, b_mul, sat=1.0, bright=1.0):
    work = ImageEnhance.Color(im).enhance(sat)
    work = ImageEnhance.Brightness(work).enhance(bright)
    r, g, b, a = work.split()
    r = r.point(lambda v: min(255, int(v * r_mul)))
    g = g.point(lambda v: min(255, int(v * g_mul)))
    b = b.point(lambda v: min(255, int(v * b_mul)))
    return Image.merge("RGBA", (r, g, b, a))

def load_nb_single(filename):
    for ext in ("", ".png", ".webp"):
        path = os.path.join(SPRITES_DIR, filename + ext)
        if os.path.isfile(path):
            im = Image.open(path).convert("RGBA")
            im.thumbnail((256, 256), Image.Resampling.LANCZOS)
            return strip_white_bg(im)
    return None

def slice_sheet_4x2(filename, tw=64, th=64, align="bottom", scale=0.94):
    """Slices a 4x2 Nano Banana sprite sheet into 8 clean fitted NDS frames."""
    for ext in ("", ".png", ".webp"):
        path = os.path.join(SPRITES_DIR, filename + ext)
        if os.path.isfile(path):
            sheet = Image.open(path).convert("RGBA")
            sw, sh = sheet.size
            cw, ch = sw // 4, sh // 2
            frames = []
            for row in range(2):
                for col in range(4):
                    cell = sheet.crop((col * cw, row * ch, (col + 1) * cw, (row + 1) * ch))
                    cell.thumbnail((192, 192), Image.Resampling.LANCZOS)
                    clean = strip_white_bg(cell)
                    frames.append(fit_canvas(clean, tw, th, align=align, scale=scale))
            return frames
    return None

# =========================================================================
# PIXEL-ART SPRITE PAINTERS (16-Bit NeoGeo Metal Slug Inspired Shading!)
# =========================================================================
def add_dark_outline(im, outline_col=(18, 20, 26, 255)):
    w, h = im.size
    px = im.load()
    out = im.copy()
    opx = out.load()
    for y in range(h):
        for x in range(w):
            if px[x, y][3] < 128:
                for dx, dy in ((-1,0),(1,0),(0,-1),(0,1)):
                    nx, ny = x + dx, y + dy
                    if 0 <= nx < w and 0 <= ny < h and px[nx, ny][3] >= 128:
                        opx[x, y] = outline_col
                        break
    return out

def paint_hero(pose, frame):
    """32x32 crisp shaded Marco-style commando sprite."""
    im = Image.new("RGBA", (32, 32), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")

    skin    = (242, 192, 148, 255)
    skin_s  = (205, 148, 106, 255)
    hair    = (186, 124,  48, 255)
    band    = (224,  46,  42, 255)
    vest    = (228, 224, 208, 255)
    vest_s  = (176, 172, 156, 255)
    shirt   = ( 68, 118, 178, 255)
    pants   = ( 86, 108,  72, 255)
    pants_s = ( 56,  72,  46, 255)
    boot    = ( 72,  52,  38, 255)
    gun_l   = (168, 182, 198, 255)
    gun_d   = ( 66,  76,  90, 255)
    pack    = (132,  94,  52, 255)

    crouch = (pose == "crouch")
    jump   = (pose == "jump")
    knife  = (pose == "knife")
    aim_up = (pose == "up")
    bob = 1 if (pose == "run" and (frame & 1)) else 0
    y0 = 7 if crouch else (1 if jump else (2 + bob))

    # Backpack
    d.rectangle([7, y0 + 10, 12, y0 + 19], fill=pack)
    d.rectangle([8, y0 + 11, 11, y0 + 13], fill=(172, 128, 72, 255))

    # Legs & Boots
    if crouch:
        d.rectangle([10, 24, 18, 29], fill=pants_s)
        d.rectangle([16, 23, 22, 28], fill=pants)
        d.rectangle([9,  28, 14, 30], fill=boot)
        d.rectangle([19, 28, 24, 30], fill=boot)
    elif jump:
        d.rectangle([10, 21, 15, 27], fill=pants_s)
        d.rectangle([16, 19, 22, 25], fill=pants)
        d.rectangle([9,  26, 15, 29], fill=boot)
        d.rectangle([18, 24, 24, 27], fill=boot)
    elif pose == "run":
        step = (frame % 4)
        lx = [11, 14, 17, 13][step]
        rx = [17, 14, 11, 16][step]
        d.rectangle([lx, y0 + 19, lx + 4, 28], fill=pants_s)
        d.rectangle([lx - 1, 27, lx + 4, 30], fill=boot)
        d.rectangle([rx, y0 + 19, rx + 4, 28], fill=pants)
        d.rectangle([rx, 27, rx + 5, 30], fill=boot)
    else:
        d.rectangle([11, y0 + 19, 15, 28], fill=pants_s)
        d.rectangle([16, y0 + 19, 20, 28], fill=pants)
        d.rectangle([10, 27, 15, 30], fill=boot)
        d.rectangle([16, 27, 22, 30], fill=boot)

    # Torso (Tactical White/Khaki Vest over Blue Shirt)
    d.rectangle([11, y0 + 10, 20, y0 + 19], fill=vest)
    d.rectangle([11, y0 + 15, 20, y0 + 19], fill=vest_s)
    d.rectangle([12, y0 + 11, 14, y0 + 17], fill=shirt)
    d.line([(11, y0 + 18), (20, y0 + 18)], fill=(78, 60, 42, 255)) # belt
    d.point((16, y0 + 18), fill=(242, 208, 86, 255)) # buckle

    # Head + Red Bandana + Flowing Tails
    d.rectangle([12, y0 + 3, 20, y0 + 10], fill=skin)
    d.rectangle([12, y0 + 8, 20, y0 + 10], fill=skin_s)
    d.rectangle([11, y0 + 1, 20, y0 + 4], fill=hair)
    d.rectangle([11, y0 + 3, 21, y0 + 5], fill=band)
    tail_y = y0 + 4 + (frame & 1)
    d.line([(10, y0 + 4), (6, tail_y)], fill=band, width=2)
    d.point((18, y0 + 6), fill=(24, 28, 36, 255)) # eye
    d.point((19, y0 + 6), fill=(24, 28, 36, 255))

    # Weapon / Knife Arm
    if knife:
        d.rectangle([18, y0 + 11, 24, y0 + 14], fill=skin)
        # Gleaming crescent combat knife slash!
        d.polygon([(22, y0 + 6), (30, y0 + 11), (28, y0 + 19), (23, y0 + 15)], fill=(235, 248, 255, 255))
        d.line([(23, y0 + 8), (29, y0 + 12), (27, y0 + 18)], fill=(120, 215, 255, 255), width=2)
    elif aim_up:
        d.rectangle([17, y0 + 7, 20, y0 + 14], fill=skin)
        d.rectangle([17, y0 - 2, 20, y0 + 9], fill=gun_d)
        d.rectangle([18, y0 - 2, 19, y0 + 8], fill=gun_l)
    else:
        d.rectangle([16, y0 + 12, 22, y0 + 15], fill=skin)
        d.rectangle([19, y0 + 11, 29, y0 + 14], fill=gun_d)
        d.rectangle([20, y0 + 11, 29, y0 + 12], fill=gun_l)
        d.rectangle([21, y0 + 14, 23, y0 + 16], fill=gun_d)

    return add_dark_outline(im)

def paint_enemy(kind, frame):
    """32x32 Rebel Soldier: rifle, bazooka, shield, or hit/fall."""
    im = Image.new("RGBA", (32, 32), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")

    skin = (234, 186, 146, 255)
    if kind == "bazooka":
        uni, uni_s, helm = (128, 92, 62, 255), (86, 58, 38, 255), (96, 68, 44, 255)
    elif kind == "shield":
        uni, uni_s, helm = (76, 84, 108, 255), (48, 54, 72, 255), (62, 70, 92, 255)
    else:
        uni, uni_s, helm = (98, 118, 72, 255), (64, 78, 46, 255), (76, 94, 56, 255)
    boot = (44, 38, 34, 255)
    bob = frame & 1

    # Legs (facing left by default so enemies walk toward hero!)
    step = frame & 3
    lx = [10, 13, 16, 12][step]
    rx = [17, 14, 11, 16][step]
    d.rectangle([lx, 21 + bob, lx + 4, 28], fill=uni)
    d.rectangle([lx - 1, 27, lx + 4, 30], fill=boot)
    d.rectangle([rx, 21 + bob, rx + 4, 28], fill=uni_s)
    d.rectangle([rx, 27, rx + 4, 30], fill=boot)

    # Torso
    d.rectangle([11, 12 + bob, 20, 21 + bob], fill=uni)
    d.rectangle([15, 13 + bob, 20, 21 + bob], fill=uni_s)
    d.line([(11, 19 + bob), (20, 19 + bob)], fill=(54, 42, 32, 255))

    # Head + Classic Steel Rebel Helmet + Visor
    d.rectangle([11, 6 + bob, 19, 12 + bob], fill=skin)
    d.rectangle([10, 3 + bob, 21, 7 + bob], fill=helm)
    d.rectangle([11, 3 + bob, 19, 4 + bob], fill=(146, 164, 112, 255))
    d.point((12, 8 + bob), fill=(24, 24, 28, 255))
    # Red rebel armband
    d.rectangle([15, 13 + bob, 18, 15 + bob], fill=(214, 48, 46, 255))

    if kind == "bazooka":
        # Shoulder-mounted RPG launcher
        d.rectangle([4, 9 + bob, 24, 13 + bob], fill=(82, 92, 72, 255))
        d.rectangle([4, 8 + bob, 7, 14 + bob], fill=(195, 76, 48, 255)) # warhead tip
        d.rectangle([22, 8 + bob, 25, 14 + bob], fill=(56, 62, 54, 255))
    elif kind == "shield":
        # Heavy Riot Shield on left side
        d.rectangle([4, 8 + bob, 10, 27 + bob], fill=(116, 130, 148, 255))
        d.rectangle([5, 9 + bob, 7, 26 + bob], fill=(176, 192, 210, 255))
        d.rectangle([5, 12 + bob, 9, 14 + bob], fill=(42, 56, 72, 255)) # viewport slit
        d.rectangle([6, 18 + bob, 9, 21 + bob], fill=(210, 56, 52, 255)) # emblem
    else:
        # Assault Rifle pointing left
        d.rectangle([3, 14 + bob, 15, 16 + bob], fill=(64, 72, 82, 255))
        d.rectangle([4, 14 + bob, 12, 15 + bob], fill=(146, 160, 174, 255))
        d.rectangle([11, 15 + bob, 15, 17 + bob], fill=(122, 82, 46, 255))

    return add_dark_outline(im)

def paint_pow(state):
    """32x32 Classic bearded Metal Slug POW (tied / freed saluting)."""
    im = Image.new("RGBA", (32, 32), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    skin  = (240, 192, 148, 255)
    hair  = (232, 224, 186, 255)
    pants = (214, 186, 122, 255)
    rope  = (184, 132,  66, 255)
    if state == 0:
        # Sitting tied up
        d.rectangle([9, 20, 23, 29], fill=pants)
        d.rectangle([11, 13, 21, 21], fill=skin)
        d.rectangle([10, 6, 22, 15], fill=hair) # messy beard & hair
        d.rectangle([13, 8, 19, 12], fill=skin)
        d.line([(10, 18), (22, 18)], fill=rope, width=2)
        d.line([(10, 23), (22, 23)], fill=rope, width=2)
    else:
        # Freed & saluting!
        d.rectangle([12, 20, 16, 29], fill=pants)
        d.rectangle([17, 20, 21, 29], fill=pants)
        d.rectangle([11, 12, 21, 20], fill=skin)
        d.rectangle([11, 4, 21, 13], fill=hair)
        d.rectangle([13, 6, 19, 10], fill=skin)
        d.rectangle([20, 7, 24, 14], fill=skin) # salute arm
    return add_dark_outline(im)

def paint_metal_slug_tank(frame):
    """64x64 iconic SV-001 Metal Slug Tank (rounded hull, twin treads, cannon, vulcan)!"""
    im = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")

    hull_l = (182, 198, 212, 255)
    hull_m = (128, 146, 164, 255)
    hull_d = ( 76,  90, 106, 255)
    tread  = ( 54,  58,  64, 255)
    wheel  = ( 96, 104, 114, 255)
    gold   = (244, 198,  72, 255)
    red    = (224,  58,  52, 255)

    bob = frame & 1
    # Heavy Caterpillar Treads
    d.rounded_rectangle([6, 44, 56, 60], radius=7, fill=tread, outline=(28, 32, 38, 255), width=2)
    off = (frame & 1) * 3
    for wx in range(12, 52, 10):
        d.ellipse([wx - 4, 48, wx + 4, 56], fill=wheel, outline=(36, 40, 46, 255))
        d.point((wx + (off - 1), 52), fill=(210, 220, 232, 255))

    # Armored Lower Chassis & Mudguards
    d.polygon([(8, 44), (16, 33 + bob), (48, 33 + bob), (57, 44)], fill=hull_m)
    d.line([(16, 34 + bob), (48, 34 + bob)], fill=hull_l, width=2)
    d.rectangle([12, 39 + bob, 50, 44], fill=hull_d)

    # Iconic Rounded SV-001 Dome Turret
    d.ellipse([14, 15 + bob, 48, 42 + bob], fill=hull_m)
    d.pieslice([15, 16 + bob, 47, 41 + bob], 190, 350, fill=hull_l)
    d.rectangle([25, 11 + bob, 37, 17 + bob], fill=hull_d) # Commander hatch
    d.rectangle([26, 12 + bob, 36, 14 + bob], fill=hull_l)

    # Emblem Star & Glowing Headlight
    d.ellipse([27, 25 + bob, 35, 33 + bob], fill=red)
    d.rectangle([29, 27 + bob, 33, 31 + bob], fill=gold)
    d.ellipse([47, 34 + bob, 53, 40 + bob], fill=(255, 244, 160, 255))

    # Heavy 120mm Cannon Barrel + Twin Vulcan Pod
    d.rectangle([42, 21 + bob, 62, 28 + bob], fill=hull_d)
    d.rectangle([42, 22 + bob, 61, 24 + bob], fill=hull_l)
    d.rectangle([58, 20 + bob, 63, 29 + bob], fill=hull_m) # muzzle brake
    d.rectangle([38, 31 + bob, 52, 35 + bob], fill=(64, 72, 86, 255)) # vulcan

    return add_dark_outline(im)

def paint_rebel_vehicle(frame):
    """64x32 Rebel Armored Halftrack / Mini-Tank facing left!"""
    im = Image.new("RGBA", (64, 32), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    body = (118, 108, 76, 255)
    hi   = (164, 152, 112, 255)
    sh   = ( 72,  66, 46, 255)
    bob = frame & 1

    # Treads & Wheels
    d.rounded_rectangle([8, 22, 56, 30], radius=4, fill=(46, 50, 56, 255))
    for wx in (14, 24, 36, 48):
        d.ellipse([wx - 3, 23, wx + 3, 29], fill=(108, 114, 122, 255))
    # Armored Body
    d.polygon([(8, 22), (14, 13 + bob), (54, 13 + bob), (58, 22)], fill=body)
    d.line([(14, 14 + bob), (54, 14 + bob)], fill=hi, width=2)
    d.rectangle([12, 18 + bob, 54, 22], fill=sh)
    # Turret & Barrel pointing left
    d.rectangle([22, 6 + bob, 44, 14 + bob], fill=body)
    d.rectangle([23, 7 + bob, 43, 9 + bob], fill=hi)
    d.rectangle([2, 8 + bob, 23, 12 + bob], fill=(68, 74, 80, 255))
    d.rectangle([2, 8 + bob, 6, 12 + bob], fill=(196, 62, 54, 255))
    d.rectangle([34, 15 + bob, 42, 18 + bob], fill=(214, 52, 48, 255))
    return add_dark_outline(im)

def paint_destructible_structure(kind, dmg_stage):
    """64x64 4-stage destructible Watchtower / Bunker / Crate (dmg_stage: 0=intact .. 3=rubble)."""
    im = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    rng = random.Random(kind * 97 + dmg_stage * 31)

    if kind == 0:  # Wooden & Steel Watchtower
        wood, wood_d = (146, 98, 54, 255), (94, 60, 32, 255)
        roof, steel  = (88, 114, 78, 255), (122, 132, 144, 255)
        if dmg_stage < 3:
            h_top = 4 + dmg_stage * 5
            # Support stilts
            d.rectangle([14, 34, 20, 62], fill=wood_d)
            d.rectangle([44, 34, 50, 62], fill=wood_d)
            d.line([(16, 58), (46, 36)], fill=wood, width=3)
            d.line([(46, 58), (16, 36)], fill=wood, width=3)
            # Platform & Cabin
            d.rectangle([10, 30, 54, 36], fill=steel)
            d.rectangle([12, h_top + 8, 52, 31], fill=wood)
            d.rectangle([18, h_top + 12, 46, max(h_top + 16, 26)], fill=(32, 38, 46, 255)) # gun slit
            if dmg_stage == 0:
                d.polygon([(6, h_top + 9), (32, h_top), (58, h_top + 9)], fill=roof)
            elif dmg_stage == 1:
                d.polygon([(8, h_top + 9), (28, h_top + 2), (50, h_top + 10)], fill=roof)
            # Cracks & blast holes
            for _ in range(dmg_stage * 5):
                cx, cy = rng.randint(14, 48), rng.randint(h_top + 10, 54)
                d.ellipse([cx - 3, cy - 3, cx + 3, cy + 3], fill=(24, 20, 18, 255))
            if dmg_stage == 2:
                # Glowing fire inside damaged tower
                d.ellipse([24, 20, 40, 32], fill=(255, 134, 38, 255))
                d.ellipse([28, 22, 36, 30], fill=(255, 232, 108, 255))
        else:
            # Stage 3: Charred Rubble Pile
            d.polygon([(8, 62), (18, 48), (32, 44), (48, 50), (58, 62)], fill=(74, 54, 38, 255))
            d.polygon([(14, 62), (26, 51), (42, 53), (52, 62)], fill=(96, 86, 76, 255))
            d.rectangle([20, 53, 38, 56], fill=wood)
    else:  # Armored Concrete Sandbag Bunker
        conc, conc_d = (144, 148, 142, 255), (92, 96, 92, 255)
        bag, bag_d   = (194, 168, 114, 255), (138, 116, 72, 255)
        if dmg_stage < 3:
            top_y = 20 + dmg_stage * 7
            d.rounded_rectangle([6, top_y, 58, 62], radius=6, fill=conc)
            d.rectangle([8, top_y + 12, 56, 62], fill=conc_d)
            d.rectangle([14, top_y + 8, 50, top_y + 16], fill=(22, 26, 32, 255)) # firing embrasure
            # Sandbags along base
            for bx in range(6, 54, 10):
                d.ellipse([bx, 52, bx + 11, 61], fill=bag, outline=bag_d)
            for _ in range(dmg_stage * 6):
                cx, cy = rng.randint(10, 52), rng.randint(top_y + 4, 56)
                d.line([(cx - 4, cy - 2), (cx + 4, cy + 3)], fill=(34, 34, 38, 255), width=2)
            if dmg_stage == 2:
                d.ellipse([22, top_y + 6, 40, top_y + 18], fill=(255, 116, 34, 255))
        else:
            d.polygon([(6, 62), (16, 46), (34, 48), (50, 44), (58, 62)], fill=conc_d)
            for bx in (10, 26, 40):
                d.ellipse([bx, 53, bx + 12, 61], fill=bag_d)

    return add_dark_outline(im)

def paint_boss_part(mission, part, damaged):
    """64x64 Multi-Part Boss components: 0=Core Hull, 1=Upper/Left Turret, 2=Lower/Right Pod."""
    im = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    palettes = [
        ((102, 124, 96), (146, 174, 134), (62, 78, 58), (242, 74, 52)),   # M1: Iron Crab Olive
        ((164, 136, 92), (214, 184, 130), (108, 86, 54), (255, 168, 48)), # M2: Dune Juggernaut Sand
        ((92, 106, 134), (142, 162, 198), (52, 62, 82), (82, 224, 255)),  # M3: Sky Valkyrie Steel
    ]
    mid, hi, dark, glow = palettes[mission % 3]
    if damaged:
        mid  = (mid[0]//2, mid[1]//2, mid[2]//2)
        hi   = (hi[0]//2,  hi[1]//2,  hi[2]//2)
        glow = (255, 92, 36)

    if part == 0:  # Massive Boss Main Chassis + Weak-Point Core
        d.polygon([(12, 8), (58, 6), (62, 56), (8, 58), (4, 32)], fill=mid + (255,))
        d.polygon([(14, 10), (56, 8), (56, 18), (10, 20)], fill=hi + (255,))
        d.rectangle([10, 46, 60, 58], fill=dark + (255,))
        # Rivet plates
        for ry in (14, 26, 40):
            for rx in (18, 32, 46, 54):
                d.rectangle([rx, ry, rx + 2, ry + 2], fill=dark + (255,))
        # Glowing Reactor / Cockpit Core
        d.ellipse([14, 22, 38, 44], fill=dark + (255,), outline=hi + (255,), width=2)
        d.ellipse([18, 26, 34, 40], fill=glow + (255,))
        d.ellipse([22, 29, 29, 35], fill=(255, 250, 225, 255))
    elif part == 1:  # Heavy Twin Cannon / Mortar Turret
        d.rounded_rectangle([18, 14, 58, 50], radius=8, fill=mid + (255,))
        d.rectangle([20, 16, 56, 24], fill=hi + (255,))
        d.rectangle([2, 20, 26, 29], fill=dark + (255,))
        d.rectangle([2, 35, 26, 44], fill=dark + (255,))
        d.rectangle([2, 21, 24, 24], fill=hi + (255,))
        d.rectangle([2, 36, 24, 39], fill=hi + (255,))
        d.ellipse([34, 26, 48, 40], fill=glow + (255,))
    else:  # Armored Missile / Gatling Pod
        d.rounded_rectangle([14, 16, 56, 48], radius=6, fill=dark + (255,))
        d.rectangle([16, 18, 54, 26], fill=mid + (255,))
        for py in (22, 30, 38):
            d.ellipse([18, py, 28, py + 7], fill=(28, 30, 36, 255))
            if not damaged:
                d.ellipse([20, py + 1, 25, py + 5], fill=glow + (255,))
        d.rectangle([34, 24, 50, 40], fill=hi + (255,))
    return add_dark_outline(im)

def paint_pickup(letter, bg_col, rim_col):
    """16x16 iconic Metal Slug Weapon / Ammo / Medkit Box!"""
    im = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.rectangle([1, 1, 14, 14], fill=bg_col, outline=rim_col, width=2)
    d.line([(2, 2), (13, 2)], fill=(255, 255, 240, 255))
    # Crisp 5x7 pixel letters
    FONT = {
        "H": ["10001","10001","10001","11111","10001","10001","10001"],
        "S": ["01111","10000","10000","01110","00001","00001","11110"],
        "R": ["11110","10001","10001","11110","10100","10010","10001"],
        "F": ["11111","10000","10000","11110","10000","10000","10000"],
        "+": ["00100","00100","11111","00100","00100","00000","00000"],
        "G": ["01110","10001","10000","10111","10001","10001","01110"],
    }
    pat = FONT[letter]
    for ry, row in enumerate(pat):
        for rx, ch in enumerate(row):
            if ch == "1":
                d.point((5 + rx + 1, 4 + ry + 1), fill=(20, 20, 24, 255))
                d.point((5 + rx,     4 + ry),     fill=(255, 252, 232, 255))
    return add_dark_outline(im)

def paint_explosion(f_idx):
    """32x32 6-frame arcade fireball & billowing smoke explosion (A3I5 smooth alpha!)."""
    im = Image.new("RGBA", (32, 32), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    t = f_idx / 5.0
    cx, cy = 16, 16
    r = int(5 + math.sin(min(1.0, t * 1.15) * math.pi * 0.72) * 11)
    if f_idx <= 3:
        d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=(224, 62, 24, 235))
        r2 = max(2, int(r * 0.76))
        d.ellipse([cx - r2, cy - r2, cx + r2, cy + r2], fill=(255, 168, 38, 250))
        r3 = max(1, int(r * 0.45))
        d.ellipse([cx - r3, cy - r3, cx + r3, cy + r3], fill=(255, 250, 204, 255))
    else:
        alpha = 185 if f_idx == 4 else 115
        for ox, oy, sr in ((-4,-3,8),(5,-2,7),(0,4,8),(-3,3,6)):
            d.ellipse([cx + ox - sr, cy + oy - sr, cx + ox + sr, cy + oy + sr], fill=(92, 86, 82, alpha))
        if f_idx == 4:
            d.ellipse([11, 11, 21, 21], fill=(235, 112, 34, 165))
    return im

def paint_projectiles():
    res = {}
    # Bullet (16x8)
    im = Image.new("RGBA", (16, 8), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.rounded_rectangle([1, 2, 14, 6], radius=2, fill=(255, 224, 72, 255))
    d.rectangle([8, 3, 14, 5], fill=(255, 255, 235, 255))
    res["proj_bullet"] = (im, 2)

    # Enemy Red Orb Shot (16x16)
    im = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.ellipse([3, 3, 13, 13], fill=(238, 42, 54, 245))
    d.ellipse([5, 5, 11, 11], fill=(255, 206, 112, 255))
    d.ellipse([6, 6, 9, 9],   fill=(255, 255, 245, 255))
    res["proj_enemy"] = (im, 2)

    # Heavy Rocket (16x16)
    im = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.polygon([(1, 8), (5, 5), (5, 11)], fill=(255, 158, 42, 230))
    d.rectangle([5, 5, 13, 11], fill=(168, 178, 190, 255))
    d.polygon([(12, 5), (15, 8), (12, 11)], fill=(226, 48, 42, 255))
    res["proj_rocket"] = (add_dark_outline(im), 1)

    # Flame Ball (16x16)
    im = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.ellipse([1, 2, 15, 14], fill=(242, 74, 24, 220))
    d.ellipse([4, 4, 13, 12], fill=(255, 184, 42, 245))
    d.ellipse([7, 6, 11, 10], fill=(255, 252, 198, 255))
    res["proj_flame"] = (im, 2)

    # Grenade (16x16)
    im = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.ellipse([4, 5, 12, 14], fill=(74, 106, 62, 255))
    d.rectangle([6, 3, 10, 6], fill=(156, 166, 174, 255))
    d.point((7, 8), fill=(138, 184, 108, 255))
    res["proj_grenade"] = (add_dark_outline(im), 1)

    # Shotgun Blast Cone (32x16)
    im = Image.new("RGBA", (32, 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    d.polygon([(1, 7), (30, 1), (31, 14), (1, 9)], fill=(255, 152, 36, 215))
    d.polygon([(2, 7), (24, 4), (25, 12), (2, 9)], fill=(255, 242, 165, 250))
    res["proj_shotgun"] = (im, 2)

    return res

def paint_bg_layer(mission, layer):
    """128x128 seamless parallax sky/midground and 64x32 ground tile per mission."""
    if layer == "sky":
        im = Image.new("RGB", (128, 128))
        px = im.load()
        for y in range(128):
            t = y / 127.0
            if mission == 0:   # Dawn Jungle sky
                r = int(28 + t * 88);  g = int(58 + t * 116); b = int(112 + t * 76)
            elif mission == 1: # Blazing Crimson Desert sky
                r = int(112 + t * 134); g = int(42 + t * 118); b = int(48 + t * 44)
            else:              # Midnight Steel Citadel storm sky
                r = int(12 + t * 26);  g = int(18 + t * 40);  b = int(38 + t * 62)
            for x in range(128):
                px[x, y] = (r, g, b)
        d = ImageDraw.Draw(im)
        # Distant mountains / silhouettes (seamless at x=0 and x=128!)
        mcol = [(24, 56, 52), (118, 64, 42), (24, 34, 52)][mission]
        pts = [(0, 128)]
        for x in range(0, 129, 8):
            h = 84 - int(18 * math.sin(x * math.pi * 2 / 128.0) + 10 * math.cos(x * math.pi * 4 / 128.0))
            pts.append((x, h))
        pts.append((128, 128))
        d.polygon(pts, fill=mcol)
        # Sun / Moon / Spotlights
        if mission == 0:
            d.ellipse([86, 18, 108, 40], fill=(255, 232, 152))
        elif mission == 1:
            d.ellipse([48, 22, 76, 50], fill=(255, 210, 110))
        else:
            d.polygon([(20, 128), (44, 0), (62, 0), (34, 128)], fill=(36, 54, 82))
            d.polygon([(92, 128), (74, 0), (88, 0), (104, 128)], fill=(36, 54, 82))
        return im.convert("RGBA"), 0

    if layer == "mid":
        im = Image.new("RGBA", (128, 64), (0, 0, 0, 0))
        d = ImageDraw.Draw(im, "RGBA")
        if mission == 0:   # Jungle canopy & palms
            for cx in range(0, 128, 16):
                d.ellipse([cx - 10, 26, cx + 18, 64], fill=(32, 82, 46, 255))
                d.ellipse([cx - 6,  32, cx + 14, 62], fill=(48, 114, 60, 255))
            for tx in (22, 74, 114):
                d.rectangle([tx, 14, tx + 4, 64], fill=(92, 62, 38, 255))
                d.ellipse([tx - 10, 4, tx + 14, 22], fill=(42, 124, 58, 255))
        elif mission == 1: # Desert canyon cliffs & ancient ruined arches
            d.polygon([(0, 64), (0, 32), (24, 24), (48, 36), (76, 18), (102, 32), (128, 32), (128, 64)], fill=(154, 96, 54, 255))
            d.rectangle([28, 22, 36, 64], fill=(182, 124, 74, 255))
            d.rectangle([90, 26, 100, 64], fill=(182, 124, 74, 255))
        else:              # Steel Fortress girders, pipes & red warning lights
            d.rectangle([0, 28, 128, 64], fill=(42, 52, 68, 255))
            for gx in range(0, 128, 32):
                d.rectangle([gx + 4, 8, gx + 14, 64], fill=(64, 78, 98, 255))
                d.line([(gx + 14, 14), (gx + 36, 48)], fill=(52, 64, 84, 255), width=2)
                d.ellipse([gx + 6, 10, gx + 12, 16], fill=(235, 56, 56, 255))
        return im, 1

    # Ground tile (64x32 opaque)
    im = Image.new("RGB", (64, 32))
    d = ImageDraw.Draw(im)
    if mission == 0:   # Mossy jungle road & earth
        d.rectangle([0, 0, 63, 6],   fill=(72, 134, 62))
        d.rectangle([0, 5, 63, 10],  fill=(118, 96, 64))
        d.rectangle([0, 10, 63, 31], fill=(82, 60, 42))
        for rx in range(2, 62, 12):
            d.rectangle([rx, 14, rx + 6, 20], fill=(104, 78, 54))
            d.rectangle([rx + 4, 2, rx + 8, 5], fill=(96, 166, 78))
    elif mission == 1: # Desert sandstone highway
        d.rectangle([0, 0, 63, 6],   fill=(228, 186, 118))
        d.rectangle([0, 6, 63, 31],  fill=(178, 128, 72))
        for rx in range(0, 64, 16):
            d.rectangle([rx + 2, 12, rx + 12, 18], fill=(146, 98, 54))
            d.rectangle([rx + 6, 22, rx + 14, 27], fill=(198, 148, 86))
    else:              # Steel Fortress Decking with hazard stripes!
        d.rectangle([0, 0, 63, 6],   fill=(136, 152, 170))
        d.rectangle([0, 6, 63, 31],  fill=(68, 78, 94))
        for rx in range(0, 64, 16):
            d.polygon([(rx, 6), (rx + 8, 6), (rx + 4, 12), (rx - 4, 12)], fill=(232, 186, 44))
            d.rectangle([rx + 2, 16, rx + 13, 28], outline=(98, 112, 130))
    return im.convert("RGBA"), 0

def paint_game_logo_banner():
    """256x64 Arcade Title Logo for Main Menu (packed in ms_gfx.pak as 2x 128x64!)."""
    S = 2
    W, H = 256 * S, 64 * S
    im = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")

    # Camo-Steel Plate Backing
    d.rounded_rectangle([12, 8, W - 12, H - 8], radius=14, fill=(14, 24, 38, 235), outline=(244, 194, 62, 255), width=4)
    d.rounded_rectangle([20, 14, W - 20, H - 14], radius=10, outline=(220, 56, 46, 220), width=2)

    try:
        f_big = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 54)
        f_sub = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 21)
    except Exception:
        f_big = ImageFont.load_default(size=48)
        f_sub = ImageFont.load_default(size=18)

    t1 = "METAL SLUG DS"
    bb = d.textbbox((0, 0), t1, font=f_big)
    tx = (W - (bb[2] - bb[0])) // 2 - bb[0]
    ty = 16 - bb[1]
    for ox in (-3, 0, 3):
        for oy in (-3, 0, 3):
            if ox or oy:
                d.text((tx + ox, ty + oy), t1, font=f_big, fill=(16, 12, 10, 255))
    d.text((tx, ty + 4), t1, font=f_big, fill=(186, 42, 34, 255))
    d.text((tx, ty),     t1, font=f_big, fill=(255, 222, 82, 255))

    t2 = "OPERATION IRON STORM"
    bb2 = d.textbbox((0, 0), t2, font=f_sub)
    tx2 = (W - (bb2[2] - bb2[0])) // 2 - bb2[0]
    ty2 = 82 - bb2[1]
    d.text((tx2 + 2, ty2 + 2), t2, font=f_sub, fill=(8, 12, 18, 255))
    d.text((tx2, ty2), t2, font=f_sub, fill=(120, 232, 255, 255))

    im256 = im.resize((256, 64), Image.Resampling.LANCZOS)
    return im256.crop((0, 0, 128, 64)), im256.crop((128, 0, 256, 64))

# =========================================================================
# RETRO ARCADE AUDIO SYNTHESIZER (SFX + LOOPING MILITARY ROCK BGM!)
# =========================================================================
SR = 11025

def synth_sfx():
    rng = random.Random(42)
    def noise(): return rng.uniform(-1.0, 1.0)
    def pack8(arr):
        if not arr: return b"\x00" * 64
        pk = max(0.001, max(abs(x) for x in arr))
        sc = min(1.5, 0.92 / pk)
        out = [max(-127, min(127, int(round(x * sc * 124.0)))) & 0xFF for x in arr]
        while len(out) % 4 != 0: out.append(0)
        return bytes(out)

    clips = {}

    # 1. Pistol shot
    a = []
    for i in range(int(SR * 0.14)):
        t = i / SR
        v = (math.sin(2*math.pi*(420 - 280*t/0.14)*t)*0.55 + noise()*0.55) * math.exp(-t*28)
        a.append(v)
    clips["sfx_pistol"] = pack8(a)

    # 2. Heavy Machine Gun (punchy metallic bark)
    a = []
    for i in range(int(SR * 0.11)):
        t = i / SR
        sq = 1.0 if math.sin(2*math.pi*(260 - 150*t/0.11)*t) >= 0 else -1.0
        v = (sq * 0.45 + noise() * 0.65) * math.exp(-t * 32)
        a.append(v)
    clips["sfx_hmg"] = pack8(a)

    # 3. Shotgun Blast
    a = []
    lp = 0.0
    for i in range(int(SR * 0.34)):
        t = i / SR
        lp = lp * 0.65 + noise() * 0.35
        v = (math.sin(2*math.pi*(140 - 90*t)*t)*0.65 + lp * 0.95) * math.exp(-t * 9.5)
        a.append(v)
    clips["sfx_shotgun"] = pack8(a)

    # 4. Rocket / Tank Cannon launch
    a = []
    lp = 0.0
    for i in range(int(SR * 0.36)):
        t = i / SR
        lp = lp * 0.78 + noise() * 0.22
        v = (math.sin(2*math.pi*(180 - 110*t)*t)*0.70 + lp * 0.75) * math.exp(-t * 7.5)
        a.append(v)
    clips["sfx_rocket"] = pack8(a)

    # 5. Flame Shot roar
    a = []
    lp = 0.0
    for i in range(int(SR * 0.24)):
        t = i / SR
        lp = lp * 0.85 + noise() * 0.15
        v = lp * (1.0 - math.exp(-t * 40)) * math.exp(-t * 8.0)
        a.append(v)
    clips["sfx_flame"] = pack8(a)

    # 6. Knife Slash
    a = []
    for i in range(int(SR * 0.12)):
        t = i / SR
        v = (math.sin(2*math.pi*(900 + 1400*t)*t)*0.3 + noise()*0.7) * math.exp(-t * 24)
        a.append(v)
    clips["sfx_knife"] = pack8(a)

    # 7. Big Arcade Explosion
    a = []
    lp = 0.0
    for i in range(int(SR * 0.62)):
        t = i / SR
        lp = lp * 0.76 + noise() * 0.24
        sub = math.sin(2*math.pi*(85 - 45*t)*t) * 0.6
        v = (sub + lp * 1.1) * math.exp(-t * 4.8)
        a.append(v)
    clips["sfx_explosion"] = pack8(a)

    # 8. Enemy Hit / Hurt
    a = []
    for i in range(int(SR * 0.16)):
        t = i / SR
        f = 340 - 180 * (t / 0.16)
        v = ((1.0 if math.sin(2*math.pi*f*t) >= 0 else -1.0) * 0.5 + noise() * 0.35) * math.exp(-t * 16)
        a.append(v)
    clips["sfx_hit"] = pack8(a)

    # 9. POW Rescue / Weapon Pickup Fanfare
    notes = [(523.25, 0.07), (659.25, 0.07), (783.99, 0.08), (1046.5, 0.18)]
    a = []
    for freq, dur in notes:
        for i in range(int(SR * dur)):
            t = i / SR
            sq = 1.0 if math.sin(2*math.pi*freq*t) >= 0 else -1.0
            a.append(sq * 0.6 * math.exp(-t * 5.0))
    clips["sfx_pickup"] = pack8(a)

    # 10. Jump / UI Click
    a = []
    for i in range(int(SR * 0.11)):
        t = i / SR
        f = 240 + 480 * (t / 0.11)
        a.append(math.sin(2*math.pi*f*t) * 0.65 * math.exp(-t * 14))
    clips["sfx_jump"] = pack8(a)

    # 11. Mission Complete Jingle
    win_notes = [(392.0,0.10),(523.25,0.10),(659.25,0.10),(783.99,0.16),(659.25,0.10),(1046.5,0.34)]
    a = []
    for freq, dur in win_notes:
        for i in range(int(SR * dur)):
            t = i / SR
            sq = 1.0 if math.sin(2*math.pi*freq*t) >= 0 else -1.0
            a.append((sq * 0.45 + math.sin(2*math.pi*freq*0.5*t)*0.35) * math.exp(-t * 3.2))
    clips["sfx_victory"] = pack8(a)

    # 12. Looping Energetic Metal-Slug Style Military March BGM (8 seconds seamless loop!)
    def make_bgm(bpm, lead_seq, bass_seq):
        step_s = 60.0 / bpm / 2.0  # eighth notes
        n_steps = len(lead_seq)
        total_samples = int(round(n_steps * step_s * SR))
        out = [0.0] * total_samples
        def midi_hz(m): return 440.0 * (2.0 ** ((m - 69) / 12.0))
        for si in range(n_steps):
            s0 = int(si * step_s * SR)
            s1 = min(total_samples, int((si + 1) * step_s * SR))
            lm = lead_seq[si]
            bm = bass_seq[si % len(bass_seq)]
            lf = midi_hz(lm) if lm > 0 else 0.0
            bf = midi_hz(bm) if bm > 0 else 0.0
            is_kick  = (si % 4 == 0)
            is_snare = (si % 4 == 2)
            for idx in range(s0, s1):
                lt = (idx - s0) / SR
                v = 0.0
                if lf > 0:
                    duty = 0.25
                    ph = (lf * lt) % 1.0
                    v += (1.0 if ph < duty else -1.0) * 0.28 * math.exp(-lt * 4.5)
                if bf > 0:
                    ph = (bf * lt) % 1.0
                    tri = 4.0 * abs(ph - 0.5) - 1.0
                    v += tri * 0.34 * math.exp(-lt * 3.0)
                if is_kick and lt < 0.07:
                    v += math.sin(2*math.pi*(120 - 80*lt/0.07)*lt) * 0.42 * math.exp(-lt * 35)
                if is_snare and lt < 0.06:
                    v += noise() * 0.28 * math.exp(-lt * 42)
                out[idx] = v
        return pack8(out)

    # Driving D-minor military action melody (32 eighth-note steps)
    lead_stage = [
        62, 62, 65, 69, 67, 65, 62,  0,  69, 69, 72, 74, 72, 69, 67,  0,
        65, 65, 67, 69, 70, 69, 67, 65,  64, 62, 61, 64, 62,  0, 62,  0
    ]
    bass_stage = [
        38, 38, 45, 38, 38, 38, 45, 43,  41, 41, 48, 41, 43, 43, 45, 40
    ]
    clips["bgm_mission"] = make_bgm(142.0, lead_stage, bass_stage)

    # Intense Boss Theme (E-minor heavy riff)
    lead_boss = [
        64, 64, 67, 70, 69, 67, 64, 62,  64, 64, 71, 72, 71, 67, 64,  0,
        76, 74, 72, 71, 70, 67, 64, 62,  64, 67, 69, 70, 71,  0, 64,  0
    ]
    bass_boss = [
        40, 40, 40, 43, 40, 40, 46, 45,  40, 40, 47, 48, 43, 43, 42, 39
    ]
    clips["bgm_boss"] = make_bgm(158.0, lead_boss, bass_boss)

    return clips

# =========================================================================
# 32x32 4bpp NINTENDO DS ROM ICON (STRICTLY <= 14 COLORS FOR NDSTOOL v2.0.2!)
# =========================================================================
def build_ds_icon():
    """
    Generates a crisp 32x32 4bpp BMP icon rendered from the REAL Nano Banana SV-001 Tank
    with strictly <= 14 unique colors (index 0 = magenta corner key, indices 1..13 = art).
    Even if BlocksDS ndstool v2.0.2 shifts the palette to reserve index 0 for transparency,
    14 + 1 = 15 <= 16 colors, so it NEVER fails with 'too many colors (frame 0)'.
    """
    canvas = Image.new("RGBA", (32, 32), (24, 38, 58, 255))
    d = ImageDraw.Draw(canvas, "RGBA")
    # Sky & explosion glow gradient
    d.rectangle([0, 0, 31, 13], fill=(32, 54, 86, 255))
    d.rectangle([0, 14, 31, 22], fill=(64, 96, 128, 255))
    d.rectangle([0, 23, 31, 31], fill=(74, 94, 52, 255))
    d.ellipse([4, 4, 24, 22], fill=(232, 88, 32, 255))
    d.ellipse([8, 7, 20, 18], fill=(255, 208, 64, 255))

    # Composite real Nano Banana SV-001 Tank if available!
    tk = slice_sheet_4x2("sheet_tank", 28, 28, "bottom", 0.96)
    if tk:
        canvas.alpha_composite(tk[0], (2, 2))
    else:
        t_fb = paint_metal_slug_tank(0).resize((26, 26), Image.Resampling.LANCZOS)
        canvas.alpha_composite(t_fb, (3, 3))

    # Crisp gold arcade emblem border
    d.rectangle([1, 1, 30, 30], outline=(248, 202, 58, 255), width=1)
    d.rectangle([2, 2, 29, 29], outline=(24, 24, 30, 255), width=1)

    # Quantize visible art to STRICTLY 13 colors (indices 1..13), leaving index 0 for corners
    # and indices 14..15 completely unused!
    rgb_im = canvas.convert("RGB")
    q = rgb_im.quantize(colors=13, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    pal_raw = q.getpalette() or []
    pal = [(255, 0, 255)]  # index 0: transparent outer corners
    for i in range(13):
        r = pal_raw[i * 3] if (i * 3 + 2) < len(pal_raw) else 0
        g = pal_raw[i * 3 + 1] if (i * 3 + 2) < len(pal_raw) else 0
        b = pal_raw[i * 3 + 2] if (i * 3 + 2) < len(pal_raw) else 0
        pal.append((r, g, b))
    # Pad palette table to 14 entries (biClrUsed=14 -> ndstool always has room for alpha!)
    q_px = q.load()
    grid = [[0] * 32 for _ in range(32)]
    for y in range(32):
        for x in range(32):
            dc = min(x + y, (31 - x) + y, x + (31 - y), (31 - x) + (31 - y))
            if dc < 3:
                grid[y][x] = 0
            else:
                grid[y][x] = int(q_px[x, y]) + 1  # 1..13 strictly!

    px_data = bytearray()
    for y in range(31, -1, -1):
        for x in range(0, 32, 2):
            px_data.append(((grid[y][x] & 0xF) << 4) | (grid[y][x + 1] & 0xF))
    pal_data = b"".join(struct.pack("<BBBB", b, gr, r, 0) for (r, gr, b) in pal)
    off = 14 + 40 + len(pal_data)
    hdr = struct.pack("<2sIHHI", b"BM", off + len(px_data), 0, 0, off)
    info = struct.pack("<IIIHHIIIIII", 40, 32, 32, 1, 4, 0, len(px_data), 2835, 2835, len(pal), len(pal))
    with open("icon.bmp", "wb") as f:
        f.write(hdr + info + pal_data + px_data)

def make_seamless_tile(im, tw, th):
    """Resizes an illustrated background slice to (tw, th) and cross-fades edges for seamless scrolling."""
    src = im.convert("RGB").resize((tw, th), Image.Resampling.LANCZOS)
    blend_w = min(20, tw // 8)
    out = src.copy()
    sp = src.load()
    op = out.load()
    for y in range(th):
        for i in range(blend_w):
            t = i / float(blend_w)
            lx = i
            rx = tw - 1 - i
            r1, g1, b1 = sp[lx, y]
            r2, g2, b2 = sp[rx, y]
            # Smoothly blend left & right borders toward their midpoint
            mid_r = (r1 + r2) * 0.5
            mid_g = (g1 + g2) * 0.5
            mid_b = (b1 + b2) * 0.5
            op[lx, y] = (int(mid_r * (1.0 - t) + r1 * t), int(mid_g * (1.0 - t) + g1 * t), int(mid_b * (1.0 - t) + b1 * t))
            op[rx, y] = (int(mid_r * (1.0 - t) + r2 * t), int(mid_g * (1.0 - t) + g2 * t), int(mid_b * (1.0 - t) + b2 * t))
    return out.convert("RGBA")

def load_illustrated_bg(stem, mission_idx):
    """Loads a real Nano Banana illustrated 16:9 background and slices seamless sky (256x128) + ground (128x32)."""
    for ext in ("", ".webp", ".png", ".jpg", ".jpeg"):
        path = os.path.join(SPRITES_DIR, stem + ext)
        if os.path.isfile(path):
            full = Image.open(path).convert("RGB")
            fw, fh = full.size
            sky_crop = full.crop((0, 0, fw, int(fh * 0.80)))
            gnd_crop = full.crop((0, int(fh * 0.80), fw, fh))
            sky_im = make_seamless_tile(sky_crop, 256, 128)
            gnd_im = make_seamless_tile(gnd_crop, 128, 32)
            return sky_im, gnd_im, True
    # Procedural fallback if background not uploaded
    sky_fb, _ = paint_bg_layer(mission_idx, "sky")
    gnd_fb, _ = paint_bg_layer(mission_idx, "gnd")
    return sky_fb.resize((256, 128), Image.Resampling.LANCZOS), gnd_fb.resize((128, 32), Image.Resampling.LANCZOS), False

def auto_extract_sprites_from_zips():
    """Automatically finds any .zip in the repo and extracts all sprite sheets & illustrated backgrounds into sprites/."""
    os.makedirs(SPRITES_DIR, exist_ok=True)
    extracted_total = 0
    zip_paths = []
    for root, dirs, files in os.walk("."):
        dirs[:] = [d for d in dirs if d not in (".git", "build", "nitrofiles", "__pycache__")]
        for fn in sorted(files):
            if fn.lower().endswith(".zip"):
                zip_paths.append(os.path.join(root, fn))

    for zp in zip_paths:
        try:
            with zipfile.ZipFile(zp, "r") as zf:
                cnt = 0
                for name in zf.namelist():
                    if name.endswith("/"):
                        continue
                    norm = name.replace("\\", "/")
                    base = os.path.basename(norm)
                    low = base.lower()
                    if not low.endswith((".png", ".webp", ".jpg", ".jpeg")):
                        continue
                    in_sprites_dir = ("/sprites/" in ("/" + norm))
                    is_asset_file = low.startswith(("sheet_", "bg0_", "bg1_", "bg2_"))
                    if not (in_sprites_dir or is_asset_file):
                        continue
                    dst = os.path.join(SPRITES_DIR, base)
                    if not os.path.exists(dst):
                        with open(dst, "wb") as out_f:
                            out_f.write(zf.read(name))
                        cnt += 1
                if cnt > 0:
                    print(f"[generate_assets] Auto-extracted {cnt} assets from {zp} -> {SPRITES_DIR}/")
                    extracted_total += cnt
        except Exception as e:
            print(f"[generate_assets] Skipping zip {zp}: {e}")
    return extracted_total

def main():
    os.makedirs("source", exist_ok=True)
    os.makedirs(OUT_DIR, exist_ok=True)
    auto_extract_sprites_from_zips()

    gfx_items = []
    sheets_loaded = 0
    bgs_loaded = 0
    def add(name, im, fmt):
        gfx_items.append((name, im, fmt))

    def load_sheet(fn, tw=64, th=64, align="bottom", scale=0.94):
        nonlocal sheets_loaded
        res = slice_sheet_4x2(fn, tw, th, align, scale)
        if res is not None:
            sheets_loaded += 1
        return res

    # 1-3. HERO MARCO ROSSI (24 frames: 8 run + 8 combat + 8 extra grenade/diag/hurt/victory!)
    hr = load_sheet("sheet_hero_run", 64, 64, "bottom", 0.94)
    for f in range(8):
        add(f"hero_run_{f}", hr[f] if hr else fit_canvas(paint_hero("run", f & 3), 64, 64), 3)

    ha = load_sheet("sheet_hero_actions", 64, 64, "bottom", 0.94)
    ha_names = ["hero_idle_0", "hero_idle_1", "hero_up_0", "hero_up_1",
                "hero_jump", "hero_fall", "hero_crouch", "hero_knife"]
    ha_fb    = ["idle", "idle", "up", "up", "jump", "jump", "crouch", "knife"]
    for i, nm in enumerate(ha_names):
        add(nm, ha[i] if ha else fit_canvas(paint_hero(ha_fb[i], i & 1), 64, 64), 3)

    hx = load_sheet("sheet_hero_extra", 64, 64, "bottom", 0.94)
    hx_names = ["hero_grenade_0", "hero_grenade_1", "hero_diag_up_0", "hero_diag_up_1",
                "hero_hurt_0", "hero_hurt_1", "hero_victory_0", "hero_victory_1"]
    for i, nm in enumerate(hx_names):
        add(nm, hx[i] if hx else fit_canvas(paint_hero("idle", 0), 64, 64), 3)

    # 4-8. ALL REBEL SOLDIERS & 8 NEW ENEMY CLASSES (40 frames!)
    rc = load_sheet("sheet_rebel_combat", 64, 64, "bottom", 0.94)
    rc_names = ["rebel_run_0", "rebel_run_1", "rebel_run_2", "rebel_run_3",
                "rebel_aim", "rebel_fire", "rebel_recoil", "rebel_reload"]
    for i, nm in enumerate(rc_names):
        add(nm, rc[i] if rc else fit_canvas(paint_enemy("rifle", i & 1), 64, 64), 3)

    rk = load_sheet("sheet_rebel_comedy", 64, 64, "bottom", 0.92)
    rk_names = ["rebel_panic_0", "rebel_panic_1", "rebel_panic_2", "rebel_panic_3",
                "rebel_die_0", "rebel_die_1", "rebel_die_2", "rebel_die_3"]
    for i, nm in enumerate(rk_names):
        add(nm, rk[i] if rk else fit_canvas(paint_enemy("rifle", i & 1), 64, 64), 3)

    rg = load_sheet("sheet_rebel_idle_gags", 64, 64, "bottom", 0.92)
    rg_names = ["rebel_gag_sausage", "rebel_gag_coffee", "rebel_gag_sleep", "rebel_gag_laugh",
                "rebel_gag_binoc", "rebel_gag_grenade", "rebel_gag_flag", "rebel_gag_salute"]
    for i, nm in enumerate(rg_names):
        add(nm, rg[i] if rg else (rk[0] if rk else fit_canvas(paint_enemy("rifle", 0), 64, 64)), 3)

    rbs = load_sheet("sheet_rebel_bazooka_shield", 64, 64, "bottom", 0.94)
    rbs_names = ["bazooka_0", "bazooka_1", "bazooka_2", "bazooka_3",
                 "shield_0",  "shield_1",  "shield_2",  "shield_3"]
    for i, nm in enumerate(rbs_names):
        add(nm, rbs[i] if rbs else fit_canvas(paint_enemy("bazooka" if i < 4 else "shield", i & 1), 64, 64), 3)

    ne = load_sheet("sheet_new_enemies", 64, 64, "bottom", 0.94)
    ne_names = ["enemy_grenadier", "enemy_flamer", "enemy_officer", "enemy_sniper",
                "enemy_para", "enemy_jetpack", "enemy_mortar", "enemy_frogman"]
    for i, nm in enumerate(ne_names):
        add(nm, ne[i] if ne else fit_canvas(paint_enemy("rifle", i & 1), 64, 64), 3)

    # 9-11. VEHICLES & RIDEABLE SLUGS (24 frames: SV-001 Tank + Halftrack + 8 NEW Vehicles/Slugs!)
    tk = load_sheet("sheet_tank", 64, 64, "bottom", 0.95)
    tk_names = ["slug_tank_0", "slug_tank_1", "slug_tank_2", "slug_tank_3",
                "slug_tank_charge", "slug_tank_fire", "slug_tank_jump", "slug_tank_land"]
    for i, nm in enumerate(tk_names):
        add(nm, tk[i] if tk else paint_metal_slug_tank(i & 1), 3)

    ht = load_sheet("sheet_halftrack", 64, 64, "bottom", 0.95)
    ht_names = ["halftrack_0", "halftrack_1", "halftrack_2", "halftrack_3",
                "halftrack_fire", "halftrack_panic", "halftrack_dmg", "halftrack_wreck"]
    for i, nm in enumerate(ht_names):
        add(nm, ht[i] if ht else fit_canvas(paint_rebel_vehicle(i & 1), 64, 64, "bottom", 0.95), 3)

    nv = load_sheet("sheet_new_vehicles", 64, 64, "bottom", 0.95)
    nv_names = ["veh_chopper", "veh_jeep", "veh_biplane", "veh_drone",
                "slug_camel", "slug_flyer", "veh_howitzer", "veh_bulldozer"]
    for i, nm in enumerate(nv_names):
        add(nm, nv[i] if nv else fit_canvas(paint_rebel_vehicle(i & 1), 64, 64, "bottom", 0.95), 3)

    # 12. NEW BATTLEFIELD PROPS & COMICAL CREATURES (8 models!)
    np_a = load_sheet("sheet_new_props_animals", 64, 64, "bottom", 0.94)
    npa_names = ["prop_barrel", "prop_crates", "prop_trap", "prop_radio",
                 "critter_dog", "critter_monkey", "critter_camel", "critter_spider"]
    for i, nm in enumerate(npa_names):
        add(nm, np_a[i] if np_a else fit_canvas(paint_destructible_structure(1, 0), 64, 64), 3)

    # 13-15. POW PRISONER (8f) + DESTRUCTIBLE WATCHTOWER (8f) + CONCRETE BUNKER (8f)
    pw = load_sheet("sheet_pow", 64, 64, "bottom", 0.92)
    for f in range(8):
        add(f"pow_{f}", pw[f] if pw else fit_canvas(paint_pow(1 if f >= 2 else 0), 64, 64), 3)

    tw = load_sheet("sheet_tower", 64, 64, "bottom", 0.96)
    for f in range(8):
        add(f"struct_tower_{f}", tw[f] if tw else paint_destructible_structure(0, f // 2), 3)

    bk = load_sheet("sheet_bunker", 64, 64, "bottom", 0.96)
    for f in range(8):
        add(f"struct_bunker_{f}", bk[f] if bk else paint_destructible_structure(1, f // 2), 3)

    # 16-19. ALL 3 MULTI-PART TACTICAL BOSSES (32 frames!)
    bc = load_sheet("sheet_boss_crab_body", 64, 64, "bottom", 0.96)
    for f in range(8):
        add(f"boss0_body_{f}", bc[f] if bc else paint_boss_part(0, 0, f >= 6), 3)

    bw = load_sheet("sheet_boss_crab_weapons", 64, 64, "center", 0.94)
    bw_names = ["boss0_turret_0", "boss0_turret_1", "boss0_turret_2", "boss0_turret_3",
                "boss0_pod_0",    "boss0_pod_1",    "boss0_pod_2",    "boss0_pod_3"]
    for i, nm in enumerate(bw_names):
        add(nm, bw[i] if bw else paint_boss_part(0, 1 if i < 4 else 2, (i & 3) == 3), 3)

    bd = load_sheet("sheet_boss_dune_juggernaut", 64, 64, "bottom", 0.96)
    for f in range(8):
        add(f"boss1_body_{f}", bd[f] if bd else paint_boss_part(1, 0, f >= 6), 3)

    bv = load_sheet("sheet_boss_sky_valkyrie", 64, 64, "center", 0.95)
    for f in range(8):
        add(f"boss2_body_{f}", bv[f] if bv else paint_boss_part(2, 0, f >= 6), 3)

    # 20. PICKUPS & BONUS ITEMS (8 frames @ 32x32 GL_RGB16)
    pk = load_sheet("sheet_pickups_weapons", 32, 32, "center", 0.94)
    pk_defs = [
        ("pick_h", "H", (214,  52,  44, 255), (255, 220,  96, 255)),
        ("pick_s", "S", ( 48, 124, 214, 255), (255, 220,  96, 255)),
        ("pick_r", "R", (152,  68, 214, 255), (255, 220,  96, 255)),
        ("pick_f", "F", (234, 128,  32, 255), (255, 236, 120, 255)),
        ("pick_g", "G", ( 64, 152,  76, 255), (220, 240, 175, 255)),
        ("pick_m", "+", (230, 236, 242, 255), (224,  46,  46, 255)),
        ("pick_food",  "+", (218, 134,  52, 255), (255, 228, 132, 255)),
        ("pick_chest", "G", (232, 186,  48, 255), (255, 245, 180, 255)),
    ]
    for i, (nm, ch, bgc, rimc) in enumerate(pk_defs):
        add(nm, pk[i] if pk else fit_canvas(paint_pickup(ch, bgc, rimc), 32, 32, "center", 0.94), 3)

    # 21. PROJECTILES & MUZZLE VFX (8 frames @ 32x32 GL_RGB16)
    pr = load_sheet("sheet_projectiles_vfx", 32, 32, "center", 0.94)
    pr_fb = paint_projectiles()
    pr_names = [
        ("proj_bullet",  "proj_bullet"),
        ("proj_rocket",  "proj_rocket"),
        ("proj_flame",   "proj_flame"),
        ("proj_shotgun", "proj_shotgun"),
        ("proj_grenade", "proj_grenade"),
        ("proj_enemy",   "proj_enemy"),
        ("vfx_muzzle",   "proj_shotgun"),
        ("vfx_spark",    "proj_enemy"),
    ]
    for i, (nm, fb_k) in enumerate(pr_names):
        add(nm, pr[i] if pr else fit_canvas(pr_fb[fb_k][0], 32, 32, "center", 0.92), 3)

    # 22. ARCADE EXPLOSION (8 progressive frames @ 64x64 GL_RGB16)
    ex = load_sheet("sheet_explosion", 64, 64, "center", 0.96)
    for f in range(8):
        add(f"vfx_exp_{f}", ex[f] if ex else fit_canvas(paint_explosion(min(f, 5)), 64, 64, "center", 0.95), 3)

    # 23-25. REAL NANO BANANA ARTICULATED MOVING PARTS (24 parts @ 32x32 GL_RGB16!)
    pv = load_sheet("sheet_parts_vehicles", 32, 32, "center", 0.94)
    pv_names = ["part_tank_vulcan", "part_tank_wheel", "part_ht_wheel", "part_ht_gun",
                "part_smoke_ring_0", "part_smoke_ring_1", "part_shell_casing", "part_headband_tail"]
    for i, nm in enumerate(pv_names):
        add(nm, pv[i] if pv else Image.new("RGBA", (32, 32), (0, 0, 0, 0)), 3)

    pb = load_sheet("sheet_parts_bosses", 32, 32, "center", 0.94)
    pb_names = ["part_crab_claw_open", "part_crab_claw_shut", "part_boss_laser_0", "part_boss_laser_1",
                "part_rotor_0", "part_rotor_1", "part_jet_flame_0", "part_general_chute"]
    for i, nm in enumerate(pb_names):
        add(nm, pb[i] if pb else Image.new("RGBA", (32, 32), (0, 0, 0, 0)), 3)

    pwld = load_sheet("sheet_parts_world", 32, 32, "center", 0.94)
    pwld_names = ["part_flag_0", "part_flag_1", "part_coffee_mug", "part_debris_wood",
                  "part_debris_metal", "part_env_palm", "part_env_tumble", "part_env_radar"]
    for i, nm in enumerate(pwld_names):
        add(nm, pwld[i] if pwld else Image.new("RGBA", (32, 32), (0, 0, 0, 0)), 3)

    # 3 REAL ILLUSTRATED NANO BANANA MISSION BACKGROUNDS (256x128 Seamless Panorama + 128x32 Ground!)
    for m, stem in enumerate(("bg0_jungle", "bg1_desert", "bg2_fortress")):
        sky_im, gnd_im, ok = load_illustrated_bg(stem, m)
        if ok:
            bgs_loaded += 1
        add(f"bg{m}_sky", sky_im, 0)
        add(f"bg{m}_gnd", gnd_im, 0)

    # Main Menu Title Logo (2 halves of 128x64 A3I5, loaded only in ST_MENU!)
    logo_l, logo_r = paint_game_logo_banner()
    add("logo_left",  logo_l, 2)
    add("logo_right", logo_r, 2)

    # Pack ms_gfx.pak
    entries, blobs = [], []
    cur_off = 8 + len(gfx_items) * 16
    for nm, im, fmt in gfx_items:
        w, h = im.size
        tb, pb_b = pack_texture(im, fmt)
        t_off = cur_off; cur_off += len(tb)
        p_off = cur_off; cur_off += len(pb_b)
        entries.append((t_off, p_off, w, h, fmt, SIZE_ENUM[w], SIZE_ENUM[h], 16))
        blobs.append(tb); blobs.append(pb_b)

    with open(OUT_GFX, "wb") as fg:
        fg.write(struct.pack("<4sI", b"MS3D", len(entries)))
        for e in entries:
            fg.write(struct.pack("<IIHHBBBB", *e))
        for b in blobs:
            fg.write(b)

    # Pack ms_sfx.pak
    sfx_map = synth_sfx()
    sfx_names = sorted(sfx_map.keys())
    sfx_entries, sfx_blobs = [], []
    cur_off = 8 + len(sfx_names) * 12
    for nm in sfx_names:
        pcm = sfx_map[nm]
        sfx_entries.append((cur_off, len(pcm), SR, 1))
        sfx_blobs.append(pcm)
        cur_off += len(pcm)

    with open(OUT_SFX, "wb") as fs:
        fs.write(struct.pack("<4sI", b"MSSX", len(sfx_entries)))
        for e in sfx_entries:
            fs.write(struct.pack("<IIHH", *e))
        for b in sfx_blobs:
            fs.write(b)

    # Emit source/ms_assets.h
    with open(OUT_H, "w", encoding="utf-8") as fh:
        fh.write("#pragma once\n#include <stdint.h>\n\n")
        fh.write("enum GfxId : int16_t {\n    GFX_NONE = -1,\n")
        for i, (nm, _, _) in enumerate(gfx_items):
            fh.write(f"    GFX_{nm.upper()} = {i},\n")
        fh.write(f"    GFX_COUNT = {len(gfx_items)}\n}};\n\n")
        fh.write("enum SfxId : int16_t {\n    SFX_NONE = -1,\n")
        for i, nm in enumerate(sfx_names):
            fh.write(f"    SFX_{nm.upper()} = {i},\n")
        fh.write(f"    SFX_COUNT = {len(sfx_names)}\n}};\n")

    build_ds_icon()
    print(f"[generate_assets] Loaded {sheets_loaded}/25 HD 4x2 sheets + {bgs_loaded}/3 HD backgrounds | Total GFX: {len(gfx_items)} ({os.path.getsize(OUT_GFX)/1024:.1f} KB) | Audio: {len(sfx_names)} ({os.path.getsize(OUT_SFX)/1024:.1f} KB)")

if __name__ == "__main__":
    main()
