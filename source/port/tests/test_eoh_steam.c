/* SPDX-License-Identifier: GPL-2.0-or-later */
/* packaging/windows/eoh_steam.c on a fake Steam folder: a new shortcut list, adding to a list that holds
 * another game (kept byte for byte, next free number), no duplicate on a second press, the backup, and
 * the "Online" entry next to a list that already has the offline one (from an older beta), the pictures when the player's game folder is there (EOH_TEST_SCE_SYS). Never touches the real Steam. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "eoh_steam.h"

static size_t slurp(const wchar_t *path, unsigned char *out, size_t cap) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    const size_t n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}
static int has(const unsigned char *d, size_t n, const char *s, size_t len) {
    for (size_t i = 0; i + len <= n; ++i) if (!memcmp(d + i, s, len)) return 1;
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    assert(argc == 2); /* an empty work folder */
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const wchar_t *root = argv[1];
    wchar_t steam[600], path[700];
    swprintf(steam, 600, L"%ls\\Steam", root);
    CreateDirectoryW(steam, NULL);
    wchar_t what[512];
    assert(eoh_steam_add(steam, L"C:\\EoH\\Eyes of Heaven.exe", L"C:\\EoH", NULL, NULL, 0, what, 512) == EOH_STEAM_NO_STEAM);

    swprintf(path, 700, L"%ls\\userdata", steam); CreateDirectoryW(path, NULL);
    swprintf(path, 700, L"%ls\\userdata\\0", steam); CreateDirectoryW(path, NULL);
    swprintf(path, 700, L"%ls\\userdata\\111", steam); CreateDirectoryW(path, NULL);
    swprintf(path, 700, L"%ls\\userdata\\222", steam); CreateDirectoryW(path, NULL);
    swprintf(path, 700, L"%ls\\userdata\\222\\config", steam); CreateDirectoryW(path, NULL);
    /* Account 222 already has another game as entry "4". */
    static const unsigned char other[] = "\0shortcuts\0\0" "4\0\x01" "AppName\0Other Game\0\x01" "Exe\0\"C:\\Other.exe\"\0"
                                         "\x02" "appid\0\x01\x02\x03\x84\0tags\0\x01" "0\0favorite\0\x08\x08\x08\x08";
    swprintf(path, 700, L"%ls\\userdata\\222\\config\\shortcuts.vdf", steam);
    FILE *f = _wfopen(path, L"wb");
    fwrite(other, 1, sizeof other - 1, f);
    fclose(f);

    wchar_t sce[600] = L"";
    GetEnvironmentVariableW(L"EOH_TEST_SCE_SYS", sce, 600);
    const wchar_t *exe = L"C:\\Games\\EoH \x00e9\\Eyes of Heaven.exe";
    static unsigned char band[1 << 20];
    const size_t band_size = slurp(L"packaging\\windows\\launcher_art\\steam_band.png", band, sizeof band);
    assert(band_size);
    assert(eoh_steam_add(steam, exe, L"C:\\Games\\EoH \x00e9", sce, band, band_size, what, 512) == EOH_STEAM_ADDED);
    wprintf(L"%ls\n", what);
    const unsigned id = eoh_steam_appid(exe, 0), online_id = eoh_steam_appid(exe, 1);
    assert((id & 0x80000000u) && (online_id & 0x80000000u) && id != online_id);

    unsigned char d[8192];
    swprintf(path, 700, L"%ls\\userdata\\111\\config\\shortcuts.vdf", steam);
    size_t n = slurp(path, d, sizeof d);
    assert(n > 40 && !memcmp(d, "\0shortcuts\0\0" "0\0", 14) && d[n - 1] == 8 && d[n - 2] == 8 && d[n - 3] == 8);
    static const char exe_entry[] = "\x01" "Exe\0\"C:\\Games\\EoH \xc3\xa9\\Eyes of Heaven.exe\"\0";
    assert(has(d, n, exe_entry, sizeof exe_entry - 1));
    static const char launch[] = "\x01" "LaunchOptions\0--play\0";
    assert(has(d, n, launch, sizeof launch - 1));
    static const char launch_online[] = "\x01" "LaunchOptions\0--play-online\0";
    static const char name_online[] = "\x01" "AppName\0JoJo's Bizarre Adventure: Eyes of Heaven Online\0";
    assert(has(d, n, launch_online, sizeof launch_online - 1) && has(d, n, name_online, sizeof name_online - 1));
    assert(has(d, n, "\x08\0" "1\0", 4) && has(d, n, (const char *)&online_id, 4));
    assert(has(d, n, "\x02" "appid\0", 7) && has(d, n, (const char *)&id, 4));

    swprintf(path, 700, L"%ls\\userdata\\222\\config\\shortcuts.vdf", steam);
    n = slurp(path, d, sizeof d);
    assert(!memcmp(d, other, sizeof other - 3)); /* the other game kept byte for byte */
    assert(has(d, n, "\x08\0" "5\0", 4) && has(d, n, "\x08\0" "6\0", 4)); /* ours are entries 5 and 6 */
    assert(d[n - 1] == 8 && d[n - 2] == 8 && d[n - 3] == 8);
    swprintf(path, 700, L"%ls\\userdata\\222\\config\\shortcuts.vdf.eoh-backup", steam);
    unsigned char b[8192];
    assert(slurp(path, b, sizeof b) == sizeof other - 1 && !memcmp(b, other, sizeof other - 1));
    swprintf(path, 700, L"%ls\\userdata\\0\\config", steam);
    assert(GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES); /* "0" is not an account */

    /* A second press adds nothing. */
    assert(eoh_steam_add(steam, exe, L"C:\\Games\\EoH \x00e9", sce, band, band_size, what, 512) == EOH_STEAM_ALREADY);
    swprintf(path, 700, L"%ls\\userdata\\222\\config\\shortcuts.vdf", steam);
    assert(slurp(path, b, sizeof b) == n);

    /* A list from an older beta has only the offline entry: only the online one is added. */
    size_t cut = 0;
    for (size_t i = 0; i + 4 <= n; ++i) if (!memcmp(d + i, "\x08\0" "6\0", 4)) cut = i + 1;
    assert(cut);
    f = _wfopen(path, L"wb");
    fwrite(d, 1, cut, f);
    fwrite("\x08\x08", 1, 2, f);
    fclose(f);
    assert(eoh_steam_add(steam, exe, L"C:\\Games\\EoH \x00e9", sce, band, band_size, what, 512) == EOH_STEAM_ADDED);
    assert(slurp(path, b, sizeof b) == n && !memcmp(b, d, n));

    if (sce[0]) {
        static const wchar_t *const pics[] = {L"%ls\\userdata\\111\\config\\grid\\%up.png",
                                              L"%ls\\userdata\\111\\config\\grid\\%u.png",
                                              L"%ls\\userdata\\111\\config\\grid\\%u_hero.png",
                                              L"%ls\\userdata\\111\\config\\grid\\%u_icon.png"};
        for (int i = 0; i < 8; ++i) {
            swprintf(path, 700, pics[i % 4], steam, i < 4 ? id : online_id);
            assert(GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES);
        }
        swprintf(path, 700, L"%ls\\userdata\\111\\config\\grid\\%u_icon.png", steam, id);
        char icon8[700];
        WideCharToMultiByte(CP_UTF8, 0, path, -1, icon8, sizeof icon8, NULL, NULL);
        swprintf(path, 700, L"%ls\\userdata\\111\\config\\shortcuts.vdf", steam);
        n = slurp(path, d, sizeof d);
        assert(has(d, n, icon8, strlen(icon8) + 1));
        wprintf(L"pictures: %u\n", id);
    } else {
        puts("SKIP: pictures (set EOH_TEST_SCE_SYS to a game's sce_sys folder)");
    }
    CoUninitialize();
    puts("eoh-steam-test: PASS");
    return 0;
}
