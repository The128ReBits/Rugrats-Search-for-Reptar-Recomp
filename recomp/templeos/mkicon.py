"""Turns a picture into the game's TempleOS icon (icon.txt: one line per picture row, one hex digit = TempleOS colour per pixel).
usage: python mkicon.py <picture> [width]   (needs Pillow and numpy; width a multiple of 8, at most 160)"""
import os, sys
from PIL import Image, ImageEnhance, ImageFilter
import numpy as np
H = os.path.dirname(os.path.abspath(__file__)); W = int(sys.argv[2]) if len(sys.argv) > 2 else 128
assert W % 8 == 0
# TempleOS's 16 standard colours
PAL = np.array([[0,0,0],[0,0,170],[0,170,0],[0,170,170],[170,0,0],[170,0,170],[170,85,0],[170,170,170],
                [85,85,85],[85,85,255],[85,255,85],[85,255,255],[255,85,85],[255,85,255],[255,255,85],[255,255,255]], float)
im = Image.open(sys.argv[1]).convert('RGB'); h = round(im.height * W / im.width)
im = im.resize((W, h), Image.LANCZOS).filter(ImageFilter.UnsharpMask(1, 90, 0)); im = ImageEnhance.Color(im).enhance(1.15)
a = np.asarray(im).astype(float); out = np.zeros((h, W), np.uint8)
wt = np.array([.30, .45, .25]); B = np.array([[0,8,2,10],[12,4,14,6],[3,11,1,9],[15,7,13,5]]) / 16.0
# ordered dither between the best pair of colours: steadier than error diffusion at this size
pairs = [(i, j, k / 4) for i in range(16) for j in range(i, 16) for k in ((0,) if i == j else (1, 2, 3))]
mix = np.array([PAL[i] * (1 - t) + PAL[j] * t for i, j, t in pairs]); rough = np.array([((PAL[i] - PAL[j])**2 @ wt) * (t * (1 - t)) for i, j, t in pairs])
for y in range(h):
    for x in range(W):
        d = ((mix - a[y, x])**2) @ wt + .16 * rough; i, j, t = pairs[int(d.argmin())]
        out[y, x] = j if t > B[y % 4, x % 4] else i
open(os.path.join(H, 'icon.txt'), 'w', newline='\n').write('\n'.join(''.join('%x' % c for c in r) for r in out) + '\n')
print(W, h)
