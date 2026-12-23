/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's copies of the saves (packaging/windows/eoh_saves.c) on made-up saves in the folder given. */
#undef NDEBUG
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "eoh_saves.h"

#define SAVE L"savedata\\1\\CUSA04909\\JOJOEOH.S\\JOJOEOH.S"
#define ICON L"savedata\\1\\CUSA04909\\JOJOEOH.S.sce_sys\\icon0.png"
static const wchar_t *work;
static wchar_t *at(const wchar_t *name) {
    static wchar_t path[4][1200];
    static int n;
    n = (n + 1) % 4;
    swprintf(path[n], 1200, L"%ls\\%ls", work, name);
    return path[n];
}
static int there(const wchar_t *name) { return GetFileAttributesW(at(name)) != INVALID_FILE_ATTRIBUTES; }
static void file(const wchar_t *name, const char *text) {
    wchar_t path[1200];
    wcscpy(path, at(name));
    for (wchar_t *p = path + wcslen(work) + 1; *p; ++p)
        if (*p == L'\\') { *p = 0; CreateDirectoryW(path, NULL); *p = L'\\'; }
    FILE *f = _wfopen(path, L"wb");
    assert(f);
    fputs(text, f);
    fclose(f);
}
/* As if the game had written it then (local time). */
static void dated(const wchar_t *name, SYSTEMTIME local) {
    SYSTEMTIME utc;
    FILETIME t;
    const HANDLE f = CreateFileW(at(name), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    assert(f != INVALID_HANDLE_VALUE && TzSpecificLocalTimeToSystemTime(NULL, &local, &utc) && SystemTimeToFileTime(&utc, &t));
    assert(SetFileTime(f, NULL, NULL, &t));
    CloseHandle(f);
}
static int holds(const wchar_t *name, const char *text) {
    char is[64] = "";
    FILE *f = _wfopen(at(name), L"rb");
    if (!f) return 0;
    is[fread(is, 1, sizeof is - 1, f)] = 0;
    fclose(f);
    return !strcmp(is, text);
}
static wchar_t *in_copy(const EohSaveCopy *copy, const wchar_t *name) {
    static wchar_t path[600];
    swprintf(path, 600, L"save-backups\\%ls\\%ls", copy->name, name + wcslen(L"savedata\\"));
    return path;
}

/* A save the way shadPS4 keeps it: the game's file, and sce_sys inside with a picture and param.sfo. */
static void foreign(const wchar_t *folder, int size, char mark, int month) {
    static char save[1584008];
    static const unsigned char sfo[] = {0, 'P', 'S', 'F', 1, 1, 0, 0, 68, 0, 0, 0, 108, 0, 0, 0, 3, 0, 0, 0,
        0, 0, 4, 2, 5, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0,   10, 0, 4, 2, 5, 0, 0, 0, 8, 0, 0, 0, 8, 0, 0, 0,
        19, 0, 4, 4, 4, 0, 0, 0, 4, 0, 0, 0, 16, 0, 0, 0,
        'M','A','I','N','T','I','T','L','E',0, 'S','U','B','T','I','T','L','E',0,
        'S','A','V','E','D','A','T','A','_','L','I','S','T','_','P','A','R','A','M',0,0,
        'E','y','e','s',0,0,0,0, 'S','l','o','t',0,0,0,0, 7,0,0,0};
    wchar_t path[600];
    memset(save, 0, sizeof save);
    save[0] = (char)0xe8, save[1] = 3, save[7] = mark;
    swprintf(path, 600, L"%ls\\sce_sys\\icon0.png", folder);
    file(path, "their icon");
    swprintf(path, 600, L"%ls\\sce_sys\\param.sfo", folder);
    FILE *f = _wfopen(at(path), L"wb");
    assert(f && fwrite(sfo, sizeof sfo, 1, f) == 1 && !fclose(f));
    swprintf(path, 600, L"%ls\\JOJOEOH.S", folder);
    f = _wfopen(at(path), L"wb");
    assert(f && fwrite(save, (size_t)size, 1, f) == 1 && !fclose(f));
    dated(path, (SYSTEMTIME){.wYear = 2021, .wMonth = (WORD)month, .wDay = 5, .wHour = 12});
}

int wmain(int argc, wchar_t **argv) {
    EohSaveCopy list[EOH_SAVES_MAX + 1];
    assert(argc >= 2);
    work = argv[1];

    /* Nothing to copy yet: a new player, then a save that is empty. */
    assert(eoh_saves_keep(work) == EOH_SAVES_NONE && !there(L"save-backups"));
    file(SAVE, "");
    assert(eoh_saves_keep(work) == EOH_SAVES_NONE && eoh_saves_list(work, list, 11) == 0);

    /* The first copy, and none when nothing changed. */
    file(SAVE, "one");
    file(ICON, "icon");
    assert(eoh_saves_keep(work) == EOH_SAVES_COPIED && eoh_saves_keep(work) == EOH_SAVES_SAME);
    assert(eoh_saves_list(work, list, 11) == 1);
    assert(holds(in_copy(&list[0], SAVE), "one") && holds(in_copy(&list[0], ICON), "icon"));

    /* Two changes in the same second: two copies, the newer one first. */
    file(SAVE, "two");
    assert(eoh_saves_keep(work) == EOH_SAVES_COPIED);
    assert(eoh_saves_list(work, list, 11) == 2);
    assert(holds(in_copy(&list[0], SAVE), "two") && holds(in_copy(&list[1], SAVE), "one"));
    assert(wcscmp(list[0].name, list[1].name) > 0);
    puts("PASS: a changed save is copied, an unchanged or empty one is not");

    /* Restoring, and undoing it. A file the old save did not have goes away. */
    wchar_t one[24], two[24];
    wcscpy(two, list[0].name), wcscpy(one, list[1].name);
    file(SAVE, "ruined");
    file(L"savedata\\1\\CUSA04909\\JOJOEOH.S\\extra", "x");
    assert(eoh_saves_restore(work, one));
    assert(holds(SAVE, "one") && holds(ICON, "icon") && !there(L"savedata\\1\\CUSA04909\\JOJOEOH.S\\extra"));
    assert(!there(L"savedata.old") && !there(L"savedata.new"));
    assert(eoh_saves_list(work, list, 11) == 3 && holds(in_copy(&list[0], SAVE), "ruined"));
    assert(eoh_saves_restore(work, list[0].name) && holds(SAVE, "ruined"));
    assert(eoh_saves_restore(work, two) && holds(SAVE, "two"));
    assert(eoh_saves_list(work, list, 11) == 3); /* nothing is kept twice */
    for (int i = 0; i < 3; ++i) assert(list[i].now == !wcscmp(list[i].name, two));
    puts("PASS: a copy is put back, and that can be undone");

    /* Names from outside, and one that is gone: refused, the save stays. */
    assert(!eoh_saves_restore(work, L"..") && !eoh_saves_restore(work, L"..\\..\\2026-12-22 08") && !eoh_saves_restore(work, L""));
    assert(!eoh_saves_restore(work, L"2001-01-01 00-00-00") && holds(SAVE, "two") && !there(L"savedata.new"));
    /* The save is open in another program: nothing is lost either. */
    HANDLE open = CreateFileW(at(SAVE), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    assert(open != INVALID_HANDLE_VALUE);
    assert(!eoh_saves_restore(work, one) && eoh_saves_keep(work) == EOH_SAVES_FAILED);
    CloseHandle(open);
    assert(holds(SAVE, "two") && holds(ICON, "icon") && !there(L"savedata.new") && !there(L"savedata.old"));
    puts("PASS: a restore that cannot work leaves the save alone");

    /* The power went out in the middle of a restore, and in the middle of a copy. */
    assert(MoveFileW(at(L"savedata"), at(L"savedata.old")));
    file(L"savedata.new\\1\\half", "x");
    file(L"save-backups\\2026-01-01 00-00-00.part\\half", "x");
    assert(eoh_saves_keep(work) != EOH_SAVES_FAILED && holds(SAVE, "two"));
    file(SAVE, "three");
    assert(eoh_saves_keep(work) == EOH_SAVES_COPIED);
    assert(!there(L"savedata.old") && !there(L"savedata.new") && !there(L"save-backups\\2026-01-01 00-00-00.part"));
    puts("PASS: a power cut half way is repaired at the next start");

    /* Many copies: the newest five stay, and the last of each of five earlier days. A player's own folder stays too. */
    for (int day = 1; day <= 8; ++day)
        for (int hour = 10; hour <= 12; ++hour) {
            wchar_t name[80];
            swprintf(name, 80, L"save-backups\\2020-03-%02d %02d-00-00\\1\\old", day, hour);
            file(name, "old");
            dated(name, (SYSTEMTIME){.wYear = 2020, .wMonth = 3, .wDay = (WORD)day, .wHour = (WORD)hour});
        }
    file(L"save-backups\\my own\\note", "mine");
    for (int i = 0; i < 7; ++i) {
        char text[16];
        snprintf(text, sizeof text, "new %d", i);
        file(SAVE, text);
        assert(eoh_saves_keep(work) == EOH_SAVES_COPIED);
    }
    assert(eoh_saves_list(work, list, EOH_SAVES_MAX + 1) == EOH_SAVES_MAX);
    for (int i = 0; i < 5; ++i) {
        char text[16];
        snprintf(text, sizeof text, "new %d", 6 - i);
        assert(holds(in_copy(&list[i], SAVE), text));
        assert(list[5 + i].when.wYear == 2020 && list[5 + i].when.wDay == 8 - i && list[5 + i].when.wHour == 12);
    }
    assert(there(L"save-backups\\my own\\note"));
    puts("PASS: old copies make room, one of each day stays");

    /* A save from shadPS4: the newest whole one is found and becomes the save in use; the one before is a backup. */
    wchar_t folder[1200], first[1200];
    SYSTEMTIME when;
    if (argc > 2) { /* a real shadPS4 folder, only read */
        assert(eoh_saves_find(argv[2], folder, 1200, &when) && eoh_saves_bring(work, folder));
        printf("Brought over: %ls, %04u-%02u-%02u %02u:%02u\n", folder, when.wYear, when.wMonth, when.wDay, when.wHour, when.wMinute);
        return 0;
    }
    assert(!eoh_saves_find(work, folder, 1200, &when)); /* only text files so far */
    foreign(L"shad\\savedata\\1\\CUSA04909\\JOJOEOH.S", 1584008, 'a', 1);
    foreign(L"shad\\user\\home\\1000\\savedata\\CUSA04909\\JOJOEOH.S", 1584008, 'b', 2);
    foreign(L"shad\\old\\1\\CUSA04909\\JOJOEOH.S", 1584007, 'c', 3); /* the newest, but cut off */
    assert(eoh_saves_find(at(L"shad"), folder, 1200, &when) && wcsstr(folder, L"home\\1000") && when.wMonth == 2);
    assert(eoh_saves_find(at(L"shad\\savedata\\1\\CUSA04909\\JOJOEOH.S"), first, 1200, &when) && when.wMonth == 1);
    file(L"savedata\\1\\CUSA04909\\OTHER.S\\OTHER.S", "other");
    file(SAVE, "mine");
    assert(!eoh_saves_bring(work, at(L"shad\\old\\1\\CUSA04909\\JOJOEOH.S")) && holds(SAVE, "mine") && !there(L"savedata.new"));
    assert(eoh_saves_bring(work, folder) && holds(L"savedata\\1\\CUSA04909\\OTHER.S\\OTHER.S", "other"));
    unsigned char got[1328] = {0}, wanted[1328] = {0};
    FILE *f = _wfopen(at(SAVE), L"rb");
    assert(f && fread(got, 1, 8, f) == 8 && got[0] == 0xe8 && got[7] == 'b' && !fseek(f, 0, SEEK_END) && ftell(f) == 1584008);
    fclose(f);
    memcpy(wanted, "Eyes", 4), memcpy(wanted + 128, "Slot", 4), wanted[1280] = 7;
    f = _wfopen(at(L"savedata\\1\\CUSA04909\\JOJOEOH.S.sce_sys\\param.bin"), L"rb");
    assert(f && fread(got, 1, 1328, f) == 1328 && fgetc(f) == EOF && !memcmp(got, wanted, 1328));
    fclose(f);
    assert(holds(ICON, "their icon") && there(L"shad\\user\\home\\1000\\savedata\\CUSA04909\\JOJOEOH.S\\JOJOEOH.S"));
    const int count = eoh_saves_list(work, list, EOH_SAVES_MAX + 1);
    int mine = -1;
    for (int i = 0; i < count; ++i) if (holds(in_copy(&list[i], SAVE), "mine")) mine = i;
    assert(mine >= 0 && eoh_saves_restore(work, list[mine].name) && holds(SAVE, "mine") && !there(L"savedata.old"));
    puts("PASS: a save from shadPS4 comes over, a cut-off one does not, and it can be undone");
    return 0;
}
