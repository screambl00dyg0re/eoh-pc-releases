/* SPDX-License-Identifier: GPL-2.0-or-later */
/* `spartanport-probe --prepare GAME OUT`: the work of scripts/prepare.py, link_modules.py and
 * content_profile.py without Python, for the launcher. From the player's own game folder it writes
 * OUT/boot-linked.bin (G3PROBE5: eboot.bin linked with sce_module/libc.prx and libSceFios2.prx) and
 * OUT/content.bin (G3CONT01). The output is byte for byte what the scripts write (checked by
 * tests/prepare_compare.sh); the scripts' reports (analysis.json, link.json...) are not written. */
#include "prepare_game.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavutil/base64.h>
#include <libavutil/mem.h>
#include <libavutil/sha.h>

#define LIMIT (512ull * 1024 * 1024)
static char failure[512];
static int fail(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(failure, sizeof failure, format, args);
    va_end(args);
    return 0;
}
#define TRY(x) do { if (!(x)) return 0; } while (0)

static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const unsigned char *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr64(unsigned char *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = (unsigned char)(v >> (8 * i)); }
/* offset + size inside a buffer of `length` bytes (prepare.py's span). */
static int inside(uint64_t offset, uint64_t size, uint64_t length) { return offset <= length && size <= length - offset; }

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { fail("cannot read %s", path); return NULL; }
    unsigned char *data = NULL;
    size_t used = 0, capacity = 0;
    for (;;) {
        if (used == capacity) {
            capacity = capacity ? capacity * 2 : 1 << 20;
            unsigned char *bigger = realloc(data, capacity);
            if (!bigger) { free(data); fclose(f); fail("out of memory reading %s", path); return NULL; }
            data = bigger;
        }
        size_t n = fread(data + used, 1, capacity - used, f);
        used += n;
        if (n == 0) break;
    }
    const int broken = ferror(f);
    fclose(f);
    if (broken) { free(data); fail("cannot read all of %s (disk read error)", path); return NULL; }
    *size = used;
    return data;
}

/* ---- SELF / ELF (prepare.py parse_self) ---- */
typedef struct { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; } Ph;
typedef struct {
    unsigned char *elf; uint64_t elf_size, entry;
    Ph ph[256]; int nph;
} Elf;
static int parse_self(const char *name, const unsigned char *data, size_t size, Elf *out) {
    memset(out, 0, sizeof *out);
    if (!size) return fail("%s is empty (0 bytes): the game files are incomplete", name);
    if (size < 4) return fail("%s: out of bounds", name);
    const int plain = !memcmp(data, "\x7f" "ELF", 4);
    uint64_t count = 0, base = 0;
    if (!plain) {
        if (memcmp(data, "O\x15=\x1d", 4)) return fail("%s: expected PS4 SELF or ELF", name);
        if (!inside(24, 2, size)) return fail("%s: out of bounds", name);
        count = rd16(data + 24);
        base = 32 + count * 32;
    }
    if (!inside(base, 64, size)) return fail("%s: out of bounds", name);
    const unsigned char *h = data + base;
    if (memcmp(h, "\x7f" "ELF\x02\x01\x01", 7) || rd16(h + 18) != 62) return fail("%s: expected little-endian x86-64 ELF", name);
    const uint64_t phoff = rd64(h + 32);
    const unsigned phentsize = rd16(h + 54), phnum = rd16(h + 56);
    if (phentsize != 56 || !(phnum > 0 && phnum < 256)) return fail("%s: unsupported program headers", name);
    if (!inside(phoff, phnum * 56, LIMIT) || !inside(base + phoff, phnum * 56, size)) return fail("%s: out of bounds", name);
    out->entry = rd64(h + 24);
    out->nph = (int)phnum;
    uint64_t header_end = phoff + phnum * 56, end = header_end;
    for (unsigned i = 0; i < phnum; ++i) {
        if (!inside(base + phoff + i * 56, 56, size)) return fail("%s: out of bounds", name);
        const unsigned char *p = data + base + phoff + i * 56;
        Ph *q = &out->ph[i];
        q->type = rd32(p); q->flags = rd32(p + 4); q->offset = rd64(p + 8); q->vaddr = rd64(p + 16);
        q->paddr = rd64(p + 24); q->filesz = rd64(p + 32); q->memsz = rd64(p + 40); q->align = rd64(p + 48);
        if (!inside(q->offset, q->filesz, LIMIT)) return fail("%s: probe image exceeds 512 MiB limit", name);
        if (q->offset + q->filesz > end) end = q->offset + q->filesz;
    }
    if (end > LIMIT) return fail("%s: probe image exceeds 512 MiB limit", name);
    if (plain) {
        if (!inside(0, end, size)) return fail("%s: out of bounds", name);
        out->elf = malloc(end ? end : 1);
        if (!out->elf) return fail("out of memory");
        memcpy(out->elf, data, end);
        out->elf_size = end;
        return 1;
    }
    out->elf = calloc(end ? end : 1, 1);
    if (!out->elf) return fail("out of memory");
    out->elf_size = end;
    if (!inside(base, header_end, size)) return fail("%s: out of bounds", name);
    memcpy(out->elf, data + base, header_end);
    uint64_t covered[257][2]; int ncovered = 0;
    covered[ncovered][0] = 0; covered[ncovered++][1] = header_end;
    for (uint64_t i = 0; i < count; ++i) {
        if (!inside(32 + i * 32, 32, size)) return fail("%s: out of bounds", name);
        const unsigned char *s = data + 32 + i * 32;
        const uint64_t flags = rd64(s), off = rd64(s + 8), sz = rd64(s + 16), mem = rd64(s + 24);
        if (!(flags & 0x800)) continue;
        if (flags & 10) return fail("%s: encrypted/compressed SELF segment is unsupported", name);
        const uint64_t index = (flags >> 20) & 4095;
        if (index >= phnum) return fail("%s: invalid segment index", name);
        const Ph *p = &out->ph[index];
        if (sz != p->filesz || sz != mem) return fail("%s: unsupported blocked segment layout", name);
        if (!inside(off, sz, size) || !inside(p->offset, sz, end)) return fail("%s: out of bounds", name);
        memcpy(out->elf + p->offset, data + off, sz);
        if (ncovered < 257) { covered[ncovered][0] = p->offset; covered[ncovered++][1] = p->offset + sz; }
    }
    for (unsigned i = 0; i < phnum; ++i) {
        const Ph *p = &out->ph[i];
        if (!p->filesz) continue;
        int found = 0;
        for (int k = 0; k < ncovered && !found; ++k) found = covered[k][0] <= p->offset && p->offset + p->filesz <= covered[k][1];
        if (!found && (p->type == 1 || p->type == 2 || p->type == 0x61000000 || p->type == 0x61000010))
            return fail("%s: required segment %u is unavailable", name, i);
    }
    return 1;
}

/* ---- Eyes of Heaven game check (the launcher's first-run checks) ---- */
/* The only build the port's patches are written for: EU CUSA04909 version 01.00. Its fingerprint is
 * the SHA-256 of the unwrapped ELF as parse_self builds it (header, program headers and segments),
 * so the same game wrapped by a different dumping tool still matches. */
#define EOH_TITLE_ID "CUSA04909"
#define EOH_VERSION "01.00"
static const char EOH_FINGERPRINT[] = "011aa0b2818519c6af6e4a8ea0fbbeceb2c6634f48ed788551f005b6cc6f363f";

/* Some fake-PKG rebuilds of this game carry a homebrew DLC-loader patch (dlcldr.prx, built with
 * OpenOrbis) that crashes it at start (docs/HANDOFF.md, "Solved: startup crash"). These are its 11
 * changes as offsets in the unwrapped ELF (code: segment 0 at file 0x4000, vaddr 0), with the
 * patched and the original bytes (NULL: zeros). Undoing them gives exactly the clean fingerprint. */
typedef struct { uint64_t offset; unsigned length; const char *patched, *original; } DlcEdit;
#define DLC_STUB "\x48\x8d\x3d\x17\x00\x00\x00\x48\x31\xf6\x48\x31\xd2\x48\x31\xc9\x4d\x31\xc0\x4d\x31\xc9" \
                 "\xe8\x94\x73\x57\xff\x31\xc0\xc3/app0/dlcldr.prx"
static const DlcEdit dlc_edits[] = {
    /* call injected stub -> call sceSysmoduleLoadModule (AppContent) */
    {0x4000 + 0x8dc461, 5, "\xe8\x1b\xce\x43\x01", "\xe8\x8a\x41\x9b\x00"},
    /* mov eax,0 -> call sceAppContentInitialize */
    {0x4000 + 0x8dc48f, 5, "\xb8\x00\x00\x00\x00", "\xe8\x9c\x41\x9b\x00"},
    /* the injected stub and its "/app0/dlcldr.prx" (with its NUL) in the padding after .eh_frame_hdr */
    {0x4000 + 0x1d19281, sizeof DLC_STUB, DLC_STUB, NULL},
    /* import NIDs: sceKernelLoadStartModule and the dlcldr_* names back to the sceAppContent functions */
    {0x2081ad4, 15, "wzvqT4UqKX8#8#F", "R9lA82OraNs#r#r"},
    {0x2081ae4, 15, "poKGEU5-8KI#r#r", "3rHWaV-1KC4#r#r"},
    {0x2081af4, 15, "vihJsMyK6Fo#r#r", "xnd8BJzAxmk#r#r"},
    {0x2081b04, 15, "FMUirmwfWxg#r#r", "m47juOmH0VE#r#r"},
    {0x2081b14, 15, "rI2wjY2bGHA#r#r", "XTWR0UXvcgs#r#r"},
    {0x2081b24, 15, "lOLgyPyECpM#r#r", "VANhIWcqYak#r#r"},
    /* the needed module and the imported library names (with their NULs) */
    {0x20818a9, 21, "dlcldr\0\0\0\0\0\0\0\0\0\0\0\0\0\0", "libSceAppContentUtil"},
    {0x208194e, 17, "dlcldr\0\0\0\0\0\0\0\0\0\0", "libSceAppContent"},
};
static int dlc_repaired;
static int names_dlcldr(const Elf *e, uint64_t *at) {
    for (uint64_t i = 0; i + 6 <= e->elf_size; ++i)
        if (e->elf[i] == 'd' && !memcmp(e->elf + i, "dlcldr", 6)) { *at = i; return 1; }
    return 0;
}
/* 0: no patch found; 1: patch undone in memory; 0 with a failure set: a patch this table does not
 * describe (prepare stops). */
static int repair_dlc_loader(Elf *e) {
    uint64_t at;
    if (!names_dlcldr(e, &at)) return 0;
    const size_t count = sizeof dlc_edits / sizeof *dlc_edits;
    for (size_t k = 0; k < count; ++k) {
        const DlcEdit *d = &dlc_edits[k];
        if (!inside(d->offset, d->length, e->elf_size) || memcmp(e->elf + d->offset, d->patched, d->length))
            return fail("eboot.bin was changed by a DLC-loader patch this port does not recognise (change %zu of "
                        "%zu differs). Please use a clean dump of the game", k + 1, count);
    }
    for (size_t k = 0; k < count; ++k) {
        const DlcEdit *d = &dlc_edits[k];
        if (d->original) memcpy(e->elf + d->offset, d->original, d->length);
        else memset(e->elf + d->offset, 0, d->length);
    }
    if (names_dlcldr(e, &at)) return fail("eboot.bin still names dlcldr after the repair (at 0x%llx)", (unsigned long long)at);
    return 1;
}
static int elf_fingerprint(const Elf *e, char out[65]) {
    uint8_t digest[32];
    struct AVSHA *sha = av_sha_alloc();
    if (!sha) return fail("out of memory");
    av_sha_init(sha, 256);
    for (uint64_t at = 0; at < e->elf_size;) {
        const uint64_t chunk = e->elf_size - at > (1u << 30) ? (1u << 30) : e->elf_size - at;
        av_sha_update(sha, e->elf + at, (size_t)chunk);
        at += chunk;
    }
    av_sha_final(sha, digest);
    av_free(sha);
    for (int i = 0; i < 32; ++i) snprintf(out + i * 2, 3, "%02x", digest[i]);
    return 1;
}
/* A string value of param.sfo, printable ASCII only (empty when absent). */
static void sfo_string(const unsigned char *data, size_t size, const char *wanted, char *out, size_t out_size) {
    out[0] = 0;
    if (size < 20 || memcmp(data, "\0PSF", 4)) return;
    const uint32_t keys = rd32(data + 8), values = rd32(data + 12), count = rd32(data + 16);
    for (uint32_t i = 0; i < count; ++i) {
        if (!inside(20 + (uint64_t)i * 16, 16, size)) return;
        const unsigned char *e = data + 20 + i * 16;
        const uint64_t key = (uint64_t)keys + rd16(e), value = (uint64_t)values + rd32(e + 12);
        const uint32_t length = rd32(e + 4);
        if (key >= size || !memchr(data + key, 0, size - key) || !inside(value, length, size)) return;
        if (strcmp((const char *)data + key, wanted) || rd16(e + 2) == 0x404) continue;
        size_t n = 0;
        while (n < length && n + 1 < out_size && data[value + n]) {
            const unsigned char c = data[value + n];
            out[n++] = c >= 32 && c < 127 ? (char)c : '?';
        }
        out[n] = 0;
        return;
    }
}

/* ---- Modules (link_modules.py module) ---- */
typedef struct { const char *name; unsigned version; } Named;           /* library or module */
typedef struct { char key[16]; Named value; } IdEntry;
typedef struct { char nid[64]; Named lib, mod; int valid; } Identity;
typedef struct { const char *name; unsigned type, binding, section; uint64_t value, size; Identity id; } Symbol;
typedef struct { uint64_t target; uint32_t kind, sym; int64_t addend; } Reloc;
typedef struct {
    Elf e;
    uint64_t (*tags)[2]; int ntags;           /* dynamic entries up to DT_NULL */
    const unsigned char *strings; uint64_t nstrings;
    IdEntry libraries[512], modules[512]; int nlibraries, nmodules;
    Symbol *symbols; size_t nsymbols;
    Reloc *relocs; size_t nrelocs;
} Module;

static int same_named(const Named *a, const Named *b) { return a->version == b->version && !strcmp(a->name, b->name); }
static int same_identity(const Identity *a, const Identity *b) {
    if (!a->valid || !b->valid) return a->valid == b->valid;
    return !strcmp(a->nid, b->nid) && same_named(&a->lib, &b->lib) && same_named(&a->mod, &b->mod);
}
static int tag(const Module *m, uint64_t which, uint64_t *value) {
    int found = 0;
    for (int i = 0; i < m->ntags; ++i) if (m->tags[i][0] == which) { *value = m->tags[i][1]; found = 1; }
    return found;
}
static const Ph *find_ph(const Elf *e, uint32_t type) {
    for (int i = 0; i < e->nph; ++i) if (e->ph[i].type == type) return &e->ph[i];
    return NULL;
}
static const char *string_at(const Module *m, uint64_t offset) {
    if (offset >= m->nstrings) return NULL;
    if (!memchr(m->strings + offset, 0, m->nstrings - offset)) return NULL;
    return (const char *)m->strings + offset;
}
static void encode_id(uint64_t value, char *out) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";
    char reversed[16]; int n = 0;
    reversed[n++] = alphabet[value & 63];
    value >>= 6;
    while (value) { reversed[n++] = alphabet[value & 63]; value >>= 6; }
    for (int i = 0; i < n; ++i) out[i] = reversed[n - 1 - i];
    out[n] = 0;
}
static const Named *lookup_id(const IdEntry *table, int count, const char *key) {
    for (int i = 0; i < count; ++i) if (!strcmp(table[i].key, key)) return &table[i].value;
    return NULL;
}
/* NID#library#module -> identity; invalid (not 3 parts or empty) like link_modules.py's None. */
static int make_identity(const Module *m, const char *name, Identity *id, const char *file) {
    memset(id, 0, sizeof *id);
    const char *a = strchr(name, '#'), *b = a ? strchr(a + 1, '#') : NULL;
    if (!*name || !a || !b || strchr(b + 1, '#')) return 1;
    if ((size_t)(a - name) >= sizeof id->nid) return fail("%s: symbol name too long", file);
    char lib[16], mod[16];
    if ((size_t)(b - a - 1) >= sizeof lib || strlen(b + 1) >= sizeof mod) return fail("%s: bad symbol encoding %s", file, name);
    memcpy(id->nid, name, (size_t)(a - name));
    memcpy(lib, a + 1, (size_t)(b - a - 1)); lib[b - a - 1] = 0;
    strcpy(mod, b + 1);
    const Named *l = lookup_id(m->libraries, m->nlibraries, lib), *o = lookup_id(m->modules, m->nmodules, mod);
    if (!l || !o) return fail("%s: unknown library or module in %s", file, name);
    id->lib = *l; id->mod = *o; id->valid = 1;
    return 1;
}
static void free_module(Module *m) { free(m->e.elf); free(m->tags); free(m->symbols); free(m->relocs); memset(m, 0, sizeof *m); }
static int load_module(const char *path, const char *file, Module *m) {
    memset(m, 0, sizeof *m);
    size_t size;
    unsigned char *data = read_file(path, &size);
    if (!data) return 0;
    const int parsed = parse_self(file, data, size, &m->e);
    free(data);
    if (!parsed) return 0;
    /* Before the tables are read: the patch renames imports and libraries. */
    if (!strcmp(file, "eboot.bin")) {
        failure[0] = 0;
        dlc_repaired = repair_dlc_loader(&m->e);
        if (!dlc_repaired && failure[0]) return 0;
    }
    const Elf *e = &m->e;
    const Ph *dp = find_ph(e, 2), *lp = find_ph(e, 0x61000000);
    if (!dp || !lp) return fail("%s: no dynamic segment", file);
    for (uint64_t pos = dp->offset; pos < dp->offset + dp->filesz; pos += 16) {
        if (!inside(pos, 16, e->elf_size)) return fail("%s: out of bounds", file);
        const uint64_t t = rd64(e->elf + pos), v = rd64(e->elf + pos + 8);
        if (!t) break;
        if (!(m->ntags & 63)) {
            uint64_t (*bigger)[2] = realloc(m->tags, (size_t)(m->ntags + 64) * sizeof *m->tags);
            if (!bigger) return fail("out of memory");
            m->tags = bigger;
        }
        m->tags[m->ntags][0] = t; m->tags[m->ntags++][1] = v;
    }
    if (!inside(lp->offset, lp->filesz, e->elf_size)) return fail("%s: out of bounds", file);
    const unsigned char *blob = e->elf + lp->offset;
    const uint64_t nblob = lp->filesz;
    uint64_t so, ss, yo, ys;
    if (!tag(m, 0x61000035, &so) || !tag(m, 0x61000037, &ss) || !tag(m, 0x61000039, &yo) || !tag(m, 0x6100003f, &ys))
        return fail("%s: missing dynamic tables", file);
    if (!inside(so, ss, nblob) || !inside(yo, ys, nblob)) return fail("%s: out of bounds", file);
    m->strings = blob + so; m->nstrings = ss;
    for (int i = 0; i < m->ntags; ++i) {
        const uint64_t t = m->tags[i][0], v = m->tags[i][1];
        if (t != 0x61000013 && t != 0x61000015 && t != 0x6100000d && t != 0x6100000f) continue;
        const int library = t == 0x61000013 || t == 0x61000015;
        IdEntry *table = library ? m->libraries : m->modules;
        int *count = library ? &m->nlibraries : &m->nmodules;
        IdEntry entry;
        encode_id(v >> 48, entry.key);
        entry.value.name = string_at(m, v & 0xffffffff);
        entry.value.version = (unsigned)((v >> 32) & 65535);
        if (!entry.value.name) return fail("%s: out of bounds", file);
        const Named *known = lookup_id(table, *count, entry.key);
        if (known) { if (!same_named(known, &entry.value)) return fail("%s: conflicting module/library IDs", file); continue; }
        if (*count == 512) return fail("%s: too many libraries", file);
        table[(*count)++] = entry;
    }
    if (ys % 24) return fail("%s: bad symbol table size", file);
    m->nsymbols = ys / 24;
    m->symbols = calloc(m->nsymbols ? m->nsymbols : 1, sizeof *m->symbols);
    if (!m->symbols) return fail("out of memory");
    for (size_t i = 0; i < m->nsymbols; ++i) {
        const unsigned char *s = blob + yo + i * 24;
        Symbol *y = &m->symbols[i];
        y->name = string_at(m, rd32(s));
        if (!y->name) return fail("%s: out of bounds", file);
        y->type = s[4] & 15; y->binding = s[4] >> 4; y->section = rd16(s + 6);
        y->value = rd64(s + 8); y->size = rd64(s + 16);
        TRY(make_identity(m, y->name, &y->id, file));
    }
    static const uint64_t tables[2][2] = {{0x61000029, 0x6100002d}, {0x6100002f, 0x61000031}};
    uint64_t total = 0, offsets[2], sizes[2];
    for (int k = 0; k < 2; ++k) {
        if (!tag(m, tables[k][0], &offsets[k]) || !tag(m, tables[k][1], &sizes[k])) return fail("%s: missing relocation table", file);
        if (!inside(offsets[k], sizes[k], nblob)) return fail("%s: out of bounds", file);
        if (sizes[k] % 24) return fail("%s: bad relocation table size", file);
        total += sizes[k] / 24;
    }
    m->relocs = calloc(total ? total : 1, sizeof *m->relocs);
    if (!m->relocs) return fail("out of memory");
    for (int k = 0; k < 2; ++k)
        for (uint64_t pos = 0; pos < sizes[k]; pos += 24) {
            const unsigned char *r = blob + offsets[k] + pos;
            Reloc *q = &m->relocs[m->nrelocs++];
            const uint64_t info = rd64(r + 8);
            q->target = rd64(r); q->kind = (uint32_t)info; q->sym = (uint32_t)(info >> 32); q->addend = (int64_t)rd64(r + 16);
        }
    return 1;
}

/* ---- NIDs (prepare.py nid) ---- */
static int nid_of(const char *name, char *out) {
    static const unsigned char salt[16] = {0x51,0x8d,0x64,0xa6,0x35,0xde,0xd8,0xc1,0xe6,0xb0,0x39,0xb1,0xc3,0xe5,0x52,0x30};
    struct AVSHA *sha = av_sha_alloc();
    unsigned char digest[20], reversed[8];
    if (!sha) return fail("out of memory");
    av_sha_init(sha, 160);
    av_sha_update(sha, (const uint8_t *)name, strlen(name));
    av_sha_update(sha, salt, sizeof salt);
    av_sha_final(sha, digest);
    av_free(sha);
    for (int i = 0; i < 8; ++i) reversed[i] = digest[7 - i];
    av_base64_encode(out, 16, reversed, 8);
    for (char *p = out; *p; ++p) { if (*p == '=') { *p = 0; break; } if (*p == '/') *p = '-'; }
    return 1;
}
static int mapped_in(const Ph *const *loads, int n, uint64_t address, uint64_t length) {
    for (int i = 0; i < n; ++i) if (loads[i]->vaddr <= address && inside(address - loads[i]->vaddr, length, loads[i]->memsz)) return 1;
    return 0;
}
static int collect_loads(const Elf *e, const Ph **loads) {
    int n = 0;
    for (int i = 0; i < e->nph; ++i) if (e->ph[i].type == 1 || e->ph[i].type == 0x61000010) loads[n++] = &e->ph[i];
    return n;
}
/* The end of the highest load segment; 0 with a failure set when one doesn't fit in LIMIT (this also
 * keeps vaddr + memsz from wrapping round in a damaged file). */
static int image_size(const char *file, const Ph *const *loads, int n, uint64_t *size) {
    *size = 0;
    for (int i = 0; i < n; ++i) {
        if (!inside(loads[i]->vaddr, loads[i]->memsz, LIMIT)) return fail("%s: invalid memory image", file);
        if (loads[i]->vaddr + loads[i]->memsz > *size) *size = loads[i]->vaddr + loads[i]->memsz;
    }
    return 1;
}
/* libc's _init_env is exactly RET (prepare.py inspect_libc): the boot flag. */
static int libc_init_env_is_ret(const Module *libc, int *is_ret) {
    char want[16];
    TRY(nid_of("_init_env", want));
    *is_ret = 0;
    for (size_t i = 0; i < libc->nsymbols; ++i) {
        const Symbol *s = &libc->symbols[i];
        const size_t length = strcspn(s->name, "#");
        if (length != strlen(want) || strncmp(s->name, want, length) || !s->section || s->type != 2) continue;
        const Ph *p = NULL;
        for (int k = 0; k < libc->e.nph && !p; ++k) {
            const Ph *q = &libc->e.ph[k];
            if (q->type == 1 && (q->flags & 1) && q->vaddr <= s->value && s->value < q->vaddr + q->filesz) p = q;
        }
        if (!p) return fail("libc.prx: _init_env outside its code");
        const uint64_t at = p->offset + s->value - p->vaddr;
        if (!inside(at, s->size, libc->e.elf_size)) return fail("libc.prx: out of bounds");
        *is_ret = s->size == 1 && libc->e.elf[at] == 0xc3;
    }
    return 1;
}

/* ---- Output buffer ---- */
typedef struct { unsigned char *data; size_t size, capacity; } Buffer;
static int put(Buffer *b, const void *data, size_t size) {
    if (!size) return 1;                       /* memcpy may not be given NULL, even for 0 bytes */
    if (b->size + size > b->capacity) {
        size_t capacity = b->capacity ? b->capacity : 1 << 20;
        while (capacity < b->size + size) capacity *= 2;
        unsigned char *bigger = realloc(b->data, capacity);
        if (!bigger) return fail("out of memory");
        b->data = bigger; b->capacity = capacity;
    }
    memcpy(b->data + b->size, data, size);
    b->size += size;
    return 1;
}
static int put64(Buffer *b, uint64_t v) { unsigned char x[8]; wr64(x, v); return put(b, x, 8); }

/* ---- Link (prepare.py prepare + link_modules.py link) ---- */
typedef struct { Identity id; size_t index; } IdIndex;
typedef struct { Identity id; uint64_t address, kind; } Export;
typedef struct { uint64_t target, kind; int64_t value, addend; } Out;
typedef struct {
    unsigned char *image; uint64_t size;
    uint64_t (*segments)[3]; size_t nsegments, csegments;
    char (*names)[128]; size_t nnames, cnames;
    Out *relocs; size_t nrelocs, crelocs;
    IdIndex *ids; size_t nids, cids;
    Export *exports; size_t nexports, cexports;
} Link;
#define GROW(array, count, capacity) \
    ((count) < (capacity) || ((capacity) = (capacity) ? (capacity) * 2 : 256, \
      ((array) = realloc((array), (capacity) * sizeof *(array))) != NULL) ? 1 : fail("out of memory"))
static int add_segment(Link *l, uint64_t a, uint64_t b, uint64_t c) {
    TRY(GROW(l->segments, l->nsegments, l->csegments));
    l->segments[l->nsegments][0] = a; l->segments[l->nsegments][1] = b; l->segments[l->nsegments++][2] = c;
    return 1;
}
static int add_reloc(Link *l, uint64_t target, uint64_t kind, int64_t value, int64_t addend) {
    TRY(GROW(l->relocs, l->nrelocs, l->crelocs));
    l->relocs[l->nrelocs++] = (Out){target, kind, value, addend};
    return 1;
}
static int add_name(Link *l, const char *name) {
    if (strlen(name) >= 128) return fail("name too long");
    TRY(GROW(l->names, l->nnames, l->cnames));
    memset(l->names[l->nnames], 0, 128);
    strcpy(l->names[l->nnames++], name);
    return 1;
}
static IdIndex *find_id(Link *l, const Identity *id) {
    for (size_t i = 0; i < l->nids; ++i) if (same_identity(&l->ids[i].id, id)) return &l->ids[i];
    return NULL;
}
/* Python's dict: a repeated key keeps its first position and takes the new value. */
static int set_id(Link *l, const Identity *id, size_t index) {
    IdIndex *known = find_id(l, id);
    if (known) { known->index = index; return 1; }
    TRY(GROW(l->ids, l->nids, l->cids));
    l->ids[l->nids++] = (IdIndex){*id, index};
    return 1;
}
static void canonical(const Identity *id, const char *fallback, char *out) {
    if (id->valid) snprintf(out, 128 + 64, "%s#%s", id->nid, id->lib.name);
    else snprintf(out, 128 + 64, "%s", fallback);
}
static int grow_image(Link *l, uint64_t size) {
    if (size <= l->size) return 1;
    unsigned char *bigger = realloc(l->image, size);
    if (!bigger) return fail("out of memory");
    memset(bigger + l->size, 0, size - l->size);
    l->image = bigger; l->size = size;
    return 1;
}
static uint64_t patch_fs_loads(Link *l, const Elf *e, uint64_t base) {
    static const unsigned char fs_load[9] = {0x64,0x48,0x8b,0x04,0x25,0,0,0,0};
    uint64_t patched = 0;
    for (int i = 0; i < e->nph; ++i) {
        const Ph *p = &e->ph[i];
        if (p->type != 1 || !(p->flags & 1)) continue;
        uint64_t at = base + p->vaddr, end = base + p->vaddr + p->filesz;
        if (end > l->size) end = l->size;
        while (at + 9 <= end) {
            unsigned char *hit = memchr(l->image + at, 0x64, end - at);
            if (!hit || (uint64_t)(hit - l->image) + 9 > end) break;
            if (!memcmp(hit, fs_load, 9)) { *hit = 0x65; ++patched; at = (uint64_t)(hit - l->image) + 9; }
            else at = (uint64_t)(hit - l->image) + 1;
        }
    }
    return patched;
}

static int link_game(const char *game, const char *out_dir, int quiet) {
    char path[4096], name[256];
    Link l = {0};
    /* Identities point into the modules' string tables: every module stays loaded until the end. */
    static Module main_module, libc_module, mods[2];
    int ok = 0;
    memset(&main_module, 0, sizeof main_module);
    memset(&libc_module, 0, sizeof libc_module);
    memset(mods, 0, sizeof mods);
    Module *m = &main_module;
    snprintf(path, sizeof path, "%s/eboot.bin", game);
    if (!load_module(path, "eboot.bin", m)) goto done;

    /* prepare.py: the eboot's memory image, its relocations and imports. */
    const Ph *loads[256];
    const int nloads = collect_loads(&m->e, loads);
    uint64_t size;
    if (!image_size("eboot.bin", loads, nloads, &size)) goto done;
    if (!mapped_in(loads, nloads, m->e.entry, 1)) { fail("eboot.bin: invalid memory image"); goto done; }
    if (!grow_image(&l, size)) goto done;
    for (int i = 0; i < nloads; ++i) {
        const Ph *p = loads[i];
        if (p->filesz > p->memsz) { fail("eboot.bin: segment file size exceeds memory size"); goto done; }
        if (!inside(p->offset, p->filesz, m->e.elf_size)) { fail("eboot.bin: out of bounds"); goto done; }
        memcpy(l.image + p->vaddr, m->e.elf + p->offset, p->filesz);
        if (!add_segment(&l, p->vaddr, p->memsz, p->flags)) goto done;
    }
    /* Imports in the order of their first relocation, keyed by symbol index. */
    uint32_t *import_of = malloc((m->nsymbols ? m->nsymbols : 1) * sizeof *import_of);
    size_t nimports = 0;
    if (!import_of) { fail("out of memory"); goto done; }
    for (size_t i = 0; i < m->nsymbols; ++i) import_of[i] = UINT32_MAX;
    for (size_t i = 0; i < m->nrelocs; ++i) {
        const Reloc *r = &m->relocs[i];
        if (!mapped_in(loads, nloads, r->target, 8)) { free(import_of); fail("eboot.bin: relocation outside mapped segments: 0x%llx", (unsigned long long)r->target); goto done; }
        if (r->kind == 8) { if (!add_reloc(&l, r->target, 0, r->addend, 0)) { free(import_of); goto done; } continue; }
        if (r->kind != 1 && r->kind != 6 && r->kind != 7) { free(import_of); fail("eboot.bin: unsupported relocation %u", r->kind); goto done; }
        if (r->sym >= m->nsymbols) { free(import_of); fail("eboot.bin: bad symbol index"); goto done; }
        const Symbol *s = &m->symbols[r->sym];
        if (s->section) {
            if (s->section == 0xfff1) wr64(l.image + r->target, s->value + (uint64_t)r->addend);
            else if (!add_reloc(&l, r->target, 0, (int64_t)(s->value + (uint64_t)r->addend), 0)) { free(import_of); goto done; }
            continue;
        }
        if (import_of[r->sym] == UINT32_MAX) {
            import_of[r->sym] = (uint32_t)nimports++;
            if (!make_identity(m, s->name, &(Identity){0}, "eboot.bin") || !add_name(&l, s->name)) { free(import_of); goto done; }
        }
        const unsigned kind = s->type == 1 ? 2 : 1;
        if ((kind == 1 && r->addend) || r->addend < 0 || r->addend >= 4096) { free(import_of); fail("eboot.bin: unsupported import addend"); goto done; }
        if (!add_reloc(&l, r->target, kind, import_of[r->sym], r->addend)) { free(import_of); goto done; }
    }
    free(import_of);
    const uint64_t entry = m->e.entry, eboot_size = size;

    snprintf(path, sizeof path, "%s/sce_module/libc.prx", game);
    if (!load_module(path, "libc.prx", &libc_module)) goto done;
    int init_env_is_ret;
    if (!libc_init_env_is_ret(&libc_module, &init_env_is_ret)) goto done;
    free_module(&libc_module);

    /* link_modules.py: identities, canonical names, then each bundled module after the last. */
    for (size_t i = 0; i < l.nnames; ++i) {
        Identity id;
        if (!make_identity(m, l.names[i], &id, "eboot.bin") || !set_id(&l, &id, i)) goto done;
        char spelled[128 + 64];
        canonical(&id, l.names[i], spelled);
        if (strlen(spelled) >= 128) { fail("name too long"); goto done; }
        memset(l.names[i], 0, 128);
        strcpy(l.names[i], spelled);
    }
    uint64_t fs_patched = patch_fs_loads(&l, &m->e, 0);
    uint64_t base = (eboot_size + 65535) & ~(uint64_t)65535;
    uint64_t table[2][7];
    static const char *const files[2] = {"libc.prx", "libSceFios2.prx"};
    uint64_t tls_module = 2;
    for (int f = 0; f < 2; ++f) {
        Module *const module = &mods[f];
#define mod (*module)
        snprintf(path, sizeof path, "%s/sce_module/%s", game, files[f]);
        snprintf(name, sizeof name, "%s", files[f]);
        if (!load_module(path, name, &mod)) goto done;
        const Ph *ml[256];
        const int nml = collect_loads(&mod.e, ml);
        uint64_t modsize;
        int good = image_size(name, ml, nml, &modsize) && (base + modsize <= LIMIT || fail("linked image exceeds probe limit"));
        good = good && grow_image(&l, base + modsize);
        for (int i = 0; good && i < nml; ++i) {
            const Ph *p = ml[i];
            if (p->filesz > p->memsz) good = fail("%s: invalid segment size", name);
            else if (!inside(p->offset, p->filesz, mod.e.elf_size)) good = fail("%s: out of bounds", name);
            else { memcpy(l.image + base + p->vaddr, mod.e.elf + p->offset, p->filesz); good = add_segment(&l, base + p->vaddr, p->memsz, p->flags); }
        }
        const Ph *tls = find_ph(&mod.e, 7);
        uint64_t module_id = 0;
        if (good && tls) {
            if (tls->filesz > tls->memsz || !mapped_in(ml, nml, tls->vaddr, tls->memsz)) good = fail("%s: unsupported TLS layout", name);
            else module_id = tls_module++;
        }
        for (size_t i = 0; good && i < mod.nrelocs; ++i) {
            const Reloc *r = &mod.relocs[i];
            if (!mapped_in(ml, nml, r->target, 8)) { good = fail("%s: relocation outside image 0x%llx", name, (unsigned long long)r->target); break; }
            const uint64_t target = r->target + base;
            if (r->kind == 8) { good = add_reloc(&l, target, 0, (int64_t)(base + (uint64_t)r->addend), 0); continue; }
            if (r->sym >= mod.nsymbols) { good = fail("%s: bad symbol index", name); break; }
            const Symbol *s = &mod.symbols[r->sym];
            if (r->kind == 16) {
                if (s->name[0] || s->type != 3 || r->addend || !module_id) good = fail("%s: unsupported external TLS relocation", name);
                else wr64(l.image + target, module_id);
            } else if (r->kind == 1 || r->kind == 6 || r->kind == 7) {
                if (s->section) {
                    if (s->section == 0xfff1) wr64(l.image + target, s->value + (uint64_t)r->addend);
                    else good = add_reloc(&l, target, 0, (int64_t)(base + s->value + (uint64_t)r->addend), 0);
                } else if (!s->id.valid && s->binding == 2) {
                    wr64(l.image + target, 0);                 /* weak undefined (module_start/stop) */
                } else {
                    const unsigned kind = s->type == 1 ? 2 : 1;
                    if ((kind == 1 && r->addend) || r->addend < 0 || r->addend >= 4096) { good = fail("%s: unsupported import addend", name); break; }
                    IdIndex *known = find_id(&l, &s->id);
                    size_t index;
                    if (known) index = known->index;
                    else {
                        char spelled[128 + 64];
                        canonical(&s->id, "", spelled);
                        index = l.nnames;
                        good = set_id(&l, &s->id, index) && add_name(&l, spelled);
                    }
                    good = good && add_reloc(&l, target, kind, (int64_t)index, r->addend);
                }
            } else good = fail("%s: unsupported relocation type %u", name, r->kind);
        }
        for (size_t i = 0; good && i < mod.nsymbols; ++i) {
            const Symbol *s = &mod.symbols[i];
            if (!(s->section && (s->binding == 1 || s->binding == 2) && s->id.valid && (s->type == 1 || s->type == 2))) continue;
            if (!mapped_in(ml, nml, s->value, s->size ? s->size : 1)) { good = fail("%s: export outside load segments", name); break; }
            for (size_t k = 0; k < l.nexports; ++k) if (same_identity(&l.exports[k].id, &s->id)) { good = fail("%s: ambiguous export", name); break; }
            if (!good || !GROW(l.exports, l.nexports, l.cexports)) { good = 0; break; }
            l.exports[l.nexports++] = (Export){s->id, base + s->value, s->type == 1 ? 2 : 1};
        }
        if (good) {
            fs_patched += patch_fs_loads(&l, &mod.e, base);
            uint64_t init = 0;
            tag(&mod, 12, &init);
            table[f][0] = base; table[f][1] = modsize; table[f][2] = base + init;
            table[f][3] = tls ? base + tls->vaddr : 0; table[f][4] = tls ? tls->memsz : 0;
            table[f][5] = tls ? tls->filesz : 0; table[f][6] = module_id;
            base = (base + modsize + 65535) & ~(uint64_t)65535;
        }
#undef mod
        if (!good) goto done;
    }

    /* Bindings in the order the identities were first seen; libSceLibcInternal falls back to libc's
     * single export of the same NID. */
    Buffer bindings = {0};
    size_t nbindings = 0, unresolved = 0;
    for (size_t i = 0; i < l.nids; ++i) {
        const Identity *id = &l.ids[i].id;
        const Export *found = NULL;
        for (size_t k = 0; id->valid && k < l.nexports && !found; ++k) if (same_identity(&l.exports[k].id, id)) found = &l.exports[k];
        if (!found && id->valid && !strcmp(id->lib.name, "libSceLibcInternal")) {
            const Export *only = NULL; int count = 0;
            for (size_t k = 0; k < l.nexports; ++k)
                if (!strcmp(l.exports[k].id.nid, id->nid) && !strcmp(l.exports[k].id.lib.name, "libc")) { only = &l.exports[k]; ++count; }
            if (count == 1) found = only;
        }
        if (!found) { ++unresolved; continue; }
        if (!put64(&bindings, l.ids[i].index) || !put64(&bindings, found->address) || !put64(&bindings, found->kind)) { free(bindings.data); goto done; }
        ++nbindings;
    }

    const Ph *main_tls = find_ph(&m->e, 7);
    uint64_t tls_values[4] = {0, 0, 0, 0};
    if (main_tls) {
        tls_values[0] = main_tls->vaddr; tls_values[1] = main_tls->filesz; tls_values[2] = main_tls->memsz; tls_values[3] = main_tls->align;
        if (main_tls->filesz > main_tls->memsz || main_tls->memsz > 1024 * 1024 || !inside(main_tls->vaddr, main_tls->filesz, eboot_size)) {
            free(bindings.data); fail("unsupported eboot TLS layout"); goto done;
        }
    }
    const Ph *procparam = find_ph(&m->e, 0x61000001);
    if (!procparam) { free(bindings.data); fail("eboot.bin: no process parameters"); goto done; }

    Buffer b = {0};
    int written = put(&b, "G3PROBE5", 8) && put64(&b, l.size) && put64(&b, entry) && put64(&b, l.nsegments) &&
                  put64(&b, l.nrelocs) && put64(&b, l.nnames) && put64(&b, (uint64_t)init_env_is_ret) &&
                  put64(&b, procparam->vaddr);
    for (int i = 0; written && i < 4; ++i) written = put64(&b, tls_values[i]);
    written = written && put64(&b, 2);
    for (int f = 0; written && f < 2; ++f) for (int i = 0; written && i < 7; ++i) written = put64(&b, table[f][i]);
    written = written && put64(&b, nbindings) && put(&b, bindings.data, bindings.size);
    free(bindings.data);
    for (size_t i = 0; written && i < l.nsegments; ++i) written = put64(&b, l.segments[i][0]) && put64(&b, l.segments[i][1]) && put64(&b, l.segments[i][2]);
    for (size_t i = 0; written && i < l.nnames; ++i) written = put(&b, l.names[i], 128);
    for (size_t i = 0; written && i < l.nrelocs; ++i)
        written = put64(&b, l.relocs[i].target) && put64(&b, l.relocs[i].kind) && put64(&b, (uint64_t)l.relocs[i].value) && put64(&b, (uint64_t)l.relocs[i].addend);
    written = written && put(&b, l.image, l.size);
    if (written) {
        snprintf(path, sizeof path, "%s/boot-linked.bin", out_dir);
        FILE *f = fopen(path, "wb");
        written = f && fwrite(b.data, 1, b.size, f) == b.size;
        if (f && fclose(f)) written = 0;
        if (!written) fail("cannot write %s", path);
    }
    free(b.data);
    if (!written) goto done;
    if (!quiet)
        printf("Prepared: eboot entry=0x%llx, image=%llu bytes, %zu imports (%zu native, %zu host), fs->gs patched=%llu\n",
               (unsigned long long)entry, (unsigned long long)l.size, l.nnames, nbindings, unresolved, (unsigned long long)fs_patched);
    ok = 1;
done:
    free_module(&main_module);
    free_module(&libc_module);
    free_module(&mods[0]);
    free_module(&mods[1]);
    free(l.image); free(l.segments); free(l.names); free(l.relocs); free(l.ids); free(l.exports);
    return ok;
}

/* ---- content.bin (content_profile.py) ---- */
static int content_profile(const char *game, const char *out_dir) {
    char path[4096];
    snprintf(path, sizeof path, "%s/sce_sys/param.sfo", game);
    size_t size;
    unsigned char *data = read_file(path, &size);
    if (!data) return 0;
    uint32_t params[4] = {0, 0, 0, 0};
    int ok = 1;
    if (!size) ok = fail("param.sfo is empty (0 bytes): the game files are incomplete");
    else if (size < 20 || memcmp(data, "\0PSF", 4)) ok = fail("param.sfo: bad SFO signature");
    const uint32_t keys = ok ? rd32(data + 8) : 0, values = ok ? rd32(data + 12) : 0, count = ok ? rd32(data + 16) : 0;
    for (uint32_t i = 0; ok && i < count; ++i) {
        if (!inside(20 + (uint64_t)i * 16, 16, size)) { ok = fail("param.sfo: out of bounds"); break; }
        const unsigned char *e = data + 20 + i * 16;
        const uint64_t key = (uint64_t)keys + rd16(e), value = (uint64_t)values + rd32(e + 12);
        const unsigned fmt = rd16(e + 2);
        const uint32_t length = rd32(e + 4);
        if (key >= size || !memchr(data + key, 0, size - key) || !inside(value, length, size)) { ok = fail("param.sfo: out of bounds"); break; }
        const char *k = (const char *)data + key;
        if (strncmp(k, "USER_DEFINED_PARAM_", 19) || k[19] < '1' || k[19] > '4' || k[20]) continue;
        if (fmt != 0x404 || length < 4) { ok = fail("invalid user-defined parameter"); break; }
        params[k[19] - '1'] = rd32(data + value);
    }
    free(data);
    if (!ok) return 0;
    unsigned char out[28];
    memcpy(out, "G3CONT01", 8);
    const uint32_t words[5] = {3, params[0], params[1], params[2], params[3]};
    for (int i = 0; i < 5; ++i) for (int k = 0; k < 4; ++k) out[8 + i * 4 + k] = (unsigned char)(words[i] >> (8 * k));
    snprintf(path, sizeof path, "%s/content.bin", out_dir);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(out, 1, sizeof out, f) != sizeof out) { if (f) fclose(f); return fail("cannot write %s", path); }
    if (fclose(f)) return fail("cannot write %s", path);
    return 1;
}

int prepare_game(const char *game, const char *out_dir, int quiet) {
    failure[0] = 0;
    dlc_repaired = 0;
    if (link_game(game, out_dir, quiet) && content_profile(game, out_dir)) {
        if (dlc_repaired && !quiet)
            puts("Repaired: eboot.bin's DLC-loader patch (dlcldr) was undone in memory; the game folder is unchanged");
        return 0;
    }
    fprintf(stderr, "prepare failed: %s\n", failure[0] ? failure : "unknown error");
    return 1;
}
const char *prepare_game_error(void) { return failure; }

int check_game(const char *game) {
    char path[4096], title_id[64], version[64], title[256];
    failure[0] = 0;
    snprintf(path, sizeof path, "%s/sce_sys/param.sfo", game);
    size_t size = 0;
    unsigned char *sfo = read_file(path, &size);
    title_id[0] = version[0] = title[0] = 0;
    if (sfo) {
        sfo_string(sfo, size, "TITLE_ID", title_id, sizeof title_id);
        sfo_string(sfo, size, "APP_VER", version, sizeof version);
        if (!version[0]) sfo_string(sfo, size, "VERSION", version, sizeof version);
        sfo_string(sfo, size, "TITLE", title, sizeof title);
        free(sfo);
    }
    printf("title: %s\nversion: %s\nname: %s\n", title_id[0] ? title_id : "(none)", version[0] ? version : "(none)", title);
    if (!title_id[0]) {
        puts("result: error");
        puts("message: The game information file (sce_sys\\param.sfo) is missing or damaged, so this folder "
             "cannot be checked. Choose the folder of a complete dump.");
        return 1;
    }
    if (strcmp(title_id, EOH_TITLE_ID)) {
        puts("result: error");
        printf("message: This folder holds %s (%s). The port supports only the European PS4 release of "
               "JoJo's Bizarre Adventure: Eyes of Heaven, %s. Other regions are not supported yet.\n",
               title[0] ? title : "another game", title_id, EOH_TITLE_ID);
        return 1;
    }
    if (strcmp(version, EOH_VERSION)) {
        puts("result: error");
        printf("message: This is version %s of the game. The port needs version %s, the base game without "
               "any update. Dump the base game again without the update.\n", version, EOH_VERSION);
        return 1;
    }
    static Module m;
    snprintf(path, sizeof path, "%s/eboot.bin", game);
    dlc_repaired = 0;
    if (!load_module(path, "eboot.bin", &m)) {
        puts("result: error");
        printf("message: The game's program file (eboot.bin) cannot be used: %s.\n", failure);
        free_module(&m);
        return 1;
    }
    char fingerprint[65];
    const int printed = elf_fingerprint(&m.e, fingerprint);
    free_module(&m);
    if (!printed) {
        puts("result: error");
        printf("message: The game's program file (eboot.bin) cannot be used: %s.\n", failure);
        return 1;
    }
    printf("dlc-loader-patch: %s\nfingerprint: %s\n", dlc_repaired ? "found, undone in memory" : "none", fingerprint);
    if (strcmp(fingerprint, EOH_FINGERPRINT)) {
        puts("result: warning");
        puts("message: Your game is the right version, but its program file (eboot.bin) is different from the "
             "one this port was tested with. The tool that dumped or repacked it may have changed it. The game "
             "may crash or not start. A clean dump of your own copy is the safest choice.");
        return 2;
    }
    puts("result: ok");
    puts(dlc_repaired ? "message: Game found. Your dump has a homebrew DLC-loader patch that makes the game crash; "
                        "the port undoes it each time the game starts (your files are not changed)."
                      : "message: Game found: Eyes of Heaven, CUSA04909, version 01.00.");
    return 0;
}
