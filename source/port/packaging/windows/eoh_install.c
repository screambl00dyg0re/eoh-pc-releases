/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's update (eoh_install.h). */
#define WIN32_LEAN_AND_MEAN
#include "eoh_install.h"
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <winhttp.h>
#include <zlib.h>

#define PATH 1200
#define DEPTH 12
#define ZIP_MOST (600u << 20)     /* a download, and what comes out of it: far above any release so far */
#define UNPACKED_MOST (2048ull << 20)
#define FILES_MOST 20000

static int join(wchar_t *out, const wchar_t *folder, const wchar_t *name) {
    const int n = swprintf(out, PATH, L"%ls\\%ls", folder, name);
    return n > 0 && n < PATH;
}
static int there(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }
static int is_folder(const wchar_t *path) {
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}
static int make_folder(const wchar_t *path) { return CreateDirectoryW(path, NULL) || is_folder(path); }
/* Only ever for folders below update\. A link to another place is removed, not followed. */
static int remove_all(const wchar_t *path, int depth) {
    const DWORD a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES) return 1;
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(path);
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) return RemoveDirectoryW(path);
    if (depth > DEPTH) return 0;
    wchar_t inside[PATH];
    WIN32_FIND_DATAW file;
    int ok = join(inside, path, L"*");
    const HANDLE find = ok ? FindFirstFileW(inside, &file) : INVALID_HANDLE_VALUE;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(file.cFileName, L".") || !wcscmp(file.cFileName, L"..")) continue;
            ok = join(inside, path, file.cFileName) && remove_all(inside, depth + 1) && ok;
        } while (FindNextFileW(find, &file));
        FindClose(find);
    }
    return RemoveDirectoryW(path) && ok;
}

static int clear(const wchar_t *root);
/* ---- SHA-256 ---- */
typedef struct { BCRYPT_ALG_HANDLE algorithm; BCRYPT_HASH_HANDLE hash; } Sha;
static int sha_begin(Sha *s) {
    s->hash = NULL;
    if (BCryptOpenAlgorithmProvider(&s->algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0)) { s->algorithm = NULL; return 0; }
    return !BCryptCreateHash(s->algorithm, &s->hash, NULL, 0, NULL, 0, 0);
}
static int sha_end(Sha *s, unsigned char out[32]) {
    const int ok = s->hash && !BCryptFinishHash(s->hash, out, 32, 0);
    if (s->hash) BCryptDestroyHash(s->hash);
    if (s->algorithm) BCryptCloseAlgorithmProvider(s->algorithm, 0);
    return ok;
}
int eoh_sha256(const wchar_t *path, unsigned char out[32]) {
    static unsigned char part[65536];
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    Sha s;
    int ok = sha_begin(&s);
    for (size_t n; ok && (n = fread(part, 1, sizeof part, f)) > 0;) ok = !BCryptHashData(s.hash, part, (ULONG)n, 0);
    ok = ok && !ferror(f);
    fclose(f);
    return sha_end(&s, out) && ok;
}

/* ---- Download ---- */
int eoh_install_download(const wchar_t *root, const wchar_t *owner_repo, const EohRelease *release, EohProgress *progress) {
    static unsigned char part[65536];
    wchar_t folder[PATH], file[PATH], path[700];
    ULARGE_INTEGER room;
    if (!release->size || release->size > ZIP_MOST) return EOH_INSTALL_WRONG;
    if (!join(folder, root, L"update") || !join(file, folder, L"download.zip")) return EOH_INSTALL_DISK;
    if (!clear(root) || !make_folder(folder)) return EOH_INSTALL_DISK;
    /* The zip and what is in it: about three and a half times the zip. */
    if (GetDiskFreeSpaceExW(folder, &room, NULL, NULL) && room.QuadPart < (ULONGLONG)release->size * 4) return EOH_INSTALL_DISK;
    /* The address is made here, not taken from the reply: it can only be this project's own release. */
    swprintf(path, 700, L"/%ls/releases/download/%hs/%hs", owner_repo, release->tag, release->zip);
    HINTERNET session = WinHttpOpen(L"EyesOfHeavenLauncher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) WinHttpSetTimeouts(session, 10000, 10000, 20000, 20000);
    HINTERNET connection = session ? WinHttpConnect(session, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0) : NULL;
    /* GitHub sends the reader on to its file server; WinHTTP follows, but never from https to http. */
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
    DWORD status = 0, status_size = sizeof status, got = 0;
    int result = EOH_INSTALL_NETWORK;
    if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, NULL) &&
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX) &&
        status == 200) {
        Sha s;
        unsigned char is[32];
        FILE *f = _wfopen(file, L"wb");
        unsigned long long size = 0;
        int whole = 0, sha = sha_begin(&s);
        result = f && sha ? EOH_INSTALL_NETWORK : EOH_INSTALL_DISK;
        progress->total = (LONG)(release->size >> 10);
        while (f && sha) {
            if (progress->stop) { result = EOH_INSTALL_STOPPED; break; }
            if (!WinHttpReadData(request, part, sizeof part, &got)) break;
            if (!got) { whole = 1; break; }
            size += got;
            if (size > release->size) { result = EOH_INSTALL_CHANGED; break; }
            if (fwrite(part, 1, got, f) != got || BCryptHashData(s.hash, part, got, 0)) { result = EOH_INSTALL_DISK; break; }
            InterlockedExchange(&progress->done, (LONG)(size >> 10));
        }
        if (f && fclose(f) && whole) whole = 0, result = EOH_INSTALL_DISK;
        const int hashed = sha_end(&s, is);
        /* A connection that broke off early also looks like the end: then the size is wrong. */
        if (whole && size == release->size) result = hashed && !memcmp(is, release->sha256, 32) ? EOH_INSTALL_OK : EOH_INSTALL_CHANGED;
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    if (result != EOH_INSTALL_OK) remove_all(folder, 0);
    return result;
}

/* ---- Unpack ---- */
static unsigned number(const unsigned char *p, int bytes) {
    unsigned n = 0;
    while (bytes--) n = n << 8 | p[bytes];
    return n;
}
/* A name from the zip as a path below the release's folder ("eyes-of-heaven-windows/bin/x.dll" -> "bin\x.dll"; "" for
 * that folder itself). 0 for a name that could lead anywhere else, or to something that is the player's. */
static int safe_name(const unsigned char *raw, unsigned length, char top[64], wchar_t out[400]) {
    char name[400];
    if (!length || length >= sizeof name) return 0;
    for (unsigned i = 0; i < length; ++i) {
        const unsigned char c = raw[i];
        if (c < 32 || c > 126 || strchr("\\:*?\"<>|", c)) return 0; /* our own files have plain names */
        name[i] = (char)c;
    }
    name[length] = 0;
    char *slash = strchr(name, '/');
    if (!slash || slash == name || slash - name >= 64) return 0;
    *slash = 0;
    if (!top[0]) strcpy(top, name);
    if (strcmp(top, name) || !strcmp(name, ".") || !strcmp(name, "..")) return 0;
    char *rest = slash + 1;
    int first = 1;
    for (char *part = rest; *part;) {
        char *end = strchr(part, '/');
        const size_t n = end ? (size_t)(end - part) : strlen(part);
        /* Windows drops a dot or space at the end of a name: "user." is user. */
        if (!n || part[n - 1] == '.' || part[n - 1] == ' ') return 0;
        if (first && ((n == 4 && !_strnicmp(part, "user", 4)) || (n == 10 && !_strnicmp(part, "recompdata", 10)) || (n == 6 && !_strnicmp(part, "update", 6)))) return 0;
        first = 0;
        if (!end) break;
        part = end + 1;
    }
    for (char *c = rest; *c; ++c)
        if (*c == '/') *c = '\\';
    const size_t n = strlen(rest);
    if (n && rest[n - 1] == '\\') rest[n - 1] = 0;
    swprintf(out, 400, L"%hs", rest);
    return 1;
}
static int make_way(const wchar_t *base, const wchar_t *file) { /* the folders above a file */
    wchar_t path[PATH];
    if (!join(path, base, file)) return 0;
    for (wchar_t *p = path + wcslen(base) + 1; *p; ++p)
        if (*p == L'\\') {
            *p = 0;
            if (!make_folder(path)) return 0;
            *p = L'\\';
        }
    return 1;
}
/* One file out of the zip: its bytes, its size and its CRC must be what the zip's list says. */
static int unpack_one(FILE *zip, unsigned at, unsigned packed, unsigned size, unsigned crc, int method, const wchar_t *to) {
    static unsigned char in[65536], out[65536];
    unsigned char head[30];
    if (fseek(zip, (long)at, SEEK_SET) || fread(head, 1, 30, zip) != 30 || number(head, 4) != 0x04034b50 ||
        fseek(zip, (long)(number(head + 26, 2) + number(head + 28, 2)), SEEK_CUR)) return EOH_INSTALL_WRONG;
    FILE *f = _wfopen(to, L"wb");
    if (!f) return EOH_INSTALL_DISK;
    z_stream z = {0};
    int result = method == 0 || (method == 8 && inflateInit2(&z, -MAX_WBITS) == Z_OK) ? EOH_INSTALL_OK : EOH_INSTALL_WRONG, ended = method == 0;
    unsigned long long made = 0;
    uLong is = crc32(0, NULL, 0);
    while (result == EOH_INSTALL_OK && packed) {
        const unsigned n = packed < sizeof in ? packed : (unsigned)sizeof in;
        if (fread(in, 1, n, zip) != n) { result = EOH_INSTALL_WRONG; break; }
        packed -= n;
        z.next_in = in, z.avail_in = n;
        do {
            unsigned have = n;
            const unsigned char *data = in;
            if (method) {
                if (ended) { result = EOH_INSTALL_WRONG; break; }
                z.next_out = out, z.avail_out = sizeof out;
                const int r = inflate(&z, Z_NO_FLUSH);
                if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) { result = EOH_INSTALL_WRONG; break; }
                ended = r == Z_STREAM_END;
                have = (unsigned)sizeof out - z.avail_out, data = out;
            } else z.avail_in = 0;
            made += have;
            if (made > size) { result = EOH_INSTALL_WRONG; break; }
            is = crc32(is, data, have);
            if (fwrite(data, 1, have, f) != have) { result = EOH_INSTALL_DISK; break; }
        } while (z.avail_in || (method && !ended && !z.avail_out));
    }
    if (method == 8) inflateEnd(&z);
    if (fclose(f) && result == EOH_INSTALL_OK) result = EOH_INSTALL_DISK;
    return result == EOH_INSTALL_OK && (!ended || made != size || is != crc) ? EOH_INSTALL_WRONG : result;
}
int eoh_install_unpack(const wchar_t *root) {
    wchar_t folder[PATH], file[PATH], new[PATH], path[PATH], name[400];
    char top[64] = "";
    if (!join(folder, root, L"update") || !join(file, folder, L"download.zip") || !join(new, folder, L"new")) return EOH_INSTALL_DISK;
    if (!remove_all(new, 0) || !make_folder(new)) return EOH_INSTALL_DISK;
    FILE *zip = _wfopen(file, L"rb");
    if (!zip) return EOH_INSTALL_DISK;
    /* The list at the end. Ours have no comment there, so its last 22 bytes are where they must be. */
    unsigned char end[22], *list = NULL;
    unsigned count = 0, length = 0, start = 0;
    int result = EOH_INSTALL_WRONG;
    long size = 0;
    if (!fseek(zip, 0, SEEK_END) && (size = ftell(zip)) > 22 && !fseek(zip, size - 22, SEEK_SET) && fread(end, 1, 22, zip) == 22 && number(end, 4) == 0x06054b50) {
        count = number(end + 10, 2), length = number(end + 12, 4), start = number(end + 16, 4);
        if (count && count < FILES_MOST && length < 16u << 20 && start < (unsigned)size && length <= (unsigned)size - 22 - start &&
            (list = malloc(length + 1)) != NULL && !fseek(zip, (long)start, SEEK_SET) && fread(list, 1, length, zip) == length) result = EOH_INSTALL_OK;
    }
    unsigned long long all = 0;
    for (unsigned i = 0, at = 0; result == EOH_INSTALL_OK && i < count; ++i) {
        const unsigned char *e = list + at;
        if (length - at < 46 || number(e, 4) != 0x02014b50) { result = EOH_INSTALL_WRONG; break; }
        const unsigned flags = number(e + 8, 2), method = number(e + 10, 2), crc = number(e + 16, 4), packed = number(e + 20, 4), full = number(e + 24, 4),
                       n = number(e + 28, 2), more = number(e + 30, 2) + number(e + 32, 2), where = number(e + 42, 4);
        /* No passwords, no links (a Unix mode with S_IFLNK). */
        const int link = e[5] == 3 && (number(e + 40, 2) & 0170000) == 0120000;
        all += full;
        if (length - at - 46 < n + more || flags & 1 || link || all > UNPACKED_MOST || where >= start || packed > start - where || !safe_name(e + 46, n, top, name)) {
            result = EOH_INSTALL_WRONG;
            break;
        }
        at += 46 + n + more;
        if (!name[0]) continue;
        if (!make_way(new, name) || !join(path, new, name)) result = EOH_INSTALL_DISK;
        else if (e[46 + n - 1] == '/') result = make_folder(path) ? EOH_INSTALL_OK : EOH_INSTALL_DISK;
        else if (there(path)) result = EOH_INSTALL_WRONG; /* the same name twice */
        else result = unpack_one(zip, where, packed, full, crc, (int)method, path);
    }
    free(list);
    fclose(zip);
    if (result == EOH_INSTALL_OK && (!join(path, new, L"Eyes of Heaven.exe") || !there(path) || !join(path, new, L"bin\\Eyes of Heaven Game.exe") || !there(path)))
        result = EOH_INSTALL_WRONG;
    if (result != EOH_INSTALL_OK) remove_all(folder, 0);
    else DeleteFileW(file);
    return result;
}

/* ---- Swap ---- */
/* The launcher's own file comes last. Until then a cut-off swap leaves the old launcher in place, and its next start
 * undoes the rest. */
#define LAUNCHER L"Eyes of Heaven.exe"
static int move(const wchar_t *from, const wchar_t *to) {
    for (int i = 0;; ++i) {
        if (MoveFileExW(from, to, MOVEFILE_WRITE_THROUGH)) return 1;
        /* A virus scanner may still be reading what was just unpacked. */
        const DWORD error = GetLastError();
        if (i == 15 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)) return 0;
        Sleep(100);
    }
}
/* The parts of one version directly in its folder: 1 as long as each returned 1. */
static int each_part(const wchar_t *folder, int (*part)(const wchar_t *root, const wchar_t *name), const wchar_t *root) {
    static wchar_t names[1024][MAX_PATH]; /* first the names: the folder changes while they are moved */
    wchar_t all[PATH];
    WIN32_FIND_DATAW file;
    int count = 0, ok = join(all, folder, L"*");
    const HANDLE find = ok ? FindFirstFileW(all, &file) : INVALID_HANDLE_VALUE;
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(file.cFileName, L".") || !wcscmp(file.cFileName, L"..")) continue;
        if (count == 1024) ok = 0;
        else wcscpy(names[count++], file.cFileName);
    } while (ok && FindNextFileW(find, &file));
    FindClose(find);
    for (int i = 0; ok && i < count; ++i) ok = part(root, names[i]);
    return ok;
}
static int three(const wchar_t *root, const wchar_t *name, wchar_t *now, wchar_t *new, wchar_t *old) {
    wchar_t folder[PATH];
    return join(now, root, name) && join(folder, root, L"update\\new") && join(new, folder, name) && join(folder, root, L"update\\old") && join(old, folder, name);
}
static int swap_part(const wchar_t *root, const wchar_t *name) {
    wchar_t now[PATH], new[PATH], old[PATH];
    if (!_wcsicmp(name, LAUNCHER) || !_wcsicmp(name, L"mods")) return 1;
    return three(root, name, now, new, old) && (!there(now) || move(now, old)) && move(new, now);
}
static int put_back(const wchar_t *root, const wchar_t *name) {
    wchar_t now[PATH], new[PATH], old[PATH];
    if (!three(root, name, now, new, old)) return 0;
    /* What the new version put in its place goes back too, or away when that is not possible. */
    if (there(now) && !move(now, new) && !remove_all(now, 0)) return 0;
    return move(old, now);
}
static int undo(const wchar_t *root) {
    wchar_t old[PATH];
    return join(old, root, L"update\\old") && (!is_folder(old) || each_part(old, put_back, root));
}
int eoh_install_swap(const wchar_t *root) {
    wchar_t folder[PATH], path[PATH], now[PATH], new[PATH], old[PATH];
    if (!join(folder, root, L"update\\new") || !is_folder(folder) || !join(path, root, L"update\\old") || !remove_all(path, 0) || !make_folder(path)) return EOH_INSTALL_DISK;
    const int ok = each_part(folder, swap_part, root) && three(root, LAUNCHER, now, new, old) &&
                   /* A program that runs can be renamed, not replaced: the old one makes way first. */
                   (!there(now) || move(now, old)) && (move(new, now) || (move(old, now), 0));
    if (!ok) {
        undo(root);
        return EOH_INSTALL_IN_USE;
    }
    if (join(path, root, L"update\\done")) {
        const HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); return EOH_INSTALL_OK; }
    }
    undo(root);
    return EOH_INSTALL_DISK;
}
void eoh_install_undo(const wchar_t *root) {
    wchar_t done[PATH];
    if (join(done, root, L"update\\done")) DeleteFileW(done);
    undo(root);
}
/* What the player added beside the game program, such as ReShade's settings, moves to the new version. Programs and
 * DLLs do not: those are the old version's. */
static int carry(const wchar_t *root, const wchar_t *name) {
    wchar_t now[PATH], new[PATH], old[PATH], path[PATH];
    const wchar_t *const type = wcsrchr(name, L'.');
    if (type && (!_wcsicmp(type, L".dll") || !_wcsicmp(type, L".exe"))) return 1;
    if (swprintf(path, PATH, L"bin\\%ls", name) > 0 && three(root, path, now, new, old) && !there(now)) move(old, now);
    return 1;
}
/* update\ goes away. While it holds parts of the installed version (a swap that was cut off), these go back first;
 * "done" goes last, because without it what is left in old would count as such parts. */
static int clear(const wchar_t *root) {
    wchar_t folder[PATH], done[PATH], old[PATH], bin[PATH];
    if (!join(folder, root, L"update") || !join(done, folder, L"done") || !join(old, folder, L"old")) return 0;
    if (!is_folder(folder)) return !there(folder);
    if (!there(done)) { if (!undo(root)) return 0; }
    else {
        if (join(bin, old, L"bin") && is_folder(bin)) each_part(bin, carry, root);
        /* Of the mods folder only the how-to is ours. */
        wchar_t mods[PATH], from[PATH], to[PATH];
        if (join(from, folder, L"new\\mods\\README.txt") && there(from) && join(mods, root, L"mods") && make_folder(mods) && join(to, mods, L"README.txt"))
            MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING);
    }
    return remove_all(old, 0) && remove_all(folder, 0);
}
int eoh_install_lock(const wchar_t *root, HANDLE *lock) {
    wchar_t path[PATH];
    *lock = INVALID_HANDLE_VALUE;
    if (!join(path, root, L"update.lock")) return 1;
    for (int i = 0;; ++i) {
        *lock = CreateFileW(path, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (*lock != INVALID_HANDLE_VALUE) return 1;
        /* Access denied: the one before is just going away, or the folder is read-only. */
        const DWORD error = GetLastError();
        if (i == 5 || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)) return error != ERROR_SHARING_VIOLATION;
        Sleep(20);
    }
}
void eoh_install_tidy(const wchar_t *root) {
    wchar_t folder[PATH], old[PATH];
    HANDLE lock;
    if (!join(folder, root, L"update") || !join(old, folder, L"old") || !is_folder(folder)) return;
    /* Another launcher is updating: a download is left alone, but a swap is over in a moment, and until then parts of
     * this version are missing. */
    for (int i = 0; !eoh_install_lock(root, &lock); ++i)
        if (i == 30 || !is_folder(old)) return;
    /* The launcher before may still be closing. What cannot go now goes at the next start. */
    for (int i = 0; i < 20 && !clear(root); ++i) Sleep(100);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
}
