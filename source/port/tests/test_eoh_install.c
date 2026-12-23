/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's update (packaging/windows/eoh_install.c) on made-up versions: unpacking, bad zips, the swap, a swap
 * that is cut off, and what the player has. No network: eoh_install_download is not called.
 *   eoh-install-test --tidy FOLDER         the second launcher of the last test: cleans up again and again
 *   eoh-install-test FOLDER [ZIP [LIST]]   ZIP: a real package, unpacked and compared with the folder LIST. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <zlib.h>
#include "eoh_install.h"

static const wchar_t *work;
static wchar_t *at(const wchar_t *name) {
    static wchar_t paths[8][1200];
    static int n;
    wchar_t *const p = paths[n++ % 8];
    swprintf(p, 1200, L"%ls\\%ls", work, name);
    return p;
}
static int there(const wchar_t *name) { return GetFileAttributesW(at(name)) != INVALID_FILE_ATTRIBUTES; }
static void put(const wchar_t *name, const char *text) {
    wchar_t path[1200];
    wcscpy(path, at(name));
    for (wchar_t *p = path + wcslen(work) + 1; *p; ++p)
        if (*p == L'\\') { *p = 0; CreateDirectoryW(path, NULL); *p = L'\\'; }
    FILE *f = _wfopen(path, L"wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static int holds(const wchar_t *name, const char *text) {
    char is[256] = "";
    FILE *f = _wfopen(at(name), L"rb");
    if (!f) return 0;
    is[fread(is, 1, sizeof is - 1, f)] = 0;
    fclose(f);
    return !strcmp(is, text);
}
static void erase(const wchar_t *path) {
    wchar_t inside[1200];
    WIN32_FIND_DATAW file;
    swprintf(inside, 1200, L"%ls\\*", path);
    const HANDLE find = FindFirstFileW(inside, &file);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(file.cFileName, L".") || !wcscmp(file.cFileName, L"..")) continue;
            swprintf(inside, 1200, L"%ls\\%ls", path, file.cFileName);
            if (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) erase(inside);
            else DeleteFileW(inside);
        } while (FindNextFileW(find, &file));
        FindClose(find);
    }
    RemoveDirectoryW(path);
}

/* ---- A small zip writer ---- */
static unsigned char zip[1 << 20], list[1 << 18];
static unsigned zip_size, list_size, entries;
static void le(unsigned char **p, unsigned n, int bytes) { while (bytes--) *(*p)++ = (unsigned char)n, n >>= 8; }
enum { STORE = 1, BAD_CRC = 2, LONGER = 4, LINK = 8, LOCKED = 16 };
static void add(const char *name, const char *text, int how) {
    unsigned char packed[4096], *p;
    const unsigned size = (unsigned)strlen(text), length = (unsigned)strlen(name), where = zip_size;
    unsigned n = size;
    memcpy(packed, text, size);
    if (!(how & STORE)) {
        z_stream z = {0};
        assert(deflateInit2(&z, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
        z.next_in = (unsigned char *)text, z.avail_in = size, z.next_out = packed, z.avail_out = sizeof packed;
        assert(deflate(&z, Z_FINISH) == Z_STREAM_END);
        n = (unsigned)z.total_out;
        deflateEnd(&z);
    }
    const unsigned crc = (unsigned)crc32(0, (const unsigned char *)text, size) ^ (how & BAD_CRC ? 1 : 0), says = size - (how & LONGER ? 1 : 0);
    p = zip + zip_size;
    le(&p, 0x04034b50, 4), le(&p, 20, 2), le(&p, 0, 2), le(&p, how & STORE ? 0 : 8, 2), le(&p, 0, 4), le(&p, crc, 4), le(&p, n, 4), le(&p, says, 4), le(&p, length, 2), le(&p, 0, 2);
    memcpy(p, name, length), p += length;
    memcpy(p, packed, n), p += n;
    zip_size = (unsigned)(p - zip);
    p = list + list_size;
    le(&p, 0x02014b50, 4), le(&p, how & LINK ? 0x0314 : 20, 2), le(&p, 20, 2), le(&p, how & LOCKED ? 1 : 0, 2), le(&p, how & STORE ? 0 : 8, 2), le(&p, 0, 4), le(&p, crc, 4), le(&p, n, 4), le(&p, says, 4);
    le(&p, length, 2), le(&p, 0, 2), le(&p, 0, 2), le(&p, 0, 2), le(&p, 0, 2), le(&p, how & LINK ? 0120777u << 16 : 0, 4), le(&p, where, 4);
    memcpy(p, name, length), p += length;
    list_size = (unsigned)(p - list);
    ++entries;
}
static void begin(void) { zip_size = list_size = entries = 0; }
static void finish(unsigned cut) {
    const unsigned start = zip_size;
    memcpy(zip + zip_size, list, list_size);
    unsigned char *p = zip + zip_size + list_size;
    le(&p, 0x06054b50, 4), le(&p, 0, 4), le(&p, entries, 2), le(&p, entries, 2), le(&p, list_size, 4), le(&p, start, 4), le(&p, 0, 2);
    zip_size = (unsigned)(p - zip) - cut;
    CreateDirectoryW(at(L"update"), NULL);
    FILE *f = _wfopen(at(L"update\\download.zip"), L"wb");
    assert(f && fwrite(zip, 1, zip_size, f) == zip_size && !fclose(f));
}
#define TOP "eyes-of-heaven-windows/"
static void version(const char *extra, int how) {
    begin();
    add(TOP "bin/Eyes of Heaven Game.exe", "game 2", 0);
    add(TOP "bin/new.dll", "dll 2", STORE);
    add(TOP "mods/README.txt", "mods 2", 0);
    add(TOP "README.txt", "read 2", 0);
    add(TOP "licenses/", "", STORE);
    add(TOP "licenses/a.txt", "", 0);
    add(TOP "Eyes of Heaven.exe", "launcher 2", 0);
    if (extra) add(extra, "bad", how);
    finish(0);
}
static void refuse(const char *what, const char *name, int how) {
    version(name, how);
    const int r = eoh_install_unpack(work);
    if (r != EOH_INSTALL_WRONG || there(L"update")) printf("FAIL: %s: %d\n", what, r), exit(1);
}
static void installed(void) {
    put(L"Eyes of Heaven.exe", "launcher 1"), put(L"README.txt", "read 1");
    put(L"bin\\Eyes of Heaven Game.exe", "game 1"), put(L"bin\\old.dll", "dll 1"), put(L"bin\\ReShade.ini", "mine"), put(L"bin\\shaders\\a.fx", "mine");
    put(L"mods\\README.txt", "mods 1"), put(L"mods\\my.cpk", "mine");
    put(L"user\\savedata\\save", "mine"), put(L"notes.txt", "mine");
}
static void is_old(void) {
    assert(holds(L"Eyes of Heaven.exe", "launcher 1") && holds(L"README.txt", "read 1") && holds(L"bin\\Eyes of Heaven Game.exe", "game 1") && holds(L"bin\\old.dll", "dll 1"));
    assert(holds(L"bin\\ReShade.ini", "mine") && holds(L"mods\\README.txt", "mods 1") && !there(L"bin\\new.dll"));
}
static void is_new(void) {
    assert(holds(L"Eyes of Heaven.exe", "launcher 2") && holds(L"README.txt", "read 2") && holds(L"bin\\Eyes of Heaven Game.exe", "game 2") && holds(L"bin\\new.dll", "dll 2"));
    assert(holds(L"mods\\README.txt", there(L"update\\new\\mods\\README.txt") ? "mods 1" : "mods 2") && holds(L"licenses\\a.txt", "") && !there(L"bin\\old.dll"));
}
static void mine(void) { assert(holds(L"mods\\my.cpk", "mine") && holds(L"user\\savedata\\save", "mine") && holds(L"notes.txt", "mine")); }
/* Every file of a folder is in another one, with the same bytes. */
static int compare(const wchar_t *a, const wchar_t *b) {
    wchar_t pa[1200], pb[1200];
    unsigned char ha[32], hb[32];
    WIN32_FIND_DATAW file;
    int count = 0;
    swprintf(pa, 1200, L"%ls\\*", a);
    const HANDLE find = FindFirstFileW(pa, &file);
    assert(find != INVALID_HANDLE_VALUE);
    do {
        if (!wcscmp(file.cFileName, L".") || !wcscmp(file.cFileName, L"..")) continue;
        swprintf(pa, 1200, L"%ls\\%ls", a, file.cFileName), swprintf(pb, 1200, L"%ls\\%ls", b, file.cFileName);
        if (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { count += compare(pa, pb); continue; }
        assert(eoh_sha256(pa, ha) && eoh_sha256(pb, hb) && !memcmp(ha, hb, 32));
        ++count;
    } while (FindNextFileW(find, &file));
    FindClose(find);
    return count;
}

/* A second launcher (another process) that starts all the time while this one updates. */
static void second_launcher(void) {
    wchar_t self[1200], command[2600];
    STARTUPINFOW startup = {.cb = sizeof startup};
    PROCESS_INFORMATION process;
    HANDLE lock, other;
    erase(work), CreateDirectoryW(work, NULL), installed();
    assert(eoh_install_lock(work, &lock) && lock != INVALID_HANDLE_VALUE && !eoh_install_lock(work, &other) && other == INVALID_HANDLE_VALUE);
    version(NULL, 0);
    eoh_install_tidy(work);
    assert(there(L"update\\download.zip"));
    CloseHandle(lock);
    assert(!there(L"update.lock"));
    eoh_install_tidy(work);
    assert(!there(L"update"));
    is_old(), mine();
    puts("PASS: a second launcher leaves a download alone");

    GetModuleFileNameW(NULL, self, 1200);
    swprintf(command, 2600, L"\"%ls\" --tidy \"%ls\"", self, work);
    assert(CreateProcessW(self, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process));
    int rounds = 0;
    for (const ULONGLONG end = GetTickCount64() + 5000; GetTickCount64() < end; ++rounds) {
        while (!eoh_install_lock(work, &lock)) Sleep(1);
        assert(lock != INVALID_HANDLE_VALUE);
        version(NULL, 0);
        const int unpacked = eoh_install_unpack(work), swapped = unpacked == EOH_INSTALL_OK ? eoh_install_swap(work) : -1;
        CloseHandle(lock);
        if (unpacked != EOH_INSTALL_OK || swapped != EOH_INSTALL_OK) printf("FAIL: round %d: unpack %d, swap %d\n", rounds, unpacked, swapped), exit(1);
        for (int i = 0; there(L"update") && i < 3000; ++i) Sleep(1);
        assert(!there(L"update"));
        is_new(), mine();
        while (!eoh_install_lock(work, &lock)) Sleep(1);
        CloseHandle(lock);
        erase(work), CreateDirectoryW(work, NULL), installed();
    }
    TerminateProcess(process.hProcess, 0);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hProcess), CloseHandle(process.hThread);
    printf("PASS: a second launcher at any moment of an update: %d updates, all whole\n", rounds);
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    if (argc == 3 && !wcscmp(argv[1], L"--tidy")) for (;;) eoh_install_tidy(argv[2]);
    setvbuf(stdout, NULL, _IONBF, 0);
    work = argv[1];
    erase(work);
    CreateDirectoryW(work, NULL);

    static const unsigned char abc[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
                                          0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    unsigned char hash[32];
    put(L"abc", "abc");
    assert(eoh_sha256(at(L"abc"), hash) && !memcmp(hash, abc, 32) && !eoh_sha256(at(L"none"), hash));
    DeleteFileW(at(L"abc"));
    puts("PASS: SHA-256");

    installed();
    version(NULL, 0);
    assert(eoh_install_unpack(work) == EOH_INSTALL_OK && !there(L"update\\download.zip"));
    is_old();
    assert(eoh_install_swap(work) == EOH_INSTALL_OK && there(L"update\\done"));
    is_new(), mine();
    eoh_install_tidy(work);
    is_new(), mine();
    assert(!there(L"update") && holds(L"bin\\ReShade.ini", "mine") && holds(L"bin\\shaders\\a.fx", "mine"));
    puts("PASS: the new version is in, and saves, mods and the player's own files stay");

    refuse("up", TOP "../evil.txt", 0), refuse("deep up", TOP "bin/../../evil.txt", 0), refuse("drive", TOP "C:/evil.txt", 0);
    refuse("backslash", TOP "bin\\evil.txt", 0), refuse("root", "/evil.txt", 0), refuse("no folder", "evil.txt", 0), refuse("another folder", "other/evil.txt", 0);
    refuse("saves", TOP "user/savedata/save", 0), refuse("saves, written otherwise", TOP "USER./x", 0), refuse("RecompLauncher's saves", TOP "recompdata/x", 0);
    refuse("update", TOP "update/done", 0), refuse("twice", TOP "readme.TXT", 0), refuse("link", TOP "link", LINK | STORE), refuse("password", TOP "x", LOCKED);
    refuse("wrong bytes", TOP "x", BAD_CRC), refuse("longer than it says", TOP "x", LONGER), refuse("longer, stored", TOP "x", LONGER | STORE);
    version(NULL, 0), finish(40);
    assert(eoh_install_unpack(work) == EOH_INSTALL_WRONG);
    begin(), add(TOP "README.txt", "another program", 0), finish(0);
    assert(eoh_install_unpack(work) == EOH_INSTALL_WRONG);
    is_new(), mine();
    assert(!there(L"update") && !there(L"evil.txt"));
    puts("PASS: damaged and dangerous zips are refused, and nothing changes");

    /* The game still runs: its folder cannot be moved. */
    erase(work), CreateDirectoryW(work, NULL), installed();
    version(NULL, 0);
    assert(eoh_install_unpack(work) == EOH_INSTALL_OK);
    const HANDLE open = CreateFileW(at(L"bin\\Eyes of Heaven Game.exe"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    assert(open != INVALID_HANDLE_VALUE && eoh_install_swap(work) == EOH_INSTALL_IN_USE);
    CloseHandle(open);
    is_old(), mine();
    eoh_install_tidy(work);
    is_old(), mine();
    assert(!there(L"update"));
    puts("PASS: a file in use: the old version is as it was");

    /* The power went out after two of the parts. */
    version(NULL, 0);
    assert(eoh_install_unpack(work) == EOH_INSTALL_OK);
    CreateDirectoryW(at(L"update\\old"), NULL);
    assert(MoveFileW(at(L"bin"), at(L"update\\old\\bin")) && MoveFileW(at(L"update\\new\\bin"), at(L"bin")) && MoveFileW(at(L"README.txt"), at(L"update\\old\\README.txt")));
    eoh_install_tidy(work);
    is_old(), mine();
    assert(!there(L"update"));
    puts("PASS: a swap that was cut off is undone");

    /* The new launcher does not start. */
    version(NULL, 0);
    assert(eoh_install_unpack(work) == EOH_INSTALL_OK && eoh_install_swap(work) == EOH_INSTALL_OK);
    eoh_install_undo(work);
    is_old(), mine();
    eoh_install_tidy(work);
    is_old(), mine();
    puts("PASS: back to the version before");

    /* The launcher before is still open at the next start: its file stays, and is not taken for a cut-off swap. */
    version(NULL, 0);
    assert(eoh_install_unpack(work) == EOH_INSTALL_OK && eoh_install_swap(work) == EOH_INSTALL_OK);
    const HANDLE before = CreateFileW(at(L"update\\old\\Eyes of Heaven.exe"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    assert(before != INVALID_HANDLE_VALUE);
    eoh_install_tidy(work);
    is_new();
    CloseHandle(before);
    eoh_install_tidy(work);
    is_new(), mine();
    assert(!there(L"update"));
    puts("PASS: the launcher before may close late");

    second_launcher();

    if (argc > 3) {
        erase(work), CreateDirectoryW(work, NULL), CreateDirectoryW(at(L"update"), NULL);
        assert(CopyFileW(argv[2], at(L"update\\download.zip"), FALSE) && eoh_install_unpack(work) == EOH_INSTALL_OK && eoh_install_swap(work) == EOH_INSTALL_OK);
        eoh_install_tidy(work);
        printf("PASS: the real package: %d files, all the same\n", compare(argv[3], work));
    }
    erase(work);
    return 0;
}
