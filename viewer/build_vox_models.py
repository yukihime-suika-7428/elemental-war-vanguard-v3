"""
Build viewer/vox_models.js for 《元素战争·锋刃》 by:
  1. Reusing all 18 existing articulated 3D voxel character models from hide-and-seek/assets/vox_models.js
  2. Sculpting a brand-new bespoke articulated voxel model for Helium (氦猫猫, matching 全ai形象/Gemini-Helium-立绘.png)
"""
import json
import pathlib

SRC_VOX = pathlib.Path(r"c:\suikaSpace\aiWorkSpace\ai算法对抗大赛\hide-and-seek\assets\vox_models.js")
DST_VOX = pathlib.Path(r"c:\suikaSpace\aiWorkSpace\ai算法对抗大赛\元素战争对抗赛1\viewer\vox_models.js")


def mesh_voxels(voxels: dict, step: float, ox: float = 0.0, oy: float = 0.0, oz: float = 0.0):
    """Convert integer voxel map {(ix,iy,iz): '#RRGGBB'} into face-culled quad list matching VOX_MODELS schema."""
    pal = []
    pal_idx = {}

    def col_i(c: str) -> int:
        if c not in pal_idx:
            pal_idx[c] = len(pal)
            pal.append(c)
        return pal_idx[c]

    quads = []
    # 6 neighbor directions matching NORMALS: 0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z
    dirs = [
        (1, 0, 0, 0, lambda x0, y0, z0, x1, y1, z1: [x1, y0, z1, x1, y0, z0, x1, y1, z0, x1, y1, z1]),
        (-1, 0, 0, 1, lambda x0, y0, z0, x1, y1, z1: [x0, y0, z0, x0, y0, z1, x0, y1, z1, x0, y1, z0]),
        (0, 1, 0, 2, lambda x0, y0, z0, x1, y1, z1: [x0, y1, z1, x1, y1, z1, x1, y1, z0, x0, y1, z0]),
        (0, -1, 0, 3, lambda x0, y0, z0, x1, y1, z1: [x0, y0, z0, x1, y0, z0, x1, y0, z1, x0, y0, z1]),
        (0, 0, 1, 4, lambda x0, y0, z0, x1, y1, z1: [x0, y0, z1, x1, y0, z1, x1, y1, z1, x0, y1, z1]),
        (0, 0, -1, 5, lambda x0, y0, z0, x1, y1, z1: [x1, y0, z0, x0, y0, z0, x0, y1, z0, x1, y1, z0]),
    ]
    for (ix, iy, iz), hex_col in voxels.items():
        ci = col_i(hex_col)
        x0 = round(ox + ix * step, 4)
        y0 = round(oy + iy * step, 4)
        z0 = round(oz + iz * step, 4)
        x1 = round(x0 + step, 4)
        y1 = round(y0 + step, 4)
        z1 = round(z0 + step, 4)
        for dx, dy, dz, ni, fn in dirs:
            if (ix + dx, iy + dy, iz + dz) not in voxels:
                quads.append(fn(x0, y0, z0, x1, y1, z1) + [ni, ci])
    return pal, quads


def fill_box(v: dict, x0, x1, y0, y1, z0, z1, col: str):
    for x in range(x0, x1 + 1):
        for y in range(y0, y1 + 1):
            for z in range(z0, z1 + 1):
                v[(x, y, z)] = col


def build_helium_model():
    """Sculpt Helium (氦猫猫): sky-blue + gold-tip hair, twin buns, cat ears + gold bell,
    rainbow 4-point star clip, amber/cyan heterochromia eyes, sailor jacket + lavender pleated skirt,
    hot-air-balloon pouch, mismatched cloud socks, blue-to-gold cat tail!"""
    s = 0.035  # Fine resolution (2x sharper than 0.07!) matching Carbon's exact bounding box

    HAIR_MAIN = "#56A0FA"
    HAIR_DEEP = "#3B82F6"
    HAIR_LIGHT = "#93C5FD"
    GOLD_TIP = "#FCD34D"
    GOLD_RIB = "#F59E0B"
    SKIN = "#FFE0C8"
    BLUSH = "#FFA8B8"
    WHITE = "#F8FAFC"
    SAILOR = "#4A90E8"
    SKIRT = "#8B9CF6"
    SKIRT_SH = "#7486E8"
    SOCK_BLUE = "#60A5FA"
    SHOE_BLUE = "#3B82F6"
    EYE_AMBER = "#D97706"
    EYE_GOLD = "#FBBF24"
    EYE_CYAN = "#06B6D4"
    EYE_ICE = "#67E8F9"
    EAR_IN = "#F8FAFC"

    # 1. BODY (piv [0, 0, 0], world y in [0.14..0.35] => iy in [4..10])
    vb = {}
    # Pleated lavender skirt (iy = 4..6, flared)
    fill_box(vb, -5, 5, 4, 4, -5, 4, SKIRT)
    for ix in range(-5, 6):
        for iz in (-5, 4):
            vb[(ix, 4, iz)] = GOLD_TIP if (ix % 2 == 0) else WHITE
    for iz in range(-5, 5):
        for ix in (-5, 5):
            vb[(ix, 4, iz)] = GOLD_TIP if (iz % 2 == 0) else WHITE
    fill_box(vb, -4, 4, 5, 6, -4, 3, SKIRT)
    for ix in (-4, -2, 0, 2, 4):
        vb[(ix, 5, 3)] = SKIRT_SH
        vb[(ix, 5, -4)] = SKIRT_SH
    # Belt + gold buckle + hot-air balloon waist pouch on left hip (-X)!
    fill_box(vb, -4, 4, 6, 6, -4, 3, SAILOR)
    vb[(0, 6, 3)] = GOLD_RIB
    # Striped hot-air balloon pouch hanging at (-5..-4, 4..5, 2..3)
    vb[(-5, 5, 2)] = GOLD_TIP
    vb[(-5, 5, 3)] = WHITE
    vb[(-5, 4, 2)] = SOCK_BLUE
    vb[(-5, 4, 3)] = GOLD_TIP
    vb[(-4, 5, 3)] = GOLD_RIB
    # Sailor jacket & white shirt (iy = 7..10)
    fill_box(vb, -4, 4, 7, 9, -4, 3, SAILOR)
    fill_box(vb, -2, 2, 7, 9, 2, 3, WHITE)  # white inner shirt front
    # Gold buttons & sailor collar with gold trim & gold bow!
    vb[(-2, 8, 3)] = GOLD_RIB
    vb[(2, 8, 3)] = GOLD_RIB
    vb[(-2, 7, 3)] = GOLD_RIB
    vb[(2, 7, 3)] = GOLD_RIB
    fill_box(vb, -4, 4, 10, 10, -4, 3, SAILOR)
    for ix in range(-4, 5):
        vb[(ix, 10, -4)] = WHITE
    vb[(-3, 9, 3)] = WHITE
    vb[(3, 9, 3)] = WHITE
    vb[(-1, 9, 3)] = GOLD_RIB  # bow left
    vb[(0, 9, 3)] = GOLD_TIP   # bow knot
    vb[(1, 9, 3)] = GOLD_RIB   # bow right
    vb[(0, 8, 3)] = GOLD_TIP   # bow tail

    # 2. FOOT A (right leg, piv [0.105, 0.14, -0.035], local iy in [-4..-1]): SKY-BLUE knee sock + sneaker
    vfa = {}
    fill_box(vfa, -1, 1, -3, -1, -1, 1, SOCK_BLUE)
    vfa[(0, -2, 1)] = WHITE  # tiny cloud motif!
    fill_box(vfa, -1, 1, -4, -4, -1, 2, SHOE_BLUE)
    vfa[(0, -4, 2)] = WHITE
    vfa[(-1, -4, 2)] = GOLD_TIP
    vfa[(1, -4, 2)] = GOLD_TIP

    # 3. FOOT B (left leg, piv [-0.105, 0.14, -0.035], mismatched WHITE cloud sock + sneaker!)
    vfb = {}
    fill_box(vfb, -1, 1, -3, -1, -1, 1, WHITE)
    vfb[(0, -2, 1)] = SOCK_BLUE  # tiny blue cloud motif!
    vfb[(0, -1, 1)] = SOCK_BLUE  # sock stripe
    fill_box(vfb, -1, 1, -4, -4, -1, 2, SHOE_BLUE)
    vfb[(0, -4, 2)] = WHITE
    vfb[(-1, -4, 2)] = GOLD_TIP
    vfb[(1, -4, 2)] = GOLD_TIP

    # 4. ARMS (puffy white sailor sleeves + sky-blue cuff + skin hands)
    va = {}
    fill_box(va, -1, 1, -1, 1, -1, 1, WHITE)
    fill_box(va, -1, 1, -2, -2, -1, 1, SAILOR)
    fill_box(va, -1, 0, -3, -3, -1, 0, SKIN)
    vb_arm = {}
    fill_box(vb_arm, -1, 1, -1, 1, -1, 1, WHITE)
    fill_box(vb_arm, -1, 1, -2, -2, -1, 1, SAILOR)
    fill_box(vb_arm, 0, 1, -3, -3, -1, 0, SKIN)

    # 5. HEAD (piv [0.0, 0.35, -0.035], local iy in [0..19], ix in [-10..10], iz in [-7..8])
    vh = {}
    # Inner skin head cube (ix -6..6, iy 0..10, iz -5..6)
    fill_box(vh, -6, 6, 0, 10, -5, 6, SKIN)
    # Rosy cheeks
    vh[(-5, 2, 6)] = BLUSH
    vh[(5, 2, 6)] = BLUSH
    # Fluffy hair helmet wrapping top, sides, back, bangs!
    fill_box(vh, -7, 7, 8, 12, -6, 7, HAIR_MAIN)
    fill_box(vh, -6, 6, 12, 13, -5, 6, HAIR_LIGHT)
    # Back & side locks framing face with GOLDEN tips at bottom!
    fill_box(vh, -7, -6, 1, 10, -6, 5, HAIR_MAIN)
    fill_box(vh, 6, 7, 1, 10, -6, 5, HAIR_MAIN)
    fill_box(vh, -7, 7, 1, 10, -7, -5, HAIR_DEEP)
    # Golden-blonde hair tips at iy=0..2!
    fill_box(vh, -7, -6, 0, 1, -4, 5, GOLD_TIP)
    fill_box(vh, 6, 7, 0, 1, -4, 5, GOLD_TIP)
    # Swept front bangs
    for ix in range(-6, 7):
        vh[(ix, 10, 7)] = HAIR_MAIN
        if ix in (-6, -5, -2, 0, 2, 5, 6):
            vh[(ix, 9, 7)] = HAIR_LIGHT if ix % 2 == 0 else HAIR_MAIN
        if ix in (-6, -1, 1, 6):
            vh[(ix, 8, 7)] = HAIR_MAIN
    # Twin fluffy side buns at ix = ±8..10, iy = 3..7, iz = -3..2 with gold ribbons!
    for side in (-1, 1):
        bx0, bx1 = (8, 10) if side > 0 else (-10, -8)
        fill_box(vh, bx0, bx1, 3, 7, -3, 2, HAIR_MAIN)
        fill_box(vh, bx0, bx1, 2, 3, -2, 1, GOLD_TIP)
        # Gold ribbon tying bun!
        rx = 7 if side > 0 else -7
        vh[(rx, 5, 2)] = GOLD_RIB
        vh[(rx, 4, 3)] = GOLD_TIP
        vh[(rx, 6, 2)] = WHITE
    # Iconic Rainbow 4-point Gemini Star Hairclip on bangs (ix = -4..-2, iy = 9..11, iz = 7..8)!
    vh[(-3, 11, 7)] = "#FF6B8B"
    vh[(-3, 10, 8)] = "#FCD34D"
    vh[(-4, 10, 7)] = "#34D399"
    vh[(-2, 10, 7)] = "#38BDF8"
    vh[(-3, 9, 7)] = "#A78BFA"
    # Big curved top Ahoge curl!
    for ax, ay in [(0, 14), (1, 15), (2, 16), (1, 17), (0, 17), (-1, 16)]:
        vh[(ax, ay, 1)] = HAIR_LIGHT
        vh[(ax, ay, 0)] = HAIR_MAIN
    # Fluffy Cat Ears (left & right, sky-blue outer, white inner fluff, GOLD tips!)
    for side in (-1, 1):
        cx = 5 * side
        # Base of ear (iy 13..15)
        for dy in range(0, 5):
            w = max(1, 3 - dy // 2)
            for dx in range(-w, w + 1):
                ex = cx + dx + (dy // 2) * side
                for dz in (-2, -1, 0, 1):
                    col = HAIR_MAIN
                    if dy >= 4:
                        col = GOLD_TIP
                    elif dy == 3 and (dx == w * side):
                        col = GOLD_TIP
                    elif dz == 1 and abs(dx) <= max(0, w - 1) and dy <= 3:
                        col = EAR_IN
                    vh[(ex, 13 + dy, dz)] = col
    # Tiny golden bell hanging off left ear!
    vh[(-8, 13, 1)] = GOLD_RIB
    vh[(-8, 12, 1)] = GOLD_TIP

    # 6. HAIRBACK (piv [0.0, 0.525, -0.245], flowing blue-to-gold back hair)
    vhb = {}
    fill_box(vhb, -6, 6, -5, 1, -2, 0, HAIR_MAIN)
    fill_box(vhb, -7, 7, -7, -5, -2, 0, GOLD_TIP)
    fill_box(vhb, -5, 5, -8, -7, -1, 0, GOLD_TIP)

    # 7. TAIL (piv [0.0, 0.175, -0.21], curled fluffy sky-blue cat tail fading to golden tip!)
    vt = {}
    pts = [
        (0, 0, -1, HAIR_MAIN), (0, 0, -2, HAIR_MAIN), (0, 1, -3, HAIR_MAIN),
        (1, 2, -4, HAIR_MAIN), (1, 3, -5, HAIR_LIGHT), (2, 4, -5, HAIR_LIGHT),
        (2, 5, -5, GOLD_TIP), (1, 6, -4, GOLD_TIP), (0, 6, -4, GOLD_TIP),
    ]
    for tx, ty, tz, tc in pts:
        fill_box(vt, tx - 1, tx + 1, ty, ty + 1, tz - 1, tz, tc)

    # 8. FACES (Heterochromia: Right eye (+X) Amber/Gold, Left eye (-X) Sparkling Cyan!)
    def make_face(kind: str):
        vf = {}
        # Z = 7 sits cleanly just in front of skin Z=6
        if kind == "open":
            # Right eye (+X: ix 2..4, iy 3..6) -> AMBER/GOLD
            fill_box(vf, 2, 4, 3, 5, 7, 7, EYE_AMBER)
            vf[(3, 4, 7)] = EYE_GOLD
            vf[(2, 5, 7)] = WHITE
            vf[(4, 6, 7)] = "#1E293B"
            vf[(3, 6, 7)] = "#1E293B"
            vf[(2, 6, 7)] = "#1E293B"
            # Left eye (-X: ix -4..-2, iy 3..6) -> CYAN/ICE
            fill_box(vf, -4, -2, 3, 5, 7, 7, EYE_CYAN)
            vf[(-3, 4, 7)] = EYE_ICE
            vf[(-4, 5, 7)] = WHITE
            vf[(-4, 6, 7)] = "#1E293B"
            vf[(-3, 6, 7)] = "#1E293B"
            vf[(-2, 6, 7)] = "#1E293B"
            # Cute cat smile
            vf[(-1, 1, 7)] = "#C7686C"
            vf[(0, 1, 7)] = "#C7686C"
            vf[(1, 1, 7)] = "#C7686C"
        elif kind == "happy":
            for side in (-1, 1):
                vf[(2 * side, 4, 7)] = "#1E293B"
                vf[(3 * side, 5, 7)] = "#1E293B"
                vf[(4 * side, 4, 7)] = "#1E293B"
            vf[(-1, 2, 7)] = "#E05A6D"
            vf[(0, 1, 7)] = "#E05A6D"
            vf[(1, 2, 7)] = "#E05A6D"
        else:  # tight
            for side in (-1, 1):
                vf[(2 * side, 4, 7)] = "#1E293B"
                vf[(3 * side, 4, 7)] = "#1E293B"
                vf[(4 * side, 5, 7)] = "#1E293B"
            vf[(0, 1, 7)] = "#C7686C"
        return vf

    def pack_part(vox, piv, ox=0.0, oy=0.0, oz=0.0):
        pal, quads = mesh_voxels(vox, s, ox, oy, oz)
        return {"piv": piv, "pal": pal, "q": quads}

    parts = {
        "body": pack_part(vb, [0.0, 0.0, 0.0]),
        "footA": pack_part(vfa, [0.105, 0.14, -0.035]),
        "footB": pack_part(vfb, [-0.105, 0.14, -0.035]),
        "armA": pack_part(va, [0.175, 0.315, -0.035]),
        "armB": pack_part(vb_arm, [-0.175, 0.315, -0.035]),
        "head": pack_part(vh, [0.0, 0.35, -0.035]),
        "hairback": pack_part(vhb, [0.0, 0.525, -0.245]),
        "tail": pack_part(vt, [0.0, 0.175, -0.21]),
        "face_open": pack_part(make_face("open"), [0.0, 0.35, -0.035]),
        "face_happy": pack_part(make_face("happy"), [0.0, 0.35, -0.035]),
        "face_tight": pack_part(make_face("tight"), [0.0, 0.35, -0.035]),
    }
    return {"scale": 0.92, "parts": parts}


def main():
    raw = SRC_VOX.read_text(encoding="utf-8")
    i = raw.find("{")
    j = raw.rfind("}")
    models = json.loads(raw[i : j + 1])

    helium = build_helium_model()
    # Put Helium first so it appears prominently!
    ordered = {"Helium": helium}
    for k, v in models.items():
        ordered[k] = v

    out_js = "window.VOX_MODELS = " + json.dumps(ordered, separators=(",", ":")) + ";\n"
    DST_VOX.write_text(out_js, encoding="utf-8")
    h_quads = sum(len(p["q"]) for p in helium["parts"].values())
    print(f"[OK] Wrote {len(ordered)} articulated 3D AI character models -> {DST_VOX} ({len(out_js)/1024:.1f} KB)")
    print(f"     Helium bespoke voxel model: {h_quads} culled quads across {len(helium['parts'])} articulated parts!")


if __name__ == "__main__":
    main()
