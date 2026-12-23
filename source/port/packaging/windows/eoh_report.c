/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's bug report: one zip (deflate, zlib linked statically) of logs, settings and PC
 * information, small enough for a Discord upload or a GitHub issue. */
#define WIN32_LEAN_AND_MEAN
#include "eoh_report.h"
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

enum { LOG_LIMIT = 8 * 1024 * 1024 };

typedef struct { char name[64]; uint32_t crc, packed, size, offset; } ZipEntry;
typedef struct {
    FILE *f;
    ZipEntry entries[16];
    int count;
    uint16_t time, date;
} Zip;

static void put16(FILE *f, uint32_t v) { fputc(v & 0xff, f); fputc((v >> 8) & 0xff, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xffff); put16(f, v >> 16); }

static int zip_add(Zip *z, const char *name, const unsigned char *data, size_t size) {
    if (z->count == 16 || size > 0x7fffffff) return 0;
    uLongf bound = compressBound((uLong)size);
    unsigned char *packed = malloc(bound ? bound : 1);
    if (!packed) return 0;
    /* Raw deflate (zip method 8): no zlib header or trailer. */
    z_stream s = {0};
    if (deflateInit2(&s, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) { free(packed); return 0; }
    s.next_in = (Bytef *)data;
    s.avail_in = (uInt)size;
    s.next_out = packed;
    s.avail_out = (uInt)bound;
    const int done = deflate(&s, Z_FINISH) == Z_STREAM_END;
    const uint32_t packed_size = (uint32_t)s.total_out;
    deflateEnd(&s);
    if (!done) { free(packed); return 0; }
    ZipEntry *e = &z->entries[z->count++];
    snprintf(e->name, sizeof e->name, "%s", name);
    e->crc = (uint32_t)crc32(0, data, (uInt)size);
    e->packed = packed_size;
    e->size = (uint32_t)size;
    e->offset = (uint32_t)ftell(z->f);
    const size_t length = strlen(e->name);
    put32(z->f, 0x04034b50); put16(z->f, 20); put16(z->f, 0x0800); put16(z->f, 8);
    put16(z->f, z->time); put16(z->f, z->date);
    put32(z->f, e->crc); put32(z->f, e->packed); put32(z->f, e->size);
    put16(z->f, (uint32_t)length); put16(z->f, 0);
    fwrite(e->name, 1, length, z->f);
    const int ok = fwrite(packed, 1, packed_size, z->f) == packed_size;
    free(packed);
    return ok;
}
static int zip_finish(Zip *z) {
    const uint32_t start = (uint32_t)ftell(z->f);
    for (int i = 0; i < z->count; ++i) {
        const size_t length = strlen(z->entries[i].name);
        put32(z->f, 0x02014b50); put16(z->f, 20); put16(z->f, 20); put16(z->f, 0x0800); put16(z->f, 8);
        put16(z->f, z->time); put16(z->f, z->date);
        put32(z->f, z->entries[i].crc); put32(z->f, z->entries[i].packed); put32(z->f, z->entries[i].size);
        put16(z->f, (uint32_t)length); put16(z->f, 0); put16(z->f, 0); put16(z->f, 0); put16(z->f, 0);
        put32(z->f, 0); put32(z->f, z->entries[i].offset);
        fwrite(z->entries[i].name, 1, length, z->f);
    }
    const uint32_t size = (uint32_t)ftell(z->f) - start;
    put32(z->f, 0x06054b50); put16(z->f, 0); put16(z->f, 0);
    put16(z->f, (uint32_t)z->count); put16(z->f, (uint32_t)z->count);
    put32(z->f, size); put32(z->f, start); put16(z->f, 0);
    return !ferror(z->f);
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int same_ci(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return 0;
    return 1;
}
void eoh_report_hide_user(char *text, size_t *size, size_t capacity, const char *name) {
    const size_t name_length = strlen(name);
    if (!name_length) return;
    static const char *const prefixes[] = {"\\Users\\", "/Users/", "\\\\Users\\\\"};
    static const char replacement[] = "<user>";
    const size_t rep = sizeof replacement - 1;
    for (int p = 0; p < 3; ++p) {
        const size_t pre = strlen(prefixes[p]);
        for (size_t i = 0; i + pre + name_length <= *size; ++i) {
            if (!same_ci(text + i, prefixes[p], pre) || !same_ci(text + i + pre, name, name_length)) continue;
            /* Only the whole folder name: it must end at a separator, quote or the end. */
            const size_t end = i + pre + name_length;
            const char next = end < *size ? text[end] : 0;
            if (next && next != '\\' && next != '/' && next != '"' && next != '\'' && next != ' ' && next != '\r' &&
                next != '\n' && next != ';' && next != ':')
                continue;
            if (*size - name_length + rep + 1 > capacity) return;
            memmove(text + i + pre + rep, text + end, *size - end + 1);
            memcpy(text + i + pre, replacement, rep);
            *size = *size - name_length + rep;
            i += pre + rep - 1;
        }
    }
}

/* Reports go on a public page, so no internet address of any player may be in them: 203.0.113.7 becomes <ip1>, the
 * same address the same name everywhere in one report. Home-network addresses (192.168.x.x) say nothing and stay. */
static int hidden_number(EohHidden *hidden, uint32_t address) {
    for (int i = 0; i < hidden->count; ++i) if (hidden->address[i] == address) return i + 1;
    if (hidden->count == EOH_HIDDEN_MAX) return 0;
    hidden->address[hidden->count] = address;
    return ++hidden->count;
}
static int is_home_address(uint32_t a) {
    const unsigned first = a >> 24, second = a >> 16 & 255;
    return first == 0 || first == 10 || first == 127 || first >= 224 || (first == 192 && second == 168) ||
           (first == 172 && second >= 16 && second < 32) || (first == 169 && second == 254);
}
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int hex_value(int c) { return is_digit(c) ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1; }
static int line_has(const char *line, size_t length, const char *word) {
    const size_t n = strlen(word);
    for (size_t i = 0; i + n <= length; ++i) if (!memcmp(line + i, word, n)) return 1;
    return 0;
}
void eoh_report_hide_addresses(char *text, size_t *size, EohHidden *hidden) {
    size_t out = 0;   /* never ahead of `in`: every replacement is shorter than what it replaces */
    for (size_t line = 0; line < *size;) {
        const char *end_of_line = memchr(text + line, '\n', *size - line);
        const size_t end = end_of_line ? (size_t)(end_of_line - text) + 1 : *size;
        /* The online libraries also print addresses as one number (0xC80071CB) and whole messages as raw bytes. */
        const int online = line_has(text + line, end - line, "[Lib.Np") || line_has(text + line, end - line, "[NpHandler");
        char before = 0;
        for (size_t in = line; in < end;) {
            size_t next = in;
            uint32_t address = 0;
            if (is_digit((unsigned char)text[in]) && !is_digit((unsigned char)before) && before != '.') {
                int part = 0;
                for (; part < 4; ++part) {
                    unsigned value = 0;
                    int digits = 0;
                    while (next < end && is_digit((unsigned char)text[next]) && digits < 4) {
                        value = value * 10 + (unsigned)(text[next++] - '0');
                        ++digits;
                    }
                    if (!digits || digits > 3 || value > 255) break;
                    address = address << 8 | value;
                    if (part < 3 && (next >= end || text[next++] != '.')) break;
                }
                if (part < 4 || (next + 1 < end && text[next] == '.' && is_digit((unsigned char)text[next + 1]))) next = in;
            }
            if (next == in && online && text[in] == '0' && in + 2 < end && text[in + 1] == 'x') {
                size_t p = in + 2;
                uint32_t value = 0;
                while (p < end && p < in + 11 && hex_value((unsigned char)text[p]) >= 0)
                    value = value << 4 | (uint32_t)hex_value((unsigned char)text[p++]);
                static const char *const names[] = {"addr=", "addr_nbo=", "endpoint=", "server=", "local_ip=", "from ", "server ("};
                int named = 0;
                for (size_t n = 0; n < sizeof names / sizeof *names; ++n) {
                    const size_t length = strlen(names[n]);
                    named |= out >= length && !memcmp(text + out - length, names[n], length);
                }
                if (named && p >= in + 8 && p <= in + 10) {   /* its first number is the last byte */
                    address = value >> 24 | (value >> 8 & 0xff00) | (value << 8 & 0xff0000) | value << 24;
                    next = p;
                }
            }
            if (next == in && online && end - in > 4 && !memcmp(text + in, "raw=", 4)) {
                memcpy(text + out, "raw=", 4);
                out += 4;
                in = end - (end_of_line ? 1 : 0);
                before = '=';
                continue;
            }
            if (next > in && !is_home_address(address)) {
                const int number = hidden_number(hidden, address);
                char name[16];
                const int length = number ? snprintf(name, sizeof name, "<ip%d>", number) : snprintf(name, sizeof name, "<ip>");
                memcpy(text + out, name, (size_t)length);
                out += (size_t)length;
                before = '>';
                in = next;
                continue;
            }
            before = text[in];
            text[out++] = text[in++];
        }
        line = end;
    }
    text[out] = 0;
    *size = out;
}

/* The user folder's name in UTF-8 and in the ANSI code page (logs use either). */
static void user_names(char utf8[260], char ansi[260]) {
    utf8[0] = ansi[0] = 0;
    wchar_t profile[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    const wchar_t *slash = wcsrchr(profile, L'\\');
    const wchar_t *name = slash ? slash + 1 : profile;
    WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, 260, NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, name, -1, ansi, 260, NULL, NULL);
}

/* A file's text, its last LOG_LIMIT bytes if longer (from the start of a line: the start says what must be hidden in
 * the rest, as in an online message printed byte by byte), with room for the user name replacement. */
static char *read_text(const wchar_t *path, size_t *size, size_t *capacity, int *cut) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    _fseeki64(f, 0, SEEK_END);
    const long long length = _ftelli64(f);
    *cut = length > LOG_LIMIT;
    const long long keep = *cut ? LOG_LIMIT : length;
    _fseeki64(f, length - keep, SEEK_SET);
    *capacity = (size_t)keep * 2 + 64;
    char *data = malloc(*capacity);
    if (!data) { fclose(f); return NULL; }
    *size = fread(data, 1, (size_t)keep, f);
    fclose(f);
    if (*cut) {
        const char *line = memchr(data, '\n', *size);
        const size_t skip = line ? (size_t)(line - data) + 1 : *size;
        memmove(data, data + skip, *size -= skip);
    }
    data[*size] = 0;
    return data;
}

int eoh_make_report(const wchar_t *user_dir, const char *pc_info, const wchar_t *out_zip, wchar_t *why, size_t why_size) {
    /* fight-prints.txt: online fights' per-frame fingerprints (SPARTAN_NET_PRINTS, set by the launcher's
     * Play Online), so two players' reports show whether and where their fights split. Never online.ini
     * (the account password). Missing files are skipped. */
    static const wchar_t *const files[] = {L"last-run.txt", L"previous-run.txt", L"previous-run-2.txt", L"previous-run-3.txt",
                                           L"previous-run-4.txt", L"prepare-log.txt", L"check-log.txt",
                                           L"spartanport.ini", L"launcher.ini", L"fight-prints.txt"};
    char name_utf8[260], name_ansi[260];
    user_names(name_utf8, name_ansi);
    EohHidden hidden = {0};
    Zip z = {0};
    SYSTEMTIME t;
    GetLocalTime(&t);
    z.time = (uint16_t)(t.wHour << 11 | t.wMinute << 5 | t.wSecond / 2);
    z.date = (uint16_t)((t.wYear - 1980) << 9 | t.wMonth << 5 | t.wDay);
    z.f = _wfopen(out_zip, L"wb");
    if (!z.f) { swprintf(why, why_size, L"Cannot create %ls", out_zip); return 0; }
    int ok = 1;
    char notes[1024] = "";
    for (size_t i = 0; ok && i < sizeof files / sizeof *files; ++i) {
        wchar_t path[MAX_PATH * 2];
        swprintf(path, MAX_PATH * 2, L"%ls\\%ls", user_dir, files[i]);
        size_t size = 0, capacity = 0;
        int cut = 0;
        char *text = read_text(path, &size, &capacity, &cut);
        if (!text) continue;
        eoh_report_hide_user(text, &size, capacity, name_utf8);
        if (strcmp(name_utf8, name_ansi)) eoh_report_hide_user(text, &size, capacity, name_ansi);
        eoh_report_hide_addresses(text, &size, &hidden);
        char name[64];
        WideCharToMultiByte(CP_UTF8, 0, files[i], -1, name, sizeof name, NULL, NULL);
        if (cut) snprintf(notes + strlen(notes), sizeof notes - strlen(notes), "%s: only its last 8 MB are included\n", name);
        ok = zip_add(&z, name, (const unsigned char *)text, size);
        free(text);
    }
    if (ok) {
        const size_t info_length = strlen(pc_info), length = info_length + strlen(notes);
        size_t size = length, capacity = length * 2 + 64;
        char *text = malloc(capacity);
        ok = text != NULL;
        if (ok) {
            memcpy(text, pc_info, info_length);
            memcpy(text + info_length, notes, strlen(notes) + 1);
            eoh_report_hide_user(text, &size, capacity, name_utf8);
            if (strcmp(name_utf8, name_ansi)) eoh_report_hide_user(text, &size, capacity, name_ansi);
            eoh_report_hide_addresses(text, &size, &hidden);
            ok = zip_add(&z, "pc-info.txt", (const unsigned char *)text, size);
            free(text);
        }
    }
    ok = ok && zip_finish(&z);
    if (fclose(z.f)) ok = 0;
    if (!ok) {
        DeleteFileW(out_zip);
        swprintf(why, why_size, L"Writing %ls failed (is the disk full?)", out_zip);
    }
    return ok;
}
