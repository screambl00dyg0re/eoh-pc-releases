/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's setup (packaging/windows/eoh_setup.c) on fake game folders in the folder given. */
#undef NDEBUG
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "eoh_setup.h"

static const wchar_t *work;
static wchar_t *at(const wchar_t *name) {
    static wchar_t path[4][1024];
    static int n;
    n = (n + 1) % 4;
    swprintf(path[n], 1024, L"%ls\\%ls", work, name);
    return path[n];
}
static void folder(const wchar_t *name) {
    wchar_t path[1024];
    wcscpy(path, at(name));
    for (wchar_t *p = path + wcslen(work) + 1; *p; ++p)
        if (*p == L'\\') { *p = 0; CreateDirectoryW(path, NULL); *p = L'\\'; }
    CreateDirectoryW(path, NULL);
}
static void file(const wchar_t *name, const char *text) {
    FILE *f = _wfopen(at(name), L"wb");
    assert(f);
    fputs(text, f);
    fclose(f);
}
static void game(const wchar_t *name, unsigned items) {
    wchar_t p[512];
    folder(name);
#define INSIDE(x) (swprintf(p, 512, L"%ls\\%ls", name, x), p)
    if (items & 1) file(INSIDE(L"eboot.bin"), "x");
    if (items & 2) { folder(INSIDE(L"data\\sim")); }
    if (items & 4) { folder(INSIDE(L"sce_sys")); file(INSIDE(L"sce_sys\\param.sfo"), "x"); }
    if (items & 8) {
        folder(INSIDE(L"sce_module"));
        file(INSIDE(L"sce_module\\libc.prx"), "x");
        file(INSIDE(L"sce_module\\libSceFios2.prx"), "x");
    }
#undef INSIDE
}
static EohFound f;

int wmain(int argc, wchar_t **argv) {
    assert(argc == 2);
    work = argv[1];
    /* The friend's case: CUSA04909\CUSA04909\CUSA04909. */
    game(L"nested\\CUSA04909\\CUSA04909\\CUSA04909", 15);
    assert(eoh_find_game(at(L"nested"), &f) && f.have == EOH_ITEMS_ALL && !f.package);
    assert(!wcscmp(f.folder, at(L"nested\\CUSA04909\\CUSA04909\\CUSA04909")));
    assert(eoh_find_game(at(L"nested\\CUSA04909\\CUSA04909\\CUSA04909\\"), &f) && f.have == EOH_ITEMS_ALL);
    /* One of the game's own folders, and eboot.bin itself (dropped on the window). */
    assert(eoh_find_game(at(L"nested\\CUSA04909\\CUSA04909\\CUSA04909\\sce_sys"), &f) && f.have == EOH_ITEMS_ALL);
    assert(eoh_find_game(at(L"nested\\CUSA04909\\CUSA04909\\CUSA04909\\data\\sim"), &f) && f.have == EOH_ITEMS_ALL);
    assert(eoh_find_game(at(L"nested\\CUSA04909\\CUSA04909\\CUSA04909\\eboot.bin"), &f) && f.have == EOH_ITEMS_ALL);
    /* The complete one of several; what is missing is named. */
    game(L"two\\a", 1 | 4);
    game(L"two\\b\\c \x00e9\x65e5", 15);
    assert(eoh_find_game(at(L"two"), &f) && !wcscmp(f.folder, at(L"two\\b\\c \x00e9\x65e5")));
    game(L"part", 1 | 2 | 4);
    assert(eoh_find_game(at(L"part"), &f) && f.have == 7);
    game(L"noeboot", 2 | 4 | 8);
    assert(eoh_find_game(at(L"noeboot"), &f) && f.have == 14);
    folder(L"half\\sce_module");
    file(L"half\\eboot.bin", "x");
    file(L"half\\sce_module\\libc.prx", "x");
    folder(L"half\\data");
    assert(eoh_find_game(at(L"half"), &f) && f.have == 1); /* one of two .prx, and an empty data */
    /* A .pkg is recognised; data alone is no game; nothing is nothing. */
    folder(L"packed\\download");
    file(L"packed\\download\\game.PKG", "x");
    assert(!eoh_find_game(at(L"packed"), &f) && f.package);
    assert(!eoh_find_game(at(L"packed\\download\\game.PKG"), &f) && f.package);
    folder(L"other\\data\\x");
    assert(!eoh_find_game(at(L"other"), &f) && !f.package && !f.folder[0]);
    assert(!eoh_find_game(at(L"not there"), &f) && !eoh_find_game(L"", &f));

    assert(eoh_name_ok("Jo-Jo_7") && eoh_name_ok("abc") && eoh_name_ok("0123456789abcdef"));
    assert(!eoh_name_ok("ab") && !eoh_name_ok("0123456789abcdefg") && !eoh_name_ok("Jo Jo") && !eoh_name_ok("J\xc3\xb6jo"));
    /* Saves and settings: user, RecompLauncher's folder, and never a second place once one is in use. */
    wchar_t where[1024], given[1024];
    folder(L"rl");
    wcscpy(given, at(L"rl\\recompdata"));
    eoh_user_folder(at(L"rl"), NULL, where, 1024);
    assert(!wcscmp(where, at(L"rl\\user")));
    eoh_user_folder(at(L"rl"), L"", where, 1024);
    assert(!wcscmp(where, at(L"rl\\user")));
    eoh_user_folder(at(L"rl"), given, where, 1024);
    assert(!wcscmp(where, given));
    folder(L"rl\\recompdata");
    file(L"rl\\recompdata\\launcher.ini", "[launcher]");
    eoh_user_folder(at(L"rl"), NULL, where, 1024); /* later started without RecompLauncher */
    assert(!wcscmp(where, given));
    folder(L"mine");
    folder(L"mine\\user");
    file(L"mine\\user\\launcher.ini", "[launcher]");
    eoh_user_folder(at(L"mine"), at(L"mine\\recompdata"), where, 1024); /* played before RecompLauncher */
    assert(!wcscmp(where, at(L"mine\\user")));

    char text[64];
    file(L"server.txt", "\xef\xbb\xbf  10.1.2.3:31313 \r\nmore\r\n");
    assert(eoh_first_line(at(L"server.txt"), text, sizeof text) && !strcmp(text, "10.1.2.3:31313"));
    file(L"empty.txt", "\r\n");
    assert(!eoh_first_line(at(L"empty.txt"), text, sizeof text) && !eoh_first_line(at(L"none.txt"), text, sizeof text));

    /* A server on this PC answers; a closed port and a broken address do not. */
    WSADATA data;
    assert(!WSAStartup(MAKEWORD(2, 2), &data));
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int size = sizeof a;
    assert(!bind(s, (struct sockaddr *)&a, size) && !listen(s, 1) && !getsockname(s, (struct sockaddr *)&a, &size));
    snprintf(text, sizeof text, "127.0.0.1:%d", ntohs(a.sin_port));
    assert(eoh_server_answers(text, 1000));
    closesocket(s);
    assert(!eoh_server_answers(text, 500) && !eoh_server_answers("nonsense", 500) && !eoh_server_answers(":1", 500));

    /* Settings: replaced once, the rest kept, an unterminated last line kept whole. */
    const wchar_t *ini = L"set.ini";
    file(ini, "# note\r\ndlss=1\r\nantialiasing=off\nvsync=1\nantialiasing=fxaa\nkey_map=a=b");
    assert(eoh_setting(at(ini), "antialiasing", text, sizeof text) && !strcmp(text, "fxaa"));
    assert(eoh_setting(at(ini), "key_map", text, sizeof text) && !strcmp(text, "a=b") && !eoh_setting(at(ini), "anti", text, 64));
    const char *const pairs[] = {"antialiasing", "dlss", "eoh_60fps", "1"};
    assert(eoh_settings_write(at(ini), pairs, 2, "dlss"));
    char whole[512] = "";
    FILE *in = _wfopen(at(ini), L"rb");
    whole[fread(whole, 1, sizeof whole - 1, in)] = 0;
    fclose(in);
    assert(!strcmp(whole, "# note\r\nvsync=1\nkey_map=a=b\nantialiasing=dlss\neoh_60fps=1\n"));
    assert(eoh_settings_write(at(L"new.ini"), pairs, 2, NULL) && eoh_setting(at(L"new.ini"), "eoh_60fps", text, 64));

    /* After a crash of the graphics card: SMAA first, then the lightest settings, then nothing more to offer. */
    file(L"lost.txt", "Settings: x\r\nSTOP: Device lost during submit\r\n");
    file(L"fine.txt", "Settings: x\r\n");
    assert(eoh_log_lost(at(L"lost.txt")) && !eoh_log_lost(at(L"fine.txt")) && !eoh_log_lost(at(L"none.txt")));
    assert(eoh_safer_step("0", "native", "fsr3") == EOH_SAFER_SMAA && eoh_safer_step("1", "2560x1440", "dlss") == EOH_SAFER_SMAA);
    assert(eoh_safer_step("0", "1280x720", "smaa") == EOH_SAFER_LIGHT && eoh_safer_step("1", "native", "fxaa") == EOH_SAFER_LIGHT);
    assert(eoh_safer_step("0", "1280x720", "fxaa") == EOH_SAFER_NONE && eoh_safer_step("0", "1280x720", "off") == EOH_SAFER_NONE);
    assert(eoh_safer_step("0", "native", "fxaa") == EOH_SAFER_LIGHT && eoh_safer_step("1", "1280x720", "fxaa") == EOH_SAFER_LIGHT);
    puts("PASS: launcher setup (game found in nested folders, .pkg recognised, name, save folder, server, settings, safer settings)");
    return 0;
}
