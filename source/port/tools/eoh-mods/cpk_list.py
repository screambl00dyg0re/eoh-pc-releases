# SPDX-License-Identifier: GPL-2.0-or-later
# Lists the files inside a CRI .cpk archive (read only).
#   python -I cpk_list.py ARCHIVE.cpk [substring]
# Prints: directory/name, stored size, unpacked size, offset in the archive.
import struct, sys

def utf_decrypt(b):
    if b[:4] == b'@UTF':
        return b
    m, t, out = 0x655f, 0x4115, bytearray(len(b))
    for i, c in enumerate(b):
        out[i] = c ^ (m & 0xff)
        m = (m * t) & 0xffffffff
    return bytes(out)

def utf_rows(b):
    b = utf_decrypt(b)
    assert b[:4] == b'@UTF', 'not a @UTF table'
    size, rows_off, str_off, data_off, name_off, ncol, rowlen, nrows = struct.unpack('>IIIIIHHI', b[4:32])
    base = 8
    def cstr(o):
        o += base + str_off
        return b[o:b.index(b'\0', o)].decode('utf-8', 'replace')
    cols, p = [], 32
    fmt = {0: ('>B', 1), 1: ('>b', 1), 2: ('>H', 2), 3: ('>h', 2), 4: ('>I', 4), 5: ('>i', 4),
           6: ('>Q', 8), 7: ('>q', 8), 8: ('>f', 4)}
    def read(t, p):
        if t in fmt:
            f, n = fmt[t]
            return struct.unpack(f, b[p:p + n])[0], n
        if t == 0xA:
            return cstr(struct.unpack('>I', b[p:p + 4])[0]), 4
        if t == 0xB:
            o, n = struct.unpack('>II', b[p:p + 8])
            return (o, n), 8
        raise ValueError(t)
    for _ in range(ncol):
        flags = b[p]; name = cstr(struct.unpack('>I', b[p + 1:p + 5])[0]); p += 5
        storage, typ = flags & 0xf0, flags & 0x0f
        const = None
        if storage == 0x30:
            const, n = read(typ, p); p += n
        cols.append((name, storage, typ, const))
    rows = []
    for r in range(nrows):
        p = base + rows_off + r * rowlen
        row = {}
        for name, storage, typ, const in cols:
            if storage == 0x50:
                row[name], n = read(typ, p); p += n
            elif storage == 0x30:
                row[name] = const
            else:
                row[name] = None
        rows.append(row)
    return rows

def listing(path):
    with open(path, 'rb') as f:
        head = f.read(0x800)
        assert head[:4] == b'CPK ', 'not a CPK archive'
        n = struct.unpack('<I', head[8:12])[0]
        f.seek(0x10); hdr = utf_rows(f.read(n))[0]
        toc = hdr.get('TocOffset')
        if not toc:
            return hdr, []
        f.seek(toc); t = f.read(16); n = struct.unpack('<I', t[8:12])[0]
        files = utf_rows(f.read(n))
        base = min(toc, hdr.get('ContentOffset') or toc)
        for e in files:
            e['Abs'] = base + e['FileOffset']
        return hdr, files

def crilayla(src):
    """Unpacks CRI's CRILAYLA compression (a backwards bit stream; the first 0x100 bytes stored plain)."""
    assert src[:8] == b'CRILAYLA'
    size, hdr_off = struct.unpack('<II', src[8:16])
    out = bytearray(size + 0x100)
    out[0:0x100] = src[hdr_off + 0x10:hdr_off + 0x110]
    pos = len(src) - 0x100 - 1
    pool = left = 0
    end = 0x100 + size - 1
    done = 0
    def bits(n):
        nonlocal pos, pool, left
        v = got = 0
        while got < n:
            if left == 0:
                pool = src[pos]; left = 8; pos -= 1
            take = min(left, n - got)
            v = (v << take) | ((pool >> (left - take)) & ((1 << take) - 1))
            left -= take; got += take
        return v
    while done < size:
        if bits(1):
            ref = end - done + bits(13) + 3
            length = 3
            for w in (2, 3, 5, 8):
                level = bits(w); length += level
                if level != (1 << w) - 1:
                    break
            else:
                while True:
                    level = bits(8); length += level
                    if level != 255:
                        break
            for _ in range(length):
                out[end - done] = out[ref]; ref -= 1; done += 1
        else:
            out[end - done] = bits(8); done += 1
    return bytes(out)

def extract(path, entry):
    with open(path, 'rb') as f:
        f.seek(entry['Abs']); data = f.read(entry['FileSize'])
    return crilayla(data) if data[:8] == b'CRILAYLA' else data

if __name__ == '__main__':
    if len(sys.argv) > 3 and sys.argv[1] == '--extract':
        # python -I cpk_list.py --extract ARCHIVE.cpk dir/name OUTFILE
        hdr, files = listing(sys.argv[2])
        e = next(e for e in files if f"{e.get('DirName') or ''}/{e.get('FileName')}" == sys.argv[3])
        open(sys.argv[4], 'wb').write(extract(sys.argv[2], e))
        print('wrote', sys.argv[4]); sys.exit()
    hdr, files = listing(sys.argv[1])
    want = sys.argv[2].lower() if len(sys.argv) > 2 else ''
    print(f"{len(files)} files, align {hdr.get('Align')}")
    for e in files:
        name = f"{e.get('DirName') or ''}/{e.get('FileName')}"
        if want in name.lower():
            print(name, e.get('FileSize'), e.get('ExtractSize'), hex(e['Abs']))
