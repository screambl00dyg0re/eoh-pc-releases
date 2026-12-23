"""memscan.py: a small value scanner for the running game (spartanport-probe), for finding
variables such as the match timer (Windows; reads and writes another process's memory).

  python memscan.py first f32|i32 LO HI NAME     values in [LO, HI] in all writable memory
  python memscan.py next  NAME LO HI             keep candidates now in [LO, HI]
  python memscan.py delta NAME MIN MAX           keep candidates that changed by MIN..MAX since last
  python memscan.py show  NAME [N]               list up to N candidates with current values
  python memscan.py write f32|i32 ADDRESS VALUE  write one value

Candidate sets are kept in C:/eoh-pc/work/memscan/NAME.npz (addresses, kind, last values).
"""
import ctypes
import ctypes.wintypes as wt
import os
import sys

import numpy as np

STORE = "C:/eoh-pc/work/memscan"
PROCESS_VM_READ, PROCESS_VM_WRITE, PROCESS_VM_OPERATION, PROCESS_QUERY_INFORMATION = 0x10, 0x20, 0x8, 0x400
MEM_COMMIT = 0x1000
WRITABLE = {0x04, 0x40}  # PAGE_READWRITE, PAGE_EXECUTE_READWRITE
k32 = ctypes.WinDLL("kernel32", use_last_error=True)


class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", wt.DWORD), ("PartitionId", wt.WORD), ("RegionSize", ctypes.c_size_t),
                ("State", wt.DWORD), ("Protect", wt.DWORD), ("Type", wt.DWORD)]


k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                  ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.argtypes = k32.ReadProcessMemory.argtypes
k32.OpenProcess.restype = wt.HANDLE


def game_pid():
    out = os.popen('tasklist /FI "IMAGENAME eq spartanport-probe.exe" /FO CSV /NH').read()
    for line in out.splitlines():
        parts = line.strip('"').split('","')
        if parts and parts[0].lower() == "spartanport-probe.exe":
            return int(parts[1])
    sys.exit("spartanport-probe.exe is not running")


def open_game(write=False):
    access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | (PROCESS_VM_WRITE | PROCESS_VM_OPERATION if write else 0)
    h = k32.OpenProcess(access, False, game_pid())
    if not h:
        sys.exit(f"OpenProcess failed ({ctypes.get_last_error()})")
    return h


def regions(h):
    address, mbi = 0, MBI()
    while k32.VirtualQueryEx(h, ctypes.c_void_p(address), ctypes.byref(mbi), ctypes.sizeof(mbi)):
        base, size = mbi.BaseAddress or 0, mbi.RegionSize
        if mbi.State == MEM_COMMIT and (mbi.Protect & 0xff) in WRITABLE and not mbi.Protect & 0x100:
            yield base, size
        address = base + size
        if address >= 0x7fffffff0000:
            break


def read(h, address, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(address), buf, size, ctypes.byref(got)):
        return None
    return buf.raw[:got.value]


def dtype(kind):
    return {"f32": np.float32, "i32": np.int32}[kind]


def save(name, addresses, kind, values):
    os.makedirs(STORE, exist_ok=True)
    np.savez(f"{STORE}/{name}.npz", addresses=addresses, kind=kind, values=values)


def load(name):
    z = np.load(f"{STORE}/{name}.npz")
    return z["addresses"], str(z["kind"]), z["values"]


def read_many(h, addresses, kind):
    """Current values at the candidate addresses (NaN/-2^31 when unreadable), page by page."""
    t = dtype(kind)
    out = np.full(len(addresses), np.nan if kind == "f32" else np.iinfo(np.int32).min, dtype=t)
    if not len(addresses):
        return out
    pages = addresses >> 12
    starts = np.flatnonzero(np.r_[True, pages[1:] != pages[:-1]])
    ends = np.r_[starts[1:], len(addresses)]
    for s, e in zip(starts, ends):
        page = int(pages[s]) << 12
        raw = read(h, page, 0x1000)
        if raw is None:
            continue
        arr = np.frombuffer(raw, dtype=t)
        out[s:e] = arr[(addresses[s:e] - page) // 4]
    return out


def first(kind, lo, hi, name):
    h = open_game()
    t, found, total = dtype(kind), [], 0
    for base, size in regions(h):
        for off in range(0, size, 64 << 20):
            n = min(64 << 20, size - off)
            raw = read(h, base + off, n)
            if raw is None:
                continue
            total += len(raw)
            arr = np.frombuffer(raw[: len(raw) // 4 * 4], dtype=t)
            hit = np.flatnonzero((arr >= lo) & (arr <= hi))
            if len(hit):
                found.append(np.uint64(base + off) + hit.astype(np.uint64) * np.uint64(4))
    addresses = np.concatenate(found) if found else np.zeros(0, np.uint64)
    save(name, addresses, kind, read_many(h, addresses, kind))
    print(f"scanned {total / 2**20:.0f} MiB, {len(addresses)} candidates")


def keep(name, test):
    addresses, kind, last = load(name)
    h = open_game()
    now = read_many(h, addresses, kind)
    mask = test(now, last)
    save(name, addresses[mask], kind, now[mask])
    print(f"{mask.sum()} of {len(addresses)} candidates kept")


def show(name, n=40):
    addresses, kind, last = load(name)
    now = read_many(open_game(), addresses, kind)
    for a, v in list(zip(addresses, now))[:n]:
        print(f"0x{int(a):x} {v}")
    print(f"{len(addresses)} candidates")


def snapdump(directory, lo, hi):
    """Saves writable memory in [lo, hi) to DIRECTORY (one file per region), for snapdiff."""
    import json
    os.makedirs(directory, exist_ok=True)
    for f in os.listdir(directory):
        os.remove(os.path.join(directory, f))
    h, index, total = open_game(), [], 0
    for base, size in regions(h):
        if base + size <= lo or base >= hi:
            continue
        name, got = f"{base:x}.bin", 0
        with open(os.path.join(directory, name), "wb") as f:
            for off in range(0, size, 64 << 20):
                raw = read(h, base + off, min(64 << 20, size - off))
                if raw is None:
                    raw = bytes(min(64 << 20, size - off))
                f.write(raw); got += len(raw)
        index.append([base, got, name])
        total += got
    with open(os.path.join(directory, "index.json"), "w") as f:
        json.dump(index, f)
    print(f"saved {total / 2**20:.0f} MiB in {len(index)} regions")


def snapdiff(directory, kind, dmin, dmax, name):
    """Candidates whose value now minus the snapshot value is in [dmin, dmax]."""
    import json
    h, t = open_game(), dtype(kind)
    found, before, after = [], [], []
    for base, size, fname in json.load(open(os.path.join(directory, "index.json"))):
        mm = np.memmap(os.path.join(directory, fname), dtype=t, mode="r", shape=(size // 4,))
        for off in range(0, size, 64 << 20):
            n = min(64 << 20, size - off) // 4
            raw = read(h, base + off, n * 4)
            if raw is None:
                continue
            new = np.frombuffer(raw, dtype=t)
            old = np.asarray(mm[off // 4: off // 4 + n])
            with np.errstate(all="ignore"):
                d = new.astype(np.float64) - old.astype(np.float64)
            hit = np.flatnonzero((d >= dmin) & (d <= dmax))
            if len(hit):
                found.append(np.uint64(base + off) + hit.astype(np.uint64) * np.uint64(4))
                before.append(old[hit]); after.append(new[hit])
    addresses = np.concatenate(found) if found else np.zeros(0, np.uint64)
    save(name, addresses, kind, np.concatenate(after) if after else np.zeros(0, t))
    if found:
        deltas = (np.concatenate(after).astype(np.float64) - np.concatenate(before).astype(np.float64))
        vals, counts = np.unique(np.round(deltas, 3), return_counts=True)
        top = sorted(zip(counts, vals), reverse=True)[:8]
        print("most common changes:", ", ".join(f"{v:g} x{c}" for c, v in top))
    print(f"{len(addresses)} candidates")


def image_base(h):
    """The eboot's code segment: the largest execute-read region (image offsets = Ghidra addresses)."""
    address, mbi, best = 0, MBI(), (0, 0)
    while k32.VirtualQueryEx(h, ctypes.c_void_p(address), ctypes.byref(mbi), ctypes.sizeof(mbi)):
        base, size = mbi.BaseAddress or 0, mbi.RegionSize
        if mbi.State == MEM_COMMIT and (mbi.Protect & 0xff) == 0x20 and size > best[1] and base < 0x7f0000000000:
            best = (base, size)
        address = base + size
        if address >= 0x7fffffff0000:
            break
    return best[0]


def pointers(target, span):
    """Qwords anywhere in writable memory that point into [target - span, target]."""
    h = open_game()
    base = image_base(h)
    print(f"image base 0x{base:x}")
    for rbase, size in regions(h):
        for off in range(0, size, 64 << 20):
            n = min(64 << 20, size - off)
            raw = read(h, rbase + off, n)
            if raw is None:
                continue
            arr = np.frombuffer(raw[: len(raw) // 8 * 8], dtype=np.uint64)
            for i in np.flatnonzero((arr <= target) & (arr >= target - span)):
                at = rbase + off + int(i) * 8
                where = f" (image offset 0x{at - base:x})" if 0 <= at - base < 0x3000000 else ""
                print(f"0x{at:x}{where} -> 0x{int(arr[i]):x} (+0x{target - int(arr[i]):x})")


def hold(image_offset, normal, value, seconds):
    """Keeps an f32 at image base + offset at VALUE whenever the game sets it back to NORMAL."""
    import time
    h = open_game(write=True)
    address = image_base(h) + image_offset
    want = np.array([value], np.float32).tobytes()
    end, changes = time.time() + seconds, 0
    print(f"holding 0x{address:x} at {value} (instead of {normal}) for {seconds:.0f} s")
    while time.time() < end:
        raw = read(h, address, 4)
        if raw is None:
            break
        if abs(np.frombuffer(raw, np.float32)[0] - normal) < 1e-6:
            k32.WriteProcessMemory(h, ctypes.c_void_p(address), want, 4, None)
            changes += 1
        time.sleep(0.01)
    print(f"done, set {changes} times")


def write(kind, address, value):
    h = open_game(write=True)
    data = np.array([value], dtype=dtype(kind)).tobytes()
    ok = k32.WriteProcessMemory(h, ctypes.c_void_p(address), data, len(data), None)
    print("written" if ok else f"failed ({ctypes.get_last_error()})")


if __name__ == "__main__":
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == "first":
        first(args[0], float(args[1]), float(args[2]), args[3])
    elif cmd == "next":
        lo, hi = float(args[1]), float(args[2])
        keep(args[0], lambda now, last: (now >= lo) & (now <= hi))
    elif cmd == "delta":
        lo, hi = float(args[1]), float(args[2])
        keep(args[0], lambda now, last: ((now - last) >= lo) & ((now - last) <= hi))
    elif cmd == "show":
        show(args[0], int(args[1]) if len(args) > 1 else 40)
    elif cmd == "snapdump":
        snapdump(args[0], int(args[1], 16), int(args[2], 16))
    elif cmd == "snapdiff":
        snapdiff(args[0], args[1], float(args[2]), float(args[3]), args[4])
    elif cmd == "hold":
        hold(int(args[0], 16), float(args[1]), float(args[2]), float(args[3]))
    elif cmd == "ptrs":
        pointers(int(args[0], 16), int(args[1], 16))
    elif cmd == "write":
        write(args[0], int(args[1], 16), float(args[2]))
    else:
        sys.exit(__doc__)
