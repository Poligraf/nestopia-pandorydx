#!/usr/bin/env python3
# Picture check for the whole-number scale: every source pixel must have become an exact n x n block, the picture must be
# centred, and everything outside it black. Usage: check_scaling.py <shot.ppm> <n>   (<shot.ppm>.src is the game's picture)
import sys
import numpy as np

def ppm(path):
    d = open(path, 'rb').read()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return np.frombuffer(parts[3], dtype=np.uint8).reshape(h, w, 3)

shot, src, n = ppm(sys.argv[1]), ppm(sys.argv[1] + '.src'), int(sys.argv[2])
H, W = shot.shape[:2]; h, w = src.shape[:2]
pw, ph = w * n, h * n
x0, y0 = (W - pw) // 2, (H - ph) // 2
expect = np.repeat(np.repeat(src, n, axis=0), n, axis=1)
ok = True
if not np.array_equal(shot[y0:y0 + ph, x0:x0 + pw], expect):
    bad = int((shot[y0:y0 + ph, x0:x0 + pw] != expect).any(axis=2).sum())
    print('FAIL: %d pixels of the %dx%d picture are not the %dx scaled source' % (bad, pw, ph, n)); ok = False
mask = np.ones((H, W), bool); mask[y0:y0 + ph, x0:x0 + pw] = False
if shot[mask].any():
    print('FAIL: the border is not black'); ok = False
if len(np.unique(src.reshape(-1, 3), axis=0)) < 3:
    print('FAIL: the source picture has fewer than 3 colours (test would prove little)'); ok = False
print('%s: %dx%d screen, source %dx%d, integer %dx = %dx%d at (%d,%d), %d source colours' %
      ('OK' if ok else 'FAILED', W, H, w, h, n, pw, ph, x0, y0, len(np.unique(src.reshape(-1, 3), axis=0))))
sys.exit(0 if ok else 1)
