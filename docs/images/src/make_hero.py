#!/usr/bin/env python3
"""README hero: Qingping's official Air Monitor 2 render with our own screen grabs on its two units,
and the headline on the left (same lettering as the RoboLegion article posters).

usage: make_hero.py RENDER SHOTS_DIR OUT.jpg       (also writes hero-scene.jpg here: no lettering)
  RENDER     Qingping's product render, https://www.qingping.co/images/snow2/overview/first/bg.jpg
             (5120x1440; not kept in this repository)
  SHOTS_DIR  720x720 screen grabs from the monitor: air.png (white unit), settings.png (dark unit)
The render is only cropped, shaded on the left, and its two screens replaced by the grabs (warped to
the screens' corners). Fonts: Barlow Condensed (OFL) from ./fonts or $FONTS.
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

FONTS = os.environ.get('FONTS', os.path.dirname(os.path.abspath(__file__)) + '/fonts/')
render, shots, out = sys.argv[1], sys.argv[2], sys.argv[3]
W, H = 2000, 900
CROP = (750, 200, 3506, 1440)                    # 2.22:1, both units right of centre
ACC = (150, 205, 255)                            # sky blue from the lit wall
GRAD_TOP, GRAD_BOT = (240, 248, 255), (110, 180, 250)
# screen corners in the render (TL, TR, BR, BL), measured on the 5120x1440 image
SCREENS = [('air.png', [(2071, 716), (2401, 707), (2453, 1060), (2120, 1082)]),
           ('settings.png', [(2809, 678), (3112, 688), (3073, 1008), (2772, 999)])]


def coeffs(dst, src):
    """PIL perspective coefficients mapping output points dst to input points src"""
    m, v = [], []
    for (x, y), (u, w) in zip(dst, src):
        m.append([x, y, 1, 0, 0, 0, -u * x, -u * y]); v.append(u)
        m.append([0, 0, 0, x, y, 1, -w * x, -w * y]); v.append(w)
    return np.linalg.solve(np.array(m, float), np.array(v, float)).tolist()


img = Image.open(render).convert('RGB')
for name, quad in SCREENS:
    shot = Image.open(os.path.join(shots, name)).convert('RGB')
    s = shot.width
    x0, y0 = min(p[0] for p in quad), min(p[1] for p in quad)
    x1, y1 = max(p[0] for p in quad) + 1, max(p[1] for p in quad) + 1
    local = [(x - x0, y - y0) for x, y in quad]
    size = (x1 - x0, y1 - y0)
    warped = shot.transform(size, Image.PERSPECTIVE, coeffs(local, [(0, 0), (s, 0), (s, s), (0, s)]), Image.BICUBIC)
    mask = Image.new('L', (s, s), 0)                          # the panel's rounded corners
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, s - 1, s - 1), round(s * 0.035), fill=255)
    mask = mask.transform(size, Image.PERSPECTIVE, coeffs(local, [(0, 0), (s, 0), (s, s), (0, s)]), Image.BICUBIC)
    # the render's light: a faint sheen from the top left, so the grab sits in the glass
    sheen = np.linspace(1.06, 0.94, size[1])[:, None, None] * np.linspace(1.04, 0.97, size[0])[None, :, None]
    warped = Image.fromarray(np.clip(np.asarray(warped, np.float32) * sheen, 0, 255).astype(np.uint8))
    img.paste(warped, (x0, y0), mask)

img = img.crop(CROP).resize((W, H), Image.LANCZOS).convert('RGBA')
# the scene without lettering, for the GIF tour's intro and outro (make_tour.py)
img.convert('RGB').save(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'hero-scene.jpg'), quality=88)

# darken the left so the headline sits on deep blue
x = np.linspace(0, 1, W)[None, :]
sh = np.clip((0.56 - x) / 0.56, 0, 1) ** 1.3 * 0.85 * np.ones((H, 1))
shade = Image.new('RGBA', (W, H), (2, 4, 10, 0)); shade.putalpha(Image.fromarray((sh * 255).astype(np.uint8)))
img.alpha_composite(shade)

d = ImageDraw.Draw(img)
f = lambda n, s: ImageFont.truetype(FONTS + n, s)
LX, TW = 100, 700
pill, line1, line2 = 'QINGPING AIR MONITOR 2  ·  PX30', 'DEBIAN 13', 'OPEN FIRMWARE'
f_pill = f('BarlowCondensed-SemiBold.ttf', 34)
size2 = 200
while d.textlength(line2, font=f('BarlowCondensed-Black.ttf', size2)) > TW: size2 -= 2
f_l2 = f('BarlowCondensed-Black.ttf', size2)
f_l1 = f('BarlowCondensed-ExtraBold.ttf', int(size2 * 0.96))
f_sub = f('BarlowCondensed-SemiBold.ttf', 34)
ph = 60
l1h = d.textbbox((0, 0), line1, font=f_l1, anchor='lt')[3]
l2h = d.textbbox((0, 0), line2, font=f_l2, anchor='lt')[3]
top = (H - (ph + 36 + l1h + 16 + l2h + 46 + 6 + 34 + 110)) // 2 - 70   # above the bright tabletop

pw = d.textlength(pill, font=f_pill) + 60
d.rounded_rectangle([LX, top, LX + pw, top + ph], radius=ph // 2, outline=ACC, width=3)
d.text((LX + 30, top + ph / 2), pill, font=f_pill, fill=ACC, anchor='lm')
y1 = top + ph + 36
d.text((LX - 5, y1), line1, font=f_l1, fill=(246, 249, 255), anchor='lt')

y2 = y1 + l1h + 16                                # line 2: vertical gradient + soft glow
tm = Image.new('L', (W, H), 0)
ImageDraw.Draw(tm).text((LX - 5, y2), line2, font=f_l2, fill=255, anchor='lt')
tb = tm.getbbox()
t = np.clip((np.arange(H)[:, None] - tb[1]) / (tb[3] - tb[1]), 0, 1)[..., None]
g = np.array(GRAD_TOP, np.float32) * (1 - t) + np.array(GRAD_BOT, np.float32) * t
gi = Image.fromarray(np.repeat(g, W, axis=1).astype(np.uint8)).convert('RGBA'); gi.putalpha(tm)
glow = Image.new('RGBA', (W, H), GRAD_BOT + (0,))
glow.putalpha(tm.filter(ImageFilter.GaussianBlur(22)).point(lambda v: int(v * 0.8)))
img.alpha_composite(glow); img.alpha_composite(gi)

d = ImageDraw.Draw(img)
ly = tb[3] + 46
d.rectangle([LX, ly, LX + 150, ly + 6], fill=ACC)
# features as solid blue labels: plain text over the bright tabletop was hard to read
f_chip = f('BarlowCondensed-SemiBold.ttf', 32)
cx, cy, chh = LX, ly + 34, 54
for lab in ('Home Assistant', 'Apple HomeKit', 'Bluetooth proxy', None, 'MQTT', 'SIP phone', 'Weather', 'Browser UI', 'No cloud'):
    if lab is None:                                                   # second row
        cx, cy = LX, cy + chh + 16
        continue
    cw = d.textlength(lab, font=f_chip) + 40
    sh_ = Image.new('RGBA', (W, H), (0, 0, 0, 0))                     # soft shadow under each label
    ImageDraw.Draw(sh_).rounded_rectangle([cx, cy + 4, cx + cw, cy + chh + 4], radius=chh // 2, fill=(0, 10, 30, 110))
    img.alpha_composite(sh_.filter(ImageFilter.GaussianBlur(6)))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([cx, cy, cx + cw, cy + chh], radius=chh // 2, fill=(37, 128, 245))
    d.text((cx + cw / 2, cy + chh / 2), lab, font=f_chip, fill=(255, 255, 255), anchor='mm')
    cx += cw + 14
img.convert('RGB').save(out, quality=90)
print(out)
