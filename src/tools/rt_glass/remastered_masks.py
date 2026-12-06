# Glass masks fitted to Thief Gold Remastered's window textures (thiefee's
# fam/city/*.dds, fam/temple/window.dds) -- the same layouts as the stock
# textures, drawn on an 8x8 grid: where the window's glass is (white), not
# its frame or the wall about it. Writes <name>.png beside this script.
#   python3 remastered_masks.py [out-dir]
import os, sys
import numpy as np
from PIL import Image

S = 256
yy, xx = np.mgrid[0:S, 0:S]
X = (xx + 0.5) / S * 8
Y = (yy + 0.5) / S * 8

def rect(x0, y0, x1, y1):
    return (X >= x0) & (X <= x1) & (Y >= y0) & (Y <= y1)

def arch(x0, y0, x1, y1):
    # a round arch: its top a half circle
    r = (x1 - x0) / 2; cx = (x0 + x1) / 2; cy = y0 + r
    return rect(x0, cy, x1, y1) | (((X - cx) ** 2 + (Y - cy) ** 2 <= r * r) & (Y <= cy))

def parch(x0, ytop, x1, yspring, y1):
    # a pointed arch: its apex at ytop, its sides straight from yspring down
    half = (x1 - x0) / 2; h = yspring - ytop
    R = (half * half + h * h) / (2 * half)
    left = (X - (x0 + R)) ** 2 + (Y - yspring) ** 2 <= R * R
    right = (X - (x1 - R)) ** 2 + (Y - yspring) ** 2 <= R * R
    return rect(x0, yspring, x1, y1) | (left & right & (Y <= yspring) & (X >= x0) & (X <= x1))

def gable(x0, ytop, x1, yspring, y1):
    # straight sides up to a point
    cx = (x0 + x1) / 2
    t = np.clip((yspring - Y) / max(yspring - ytop, 1e-6), 0, 1)
    tri = (Y <= yspring) & (Y >= ytop) & (np.abs(X - cx) <= (1 - t) * (x1 - x0) / 2)
    return rect(x0, yspring, x1, y1) | tri

def ellipse(cx, cy, rx, ry):
    return ((X - cx) / rx) ** 2 + ((Y - cy) / ry) ** 2 <= 1

two_pointed = parch(1.55, 2.0, 3.55, 3.0, 6.7) | parch(4.55, 2.0, 6.55, 3.0, 6.7)
cfwin = (parch(1.55, 3.0, 3.75, 3.5, 6.07) | parch(4.4, 3.0, 6.6, 3.5, 6.07) |
         ellipse(2.77, 2.17, 1.2, 0.4) | ellipse(5.57, 2.17, 1.2, 0.4))
masks = {
    'fam/city/win1': two_pointed, 'fam/city/win1l': two_pointed,
    'fam/city/win11': two_pointed, 'fam/city/win11l': two_pointed,
    'fam/city/win2': gable(2.75, 0.97, 5.3, 1.8, 7.7),
    'fam/city/win3': parch(2.55, 1.8, 5.43, 2.4, 5.85),
    'fam/city/win31': parch(3.07, 1.25, 5.1, 2.1, 6.8), 'fam/city/win31l': parch(3.07, 1.25, 5.1, 2.1, 6.8),
    'fam/city/win5': arch(3.0, 1.55, 5.03, 6.8), 'fam/city/win5l': arch(3.0, 1.55, 5.03, 6.8),
    'fam/city/win51': arch(3.0, 1.55, 5.03, 6.8), 'fam/city/win51l': arch(3.0, 1.55, 5.03, 6.8),
    'fam/city/win52': arch(3.0, 3.05, 5.03, 6.35), 'fam/city/win52l': arch(3.0, 3.05, 5.03, 6.35),
    'fam/temple/window': parch(2.45, 1.15, 5.2, 1.75, 5.95),
    'fam/city/cfwinf01': cfwin, 'fam/city/cfwinl01': cfwin,
    'fam/city/win32': rect(0.6, 1.1, 7.4, 7.0), 'fam/city/win32l': rect(0.6, 1.1, 7.4, 7.0),
    'fam/city/win322': rect(2.1, 0.4, 5.85, 7.5), 'fam/city/win322l': rect(2.1, 0.4, 5.85, 7.5),
    'fam/city/win323': rect(0.5, 0.55, 7.45, 7.1), 'fam/city/win323l': rect(0.5, 0.55, 7.45, 7.1),
    'fam/city/win326l': rect(3.0, 0.57, 5.0, 5.0),
    'fam/city/win4': rect(3.1, 0.43, 4.93, 7.5),
    'fam/city/win6': rect(3.0, 1.25, 5.1, 6.5),
    'fam/city/winwd64': rect(0.5, 0.55, 2.25, 7.5) | rect(3.1, 0.55, 4.9, 7.5) | rect(5.75, 0.55, 7.5, 7.5),
    'fam/city/winwl64': rect(0.5, 0.55, 2.25, 7.5) | rect(3.1, 0.55, 4.9, 7.5) | rect(5.75, 0.55, 7.5, 7.5),
    'fam/city/winwd264': rect(0.83, 0.9, 3.55, 7.35) | rect(4.4, 0.9, 7.1, 7.35),
    'fam/city/winwl264': rect(0.83, 0.9, 3.55, 7.35) | rect(4.4, 0.9, 7.1, 7.35),
}

out = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))
for k, m in masks.items():
    name = k.lower().replace('/', '_') + '.png'
    Image.fromarray((m * 255).astype(np.uint8), 'L').save(os.path.join(out, name), optimize=True)
print(len(masks), 'masks')
