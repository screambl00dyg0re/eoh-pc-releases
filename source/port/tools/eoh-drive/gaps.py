"""Finds short holes in a port's recorded mix: 256-frame blocks of near-silence between loud blocks.
Usage: python gaps.py FILE CHANNELS [start_seconds]"""
import sys
import numpy as np

path, ch = sys.argv[1], int(sys.argv[2])
start = float(sys.argv[3]) if len(sys.argv) > 3 else 0
a = np.fromfile(path, dtype=np.float32)
a = a[: len(a) // ch * ch].reshape(-1, ch)
a = a[int(start * 48000):]
B = 256
n = len(a) // B
blocks = a[: n * B].reshape(n, B, ch)
rms = np.sqrt((blocks ** 2).mean(axis=(1, 2)))
peak = np.abs(blocks).max(axis=(1, 2))
print(f'{path}: {len(a)/48000:.1f} s analysed, mean rms {rms.mean():.4f}')
# per-second loudness
secs = rms[: len(rms) // 187 * 187].reshape(-1, 187).mean(axis=1)
print('rms per second:', ' '.join(f'{v:.3f}' for v in secs[-60:]))
# holes: block with peak < 1e-4 while the blocks 1-3 before and after average loud
holes = []
for i in range(3, n - 3):
    if peak[i] < 1e-4 and rms[i - 3:i].mean() > 0.02 and rms[i + 1:i + 4].mean() > 0.02:
        holes.append(i)
print(f'{len(holes)} short holes (silent block between loud ones)')
for i in holes[:30]:
    print(f'  at {start + i * B / 48000:8.3f} s  before {rms[i-3:i].mean():.3f} after {rms[i+1:i+4].mean():.3f}')
# sudden drops: loud block followed by a block 30 dB quieter
drops = [i for i in range(1, n) if rms[i - 1] > 0.05 and rms[i] < rms[i - 1] * 0.03]
print(f'{len(drops)} sudden drops of 30 dB or more within 5 ms')
for i in drops[:30]:
    print(f'  at {start + i * B / 48000:8.3f} s  {rms[i-1]:.3f} -> {rms[i]:.4f}')
