/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copies of the player's saves (eoh_saves.h). A copy is made as "<date>.part" and gets its name when all of it is on
 * the disk, so a half-made one is never offered. */
#define WIN32_LEAN_AND_MEAN
#include "eoh_saves.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PATH 1200
#define DEPTH 8 /* savedata\<user>\<game>\<save>\... is 4 */

typedef int (*Each)(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context);

static int is_folder(const wchar_t *path) {
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static int join(wchar_t *out, const wchar_t *folder, const wchar_t *name) {
    const int n = swprintf(out, PATH, L"%ls\\%ls", folder, name);
    return n > 0 && n < PATH;
}
/* Calls each for everything directly in the folder, while it returns 1. 0 when it did not, or the folder cannot be
 * read. Links to other places are not followed or touched. */
static int each_in(const wchar_t *folder, Each each, void *context) {
    wchar_t path[PATH];
    WIN32_FIND_DATAW file;
    if (!join(path, folder, L"*")) return 0;
    const HANDLE find = FindFirstFileW(path, &file);
    if (find == INVALID_HANDLE_VALUE) return 0;
    int ok = 1;
    do {
        if (!wcscmp(file.cFileName, L".") || !wcscmp(file.cFileName, L"..") || (file.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        ok = join(path, folder, file.cFileName) && each(path, &file, context);
    } while (ok && FindNextFileW(find, &file));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = 0;
    FindClose(find);
    return ok;
}

/* ---- Removing, copying, comparing ---- */
static int remove_folder(const wchar_t *folder);
static int remove_one(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    (void)context;
    if (file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return remove_folder(path);
    if (file->dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(path);
}
static int remove_folder(const wchar_t *folder) {
    if (!is_folder(folder)) return 1;
    return each_in(folder, remove_one, NULL) && RemoveDirectoryW(folder);
}

typedef struct { const wchar_t *to; int depth; } Copy;
static int copy_folder(const wchar_t *from, const wchar_t *to, int depth);
static int copy_one(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    const Copy *copy = context;
    wchar_t to[PATH];
    if (!join(to, copy->to, file->cFileName)) return 0;
    if (file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return copy_folder(path, to, copy->depth + 1);
    if (!CopyFileW(path, to, FALSE)) return 0;
    /* On the disk now, not whenever Windows gets to it: the copy is for a power cut. */
    SetFileAttributesW(to, FILE_ATTRIBUTE_NORMAL);
    const HANDLE f = CreateFileW(to, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    const int ok = FlushFileBuffers(f);
    CloseHandle(f);
    return ok;
}
static int copy_folder(const wchar_t *from, const wchar_t *to, int depth) {
    Copy copy = {to, depth};
    if (depth > DEPTH || (!CreateDirectoryW(to, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)) return 0;
    return each_in(from, copy_one, &copy);
}

static int same_file(const wchar_t *a, const wchar_t *b) {
    static char x[65536], y[65536];
    FILE *f = _wfopen(a, L"rb"), *g = _wfopen(b, L"rb");
    int same = f && g;
    while (same) {
        const size_t n = fread(x, 1, sizeof x, f), m = fread(y, 1, sizeof y, g);
        same = n == m && !memcmp(x, y, n) && !ferror(f) && !ferror(g);
        if (n < sizeof x) break;
    }
    if (f) fclose(f);
    if (g) fclose(g);
    return same;
}
/* Everything in the folder is in the other one too, with the same contents (contents: 0 looks at the names only). */
typedef struct { const wchar_t *other; int contents; } Match;
static int match_one(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    const Match *match = context;
    wchar_t other[PATH];
    if (!join(other, match->other, file->cFileName)) return 0;
    if (file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        Match inside = {other, match->contents};
        return is_folder(other) && each_in(path, match_one, &inside);
    }
    return match->contents ? same_file(path, other) : GetFileAttributesW(other) != INVALID_FILE_ATTRIBUTES;
}
static int same_folder(const wchar_t *a, const wchar_t *b) {
    Match forth = {b, 1}, back = {a, 0};
    return each_in(a, match_one, &forth) && each_in(b, match_one, &back);
}

static int add_size(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    if (file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return each_in(path, add_size, context);
    *(unsigned long long *)context += (unsigned long long)file->nFileSizeHigh << 32 | file->nFileSizeLow;
    return 1;
}

/* ---- The copies ---- */
static int digits(const wchar_t *text, int count) {
    int n = 0;
    for (int i = 0; i < count; ++i) {
        if (text[i] < L'0' || text[i] > L'9') return -1;
        n = n * 10 + (text[i] - L'0');
    }
    return n;
}
/* "2026-12-22 08-35-12", and nothing else: a name from outside cannot lead to another folder. */
static int read_name(const wchar_t *name, EohSaveCopy *copy) {
    static const wchar_t form[] = L"0000-00-00 00-00-00";
    if (wcslen(name) != 19) return 0;
    for (int i = 0; i < 19; ++i)
        if (form[i] != L'0' && name[i] != form[i]) return 0;
    const int year = digits(name, 4), month = digits(name + 5, 2), day = digits(name + 8, 2), hour = digits(name + 11, 2),
              minute = digits(name + 14, 2), second = digits(name + 17, 2);
    if (year < 0 || month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
        return 0;
    memset(copy, 0, sizeof *copy);
    wcscpy(copy->name, name);
    copy->when.wYear = (WORD)year, copy->when.wMonth = (WORD)month, copy->when.wDay = (WORD)day;
    copy->when.wHour = (WORD)hour, copy->when.wMinute = (WORD)minute, copy->when.wSecond = (WORD)second;
    return 1;
}
typedef struct { EohSaveCopy *all; size_t count, room; } List;
static int list_one(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    List *list = context;
    EohSaveCopy copy;
    (void)path;
    if (!(file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !read_name(file->cFileName, &copy)) return 1;
    if (list->count == list->room) {
        const size_t room = list->room ? list->room * 2 : 32;
        EohSaveCopy *all = realloc(list->all, room * sizeof *all);
        if (!all) return 0;
        list->all = all, list->room = room;
    }
    list->all[list->count++] = copy;
    return 1;
}
static int newest_first(const void *a, const void *b) {
    return wcscmp(((const EohSaveCopy *)b)->name, ((const EohSaveCopy *)a)->name);
}
/* All of them, newest first; free() the result. */
static EohSaveCopy *list_all(const wchar_t *copies, int *count) {
    List list = {0};
    if (is_folder(copies)) each_in(copies, list_one, &list);
    if (list.count) qsort(list.all, list.count, sizeof *list.all, newest_first);
    *count = (int)list.count;
    return list.all;
}

static int remove_part(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    const size_t n = wcslen(file->cFileName);
    (void)context;
    if ((file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n > 5 && !wcscmp(file->cFileName + n - 5, L".part")) remove_folder(path);
    return 1;
}
/* The newest five, and the last one of each of five earlier days, so an evening of many starts does not push out
 * last week's. */
static void thin_out(const wchar_t *copies) {
    int count, days = 0;
    EohSaveCopy *all = list_all(copies, &count);
    for (int i = EOH_SAVES_NEWEST; i < count; ++i) {
        const int new_day = wcsncmp(all[i].name, all[i - 1].name, 10) != 0;
        wchar_t path[PATH];
        if (new_day && days < EOH_SAVES_DAYS) ++days;
        else if (join(path, copies, all[i].name)) remove_folder(path);
    }
    free(all);
}

/* A restore that a power cut stopped half way: the saves from before it are still there. */
static void finish_restore(const wchar_t *user) {
    wchar_t saves[PATH], old[PATH], new[PATH];
    if (!join(saves, user, L"savedata") || !join(old, user, L"savedata.old") || !join(new, user, L"savedata.new")) return;
    if (!is_folder(saves) && is_folder(old)) MoveFileExW(old, saves, MOVEFILE_WRITE_THROUGH);
    if (is_folder(saves)) remove_folder(old);
    remove_folder(new);
}

static void write_name(wchar_t name[32], const SYSTEMTIME *t) {
    swprintf(name, 32, L"%04u-%02u-%02u %02u-%02u-%02u", t->wYear, t->wMonth, t->wDay, t->wHour, t->wMinute, t->wSecond);
}
static void second_later(const SYSTEMTIME *from, SYSTEMTIME *to) {
    FILETIME t;
    if (!SystemTimeToFileTime(from, &t)) return;
    ULARGE_INTEGER n = {.LowPart = t.dwLowDateTime, .HighPart = t.dwHighDateTime};
    n.QuadPart += 10000000;
    t.dwLowDateTime = n.LowPart, t.dwHighDateTime = n.HighPart;
    FileTimeToSystemTime(&t, to);
}
static int keep_now(const wchar_t *user) {
    wchar_t saves[PATH], copies[PATH], path[PATH], part[PATH], name[32];
    unsigned long long bytes = 0;
    if (!join(saves, user, L"savedata") || !join(copies, user, L"save-backups")) return EOH_SAVES_FAILED;
    if (!is_folder(saves)) return EOH_SAVES_NONE;
    if (!each_in(saves, add_size, &bytes)) return EOH_SAVES_FAILED;
    if (!bytes) return EOH_SAVES_NONE;
    if (!CreateDirectoryW(copies, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return EOH_SAVES_FAILED;
    each_in(copies, remove_part, NULL);

    int count;
    EohSaveCopy *all = list_all(copies, &count);
    int same = 0;
    for (int i = 0; i < count && !same; ++i) same = join(path, copies, all[i].name) && same_folder(saves, path);
    SYSTEMTIME now;
    GetLocalTime(&now);
    write_name(name, &now);
    /* The newest copy must sort first, also after the clock was set back (winter time, a flat battery). */
    if (!same && count && wcscmp(name, all[0].name) <= 0) {
        second_later(&all[0].when, &now);
        write_name(name, &now);
    }
    free(all);
    if (same) return EOH_SAVES_SAME;
    if (!join(path, copies, name) || swprintf(part, PATH, L"%ls.part", path) < 0) return EOH_SAVES_FAILED;
    if (!copy_folder(saves, part, 0) || !same_folder(saves, part) || !MoveFileExW(part, path, MOVEFILE_WRITE_THROUGH)) {
        remove_folder(part);
        return EOH_SAVES_FAILED;
    }
    thin_out(copies);
    return EOH_SAVES_COPIED;
}

int eoh_saves_keep(const wchar_t *user) {
    finish_restore(user);
    return keep_now(user);
}

static int newest_write(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    if (file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return each_in(path, newest_write, context);
    if (CompareFileTime(&file->ftLastWriteTime, context) > 0) *(FILETIME *)context = file->ftLastWriteTime;
    return 1;
}
static int newest_save_first(const void *a, const void *b) {
    const EohSaveCopy *x = a, *y = b;
    FILETIME s = {0}, t = {0};
    SystemTimeToFileTime(&x->when, &s), SystemTimeToFileTime(&y->when, &t);
    const long order = CompareFileTime(&t, &s);
    return order ? (int)order : wcscmp(y->name, x->name);
}
int eoh_saves_list(const wchar_t *user, EohSaveCopy *out, int max) {
    wchar_t copies[PATH], saves[PATH], path[PATH];
    int count;
    if (!join(copies, user, L"save-backups") || !join(saves, user, L"savedata")) return 0;
    EohSaveCopy *all = list_all(copies, &count);
    for (int i = 0; i < count; ++i) {
        FILETIME newest = {0};
        SYSTEMTIME utc;
        if (!join(path, copies, all[i].name)) continue;
        each_in(path, newest_write, &newest);
        if (newest.dwHighDateTime && FileTimeToSystemTime(&newest, &utc)) SystemTimeToTzSpecificLocalTime(NULL, &utc, &all[i].when);
        all[i].now = is_folder(saves) && same_folder(saves, path);
    }
    if (count) qsort(all, (size_t)count, sizeof *all, newest_save_first);
    if (count > max) count = max;
    if (count > 0) memcpy(out, all, (size_t)count * sizeof *out);
    free(all);
    return count;
}

/* savedata.new takes the place of savedata, which becomes a backup first. */
static int put_new(const wchar_t *user) {
    wchar_t saves[PATH], old[PATH], new[PATH];
    if (!join(saves, user, L"savedata") || !join(old, user, L"savedata.old") || !join(new, user, L"savedata.new")) return 0;
    if (keep_now(user) == EOH_SAVES_FAILED) {
        remove_folder(new);
        return 0;
    }
    if (is_folder(saves) && !MoveFileExW(saves, old, MOVEFILE_WRITE_THROUGH)) {
        remove_folder(new);
        return 0;
    }
    if (!MoveFileExW(new, saves, MOVEFILE_WRITE_THROUGH)) {
        finish_restore(user); /* puts the old ones back */
        return 0;
    }
    remove_folder(old);
    return 1;
}

int eoh_saves_restore(const wchar_t *user, const wchar_t *name) {
    wchar_t new[PATH], copies[PATH], from[PATH];
    EohSaveCopy copy;
    if (!read_name(name, &copy) || !join(new, user, L"savedata.new") || !join(copies, user, L"save-backups") || !join(from, copies, name)) return 0;
    finish_restore(user);
    /* First the wanted copy, whole and checked: keeping the saves of now may remove the oldest copies. */
    if (!is_folder(from) || !copy_folder(from, new, 0) || !same_folder(from, new)) {
        remove_folder(new);
        return 0;
    }
    return put_new(user);
}

/* ---- A save from shadPS4 ---- */
#define SAVE_NAME L"JOJOEOH.S"
#define SAVE_SIZE 1584008 /* every one of the game's, whatever is in it */
/* The save's folder holds the save itself: the right size, and the game's own first number. */
static int whole_save(const wchar_t *folder, FILETIME *written) {
    wchar_t path[PATH];
    unsigned char start[4] = {0};
    LARGE_INTEGER size = {0};
    DWORD got = 0;
    if (!join(path, folder, SAVE_NAME)) return 0;
    const HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    const int ok = GetFileSizeEx(f, &size) && size.QuadPart == SAVE_SIZE && ReadFile(f, start, 4, &got, NULL) && got == 4 &&
                   start[0] == 0xe8 && start[1] == 3 && !start[2] && !start[3] && GetFileTime(f, NULL, NULL, written);
    CloseHandle(f);
    return ok;
}
typedef struct { wchar_t best[PATH]; FILETIME written; int depth; } Search;
static void look_at(const wchar_t *folder, Search *search) {
    FILETIME written;
    if (!whole_save(folder, &written) || (search->best[0] && CompareFileTime(&written, &search->written) <= 0)) return;
    wcscpy(search->best, folder);
    search->written = written;
}
static int search_one(const wchar_t *path, const WIN32_FIND_DATAW *file, void *context) {
    Search *search = context;
    if (!(file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 1;
    if (!_wcsicmp(file->cFileName, SAVE_NAME)) look_at(path, search);
    else if (search->depth < 6) {
        ++search->depth;
        each_in(path, search_one, search); /* a folder that cannot be read is passed over */
        --search->depth;
    }
    return 1;
}
int eoh_saves_find(const wchar_t *picked, wchar_t *folder, size_t size, SYSTEMTIME *when) {
    static Search search;
    SYSTEMTIME utc;
    memset(&search, 0, sizeof search);
    look_at(picked, &search);
    if (!search.best[0]) each_in(picked, search_one, &search);
    if (!search.best[0] || wcslen(search.best) >= size) return 0;
    wcscpy(folder, search.best);
    return FileTimeToSystemTime(&search.written, &utc) && SystemTimeToTzSpecificLocalTime(NULL, &utc, when);
}

static unsigned number(const unsigned char *p, int bytes) {
    unsigned n = 0;
    while (bytes--) n = n << 8 | p[bytes];
    return n;
}
/* shadPS4 keeps a save's title and text in param.sfo; the port in param.bin, as the game gave it (OrbisSaveDataParam:
 * title 128, subtitle 128, detail 1024, a number, the date, 32 more). */
static int write_param(const wchar_t *sfo, const wchar_t *bin) {
    static const struct { const char *key; unsigned at, room; } parts[] = {
        {"MAINTITLE", 0, 128}, {"SUBTITLE", 128, 128}, {"DETAIL", 256, 1024}, {"SAVEDATA_LIST_PARAM", 1280, 4}};
    static unsigned char in[65536], out[1328];
    memset(out, 0, sizeof out);
    memcpy(out, "Eyes of Heaven", 14);
    memcpy(out + 128, "Save Data", 9);
    FILE *f = _wfopen(sfo, L"rb");
    const unsigned n = f ? (unsigned)fread(in, 1, sizeof in, f) : 0;
    if (f) fclose(f);
    if (n >= 20 && !memcmp(in, "\0PSF", 4)) {
        const unsigned keys = number(in + 8, 4), data = number(in + 12, 4), count = number(in + 16, 4);
        for (unsigned i = 0; i < count && i < 64 && 20 + (i + 1) * 16 <= n; ++i) {
            const unsigned char *entry = in + 20 + i * 16;
            const unsigned key = keys + number(entry, 2), length = number(entry + 4, 4), at = data + number(entry + 12, 4);
            if (keys >= n || data >= n || key >= n || at >= n || length > n - at || !memchr(in + key, 0, n - key)) continue;
            for (int p = 0; p < 4; ++p) {
                if (strcmp((const char *)in + key, parts[p].key)) continue;
                memset(out + parts[p].at, 0, parts[p].room);
                memcpy(out + parts[p].at, in + at, length < parts[p].room ? length : parts[p].room - (parts[p].room > 4));
            }
        }
    }
    f = _wfopen(bin, L"wb");
    if (!f) return 0;
    const int ok = fwrite(out, sizeof out, 1, f) == 1;
    return !fclose(f) && ok;
}
static int make_folder(const wchar_t *path) { return CreateDirectoryW(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS; }
/* The save, checked, and the parts beside it, into savedata.new. */
static int bring(const wchar_t *folder, const wchar_t *new) {
    wchar_t to[PATH], beside[PATH], from[PATH], path[PATH];
    FILETIME written;
    if (!make_folder(new) || !join(path, new, L"1") || !make_folder(path) || !join(to, path, L"CUSA04909") || !make_folder(to) ||
        !join(path, to, SAVE_NAME) || !join(beside, to, SAVE_NAME L".sce_sys") || !remove_folder(path) || !remove_folder(beside) ||
        !make_folder(path) || !make_folder(beside)) return 0;
    if (!join(from, folder, SAVE_NAME) || !join(to, path, SAVE_NAME) || !CopyFileW(from, to, FALSE)) return 0;
    SetFileAttributesW(to, FILE_ATTRIBUTE_NORMAL);
    if (!same_file(from, to) || !whole_save(path, &written)) return 0;
    if (!join(from, folder, L"sce_sys\\icon0.png") || !join(to, beside, L"icon0.png")) return 0;
    CopyFileW(from, to, FALSE); /* only its picture in the game's own list */
    return join(from, folder, L"sce_sys\\param.sfo") && join(to, beside, L"param.bin") && write_param(from, to);
}
int eoh_saves_bring(const wchar_t *user, const wchar_t *folder) {
    wchar_t saves[PATH], new[PATH];
    FILETIME written;
    if (!whole_save(folder, &written) || !join(saves, user, L"savedata") || !join(new, user, L"savedata.new")) return 0;
    finish_restore(user);
    /* The other saves stay (the port's own test games have other names). */
    if ((is_folder(saves) && !copy_folder(saves, new, 0)) || !bring(folder, new)) {
        remove_folder(new);
        return 0;
    }
    return put_new(user);
}
