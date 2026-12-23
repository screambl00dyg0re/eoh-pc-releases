# SPDX-License-Identifier: GPL-2.0-or-later
# Packs a folder of loose game files into a CRI .cpk archive laid out like the game's own
# (CpkMode 1: a file-name table only, files stored uncompressed, 0x800 alignment, sorted by the
# upper-case full path). The header and table columns are copied from one of the game's archives.
#   python -I cpk_pack.py SOURCE_DIR OUT.cpk TEMPLATE.cpk  (TEMPLATE: any .cpk from the game's data/sim)
# SOURCE_DIR holds files at their game paths, e.g. SOURCE_DIR/data/ui/cmn/PS4/cmn_button00.xfbin.
import os, struct, sys

ALIGN = 0x800
SIZES = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 8, 7: 8, 8: 4, 0xA: 4, 0xB: 8}
FMT = {0: '>B', 1: '>b', 2: '>H', 3: '>h', 4: '>I', 5: '>i', 6: '>Q', 7: '>q', 8: '>f'}

def schema(b):
    """Column list [(name, flags, const)] of a plain @UTF table, plus its table name."""
    assert b[:4] == b'@UTF', 'encrypted tables are not supported as templates'
    _, rows_off, str_off, data_off, name_off, ncol, rowlen, nrows = struct.unpack('>IIIIIHHI', b[4:32])
    def cstr(o):
        o += 8 + str_off
        return b[o:b.index(b'\0', o)].decode()
    cols, p = [], 32
    for _ in range(ncol):
        flags = b[p]; name = cstr(struct.unpack('>I', b[p + 1:p + 5])[0]); p += 5
        const = None
        if flags & 0xf0 == 0x30:
            typ = flags & 0xf
            if typ == 0xA:
                const = cstr(struct.unpack('>I', b[p:p + 4])[0])
            elif typ == 0xB:
                const = (0, 0)
            else:
                const = struct.unpack(FMT[typ], b[p:p + SIZES[typ]])[0]
            p += SIZES[typ]
        cols.append((name, flags, const))
    return cstr(name_off), cols

def utf(table, cols, rows):
    """Writes a plain @UTF table. rows: list of {column: value} for the per-row (0x50) columns."""
    strings = bytearray(b'<NULL>\0'); index = {'<NULL>': 0}
    def s(v):
        if v not in index:
            index[v] = len(strings); strings.extend(v.encode() + b'\0')
        return index[v]
    data = bytearray()
    def val(typ, v):
        if typ == 0xA:
            return struct.pack('>I', s('<NULL>' if v is None else v))
        if typ == 0xB:
            v = v or b''
            if isinstance(v, tuple):
                return struct.pack('>II', 0, 0)
            o = len(data); data.extend(v); return struct.pack('>II', o, len(v))
        return struct.pack(FMT[typ], v or 0)
    name_off = s(table)
    desc = bytearray()
    for name, flags, const in cols:
        desc += bytes([flags]) + struct.pack('>I', s(name))
        if flags & 0xf0 == 0x30:
            desc += val(flags & 0xf, const)
    per_row = [(n, f & 0xf) for n, f, c in cols if f & 0xf0 == 0x50]
    rowlen = sum(SIZES[t] for _, t in per_row)
    body = bytearray()
    for r in rows:
        for n, t in per_row:
            body += val(t, r.get(n))
    rows_off = 24 + len(desc)
    str_off = rows_off + len(body)
    data_off = str_off + len(strings)
    out = desc + body + strings + data
    while (len(out) + 24) % 8:
        out += b'\0'
    head = struct.pack('>IIIIHHI', rows_off, str_off, data_off, name_off, len(cols), rowlen, len(rows))
    whole = head + out
    return b'@UTF' + struct.pack('>I', len(whole)) + whole

def pad(n):
    return (n + ALIGN - 1) // ALIGN * ALIGN

def pack(src, out, template):
    with open(template, 'rb') as f:
        h = f.read(ALIGN)
        hsize = struct.unpack('<I', h[8:12])[0]
        hname, hcols = schema(h[0x10:0x10 + hsize])
        from cpk_list import utf_rows
        hrow = utf_rows(h[0x10:0x10 + hsize])[0]
        toc_at = hrow['TocOffset']
        f.seek(toc_at); t = f.read(16); tsize = struct.unpack('<I', t[8:12])[0]
        tname, tcols = schema(f.read(tsize))
    # A template may store a column once for all files (e.g. one DirName): every column we fill
    # per file is made per-row, keeping its type.
    per_file = {'DirName', 'FileName', 'FileSize', 'ExtractSize', 'FileOffset', 'ID', 'UserString'}
    tcols = [(n, 0x50 | (fl & 0xf) if n in per_file else fl, None if n in per_file else c) for n, fl, c in tcols]
    entries = []
    for root, _, names in os.walk(src):
        for n in names:
            full = os.path.join(root, n)
            rel = os.path.relpath(full, src).replace('\\', '/')
            d, base = rel.rsplit('/', 1) if '/' in rel else ('', rel)
            entries.append((rel, d, base, full, os.path.getsize(full)))
    entries.sort(key=lambda e: e[0].upper())
    assert entries, 'no files in ' + src
    # TOC rows first with placeholder offsets, to know the TOC size.
    def toc_bytes(offsets):
        rows = [{'DirName': d, 'FileName': b, 'FileSize': size, 'ExtractSize': size, 'FileOffset': off,
                 'ID': i, 'UserString': '<NULL>'} for i, ((_, d, b, _, size), off) in enumerate(zip(entries, offsets))]
        u = utf(tname, tcols, rows)
        return b'TOC ' + struct.pack('<IQ', 0xff, len(u)) + u
    toc = toc_bytes([0] * len(entries))
    content = pad(ALIGN + len(toc))
    offsets, pos = [], content
    for e in entries:
        offsets.append(pos - ALIGN)          # file offsets count from the TOC
        pos = pad(pos + e[4])
    toc = toc_bytes(offsets)
    assert ALIGN + len(toc) <= content
    total = sum(e[4] for e in entries)
    hrow.update({'ContentOffset': content, 'ContentSize': pos - content, 'TocOffset': ALIGN, 'TocSize': len(toc),
                 'Files': len(entries), 'EnabledPackedSize': total, 'EnabledDataSize': total,
                 'CpkMode': 1, 'Sorted': 1, 'EnableFileName': 1, 'Align': ALIGN})
    hu = utf(hname, hcols, [hrow])
    head = bytearray(ALIGN)
    head[0:16] = b'CPK ' + struct.pack('<IQ', 0xff, len(hu))
    head[0x10:0x10 + len(hu)] = hu
    head[ALIGN - 6:ALIGN] = b'(c)CRI'
    with open(out, 'wb') as o:
        o.write(head); o.write(toc); o.write(b'\0' * (content - ALIGN - len(toc)))
        for e, off in zip(entries, offsets):
            o.seek(off + ALIGN)
            with open(e[3], 'rb') as f:
                o.write(f.read())
        o.seek(pos - 1); o.write(b'\0')
    return entries

if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    if len(sys.argv) < 4:
        sys.exit("usage: cpk_pack.py SOURCE_DIR OUT.cpk TEMPLATE.cpk (any .cpk from the game's data/sim folder)")
    tpl = sys.argv[3]
    files = pack(sys.argv[1], sys.argv[2], tpl)
    print(f'packed {len(files)} files into {sys.argv[2]}')
