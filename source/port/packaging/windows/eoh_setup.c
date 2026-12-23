/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_LEAN_AND_MEAN
#include "eoh_setup.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- The game folder ---- */
static DWORD attributes_in(const wchar_t *dir, const wchar_t *name) {
    const size_t size = wcslen(dir) + wcslen(name) + 2;
    wchar_t *path = malloc(size * sizeof *path);
    if (!path) return INVALID_FILE_ATTRIBUTES;
    swprintf(path, size, L"%ls\\%ls", dir, name);
    const DWORD a = GetFileAttributesW(path);
    free(path);
    return a;
}
static int file_in(const wchar_t *dir, const wchar_t *name) {
    const DWORD a = attributes_in(dir, name);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static HANDLE list(const wchar_t *dir, const wchar_t *pattern, WIN32_FIND_DATAW *found) {
    const size_t size = wcslen(dir) + wcslen(pattern) + 2;
    wchar_t *path = malloc(size * sizeof *path);
    if (!path) return INVALID_HANDLE_VALUE;
    swprintf(path, size, L"%ls\\%ls", dir, pattern);
    HANDLE h = FindFirstFileExW(path, FindExInfoBasic, found, FindExSearchNameMatch, NULL, 0);
    free(path);
    return h;
}
static int dots(const wchar_t *name) { return !wcscmp(name, L".") || !wcscmp(name, L".."); }
static int not_empty(const wchar_t *dir, const wchar_t *name) {
    wchar_t pattern[64];
    WIN32_FIND_DATAW found;
    swprintf(pattern, 64, L"%ls\\*", name);
    HANDLE h = list(dir, pattern, &found);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int any = 0;
    do any = !dots(found.cFileName);
    while (!any && FindNextFileW(h, &found));
    FindClose(h);
    return any;
}
unsigned eoh_game_items(const wchar_t *dir) {
    unsigned have = 0;
    if (!dir[0]) return 0;
    if (file_in(dir, L"eboot.bin")) have |= 1u << EOH_ITEM_EBOOT;
    if (not_empty(dir, L"data")) have |= 1u << EOH_ITEM_DATA;
    if (file_in(dir, L"sce_sys\\param.sfo")) have |= 1u << EOH_ITEM_SYS;
    if (file_in(dir, L"sce_module\\libc.prx") && file_in(dir, L"sce_module\\libSceFios2.prx")) have |= 1u << EOH_ITEM_MODULE;
    return have;
}
static int count_items(unsigned have) {
    int n = 0;
    for (; have; have &= have - 1) ++n;
    return n;
}
/* A folder named data alone says nothing: something of the game must be there. */
static int looks_like_game(unsigned have) { return (have & ~(1u << EOH_ITEM_DATA)) != 0; }
static void consider(const wchar_t *dir, EohFound *out) {
    const unsigned have = eoh_game_items(dir);
    if (!looks_like_game(have)) return;
    /* The most complete one; eboot.bin decides between equals; then the first. */
    const int score = count_items(have) * 2 + (int)(have & 1), best = count_items(out->have) * 2 + (int)(out->have & 1);
    if (score <= best || wcslen(dir) >= EOH_SETUP_PATH) return;
    wcscpy(out->folder, dir);
    out->have = have;
}

typedef struct { wchar_t *path; int depth; } Folder;
enum { MAX_DEPTH = 4, MAX_FOLDERS = 5000, MAX_MS = 8000 };
static void search(const wchar_t *top, EohFound *out) {
    Folder *queue = calloc(MAX_FOLDERS, sizeof *queue);
    if (!queue) return;
    int count = 0;
    const ULONGLONG start = GetTickCount64();
    if ((queue[0].path = _wcsdup(top))) count = 1;
    for (int at = 0; at < count; ++at) {
        consider(queue[at].path, out);
        if (out->have == EOH_ITEMS_ALL || GetTickCount64() - start > MAX_MS) break;
        WIN32_FIND_DATAW found;
        HANDLE h = list(queue[at].path, L"*", &found);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const wchar_t *name = found.cFileName;
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                const wchar_t *dot = wcsrchr(name, L'.');
                if (dot && !_wcsicmp(dot, L".pkg")) out->package = 1;
                continue;
            }
            /* Links can lead in circles; hidden system folders never hold a game. */
            if (dots(name) || queue[at].depth == MAX_DEPTH || count == MAX_FOLDERS ||
                (found.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM)))
                continue;
            const size_t size = wcslen(queue[at].path) + wcslen(name) + 2;
            wchar_t *path = malloc(size * sizeof *path);
            if (!path) continue;
            swprintf(path, size, L"%ls\\%ls", queue[at].path, name);
            queue[count++] = (Folder){path, queue[at].depth + 1};
        } while (FindNextFileW(h, &found));
        FindClose(h);
    }
    for (int i = 0; i < count; ++i) free(queue[i].path);
    free(queue);
}
/* Cuts the last part of a path; 0 at the drive ("C:"). */
static int parent(wchar_t *path) {
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || slash == path) return 0;
    *slash = 0;
    return wcschr(path, L'\\') != NULL;
}
int eoh_find_game(const wchar_t *picked, EohFound *out) {
    memset(out, 0, sizeof *out);
    if (!picked[0]) return 0;
    wchar_t *dir = _wcsdup(picked);
    if (!dir) return 0;
    size_t length = wcslen(dir);
    while (length > 1 && (dir[length - 1] == L'\\' || dir[length - 1] == L'/')) dir[--length] = 0;
    const DWORD a = GetFileAttributesW(dir);
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        const wchar_t *dot = wcsrchr(dir, L'.');
        out->package = dot && !_wcsicmp(dot, L".pkg");
        parent(dir);
        /* A file next to eboot.bin (or eboot.bin itself): that folder. Its neighbours were not picked. */
        consider(dir, out);
    } else {
        search(dir, out);
        /* The player may have opened the game folder and picked one of its own folders. */
        for (int up = 0; up < 2 && out->have != EOH_ITEMS_ALL && parent(dir); ++up) consider(dir, out);
    }
    free(dir);
    if (out->have) out->package = 0;
    return out->have != 0;
}

/* ---- Online ---- */
static int used(const wchar_t *folder) {
    wchar_t path[EOH_SETUP_PATH];
    swprintf(path, EOH_SETUP_PATH, L"%ls\\launcher.ini", folder);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}
void eoh_user_folder(const wchar_t *root, const wchar_t *given, wchar_t *out, size_t size) {
    static wchar_t own[EOH_SETUP_PATH], theirs[EOH_SETUP_PATH];
    swprintf(own, EOH_SETUP_PATH, L"%ls\\user", root);
    if (given && given[0]) swprintf(theirs, EOH_SETUP_PATH, L"%ls", given);
    else swprintf(theirs, EOH_SETUP_PATH, L"%ls\\recompdata", root);
    const int recomp = used(theirs) || (given && given[0] && !used(own));
    swprintf(out, size, L"%ls", recomp ? theirs : own);
}
int eoh_name_ok(const char *name) {
    const size_t n = strlen(name);
    return n >= 3 && n <= 16 &&
           strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == n;
}
int eoh_first_line(const wchar_t *path, char *out, size_t size) {
    out[0] = 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    char line[512] = "";
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    const char *start = line;
    if (!strncmp(start, "\xef\xbb\xbf", 3)) start += 3; /* Notepad's mark */
    start += strspn(start, " \t");
    size_t n = strcspn(start, "\r\n");
    while (n && (start[n - 1] == ' ' || start[n - 1] == '\t')) --n;
    if (!n || n >= size) return 0;
    memcpy(out, start, n);
    out[n] = 0;
    return 1;
}
int eoh_server_answers(const char *address, int timeout_ms) {
    char host[256];
    const char *colon = strrchr(address, ':');
    if (!colon || colon == address || (size_t)(colon - address) >= sizeof host) return 0;
    memcpy(host, address, (size_t)(colon - address));
    host[colon - address] = 0;
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 0;
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *all = NULL;
    int ok = 0;
    if (!getaddrinfo(host, colon + 1, &hints, &all))
        for (struct addrinfo *a = all; a && !ok; a = a->ai_next) {
            SOCKET s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s == INVALID_SOCKET) continue;
            u_long nonblocking = 1;
            ioctlsocket(s, (long)FIONBIO, &nonblocking);
            ok = connect(s, a->ai_addr, (int)a->ai_addrlen) == 0;
            if (!ok && WSAGetLastError() == WSAEWOULDBLOCK) {
                fd_set writable, failed;
                FD_ZERO(&writable);
                FD_ZERO(&failed);
                writable.fd_array[writable.fd_count++] = s;
                failed.fd_array[failed.fd_count++] = s;
                const struct timeval wait = {timeout_ms / 1000, timeout_ms % 1000 * 1000};
                ok = select(0, NULL, &writable, &failed, &wait) > 0 && FD_ISSET(s, &writable);
            }
            closesocket(s);
        }
    if (all) freeaddrinfo(all);
    WSACleanup();
    return ok;
}

/* ---- Settings ---- */
static char *read_all(const wchar_t *path, size_t *size) {
    *size = 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long length = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = length >= 0 && length < 16 << 20 ? malloc((size_t)length + 1) : NULL;
    if (text) {
        *size = fread(text, 1, (size_t)length, f);
        text[*size] = 0;
    }
    fclose(f);
    return text;
}
static int is_key(const char *line, const char *key) {
    const size_t n = strlen(key);
    return !strncmp(line, key, n) && line[n] == '=';
}
int eoh_setting(const wchar_t *file, const char *key, char *out, size_t size) {
    size_t length;
    int found = 0;
    char *text = read_all(file, &length);
    for (char *line = text; line && *line;) {
        const size_t n = strcspn(line, "\r\n");
        if (is_key(line, key)) {
            snprintf(out, size, "%.*s", (int)(n - strlen(key) - 1), line + strlen(key) + 1);
            found = 1;
        }
        line += n;
        line += strspn(line, "\r\n");
    }
    free(text);
    return found;
}
int eoh_settings_write(const wchar_t *file, const char *const *pairs, int count, const char *drop) {
    size_t length;
    char *text = read_all(file, &length);
    /* A file that is there but cannot be read must not be replaced by an almost empty one. */
    if (!text && GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES) return 0;
    const size_t size = wcslen(file) + 5;
    wchar_t *temp = malloc(size * sizeof *temp);
    if (!temp) { free(text); return 0; }
    swprintf(temp, size, L"%ls.new", file);
    FILE *out = _wfopen(temp, L"wb");
    if (!out) { free(temp); free(text); return 0; }
    if (!text) fputs("# Eyes of Heaven settings (in-game menu: F1 / R3+L2)\n", out);
    for (char *line = text; line && *line;) {
        const char *end = strchr(line, '\n');
        const size_t n = end ? (size_t)(end - line) + 1 : strlen(line);
        int keep = !drop || !is_key(line, drop);
        for (int i = 0; keep && i < count; ++i) keep = !is_key(line, pairs[i * 2]);
        if (keep) fwrite(line, 1, n, out);
        if (keep && !end) fputc('\n', out);
        line += n;
    }
    for (int i = 0; i < count; ++i) fprintf(out, "%s=%s\n", pairs[i * 2], pairs[i * 2 + 1]);
    const int error = ferror(out);
    const int ok = !fclose(out) && !error && MoveFileExW(temp, file, MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(temp);
    free(temp);
    free(text);
    return ok;
}
int eoh_log_lost(const wchar_t *log) {
    FILE *f = _wfopen(log, L"rb"); /* line by line: a long game's log can be large */
    char line[4096];
    int lost = 0;
    while (f && !lost && fgets(line, sizeof line, f)) lost = strstr(line, "Device lost") != NULL;
    if (f) fclose(f);
    return lost;
}
int eoh_safer_step(const char *fps60, const char *size, const char *aa) {
    if (strcmp(aa, "off") && strcmp(aa, "fxaa") && strcmp(aa, "smaa")) return EOH_SAFER_SMAA;
    return strcmp(fps60, "0") || strcmp(size, "1280x720") || !strcmp(aa, "smaa") ? EOH_SAFER_LIGHT : EOH_SAFER_NONE;
}
