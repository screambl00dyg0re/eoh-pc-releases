/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's "Add to Steam" (see eoh_steam.h). Steam keeps non-Steam games in
 * userdata\<account>\config\shortcuts.vdf, a binary key/value file: 0x00 starts a map, 0x01 a text,
 * 0x02 a 32-bit number, 0x08 ends a map; the file is map "shortcuts" holding maps "0", "1", ... and ends
 * with 0x08 0x08. A new entry goes before that end with the next free number. Pictures go in
 * config\grid: <id>p.png (library, 600x900), <id>.png (wide, 920x430), <id>_hero.png (banner) and
 * <id>_icon.png. Steam overwrites the file when it exits, so it must not be running. */
#define COBJMACROS
#include "eoh_steam.h"
#include <windows.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APP_NAME "JoJo's Bizarre Adventure: Eyes of Heaven"
#define APP_NAME_W L"JoJo's Bizarre Adventure: Eyes of Heaven"
#define ONLINE_OPTION "--play-online"
static const char *app_name(int online) { return online ? APP_NAME " Online" : APP_NAME; }

int eoh_steam_folder(wchar_t *out, size_t size) {
    DWORD bytes = (DWORD)(size * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, out, &bytes))
        return 0;
    for (wchar_t *c = out; *c; ++c) if (*c == L'/') *c = L'\\';
    wchar_t check[1024];
    swprintf(check, 1024, L"%ls\\userdata", out);
    return GetFileAttributesW(check) != INVALID_FILE_ATTRIBUTES;
}

int eoh_steam_running(void) {
    DWORD pid = 0, bytes = sizeof pid;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", RRF_RT_REG_DWORD, NULL, &pid,
                     &bytes) || !pid)
        return 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return 0;
    DWORD code = 0;
    const int alive = GetExitCodeProcess(p, &code) && code == STILL_ACTIVE;
    CloseHandle(p);
    return alive;
}

static unsigned crc32(const unsigned char *p, size_t n) {
    unsigned c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void utf8(const wchar_t *w, char *out, int size) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, size, NULL, NULL)) out[0] = 0;
}

/* Steam's own rule for a shortcut's ID: CRC-32 of the quoted target and the name, top bit set. */
unsigned eoh_steam_appid(const wchar_t *exe, int online) {
    char target[2048], key[2200];
    utf8(exe, target, sizeof target);
    const int n = snprintf(key, sizeof key, "\"%s\"%s", target, app_name(online));
    return crc32((const unsigned char *)key, (size_t)n) | 0x80000000u;
}

/* ---- shortcuts.vdf ---- */
typedef struct { unsigned char *p; size_t n, cap; } Buf;
static int put(Buf *b, const void *s, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->n + n) cap *= 2;
        unsigned char *q = realloc(b->p, cap);
        if (!q) return 0;
        b->p = q, b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    return 1;
}
static void put_text(Buf *b, const char *key, const char *value) {
    put(b, "\x01", 1); put(b, key, strlen(key) + 1); put(b, value, strlen(value) + 1);
}
static void put_int(Buf *b, const char *key, unsigned value) {
    put(b, "\x02", 1); put(b, key, strlen(key) + 1); put(b, &value, 4);
}

/* Skips one map's contents (after its key); returns the offset after its 0x08, or 0 if malformed. */
static size_t skip_map(const unsigned char *d, size_t n, size_t at, int depth) {
    if (depth > 16) return 0;
    while (at < n) {
        const unsigned char type = d[at++];
        if (type == 8) return at;
        const unsigned char *end = memchr(d + at, 0, n - at);
        if (!end) return 0;
        at = (size_t)(end - d) + 1;
        if (type == 0) { if (!(at = skip_map(d, n, at, depth + 1))) return 0; }
        else if (type == 1) { end = memchr(d + at, 0, n - at); if (!end) return 0; at = (size_t)(end - d) + 1; }
        else if (type == 2) at += 4;
        else if (type == 7) at += 8;
        else return 0;
        if (at > n) return 0;
    }
    return 0;
}

static int holds(const unsigned char *d, size_t from, size_t to, const char *text) {
    const size_t n = strlen(text);
    for (size_t k = from; k + n <= to; ++k) if (!memcmp(d + k, text, n)) return 1;
    return 0;
}

/* Adds the entry to one list. Returns EOH_STEAM_ADDED, _ALREADY or _FAILED. Both entries start the same program:
 * the launch options tell them apart (the player may have renamed them). keep_backup: this press already wrote it. */
static int add_to_list(const wchar_t *path, const char *exe_q, const char *dir_q, const char *icon, unsigned appid, int online,
                       int keep_backup) {
    static const unsigned char head[] = "\0shortcuts";
    unsigned char *d = NULL;
    size_t n = 0;
    FILE *f = _wfopen(path, L"rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size > 0 && size < 64 << 20 && (d = malloc((size_t)size)) && fread(d, 1, (size_t)size, f) == (size_t)size)
            n = (size_t)size;
        fclose(f);
        if (size > 0 && !n) { free(d); return EOH_STEAM_FAILED; }
    }
    /* The list's top-level entries: is ours there, and what is the next free number? */
    unsigned next = 0;
    if (n) {
        if (n < sizeof head + 2 || memcmp(d, head, sizeof head) || d[n - 1] != 8 || d[n - 2] != 8) { free(d); return EOH_STEAM_FAILED; }
        size_t at = sizeof head;
        while (at < n - 2) {
            if (d[at] != 0) { free(d); return EOH_STEAM_FAILED; }
            const unsigned index = (unsigned)strtoul((const char *)d + at + 1, NULL, 10);
            const size_t body = at + 1 + strlen((const char *)d + at + 1) + 1;
            const size_t end = skip_map(d, n, body, 0);
            if (!end) { free(d); return EOH_STEAM_FAILED; }
            if (holds(d, body, end, exe_q) && holds(d, body, end, ONLINE_OPTION) == online) { free(d); return EOH_STEAM_ALREADY; }
            if (index + 1 > next) next = index + 1;
            at = end;
        }
        if (at != n - 2) { free(d); return EOH_STEAM_FAILED; }
    }
    Buf b = {0};
    if (n) put(&b, d, n - 2);
    else put(&b, head, sizeof head);
    char key[16];
    snprintf(key, sizeof key, "%u", next);
    put(&b, "\0", 1); put(&b, key, strlen(key) + 1);
    put_int(&b, "appid", appid);
    put_text(&b, "AppName", app_name(online));
    put_text(&b, "Exe", exe_q);
    put_text(&b, "StartDir", dir_q);
    put_text(&b, "icon", icon);
    put_text(&b, "ShortcutPath", "");
    put_text(&b, "LaunchOptions", online ? ONLINE_OPTION : "--play");
    put_int(&b, "IsHidden", 0);
    put_int(&b, "AllowDesktopConfig", 1);
    put_int(&b, "AllowOverlay", 1);
    put_int(&b, "OpenVR", 0);
    put_int(&b, "Devkit", 0);
    put_text(&b, "DevkitGameID", "");
    put_int(&b, "DevkitOverrideAppID", 0);
    put_int(&b, "LastPlayTime", 0);
    put_text(&b, "FlatpakAppID", "");
    put(&b, "\0tags\0\x08", 7);
    const int ok = put(&b, "\x08\x08\x08", 3);
    free(d);
    if (!ok) { free(b.p); return EOH_STEAM_FAILED; }
    wchar_t temp[1100], backup[1100];
    swprintf(temp, 1100, L"%ls.eoh-new", path);
    swprintf(backup, 1100, L"%ls.eoh-backup", path);
    if (n && !keep_backup) CopyFileW(path, backup, FALSE);
    f = _wfopen(temp, L"wb");
    const int written = f && fwrite(b.p, 1, b.n, f) == b.n;
    if (f) fclose(f);
    free(b.p);
    if (!written || !MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(temp); return EOH_STEAM_FAILED; }
    return EOH_STEAM_ADDED;
}

/* ---- pictures (Windows Imaging Component) ---- */
static IWICBitmapSource *load_png(IWICImagingFactory *wic, const wchar_t *path) {
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(wic, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)))
        return NULL;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frame)) && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(wic, &conv)) &&
        FAILED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppBGRA,
                                              WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))) {
        IWICFormatConverter_Release(conv);
        conv = NULL;
    }
    if (frame) IWICBitmapFrameDecode_Release(frame);
    IWICBitmapDecoder_Release(dec);
    return (IWICBitmapSource *)conv;
}

/* The ONLINE stripe, from memory. */
static IWICBitmapSource *load_band(IWICImagingFactory *wic, const void *data, size_t size) {
    IWICStream *stream = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *out = NULL;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(wic, &stream)) &&
        SUCCEEDED(IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)size)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(wic, (IStream *)stream, NULL, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frame)) &&
        FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource *)frame, &out)))
        out = NULL;
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (stream) IWICStream_Release(stream);
    return out;
}

/* Copies rectangle (x,y,w,h) of src, scaled to (ow,oh), into pixels at (dx,dy) of a canvas cw wide. */
static int draw(IWICImagingFactory *wic, IWICBitmapSource *src, int x, int y, int w, int h, int ow, int oh,
                unsigned char *canvas, int cw, int dx, int dy) {
    IWICBitmapClipper *clip = NULL;
    IWICBitmapScaler *scale = NULL;
    WICRect r = {x, y, w, h};
    int ok = SUCCEEDED(IWICImagingFactory_CreateBitmapClipper(wic, &clip)) &&
             SUCCEEDED(IWICBitmapClipper_Initialize(clip, src, &r)) &&
             SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(wic, &scale)) &&
             SUCCEEDED(IWICBitmapScaler_Initialize(scale, (IWICBitmapSource *)clip, (UINT)ow, (UINT)oh,
                                                   (WICBitmapInterpolationMode)4 /* HighQualityCubic */));
    if (ok) {
        WICRect all = {0, 0, ow, oh};
        ok = SUCCEEDED(IWICBitmapScaler_CopyPixels(scale, &all, (UINT)cw * 4, (UINT)(cw * 4 * oh),
                                                   canvas + ((size_t)dy * cw + dx) * 4));
    }
    if (scale) IWICBitmapScaler_Release(scale);
    if (clip) IWICBitmapClipper_Release(clip);
    return ok;
}

static int save_png(IWICImagingFactory *wic, const wchar_t *path, const unsigned char *pixels, int w, int h) {
    IWICStream *stream = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    int ok = SUCCEEDED(IWICImagingFactory_CreateStream(wic, &stream)) &&
             SUCCEEDED(IWICStream_InitializeFromFilename(stream, path, GENERIC_WRITE)) &&
             SUCCEEDED(IWICImagingFactory_CreateEncoder(wic, &GUID_ContainerFormatPng, NULL, &enc)) &&
             SUCCEEDED(IWICBitmapEncoder_Initialize(enc, (IStream *)stream, WICBitmapEncoderNoCache)) &&
             SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(enc, &frame, NULL)) &&
             SUCCEEDED(IWICBitmapFrameEncode_Initialize(frame, NULL)) &&
             SUCCEEDED(IWICBitmapFrameEncode_SetSize(frame, (UINT)w, (UINT)h)) &&
             SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(frame, &format)) &&
             IsEqualGUID(&format, &GUID_WICPixelFormat32bppBGRA) &&
             SUCCEEDED(IWICBitmapFrameEncode_WritePixels(frame, (UINT)h, (UINT)w * 4, (UINT)(w * h * 4), (BYTE *)pixels)) &&
             SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) && SUCCEEDED(IWICBitmapEncoder_Commit(enc));
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (stream) IWICStream_Release(stream);
    return ok;
}

/* The stripe across a canvas cw wide: its middle, so the word stays centred. 1 when there is no stripe to draw. */
static int stripe(IWICImagingFactory *wic, IWICBitmapSource *band, unsigned char *canvas, int cw, int y, int h) {
    UINT bw = 0, bh = 0;
    if (!band) return 1;
    IWICBitmapSource_GetSize(band, &bw, &bh);
    const int w = (int)((long long)bh * cw / h);
    return w > 0 && w <= (int)bw && draw(wic, band, ((int)bw - w) / 2, 0, w, (int)bh, cw, h, canvas, cw, 0, y);
}

/* Makes the four pictures in grid. Returns how many were written. */
static int pictures(const wchar_t *sce_sys, const wchar_t *grid, unsigned appid, const void *band_data, size_t band_size,
                    wchar_t *icon_out, size_t icon_size) {
    IWICImagingFactory *wic = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic)))
        return 0;
    wchar_t path[1100];
    swprintf(path, 1100, L"%ls\\icon0.png", sce_sys);
    IWICBitmapSource *icon = load_png(wic, path);
    swprintf(path, 1100, L"%ls\\pic0.png", sce_sys);
    IWICBitmapSource *art = load_png(wic, path);
    swprintf(path, 1100, L"%ls\\pic1.png", sce_sys);
    IWICBitmapSource *cover = load_png(wic, path);
    IWICBitmapSource *band = band_data ? load_band(wic, band_data, band_size) : NULL;
    int made = 0;
    UINT aw = 0, ah = 0, iw = 0, ih = 0, cw = 0, ch = 0;
    if (art) IWICBitmapSource_GetSize(art, &aw, &ah);
    if (icon) IWICBitmapSource_GetSize(icon, &iw, &ih);
    if (cover) IWICBitmapSource_GetSize(cover, &cw, &ch);
    unsigned char *px = malloc(600 * 900 * 4);
    /* Library (600x900): a tall slice of the art with the square cover below it. */
    if (px && art && icon && aw >= 1140 && ah >= 1080 && iw && ih) {
        swprintf(path, 1100, L"%ls\\%up.png", grid, appid);
        if (draw(wic, art, 420, 0, 720, 1080, 600, 900, px, 600, 0, 0) &&
            draw(wic, icon, 0, 0, (int)iw, (int)ih, 600, 600, px, 600, 0, 300) && stripe(wic, band, px, 600, 224, 76) &&
            save_png(wic, path, px, 600, 900))
            ++made;
    }
    /* Wide (920x430): the cover with its title, cut to Steam's shape around the middle. */
    if (px && cover && cw >= 1920 && ch >= 1080) {
        swprintf(path, 1100, L"%ls\\%u.png", grid, appid);
        if (draw(wic, cover, 0, 91, 1920, 897, 920, 430, px, 920, 0, 0) && stripe(wic, band, px, 920, 360, 70) &&
            save_png(wic, path, px, 920, 430))
            ++made;
    }
    free(px);
    /* Banner: the art as it is; icon: the square cover. */
    swprintf(path, 1100, L"%ls\\pic0.png", sce_sys);
    wchar_t to[1100];
    swprintf(to, 1100, L"%ls\\%u_hero.png", grid, appid);
    if (art && CopyFileW(path, to, FALSE)) ++made;
    swprintf(path, 1100, L"%ls\\icon0.png", sce_sys);
    swprintf(to, 1100, L"%ls\\%u_icon.png", grid, appid);
    int icon_made = 0;
    if (band && icon && iw >= 64 && ih >= 64 && iw <= 1024 && ih <= 1024 && (px = malloc((size_t)iw * ih * 4))) {
        const int h = (int)ih / 4;
        icon_made = draw(wic, icon, 0, 0, (int)iw, (int)ih, (int)iw, (int)ih, px, (int)iw, 0, 0) &&
                    stripe(wic, band, px, (int)iw, (int)ih - h, h) && save_png(wic, to, px, (int)iw, (int)ih);
        free(px);
    }
    if (icon_made || (icon && CopyFileW(path, to, FALSE))) { ++made; swprintf(icon_out, icon_size, L"%ls", to); }
    if (icon) IWICBitmapSource_Release(icon);
    if (art) IWICBitmapSource_Release(art);
    if (cover) IWICBitmapSource_Release(cover);
    if (band) IWICBitmapSource_Release(band);
    IWICImagingFactory_Release(wic);
    return made;
}

int eoh_steam_add(const wchar_t *steam, const wchar_t *exe, const wchar_t *start_dir, const wchar_t *sce_sys,
                  const void *band, size_t band_size, wchar_t *what, size_t what_size) {
    what[0] = 0;
    wchar_t pattern[1100];
    swprintf(pattern, 1100, L"%ls\\userdata\\*", steam);
    WIN32_FIND_DATAW found;
    HANDLE h = FindFirstFileW(pattern, &found);
    if (h == INVALID_HANDLE_VALUE) {
        swprintf(what, what_size, L"Steam has no accounts on this PC yet (no userdata folder). Sign in to Steam once.");
        return EOH_STEAM_NO_STEAM;
    }
    char exe_q[2100], dir_q[2100], exe8[2048], dir8[2048];
    utf8(exe, exe8, sizeof exe8);
    utf8(start_dir, dir8, sizeof dir8);
    snprintf(exe_q, sizeof exe_q, "\"%s\"", exe8);
    snprintf(dir_q, sizeof dir_q, "\"%s\"", dir8);
    int accounts = 0, added = 0, already = 0, failed = 0, pics = 0;
    do {
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const wchar_t *name = found.cFileName;
        if (!name[0] || wcsspn(name, L"0123456789") != wcslen(name) || !wcscmp(name, L"0")) continue; /* "0" = no account */
        ++accounts;
        wchar_t config[1100], grid[1100], list[1100], icon[1100] = L"";
        swprintf(config, 1100, L"%ls\\userdata\\%ls\\config", steam, name);
        swprintf(grid, 1100, L"%ls\\grid", config);
        swprintf(list, 1100, L"%ls\\shortcuts.vdf", config);
        CreateDirectoryW(config, NULL);
        CreateDirectoryW(grid, NULL);
        for (int online = 0, changed = 0; online < 2; ++online) {
            const unsigned appid = eoh_steam_appid(exe, online);
            icon[0] = 0;
            if (sce_sys && sce_sys[0])
                pics += pictures(sce_sys, grid, appid, online ? band : NULL, online ? band_size : 0, icon, 1100);
            char icon8[2048];
            utf8(icon, icon8, sizeof icon8);
            const int r = add_to_list(list, exe_q, dir_q, icon8, appid, online, changed);
            if (r == EOH_STEAM_ADDED) ++added, changed = 1;
            else if (r == EOH_STEAM_ALREADY) ++already;
            else ++failed;
        }
    } while (FindNextFileW(h, &found));
    FindClose(h);
    if (!accounts) {
        swprintf(what, what_size, L"Steam has no accounts on this PC yet. Sign in to Steam once, close it, then try again.");
        return EOH_STEAM_NO_STEAM;
    }
    if (failed && !added && !already) {
        swprintf(what, what_size, L"Steam's list of non-Steam games could not be read or written. Nothing was changed.");
        return EOH_STEAM_FAILED;
    }
    swprintf(what, what_size, L"%ls%ls",
             added ? L"Start Steam and look for \"" APP_NAME_W L"\". There are two of them: the normal one, and one with Online at the "
                     L"end that goes straight into Play Online."
                   : L"Both entries were already there: the normal one, and the one with Online at the end. Their pictures were refreshed.",
             pics ? L"" : L" (No pictures: the game folder's sce_sys pictures were not found.)");
    return added ? EOH_STEAM_ADDED : EOH_STEAM_ALREADY;
}
