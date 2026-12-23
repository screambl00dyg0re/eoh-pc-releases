"""Exact-zero runs in a recorded port mix that sit between sound (dropouts).
Usage: python zeros.py FILE CHANNELS [min_ms]"""
import sys
import numpy as np

path, ch = sys.argv[1], int(sys.argv[2])
min_ms = float(sys.argv[3]) if len(sys.argv) > 3 else 15
a = np.fromfile(path, dtype=np.float32)
a = a[: len(a) // ch * ch].reshape(-1, ch)
B = 256
n = len(a) // B
blocks = a[: n * B].reshape(n, B, ch)
zero = (np.abs(blocks).max(axis=(1, 2)) < 1e-4)
rms = np.sqrt((blocks ** 2).mean(axis=(1, 2)))
runs = []
i = 0
while i < n:
    if zero[i]:
        j = i
        while j < n and zero[j]:
            j += 1
        before = rms[max(0, i - 8):i].mean() if i else 0
        after = rms[j:j + 8].mean() if j < n else 0
        ms = (j - i) * B / 48
        if ms >= min_ms and before > 0.01 and after > 0.01:
            runs.append((i * B / 48000, ms, before, after))
        i = j
    else:
        i += 1
print(f'{path}: {n * B / 48000:.1f} s, {len(runs)} dropouts of {min_ms:g} ms or more between sound')
lengths = [r[1] for r in runs]
if runs:
    print(f'  lengths: min {min(lengths):.0f} ms, median {np.median(lengths):.0f} ms, max {max(lengths):.0f} ms')
for t, ms, b, a_ in runs[:60]:
    print(f'  {t:8.2f} s  {ms:6.0f} ms   level before {b:.3f} after {a_:.3f}')
