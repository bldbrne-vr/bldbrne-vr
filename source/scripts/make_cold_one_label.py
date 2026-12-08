"""The Great Cold One's paper label (core/vr/cold_one.h): our own drawing, an old two-colour print on
stained paper (no brand's label copied), and the two files the emulator carries it in:
src/resources/vr/cold_one_label_l.bin and _r.bin, its left and right halves, each squeezed to
400 x 400 (so the label has 800 pixels across its 74 mm: the icon files the game's loader takes are
400 x 400), BC7, PS4 tile mode 13, 416 x 416, zlib-packed, as Kos Lights' card art is
(scripts/make_kos_icon_header.py). The emulator serves them as icon files 9001 and 9002
(core/vr/bloodborne_kos_lights.cpp); the bottle's label and the VR card draw them.
usage: python scripts/make_cold_one_label.py art OUT.png      (numpy, opencv-python, pillow; the
           fonts are Windows' / Office's: Engravers MT, Old English Text MT, Garamond)
       python scripts/make_cold_one_label.py pack LABEL.png    (pillow, ispc_texcomp)"""
import sys
from pathlib import Path


def art(OUT):
    import numpy as np
    import cv2
    from PIL import Image, ImageDraw, ImageFont

    W, H = 1500, 1100
    rng = np.random.default_rng(666)
    F = 'C:/Windows/Fonts/'


    def noise(scale, seed):
        r = np.random.default_rng(seed)
        g = r.random((max(2, H // scale + 2), max(2, W // scale + 2))).astype(np.float32)
        return cv2.resize(g, (W, H), interpolation=cv2.INTER_CUBIC)


    def fbm(seed, scales=(256, 96, 32, 8, 3), weights=(1, .6, .35, .2, .12)):
        n = sum(w * noise(s, seed + i) for i, (s, w) in enumerate(zip(scales, weights)))
        return (n - n.min()) / (n.max() - n.min())


    # ---- the paper: tea-brown, blotched, darker at its edges, foxed ------------------------------------
    base = np.array([190, 168, 128], np.float32)
    blot = fbm(1)
    grain = fbm(7, (4, 2, 1), (1, .7, .5))
    paper = base[None, None, :] * (0.70 + 0.36 * blot[..., None]) * (0.93 + 0.14 * grain[..., None])
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    edge = np.minimum.reduce([xx, W - 1 - xx, yy, H - 1 - yy])
    paper *= (0.58 + 0.42 * np.clip(edge / 150.0, 0, 1) ** 0.6)[..., None]
    # damp creeping up from the bottom, and a ring where something stood on it
    damp = np.clip((yy - (H * (0.74 + 0.20 * fbm(3, (300, 120, 40), (1, .5, .3))))) / 90.0, 0, 1)
    paper *= (1 - 0.28 * damp)[..., None] * np.array([1, .97, .9], np.float32)[None, None, :] ** damp[..., None]
    rr = np.hypot(xx - 1150, (yy - 300) * 1.05)
    ring = np.exp(-((rr - 150) / 8.0) ** 2) * (0.5 + 0.5 * fbm(4, (60, 20), (1, .5)))
    paper *= (1 - 0.22 * ring)[..., None]
    fox = np.zeros((H, W), np.float32)
    for _ in range(240):
        cx, cy, r = rng.integers(0, W), rng.integers(0, H), rng.uniform(1.5, 9)
        cv2.circle(fox, (int(cx), int(cy)), int(r), float(rng.uniform(.15, .6)), -1)
    fox = cv2.GaussianBlur(fox, (0, 0), 2.2)
    paper = paper * (1 - 0.5 * fox[..., None]) + np.array([92, 58, 30], np.float32) * (0.5 * fox[..., None])


    # ---- the print: black-brown and a dried-blood red, worn ------------------------------------------
    def layer():
        return Image.new('L', (W, H), 0)


    def text_centre(d, y, s, font, spacing=0):
        widths = [d.textlength(c, font=font) for c in s]
        total = sum(widths) + spacing * (len(s) - 1)
        if spacing == 0:
            total = d.textlength(s, font=font)
            d.text(((W - total) / 2, y), s, 255, font=font)
            return total
        x = (W - total) / 2
        for c, w in zip(s, widths):
            d.text((x, y), c, 255, font=font)
            x += w + spacing
        return total


    black, red = layer(), layer()
    db, dr = ImageDraw.Draw(black), ImageDraw.Draw(red)
    # the border: a heavy rule and a hairline inside it, a stud at each corner
    for inset, wd in ((36, 7), (56, 2)):
        db.rectangle((inset, inset, W - inset, H - inset), outline=255, width=wd)
    for cx in (36, W - 36):
        for cy in (36, H - 36):
            db.ellipse((cx - 28, cy - 28, cx + 28, cy + 28), fill=0)
            db.ellipse((cx - 28, cy - 28, cx + 28, cy + 28), outline=255, width=5)
            db.ellipse((cx - 8, cy - 8, cx + 8, cy + 8), fill=255)
    # the maker
    caps = ImageFont.truetype(F + 'ENGR.TTF', 46)
    text_centre(db, 100, 'BLOODWEISSER  DISTILLERY', caps, spacing=7)
    small = ImageFont.truetype(F + 'ENGR.TTF', 32)
    tw = text_centre(db, 168, 'YHARNAM', small, spacing=14)
    for sgn in (-1, 1):
        x0 = W / 2 + sgn * (tw / 2 + 34)
        x1 = W / 2 + sgn * (W / 2 - 150)
        db.line((x0, 186, x1, 186), fill=255, width=3)
        db.polygon([(x0 - sgn * 4, 186), (x0 + sgn * 12, 176), (x0 + sgn * 28, 186), (x0 + sgn * 12, 196)],
                   fill=255)
    # the name, in blood, its black key plate a hair out of register
    title = ImageFont.truetype(F + 'OLDENGL.TTF', 292)
    shadow = layer()
    ds = ImageDraw.Draw(shadow)
    for d in (dr, ds):
        text_centre(d, 208, 'Great', title)
        text_centre(d, 462, 'Cold One', title)
    shadow = np.asarray(shadow, np.float32) / 255
    outline = cv2.dilate(shadow, np.ones((9, 9), np.uint8)) - cv2.dilate(shadow, np.ones((3, 3), np.uint8))
    outline = np.roll(np.clip(outline, 0, 1), (5, 7), (0, 1))
    # the rule under it: a moon and a drop
    y = 812
    db.line((190, y, W / 2 - 110, y), fill=255, width=3)
    db.line((W / 2 + 110, y, W - 190, y), fill=255, width=3)
    db.line((190, y + 9, W / 2 - 140, y + 9), fill=255, width=1)
    db.line((W / 2 + 140, y + 9, W - 190, y + 9), fill=255, width=1)
    db.ellipse((W / 2 - 38, y - 38, W / 2 + 38, y + 38), fill=255)
    db.ellipse((W / 2 - 18, y - 46, W / 2 + 54, y + 26), fill=0)  # the crescent's bite
    dr.ellipse((W / 2 + 4, y - 6, W / 2 + 30, y + 22), fill=255)  # the drop
    dr.polygon([(W / 2 + 6, y + 2), (W / 2 + 17, y - 30), (W / 2 + 28, y + 2)], fill=255)
    # the strength
    gar = ImageFont.truetype(F + 'GARABD.TTF', 108)
    text_centre(db, 852, '6.66% ABV', gar, spacing=6)
    text_centre(db, 984, 'BREWED  FOR  THE  HUNT', ImageFont.truetype(F + 'ENGR.TTF', 28), spacing=6)

    black = np.maximum(np.asarray(black, np.float32) / 255, outline * 0.9)
    red = np.asarray(red, np.float32) / 255
    # old ink: a little bled, thin where the plate was dry, rubbed off in places
    wear = fbm(11, (90, 30, 9, 3), (1, .7, .5, .4))
    rub = np.clip((fbm(12, (400, 60, 14), (1, .5, .25)) - 0.70) * 7, 0, 1)
    streak = cv2.GaussianBlur((np.random.default_rng(5).random((H, W)) > 0.9985).astype(np.float32), (0, 0),
                              sigmaX=30, sigmaY=1.0) * 14
    streak = np.clip(streak, 0, 1)


    # Years in an urn (the user, 2026-11-30: "a little dirtier/faded/destroyed (as if it's an old
    # beer we found)"): the print has faded, most where the damp sat on it.
    fade = np.clip(fbm(41, (500, 180, 60), (1, .6, .3)) * 1.7 - 0.45, 0, 1)
    rub = np.maximum(rub, np.clip((fbm(13, (300, 50, 12), (1, .5, .3)) - 0.70) * 6, 0, 1))


    def ink(a, strength):
        a = cv2.GaussianBlur(a, (0, 0), 1.1)
        a = np.clip(a * (0.55 + 0.75 * wear) * strength, 0, 1)
        return a * (1 - 0.7 * rub) * (1 - 0.45 * streak) * (1 - 0.34 * fade)


    a_red, a_black = ink(red, 0.96), ink(black, 0.90)
    img = paper.copy()
    img = img * (1 - a_red[..., None]) + np.array([66, 13, 11], np.float32) * a_red[..., None]
    img = img * (1 - a_black[..., None]) + np.array([30, 22, 18], np.float32) * a_black[..., None]
    img += (rub * 16)[..., None]
    # a dried smear of blood at the lower right
    sx, sy = 1240, 900
    sm = np.exp(-(((xx - sx) / 140) ** 2 + ((yy - sy) / 90) ** 2)) * np.clip(
        fbm(21, (50, 16, 5), (1, .7, .5)) * 1.7 - 0.45, 0, 1)
    drag = (np.exp(-(((yy - sy - (xx - sx) * 0.25) / 44) ** 2)) * np.clip((xx - (sx - 230)) / 300, 0, 1) *
            np.clip((W - 40 - xx) / 120, 0, 1))
    sm = np.clip(sm * 1.25 + 0.33 * drag * fbm(22, (120, 7, 3), (1, .8, .6)), 0, 1) * 0.72
    img = img * (1 - sm[..., None]) + np.array([44, 9, 7], np.float32) * sm[..., None]

    # ---- what the years did to it ---------------------------------------------------------------------
    pale = np.array([208, 196, 166], np.float32)  # the paper's own fibre, where its face is gone


    def onto(picture, colour, amount):
        return picture * (1 - amount[..., None]) + np.asarray(colour, np.float32) * amount[..., None]


    # bleached where the print faded
    img = onto(img, [196, 180, 146], 0.22 * fade)
    # grime: greasy dark patches, heavier toward the bottom and the edges
    grime = np.clip(fbm(42, (220, 70, 20, 6), (1, .7, .45, .3)) * 1.9 - 0.98 + 0.25 * (yy / H) +
                    0.30 * (1 - np.clip(edge / 120.0, 0, 1)), 0, 1)
    img = onto(img, [46, 34, 22], 0.46 * grime)
    # tide lines: where water stood and dried, a darker patch with a dark rim
    for i, level in enumerate((0.60, 0.42)):
        pool = fbm(43 + i, (260, 90, 30), (1, .5, .25))
        rim = np.exp(-((pool - level) / 0.007) ** 2) * (0.4 + 0.6 * fbm(53 + i, (40, 12), (1, .5)))
        side = pool > level if i == 0 else pool < level  # (the wet side of the line)
        img *= (1 - 0.17 * rim - 0.07 * side)[..., None]
    # runs: what dripped down it from the neck
    for _ in range(9):
        x0, w0 = rng.uniform(60, W - 60), rng.uniform(5, 16)
        reach = rng.uniform(220, 900)
        sway = 14 * np.sin(yy / rng.uniform(60, 140) + rng.uniform(0, 6))
        run = np.exp(-((xx - x0 - sway) / w0) ** 2) * np.clip(1 - yy / reach, 0, 1) ** 0.7
        img = onto(img, [58, 40, 24], 0.34 * run * (0.5 + 0.5 * wear))
    # mould: clusters of dark specks
    spots = np.zeros((H, W), np.float32)
    for _ in range(16):
        mx, my, spread = rng.uniform(0, W), rng.uniform(0, H), rng.uniform(25, 80)
        for _ in range(int(rng.uniform(14, 44))):
            cv2.circle(spots, (int(rng.normal(mx, spread)), int(rng.normal(my, spread))),
                       int(rng.uniform(1, 5)), float(rng.uniform(.4, 1.0)), -1)
    spots = np.clip(cv2.GaussianBlur(spots, (0, 0), 1.3), 0, 1)
    img = onto(img, [26, 27, 19], 0.72 * spots)
    # scuffs: bands where it rubbed against the urn's other things, its face worn to the fibre
    bands = cv2.resize(np.random.default_rng(47).random((H // 5, W // 70)).astype(np.float32), (W, H),
                       interpolation=cv2.INTER_CUBIC)
    scuff = np.clip((bands - 0.93) * 9, 0, 1) * (0.4 + 0.6 * fbm(48, (30, 8, 3), (1, .7, .5)))
    img = onto(img, pale, 0.50 * scuff)
    # scratches: thin pale lines, mostly along it
    lines = np.zeros((H, W), np.float32)
    for _ in range(11):
        x1, y1 = rng.uniform(0, W), rng.uniform(0, H)
        angle, long = rng.normal(0.0, 0.35), rng.uniform(120, 520)
        cv2.line(lines, (int(x1), int(y1)), (int(x1 + long * np.cos(angle)), int(y1 + long * np.sin(angle))),
                 float(rng.uniform(.35, 1.0)), int(rng.integers(1, 3)), cv2.LINE_AA)
    img = onto(img, pale, 0.45 * np.clip(cv2.GaussianBlur(lines, (0, 0), 0.7), 0, 1))
    # creases: it was folded once, and bent round the bottle: a dark line with a pale one beside it
    for x0, lean in ((560.0, 0.05), (1010.0, -0.03)):
        off = xx - (x0 + lean * yy + 6 * np.sin(yy / 90.0))
        img *= (1 - 0.22 * np.exp(-(off / 2.0) ** 2))[..., None]
        img = onto(img, pale, 0.20 * np.exp(-((off - 5) / 2.5) ** 2))
    img *= 0.95

    # ---- its edge: torn, two corners gone, a rip, holes --------------------------------------------------
    tear = fbm(31, (70, 22, 7, 3), (1, .6, .4, .3))
    gone = [edge - 7 - 26 * tear,
            np.hypot(xx - W, yy) - (150 + 90 * fbm(32, (60, 15, 5), (1, .5, .3))),
            np.hypot(xx * 1.1, yy - H) - (95 + 70 * fbm(33, (60, 15, 5), (1, .5, .3))),
            np.hypot((xx - 330) * 1.0, (yy - H) * 1.6) - (44 + 48 * tear)]
    # holes: where something ate it, or it stuck and tore
    for hx, hy, hr, squash in ((172, 262, 26, 1.3), (1322, 842, 32, 0.8), (955, 150, 14, 1.0),
                               (438, 968, 20, 1.5)):
        gone.append(np.hypot(xx - hx, (yy - hy) * squash) - hr * (0.55 + 0.9 * tear))
    # a rip in from the right edge
    rip_y = 668 + 26 * np.sin(xx / 37.0) + 50 * (tear - 0.5)
    gone.append(np.abs(yy - rip_y) - np.clip((xx - (W - 300)) * 0.085, -40, 40) + 2)
    rim = np.zeros((H, W), np.float32)
    alpha = np.ones((H, W), np.float32)
    for d in gone:
        alpha *= np.clip(d / 3.0, 0, 1)
        rim = np.maximum(rim, np.exp(-(np.maximum(d, 0) / 7.0) ** 2))
    # (a torn edge shows the paper's pale fibre)
    img = onto(img, pale, 0.45 * rim * (0.5 + 0.5 * wear))
    out = np.dstack([np.clip(img, 0, 255), alpha * 255]).astype(np.uint8)
    Image.fromarray(out, 'RGBA').save(OUT)
    prev = Image.new('RGB', (W + 120, H + 120), (14, 13, 15))
    prev.paste(Image.fromarray(out, 'RGBA'), (60, 60), Image.fromarray(out, 'RGBA'))
    prev.resize(((W + 120) // 2, (H + 120) // 2), Image.LANCZOS).save(OUT.replace('.png', '_preview.jpg'),
                                                                     quality=90)
    print('label written', OUT)


def pack(label):
    import zlib
    import ispc_texcomp as bc
    from PIL import Image
    art = Image.open(label).convert('RGBA')
    out_dir = Path(__file__).resolve().parents[1] / 'src/resources/vr'
    for name, box in (('l', (0, 0, art.width // 2, art.height)),
                      ('r', (art.width // 2, 0, art.width, art.height))):
        half = art.crop(box).resize((400, 400), Image.LANCZOS)
        # The 16 unused texels on the right and below repeat the picture's own edge (filtering
        # at the label's middle, where the halves meet, must not pull in an empty border).
        padded = Image.new('RGBA', (416, 416))
        padded.paste(half, (0, 0))
        padded.paste(half.crop((399, 0, 400, 400)).resize((16, 400)), (400, 0))
        padded.paste(padded.crop((0, 399, 416, 400)).resize((416, 16)), (0, 400))
        linear = bc.compress_blocks_bc7(bc.RGBASurface(padded.tobytes(), 416, 416),
                                        bc.BC7EncSettings.from_profile('alpha_slow'))
        tiled = bytearray(len(linear))
        for ty in range(13):
            for tx in range(13):
                for e in range(64):
                    x = (e & 1) | ((e >> 1) & 2) | ((e >> 2) & 4)
                    y = ((e >> 1) & 1) | ((e >> 2) & 2) | ((e >> 3) & 4)
                    src = ((ty * 8 + y) * 104 + tx * 8 + x) * 16
                    dst = ((ty * 13 + tx) * 64 + e) * 16
                    tiled[dst:dst + 16] = linear[src:src + 16]
        assert len(tiled) == 13 * 13 * 64 * 16
        packed = zlib.compress(bytes(tiled), 9)
        out = out_dir / f'cold_one_label_{name}.bin'
        out.write_bytes(packed)
        print(f'{out}: {len(tiled)} bytes packed to {len(packed)}')


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == 'art':
        art(sys.argv[2])
    elif len(sys.argv) == 3 and sys.argv[1] == 'pack':
        pack(sys.argv[2])
    else:
        sys.exit(__doc__)
