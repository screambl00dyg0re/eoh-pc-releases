/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's bug report zip (packaging/windows/eoh_report.c): the user name is hidden only as
 * a whole folder name, logs over 8 MB keep their end, and the zip is written. Its contents are
 * then checked by tests/eoh_report_check.py with Python's own zip reader. Nothing is launched.
 *   eoh-report-test.exe WORK_DIR   (writes WORK_DIR\user\... and WORK_DIR\report.zip) */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eoh_report.h"

static int failures;
static void same(const char *label, const char *got, const char *want) {
    if (strcmp(got, want)) { printf("FAIL: %s\n  got:  %s\n  want: %s\n", label, got, want); ++failures; }
    else printf("PASS: %s\n", label);
}
static void hide(const char *label, const char *in, const char *name, const char *want) {
    char text[512];
    snprintf(text, sizeof text, "%s", in);
    size_t size = strlen(text);
    eoh_report_hide_user(text, &size, sizeof text, name);
    same(label, text, want);
    if (size != strlen(text)) { printf("FAIL: %s: size %zu, text %zu\n", label, size, strlen(text)); ++failures; }
}
static void hide_ip(const char *label, const char *in, const char *want) {
    char text[512];
    snprintf(text, sizeof text, "%s", in);
    size_t size = strlen(text);
    EohHidden hidden = {0};
    eoh_report_hide_addresses(text, &size, &hidden);
    same(label, text, want);
    if (size != strlen(text)) { printf("FAIL: %s: size %zu, text %zu\n", label, size, strlen(text)); ++failures; }
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 2) { puts("usage: eoh-report-test WORK_DIR"); return 2; }
    hide("backslash path", "log C:\\Users\\Zaza\\game\\x.txt", "Zaza", "log C:\\Users\\<user>\\game\\x.txt");
    hide("forward slash, other case", "/c/users/ZAZA/eoh", "Zaza", "/c/users/<user>/eoh");
    hide("escaped JSON path", "\"C:\\\\Users\\\\Zaza\\\\a\"", "Zaza", "\"C:\\\\Users\\\\<user>\\\\a\"");
    hide("longer name is not cut", "C:\\Users\\Zazanne\\x", "Zaza", "C:\\Users\\Zazanne\\x");
    hide("name at the end", "home=C:\\Users\\Zaza", "Zaza", "home=C:\\Users\\<user>");
    hide("short name grows", "C:\\Users\\Al\\x and /Users/al/", "Al", "C:\\Users\\<user>\\x and /Users/<user>/");
    hide("word elsewhere untouched", "Zaza played as Zaza", "Zaza", "Zaza played as Zaza");
    hide_ip("internet addresses", "relay: 203.0.113.7:3658 and 198.51.100.200, again 203.0.113.7", "relay: <ip1>:3658 and <ip2>, again <ip1>");
    hide_ip("shortest address, whole text", "1.1.1.1", "<ip1>");
    hide_ip("home addresses stay", "192.168.1.26 10.0.0.2 127.0.0.1 172.16.0.1 0.0.0.0", "192.168.1.26 10.0.0.2 127.0.0.1 172.16.0.1 0.0.0.0");
    hide_ip("versions and times stay", "driver 32.0.15.9144, 1.2.3, 1.2.3.4.5, 12.5 ms", "driver 32.0.15.9144, 1.2.3, 1.2.3.4.5, 12.5 ms");
    hide_ip("address as a number", "[Lib.NpMatching2] <Info> addr=0x77100cb:3658 is 203.0.113.7\n", "[Lib.NpMatching2] <Info> addr=<ip1>:3658 is <ip1>\n");
    hide_ip("other numbers stay", "[Lib.NpMatching2] flags=0x77100cb\nJIT addr=0x77100cb\n", "[Lib.NpMatching2] flags=0x77100cb\nJIT addr=0x77100cb\n");
    hide_ip("raw messages", "[Lib.NpMatching2] room_data: size=0x8 raw=cb 00 71 07\nnext\n", "[Lib.NpMatching2] room_data: size=0x8 raw=\nnext\n");

    wchar_t user[MAX_PATH], path[MAX_PATH], zip[MAX_PATH], why[512];
    swprintf(user, MAX_PATH, L"%ls\\user", argv[1]);
    CreateDirectoryW(argv[1], NULL);
    CreateDirectoryW(user, NULL);
    /* build.sh sets USERPROFILE=C:\Users\EohTester, so the hidden name is known and the same on
     * every machine (MSYS2's bash does not pass the real one on). */
    wchar_t profile[MAX_PATH];
    if (!GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH) || !wcschr(profile, L'\\')) {
        puts("FAIL: USERPROFILE is not set (run through build.sh --test)");
        return 1;
    }
    char profile_a[MAX_PATH];
    WideCharToMultiByte(CP_UTF8, 0, profile, -1, profile_a, MAX_PATH, NULL, NULL);
    swprintf(path, MAX_PATH, L"%ls\\launcher.ini", user);
    FILE *f = _wfopen(path, L"wb");
    fprintf(f, "[launcher]\ngame=%s\\Games\\CUSA04909\n", profile_a);
    fclose(f);
    swprintf(path, MAX_PATH, L"%ls\\spartanport.ini", user);
    f = _wfopen(path, L"wb");
    fputs("antialiasing=fsr3\n", f);
    fclose(f);
    /* 9 MB of log: the report keeps the last 8 MB, ending with the marker. */
    swprintf(path, MAX_PATH, L"%ls\\last-run.txt", user);
    f = _wfopen(path, L"wb");
    fprintf(f, "FIRST LINE %s\n", profile_a);
    for (int i = 0; i < 9 * 1024; ++i) fprintf(f, "%01023d\n", i);
    fputs("Online: relay: server 203.0.113.9:31316\n", f);
    fprintf(f, "STOP: test end, saves in %s\\Saved\n", profile_a);
    fclose(f);
    /* The cut falls inside an online message printed byte by byte: what is left of it must not get out. */
    f = _wfopen(path, L"r+b");
    fseek(f, 0, SEEK_END);
    fseek(f, ftell(f) - 8 * 1024 * 1024 - 1500, SEEK_SET);
    fputs("\n[Lib.NpMatching2] <Info> room_data: raw=", f);
    for (int i = 0; i < 250; ++i) fputs("cb 00 71 07 ", f);
    fputs("\n", f);
    fclose(f);
    swprintf(zip, MAX_PATH, L"%ls\\report.zip", argv[1]);
    char info[512];
    snprintf(info, sizeof info, "Eyes of Heaven PC port test\nProfile: %s\n", profile_a);
    if (!eoh_make_report(user, info, zip, why, 512)) { wprintf(L"FAIL: report: %ls\n", why); return 1; }
    puts("PASS: report written");
    return failures ? 1 : 0;
}
