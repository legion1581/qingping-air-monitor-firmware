#!/usr/bin/env python3
"""Build docs/images/tour.gif from screen grabs taken on the monitor (720x720).

usage: make_tour.py FRAMES_DIR OUT.gif
FRAMES_DIR holds the stills and the animation bursts named in SCENES (.png or .ppm), grabbed every
~50 ms with drmgrab while the touch (or the page cycling) ran. The UI's animations were slowed 5x
for it by a temporary script (it scales Element.animate, setTimeout and CSS times), so 2 cs per
frame plays them close to real speed; set (a native scroll) is real time. The same script supplies
the demo content: the caller, the message and the rain are made up, and "Home Wi-Fi" stands in for
the network's name.
"""
import os, sys
from PIL import Image

FR, OUT = sys.argv[1], sys.argv[2]
W = H = 480                              # the screen, full frame, no captions


def load(name):
    for ext in ('.png', '.ppm'):
        p = os.path.join(FR, name + ext)
        if os.path.exists(p):
            return Image.open(p).convert('RGB').resize((W, H), Image.LANCZOS)
    raise SystemExit('missing frame ' + name)


def seq(prefix, a, b, step=1):
    return ['%s_%03d' % (prefix, i) for i in range(a, b + 1, step)]


# (frame names, centiseconds per frame, centiseconds on the last frame)
SCENES = [
    (['air'], 170, 170),                # air page
    (seq('card', 6, 31), 2, 110),       # tap a reading: it moves into the big tile
    (seq('swipe', 6, 43), 2, 2),        # swipe to the weather page
    (seq('rain', 0, 59), 3, 3),         # rain over the forecast
    (seq('cube', 61, 129, 2), 2, 90),   # page cycling, Cube
    (['msg'], 190, 190),                # a message from Home Assistant
    (['thist'], 190, 190),              # history, indoor and outdoor
    (['incoming'], 190, 190),           # a call
    (['active'], 120, 120),
    (seq('set', 4, 80, 2), 4, 80),      # settings, scrolling
    (['bt0'], 200, 200),                # Bluetooth, with the proxy for Home Assistant
    (['saver_readings'], 130, 130),     # screen savers
    (['saver_analog'], 130, 130),
    (['saver_glow'], 130, 130),
]

frames = []
for names, cs, last in SCENES:
    for k, n in enumerate(names):
        frames.append((load(n), last if k == len(names) - 1 else cs))

pal = [im.quantize(colors=255, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE) for im, _ in frames]
pal[0].save(OUT, save_all=True, append_images=pal[1:], duration=[cs * 10 for _, cs in frames], loop=0, optimize=True, disposal=1)
import shutil, subprocess
if shutil.which('gifsicle'):                 # ~6 MB -> ~3.7 MB, no visible loss
    subprocess.run(['gifsicle', '-b', '-O3', '--lossy=40', '--no-warnings', OUT], check=True)
print(OUT, len(frames), 'frames', os.path.getsize(OUT) // 1024, 'KiB')
