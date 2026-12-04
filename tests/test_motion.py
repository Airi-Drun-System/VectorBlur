"""CPU reference of the GPU block matcher. Requires NumPy and OpenCV (tests only)."""
import numpy as np
import cv2

rng = np.random.default_rng(42)
a = cv2.GaussianBlur(rng.random((128, 160), dtype=np.float32), (0, 0), 1.2)
a = (a - a.min()) / (a.max() - a.min())
coarse_offsets = np.array([(x, y) for y in range(-2, 3) for x in range(-2, 3)])
fine_offsets = np.array([(x, y) for y in (-2, 0, 2) for x in (-2, 0, 2)])

def sample(t, p, off, offsets):
    x, y = p; dx, dy = off
    return t[np.clip(y + dy + offsets[:, 1], 0, t.shape[0] - 1), np.clip(x + dx + offsets[:, 0], 0, t.shape[1] - 1)]

def match(now, old, p, offsets, candidates, penalty):
    c = sample(now, p, (0, 0), offsets)
    best = (0, 0)
    zero = float(np.mean(abs(c - sample(old, p, best, offsets))))
    err = zero
    for q in candidates:
        val = float(np.mean(abs(c - sample(old, p, q, offsets)))) + penalty * np.hypot(*q)
        if val < err:
            err, best = val, q
    return best, zero, err

for dx, dy in [(0, 0), (2, 0), (0, 3), (4, -2), (8, 0), (12, 3), (15, 15)]:
    b = np.roll(a, (dy, dx), (0, 1))
    ca = cv2.resize(a, (40, 32), interpolation=cv2.INTER_AREA)
    cb = cv2.resize(b, (40, 32), interpolation=cv2.INTER_AREA)
    hits = []
    for y in range(24, 104, 8):
        for x in range(24, 136, 8):
            p = (x + 2, y + 2); cp = (x // 4 + 1, y // 4 + 1)
            guess, z, _ = match(cb, ca, cp, coarse_offsets, ((i, j) for j in range(-4, 5) for i in range(-4, 5)), .0001)
            if z <= .0015: guess = (0, 0)
            candidates = [(i, j) for j in range(-3, 4) for i in range(-3, 4)]
            if guess != (0, 0):
                candidates.extend(tuple(np.clip((guess[0]*4+i, guess[1]*4+j), -15, 15)) for j in range(-3, 4) for i in range(-3, 4))
            best, z, _ = match(b, a, p, fine_offsets, candidates, .00035)
            if z < .006: best = (0, 0)
            hits.append(best == (-dx, -dy))
    rate = np.mean(hits)
    print(f'Synthetic translation ({dx*4:+3d}, {dy*4:+3d}) full-res pixels: {rate:.1%} exact vectors ({len(hits)} tiles)')
    assert rate >= (1 if dx == dy == 0 else .90)
print('PASS: synthetic translation tests, including no movement. Not a GPU or Windows integration test.')
