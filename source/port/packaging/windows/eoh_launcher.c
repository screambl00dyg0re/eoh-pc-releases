/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Eyes of Heaven.exe: the player's way in. No Python, no Git Bash. Its window is eoh_ui.cpp; this file is what
 * the buttons do.
 *   First start: the game folder (found inside whatever is picked, eoh_setup.c, and checked by
 *   `spartanport-probe --check-game`: the European release CUSA04909, version 01.00, the known program file; a
 *   homebrew DLC-loader patch is undone in memory), then the picture settings and the online name. Kept in
 *   user\launcher.ini, user\spartanport.ini and user\online-name.txt.
 *   Then the home screen: Play, Play Online, and the rest.
 *   Play: `spartanport-probe --prepare` links the player's own game files into user\prepared, and
 *   the game starts; its output goes to user\last-run.txt (the ones before:
 *   previous-run.txt, previous-run-2.txt to -4.txt).
 *   --play and --play-online skip the window (the in-game "Apply and restart", shortcuts); --choose-game asks
 *   for the folder again (so does holding Shift); --game FOLDER names the player's copy; --window opens the window
 *   after all; other arguments go to the game.
 *   RecompLauncher (recomplauncher.json) starts it with --play --game FOLDER, RECOMPLAUNCHER=1 (then no update
 *   check: it installs the updates) and RECOMPLAUNCHER_DATA (then used in place of user\).
 * Layout: this file next to bin\Eyes of Heaven Game.exe (a package: package_eoh.sh gives spartanport-probe.exe
 * that name), or next to spartanport-probe.exe itself (port\out during development). Everything the player makes
 * (saves, settings, shader caches, logs) stays in user\ next to this file. server.txt: the online server. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <wchar.h>
#include "../../src/eoh_trophy_texts.h"
#include "eoh_gpu.h"
#include "eoh_install.h"
#include "eoh_report.h"
#include "eoh_saves.h"
#include "eoh_setup.h"
#include "eoh_steam.h"
#include "eoh_texts.h"
#include "eoh_ui.h"
#include "eoh_update.h"

#ifndef EOH_VERSION
#define EOH_VERSION "dev"
#endif
/* Where testers report problems and download releases (the public releases repository). */
#ifndef EOH_RELEASES_URL
#define EOH_RELEASES_URL "https://github.com/screambl00dyg0re/eoh-pc-releases"
#endif
#define WIDEN2(x) L##x
#define WIDEN(x) WIDEN2(x)
#define RELEASES_W WIDEN(EOH_RELEASES_URL)
#define RELEASES_REPO (&RELEASES_W[sizeof "https://github.com/" - 1]) /* owner/name */

/* Vulkan version fields (vulkan.h is only included by eoh_gpu.c). */
#define API_MAJOR(v) (((v) >> 22) & 0x7fu)
#define API_MINOR(v) (((v) >> 12) & 0x3ffu)
#define API_PATCH(v) ((v) & 0xfffu)

#define TITLE L"Eyes of Heaven"
enum { PATH = EOH_SETUP_PATH };
static HINSTANCE module;
static wchar_t root[PATH], user[PATH], probe[PATH], ini[PATH], settings[PATH], name_file[PATH];
static wchar_t game[PATH];  /* the game folder in use; "" before the setup */
static wchar_t extra[PATH]; /* arguments passed on to the game */
static EohGpu gpus[EOH_GPU_MAX];
static int gpu_count = -1, gpu_chosen = -1;
static EohView view;

/* Only for problems before the window can open. */
static void message(UINT icon, const wchar_t *format, ...) {
    static wchar_t text[8192];
    va_list args;
    va_start(args, format);
    vswprintf(text, 8192, format, args);
    va_end(args);
    MessageBoxW(eoh_ui_window(), text, TITLE, MB_OK | icon);
}
static void utf8(const wchar_t *in, char *out, int size) {
    if (!WideCharToMultiByte(CP_UTF8, 0, in, -1, out, size, NULL, NULL)) out[0] = 0;
}
static int exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }
static int file_in(const wchar_t *dir, const wchar_t *name) {
    wchar_t path[PATH];
    swprintf(path, PATH, L"%ls\\%ls", dir, name);
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static void open_url(const wchar_t *url) { ShellExecuteW(eoh_ui_window(), L"open", url, NULL, NULL, SW_SHOWNORMAL); }
/* The probe reads its arguments in the system code page: a path it cannot spell there is passed
 * in its short (8.3) form, which is plain ASCII. 0 when neither works. */
static int narrow_path(const wchar_t *path, char *out, int size) {
    BOOL lossy = FALSE;
    int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, path, -1, out, size, NULL, &lossy);
    if (n > 0 && !lossy) return 1;
    wchar_t shorter[PATH];
    const DWORD length = GetShortPathNameW(path, shorter, PATH);
    if (!length || length >= PATH) return 0;
    lossy = FALSE;
    n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, shorter, -1, out, size, NULL, &lossy);
    return n > 0 && !lossy;
}
/* The path as the probe will read it, back in UTF-16 for a command line. */
static int probe_path(const wchar_t *path, wchar_t *out) {
    char narrow[PATH];
    if (!narrow_path(path, narrow, PATH)) return 0;
    MultiByteToWideChar(CP_ACP, 0, narrow, -1, out, PATH);
    return 1;
}
static int choose_folder(const char *title, wchar_t *out) {
    wchar_t title_w[128];
    IFileOpenDialog *dialog = NULL;
    int chosen = 0;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dialog)))
        return 0;
    FILEOPENDIALOGOPTIONS options = 0;
    IFileOpenDialog_GetOptions(dialog, &options);
    IFileOpenDialog_SetOptions(dialog, options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (MultiByteToWideChar(CP_UTF8, 0, title, -1, title_w, 128)) IFileOpenDialog_SetTitle(dialog, title_w);
    if (SUCCEEDED(IFileOpenDialog_Show(dialog, eoh_ui_window()))) {
        IShellItem *item = NULL;
        if (SUCCEEDED(IFileOpenDialog_GetResult(dialog, &item))) {
            wchar_t *path = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
                wcsncpy(out, path, PATH - 1);
                out[PATH - 1] = 0;
                CoTaskMemFree(path);
                chosen = 1;
            }
            IShellItem_Release(item);
        }
    }
    IFileOpenDialog_Release(dialog);
    return chosen;
}
/* Runs a command line with its output in log (truncated), without a console window. Returns the
 * exit code, or -1 when it could not start. wait 0: returns 0 once started. */
static DWORD run(wchar_t *command, const wchar_t *log, int wait, HANDLE *process_out) {
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    /* After "Apply and restart" the closing game may hold the log for a moment. */
    HANDLE out = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 50 && out == INVALID_HANDLE_VALUE; ++attempt) {
        if (attempt) Sleep(100);
        out = CreateFileW(log, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (out == INVALID_HANDLE_VALUE) return (DWORD)-1;
    STARTUPINFOW startup = {.cb = sizeof startup, .dwFlags = STARTF_USESTDHANDLES,
                            .hStdInput = GetStdHandle(STD_INPUT_HANDLE), .hStdOutput = out, .hStdError = out};
    PROCESS_INFORMATION process;
    const BOOL started = CreateProcessW(probe, command, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, root, &startup, &process);
    CloseHandle(out);
    if (!started) return (DWORD)-1;
    CloseHandle(process.hThread);
    if (!wait) { *process_out = process.hProcess; return 0; }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    return code;
}
/* The rest of the first line of a log that starts with `prefix`, for a message. */
static void log_line(const wchar_t *log, const char *prefix, wchar_t *out, int size) {
    out[0] = 0;
    FILE *f = _wfopen(log, L"rb");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, prefix, strlen(prefix))) continue;
        line[strcspn(line, "\r\n")] = 0;
        MultiByteToWideChar(CP_UTF8, 0, line + strlen(prefix), -1, out, size);
        break;
    }
    fclose(f);
}

/* ---- Messages over the screen ---- */
static void notice(const char *title, const char *text) {
    snprintf(view.notice_title, sizeof view.notice_title, "%s", title);
    snprintf(view.notice_text, sizeof view.notice_text, "%s", text);
    view.edit_problem[0] = 0;
    view.notice = 1;
    view.notice_input = view.notice_saves = view.notice_bar = view.progress = view.busy = view.button_count = 0;
}
static void button(const char *label, int action) {
    EohButton *b = &view.buttons[view.button_count++];
    snprintf(b->label, sizeof b->label, "%s", label);
    b->action = action;
}

/* ---- Picture settings (user\spartanport.ini: key=value lines, the game's own file) ---- */
static const EohGpu *gpu(void) { return gpu_chosen >= 0 ? &gpus[gpu_chosen] : NULL; }
/* The four choices of the setup, for this graphics card. The first two are the in-game menu's "Low-end PC" and "Fast". */
typedef struct { const char *fps60, *size, *aa, *filter; } Preset;
static Preset preset(int n) {
    const EohGpu *g = gpu();
    /* DLSS on RTX cards, FSR on NVIDIA's others. SMAA elsewhere: an AMD laptop crashed at start-up with FSR
     * chosen (2026-12-19) and the cause is not found yet, so FSR is not picked for players on AMD. */
    const char *best = g && eoh_gpu_has_dlss(g) ? "dlss" : g && g->vendor == 0x10de ? "fsr3" : "smaa";
    if (n == 0) return (Preset){"0", "1280x720", "fxaa", "2"};
    if (n == 1) return (Preset){"0", "native", "fxaa", "4"};
    if (n == 2) return (Preset){"1", "native", best, "16"};
    return (Preset){"1", "2560x1440", best, "16"};
}
/* Built-in graphics that manage 1080p at 30 FPS: a Radeon 680M does (2026-12-19 online test), newer ones are at least as fast. */
static int strong_built_in(const EohGpu *g) {
    static const wchar_t *const names[] = {L"680M", L"780M", L"880M", L"890M", L"8050S", L"8060S", L"Arc"};
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) if (wcsstr(g->name, names[i])) return 1;
    return 0;
}
static int preset_suggested(void) {
    const EohGpu *g = gpu();
    if (!g) return 1;
    if (!g->discrete) return strong_built_in(g);
    const double gb = g->memory / 1073741824.0;
    return eoh_gpu_has_dlss(g) && gb > 7.0 ? 3 : gb > 11.0 ? 3 : gb > 3.5 ? 2 : 0;
}
/* The saved settings, or the game's own defaults where a line is missing. */
static void setting(const char *key, const char *fallback, char *out, size_t size) {
    if (!eoh_setting(settings, key, out, size)) snprintf(out, size, "%s", fallback);
}
static void picture_now(char fps60[8], char size[32], char aa[16], char filter[8]) {
    setting("eoh_60fps", "0", fps60, 8);
    setting("eoh_render_size", "native", size, 32);
    if (!eoh_setting(settings, "antialiasing", aa, 16)) {
        setting("dlss", "0", aa, 16); /* an older file */
        strcpy(aa, strcmp(aa, "1") ? "off" : "dlss");
    }
    setting("anisotropy", "16", filter, 8);
}
static int preset_current(void) {
    char fps60[8], size[32], aa[16], filter[8];
    picture_now(fps60, size, aa, filter);
    for (int n = 0; n < 4; ++n) {
        const Preset p = preset(n);
        if (!strcmp(p.fps60, fps60) && !strcmp(p.size, size) && !strcmp(p.aa, aa) && !strcmp(p.filter, filter)) return n;
    }
    return -1;
}
/* The first start without the window: the best choice for this PC, except for what is already set. */
static int preset_first(void) {
    const Preset p = preset(preset_suggested());
    const char *const all[] = {"eoh_60fps", p.fps60, "eoh_render_size", p.size, "antialiasing", p.aa, "anisotropy", p.filter};
    const char *pairs[8];
    char value[64];
    int count = 0;
    for (int i = 0; i < 8; i += 2)
        if (!eoh_setting(settings, all[i], value, sizeof value)) pairs[count * 2] = all[i], pairs[count * 2 + 1] = all[i + 1], ++count;
    return !count || eoh_settings_write(settings, pairs, count, NULL);
}
static int preset_save(int n) {
    const Preset p = preset(n);
    const char *const pairs[] = {"eoh_60fps", p.fps60, "eoh_render_size", p.size, "antialiasing", p.aa, "anisotropy", p.filter};
    return eoh_settings_write(settings, pairs, 4, "dlss");
}
static void picture_words(const char *fps60, const char *res, const char *aa, char *out, size_t size) {
    static const char *const names[][2] = {{"1280x720", "720p"}, {"1600x900", "900p"}, {"native", "1080p"}, {"2560x1440", "1440p"}, {"3840x2160", "4K"}, {"5120x2880", "5K"},
                                           {"off", Tn(", no smoothing")}, {"dlss", Tn(" with DLSS")}, {"fsr3", Tn(" with FSR 3.1")},
                                           {"fsr4", Tn(" with FSR 4")}, {"smaa", Tn(" with SMAA")}, {"fxaa", Tn(" with FXAA")}};
    const char *a = res, *b = "";
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        if (!strcmp(names[i][0], res)) a = Tr(names[i][1]);
        if (!strcmp(names[i][0], aa)) b = Tr(names[i][1]);
    }
    snprintf(out, size, "%s FPS, %s%s", strcmp(fps60, "0") ? "60" : "30", a, b);
}
static void picture_text(char *out, size_t size) {
    char fps60[8], res[32], aa[16], filter[8];
    picture_now(fps60, res, aa, filter);
    picture_words(fps60, res, aa, out, size);
}
/* What stops this PC's graphics card from running the game; 0 when nothing does. */
static int card_problem(char *out, size_t size) {
    const EohGpu *g = gpu();
    char name[256];
    if (gpu_count < 0 || !g) {
        snprintf(out, size, Tr("Windows has no working Vulkan driver, which the game needs to draw.\n\nInstall the newest driver "
                            "from your graphics card's maker (NVIDIA, AMD or Intel), restart the PC, and open this again."));
        return 1;
    }
    if (eoh_gpu_usable(g)) return 0;
    utf8(g->name, name, sizeof name);
    snprintf(out, size, Tr("Your graphics card is the **%s**. Its driver offers Vulkan %u.%u, and the game needs 1.3.\n\nInstall the "
                        "newest driver from %ls. If it still says this afterwards, the card is too old for the game."),
             name, API_MAJOR(g->api), API_MINOR(g->api), eoh_gpu_vendor(g));
    return 1;
}

/* `--check-game`: 0 ok, 2 warning, 1 error, -1 not run; message gets the plain-language line. */
static int check_folder(const wchar_t *game, wchar_t *result, int size) {
    wchar_t game_n[PATH], log[PATH];
    static wchar_t command[PATH * 2];
    result[0] = 0;
    if (!probe_path(game, game_n)) return -1;
    swprintf(log, PATH, L"%ls\\check-log.txt", user);
    swprintf(command, PATH * 2, L"\"%ls\" --check-game \"%ls\"", probe, game_n);
    const DWORD code = run(command, log, 1, NULL);
    log_line(log, "message: ", result, size);
    if (code == 0 || code == 1 || code == 2) return (int)code;
    if (!result[0]) swprintf(result, size, L"The check stopped unexpectedly (code %lu).", (unsigned long)code);
    return 1;
}

/* ---- Report a problem ---- */
static void append(char *out, size_t size, const char *format, ...) {
    const size_t used = strlen(out);
    va_list args;
    va_start(args, format);
    vsnprintf(out + used, size - used, format, args);
    va_end(args);
}
static void registry_text(const wchar_t *key, const wchar_t *value, char *out, int size) {
    wchar_t text[512];
    DWORD bytes = sizeof text;
    out[0] = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, NULL, text, &bytes) == ERROR_SUCCESS)
        WideCharToMultiByte(CP_UTF8, 0, text, -1, out, size, NULL, NULL);
}
static void pc_info(char *out, size_t size) {
    char text[512], build[64], display[64];
    out[0] = 0;
    SYSTEMTIME now;
    GetLocalTime(&now);
    append(out, size, "Eyes of Heaven PC port %s, report made %04u-%02u-%02u %02u:%02u\n\n", EOH_VERSION, now.wYear,
           now.wMonth, now.wDay, now.wHour, now.wMinute);
    registry_text(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName", text, sizeof text);
    registry_text(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion", display, sizeof display);
    registry_text(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuild", build, sizeof build);
    DWORD ubr = 0, bytes = sizeof ubr;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, NULL,
                 &ubr, &bytes);
    /* ProductName still says "Windows 10" on Windows 11; the build number tells them apart. */
    append(out, size, "Windows: %s, %s, build %s.%lu%s\n", text, display, build, (unsigned long)ubr,
           atoi(build) >= 22000 ? " (Windows 11)" : "");
    registry_text(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", text, sizeof text);
    SYSTEM_INFO system;
    GetNativeSystemInfo(&system);
    append(out, size, "CPU: %s (%lu logical processors)\n", text, (unsigned long)system.dwNumberOfProcessors);
    MEMORYSTATUSEX memory = {.dwLength = sizeof memory};
    GlobalMemoryStatusEx(&memory);
    append(out, size, "RAM: %.1f GB (%.1f GB free)\n", memory.ullTotalPhys / 1073741824.0, memory.ullAvailPhys / 1073741824.0);
    if (gpu_count < 0) append(out, size, "Graphics: no Vulkan driver found\n");
    for (int i = 0; i < gpu_count; ++i) {
        char name[256], driver[64];
        WideCharToMultiByte(CP_UTF8, 0, gpus[i].name, -1, name, sizeof name, NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, gpus[i].driver, -1, driver, sizeof driver, NULL, NULL);
        append(out, size, "Graphics %d%s: %s, %ls %04x:%04x, driver %s, Vulkan %u.%u.%u, %.1f GB%s\n", i,
               i == gpu_chosen ? " (used by the game)" : "", name, eoh_gpu_vendor(&gpus[i]), gpus[i].vendor,
               gpus[i].device, driver, API_MAJOR(gpus[i].api), API_MINOR(gpus[i].api), API_PATCH(gpus[i].api),
               gpus[i].memory / 1073741824.0, gpus[i].discrete ? ", discrete" : "");
    }
    DISPLAY_DEVICEW device = {.cb = sizeof device};
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &device, 0); ++i, device.cb = sizeof device) {
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        DEVMODEW mode = {.dmSize = sizeof mode};
        if (!EnumDisplaySettingsW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) continue;
        append(out, size, "Screen %lu%s: %lux%lu at %lu Hz\n", (unsigned long)i,
               device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ? " (main)" : "", (unsigned long)mode.dmPelsWidth,
               (unsigned long)mode.dmPelsHeight, (unsigned long)mode.dmDisplayFrequency);
    }
    char picture[96];
    picture_text(picture, sizeof picture);
    append(out, size, "Picture: %s\n", picture);
    ULARGE_INTEGER free_bytes;
    if (GetDiskFreeSpaceExW(root, &free_bytes, NULL, NULL))
        append(out, size, "Free space where the port is: %.1f GB\n", free_bytes.QuadPart / 1073741824.0);
    append(out, size, "Bundled files: %s, %s\n",
           file_in(root, L"bin\\nvngx_dlss.dll") ? "DLSS present" : "no DLSS files",
           file_in(root, L"fsr4_shaders\\LICENSE-FSR4-v07.txt") ? "FSR 4 present" : "no FSR 4 files");
}
static void report(void) {
    wchar_t desktop[PATH], zip[PATH], why[1024];
    PWSTR folder = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Desktop, 0, NULL, &folder))) {
        wcsncpy(desktop, folder, PATH - 1);
        desktop[PATH - 1] = 0;
        CoTaskMemFree(folder);
    } else {
        wcscpy(desktop, user);
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    wchar_t file[64];
    swprintf(file, 64, L"EoH-report-%04u%02u%02u-%02u%02u.zip", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute);
    swprintf(zip, PATH, L"%ls\\%ls", desktop, file);
    static char text[1600], pc[16384];
    pc_info(pc, sizeof pc);
    if (!eoh_make_report(user, pc, zip, why, 1024)) {
        char reason[1200];
        utf8(why, reason, sizeof reason);
        notice(Tr("The report couldn't be made"), Tr(reason));
        button(Tr("Close"), EOH_ACT_CLOSE);
        return;
    }
    wchar_t select[PATH + 16];
    swprintf(select, PATH + 16, L"/select,\"%ls\"", zip);
    ShellExecuteW(NULL, L"open", L"explorer.exe", select, NULL, SW_SHOWNORMAL);
    snprintf(text, sizeof text,
             Tr("It's on your Desktop: **%ls**\n\nSend it to us with a few words on what happened. The easiest way is a new issue "
             "on GitHub: drag the file into it.\n\nInside: the game's logs, your settings, and which Windows, processor, memory, "
             "graphics card and screens you have. No game files, no passwords, and your Windows name is taken out."), file);
    notice(Tr("Your report is ready"), text);
    button(Tr("Open GitHub"), EOH_ACT_WEB_ISSUES);
    button(Tr("Close"), EOH_ACT_CLOSE);
}

/* ---- Online ---- */
enum { SERVER_NONE, SERVER_ASKING, SERVER_UP, SERVER_DOWN };
static char server[256];            /* host:port, or "" */
static volatile LONG server_state;
static DWORD WINAPI server_thread(void *unused) {
    (void)unused;
    InterlockedExchange(&server_state, eoh_server_answers(server, 5000) ? SERVER_UP : SERVER_DOWN);
    return 0;
}
static void start_thread(DWORD (WINAPI *function)(void *), void *data) {
    HANDLE thread = CreateThread(NULL, 0, function, data, 0, NULL);
    if (thread) CloseHandle(thread);
}
static void ask_server(void) {
    if (!server[0] || server_state == SERVER_ASKING) return;
    server_state = SERVER_ASKING;
    start_thread(server_thread, NULL);
}
/* The first line of server.txt; a test's SPARTAN_ONLINE_SERVER comes first. */
static void read_server(void) {
    wchar_t path[PATH];
    const DWORD n = GetEnvironmentVariableA("SPARTAN_ONLINE_SERVER", server, sizeof server);
    if (n && n < sizeof server) return;
    server[0] = 0;
    swprintf(path, PATH, L"%ls\\server.txt", root);
    if (!eoh_first_line(path, server, sizeof server) || !strncmp(server, "SERVER-ADDRESS-HERE", 19)) server[0] = 0;
}
static int save_name(const char *name) {
    FILE *f = _wfopen(name_file, L"wb");
    if (!f) return 0;
    fprintf(f, "%s\r\n", name);
    if (fclose(f)) return 0;
    snprintf(view.name, sizeof view.name, "%s", name);
    return 1;
}

/* ---- Play ---- */
/* Prepares and starts the game. 1 when it runs (process), else 0 with a reason. */
static int launch(int online, char *why, size_t size, HANDLE *process) {
    wchar_t game_n[PATH], user_n[PATH], prepared[PATH], prepared_n[PATH];
    swprintf(prepared, PATH, L"%ls\\prepared", user);
    CreateDirectoryW(prepared, NULL);
    if (!probe_path(game, game_n) || !probe_path(user, user_n) || !probe_path(prepared, prepared_n)) {
        snprintf(why, size, Tr("Windows can't pass the name of the game's folder, or of this program's folder, to the game. Move "
                            "them to a path with only plain letters, for example C:\\Games\\EyesOfHeaven."));
        return 0;
    }
    /* Prepare: link the player's game files (about a second). */
    static wchar_t command[PATH * 2];
    wchar_t log[PATH], previous_log[PATH];
    swprintf(log, PATH, L"%ls\\prepare-log.txt", user);
    swprintf(command, PATH * 2, L"\"%ls\" --prepare \"%ls\" \"%ls\"", probe, game_n, prepared_n);
    if (run(command, log, 1, NULL)) {
        wchar_t reason[1024];
        char reason8[1024];
        log_line(log, "prepare failed: ", reason, 1024);
        utf8(reason, reason8, sizeof reason8);
        snprintf(why, size, Tr("The game files couldn't be prepared.\n\n%s\n\nTo check your game folder, open Settings and choose Change next to Game files."),
                 reason8[0] ? Tr(reason8) : Tr("No reason was given."));
        return 0;
    }
    /* Play. The settings, saves, shader caches and logs stay in user\. */
    SetEnvironmentVariableW(L"SPARTAN_VBLANK_HZ", L"60");
    SetEnvironmentVariableW(L"SPARTAN_GPU_USER_DIR", user_n);
    wchar_t value[PATH];
    swprintf(value, PATH, L"%ls\\spartanport.ini", user_n);
    SetEnvironmentVariableW(L"SPARTAN_CONFIG", value);
    swprintf(value, PATH, L"%ls\\report-now", user_n);
    SetEnvironmentVariableW(L"SPARTAN_THREAD_REPORT_TRIGGER", value);
    SetEnvironmentVariableW(L"SPARTAN_HANG_REPORT", L"60");
    /* The upscalers are God of War III's (its scene, camera and HUD passes): in Eyes of Heaven they
     * would only shrink 1920x1080 targets with nothing rebuilding them. */
    if (!GetEnvironmentVariableW(L"SPARTAN_UPSCALER", value, PATH)) SetEnvironmentVariableW(L"SPARTAN_UPSCALER", L"none");
    if (online) {
        SetEnvironmentVariableA("SPARTAN_ONLINE", "1");
        SetEnvironmentVariableA("SPARTAN_NET_ROLLBACK", "1");
        SetEnvironmentVariableA("SPARTAN_ONLINE_SERVER", server);
        SetEnvironmentVariableA("SPARTAN_ONLINE_NAME", view.name);
        /* Each online fight frame's fingerprint, so two players' reports show whether their fights stayed the same. */
        swprintf(value, PATH, L"%ls\\fight-prints.txt", user_n);
        SetEnvironmentVariableW(L"SPARTAN_NET_PRINTS", value);
    }
    /* The menu's "Apply and restart": the game starts this launcher again (straight to play) and
     * closes; the new launcher prepares and starts the game with the saved settings. */
    {
        wchar_t self[PATH], self_short[PATH];
        if (GetModuleFileNameW(NULL, self, PATH) && probe_path(self, self_short)) {
            swprintf(value, PATH, L"\"%ls\" %ls", self_short, online ? L"--play-online" : L"--play");
            SetEnvironmentVariableW(L"SPARTAN_RESTART_COMMAND", value);
        }
    }
    /* A backup of the saves first (eoh_saves.h). The game starts without one too, but Settings says so. */
    WritePrivateProfileStringW(L"launcher", L"backup_failed", eoh_saves_keep(user) == EOH_SAVES_FAILED ? L"1" : NULL, ini);
    swprintf(log, PATH, L"%ls\\last-run.txt", user);
    /* The last five runs stay: a player often starts the game again before reporting a problem. */
    static const wchar_t *const older[] = {L"previous-run-4.txt", L"previous-run-3.txt", L"previous-run-2.txt", L"previous-run.txt", L"last-run.txt"};
    for (int i = 0; i < 4; ++i) {
        wchar_t from[PATH];
        swprintf(previous_log, PATH, L"%ls\\%ls", user, older[i]);
        swprintf(from, PATH, L"%ls\\%ls", user, older[i + 1]);
        MoveFileExW(from, previous_log, MOVEFILE_REPLACE_EXISTING);
    }
    swprintf(command, PATH * 2, L"\"%ls\" \"%ls\\boot-linked.bin\" --content-profile \"%ls\\content.bin\" --app0 \"%ls\" --user \"%ls\"%ls%ls",
             probe, prepared_n, prepared_n, game_n, user_n, extra[0] ? L" " : L"", extra);
    if (run(command, log, 0, process)) {
        snprintf(why, size, Tr("Windows couldn't start the game (bin\\Eyes of Heaven Game.exe). If it was there before, your antivirus "
                            "may have removed it: extract the download again."));
        return 0;
    }
    return 1;
}
/* When the last run's log was written, as text; "" when there is none. launcher.ini keeps the one whose crash the
 * player has been told about. */
static void run_stamp(const wchar_t *log, wchar_t out[40]) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    out[0] = 0;
    if (GetFileAttributesExW(log, GetFileExInfoStandard, &d))
        swprintf(out, 40, L"%08lx%08lx", d.ftLastWriteTime.dwHighDateTime, d.ftLastWriteTime.dwLowDateTime);
}
static int safer_step(void) {
    char fps60[8], size[32], aa[16], filter[8];
    picture_now(fps60, size, aa, filter);
    return eoh_safer_step(fps60, size, aa);
}
/* The graphics card gave up: offers the next safer settings. */
static void stopped_card(const char *title) {
    static const char *const advice[] = {
        [EOH_SAFER_NONE] = Tn("Your settings are already the lightest. Install the newest graphics driver, restart the PC and try again."),
        [EOH_SAFER_SMAA] = Tn("simpler edge smoothing (SMAA). Your other settings stay as they are. The newest graphics driver can help too."),
        [EOH_SAFER_LIGHT] = Tn("the Low-end PC settings, which are the easiest on your card: 30 FPS at 720p. The newest graphics driver can help too.")};
    const int step = safer_step();
    char text[1600];
    snprintf(text, sizeof text, Tr("Your graphics card stopped responding, so the game had to close.\n\n**What to try:** %s\n\n"
                                "A report helps us fix it."), Tr(advice[step]));
    notice(title, text);
    if (step) button(step == EOH_SAFER_SMAA ? Tr("Use SMAA") : Tr("Use Low-end PC"), EOH_ACT_SAFER);
    button(Tr("Make a report"), EOH_ACT_REPORT);
    button(Tr("Close"), EOH_ACT_CLOSE);
}
static void safer_settings(void) {
    const char *const smaa[] = {"antialiasing", "smaa"};
    if (safer_step() == EOH_SAFER_SMAA ? eoh_settings_write(settings, smaa, 1, "dlss") : preset_save(0)) return;
    notice(Tr("The settings couldn't be saved"), Tr("This folder may be read-only. Move the whole folder somewhere else, for example C:\\Games, "
                                             "and start it from there."));
    button(Tr("Close"), EOH_ACT_CLOSE);
}
/* After the game closed with an error: what happened, and what to try. */
static void stopped(DWORD code) {
    wchar_t log[PATH], reason[1024], stamp[40];
    char text[1600], line[600];
    swprintf(log, PATH, L"%ls\\last-run.txt", user);
    run_stamp(log, stamp);
    WritePrivateProfileStringW(L"launcher", L"crash_seen", stamp, ini);
    if (eoh_log_lost(log)) { stopped_card(Tr("The game stopped")); return; }
    log_line(log, "STOP", reason, 1024);
    utf8(reason, line, 400);
    if (line[0]) snprintf(text, sizeof text, Tr("The game ran into a problem and had to close.\n\nIts last words: STOP%s\n\nA report helps us fix it."), line);
    else snprintf(text, sizeof text, Tr("The game ran into a problem and had to close (code 0x%lx).\n\nA report helps us fix it."), (unsigned long)code);
    notice(Tr("The game stopped"), text);
    button(Tr("Make a report"), EOH_ACT_REPORT);
    button(Tr("Close"), EOH_ACT_CLOSE);
}
/* A crash of the graphics card that the player was not told about: this launcher was closed by then, or an older one
 * ran the game. Not when the settings were changed since. */
static void crashed_last_time(void) {
    wchar_t log[PATH], stamp[40], seen[40];
    WIN32_FILE_ATTRIBUTE_DATA ran, set;
    swprintf(log, PATH, L"%ls\\last-run.txt", user);
    run_stamp(log, stamp);
    GetPrivateProfileStringW(L"launcher", L"crash_seen", L"", seen, 40, ini);
    if (!stamp[0] || !wcscmp(stamp, seen) || !eoh_log_lost(log)) return;
    WritePrivateProfileStringW(L"launcher", L"crash_seen", stamp, ini);
    if (GetFileAttributesExW(log, GetFileExInfoStandard, &ran) && GetFileAttributesExW(settings, GetFileExInfoStandard, &set) &&
        CompareFileTime(&set.ftLastWriteTime, &ran.ftLastWriteTime) > 0) return;
    stopped_card(Tr("The game stopped last time"));
}

/* ---- How long and when the player played (launcher.ini) ---- */
static void save_number(const wchar_t *key, long long n) {
    wchar_t text[24];
    swprintf(text, 24, L"%lld", n);
    WritePrivateProfileStringW(L"launcher", key, text, ini);
}
static void played(ULONGLONG since) {
    const ULONGLONG seconds = (GetTickCount64() - since) / 1000;
    save_number(L"last_played", (long long)time(NULL));
    save_number(L"played_seconds", (long long)(GetPrivateProfileIntW(L"launcher", L"played_seconds", 0, ini) + seconds));
}
static long long day_number(time_t t) {
    struct tm local = *localtime(&t);
    return _mkgmtime(&local) / 86400; /* the local date, counted in days */
}
static const char *const months[] = {Tn("January"), Tn("February"), Tn("March"), Tn("April"), Tn("May"), Tn("June"), Tn("July"), Tn("August"), Tn("September"),
                                     Tn("October"), Tn("November"), Tn("December")};
static void played_text(void) {
    time_t last = (time_t)GetPrivateProfileIntW(L"launcher", L"last_played", 0, ini);
    const unsigned minutes = GetPrivateProfileIntW(L"launcher", L"played_seconds", 0, ini) / 60;
    if (!last) { /* played with an older version, which did not write this down */
        wchar_t log[PATH];
        WIN32_FILE_ATTRIBUTE_DATA d;
        swprintf(log, PATH, L"%ls\\last-run.txt", user);
        if (GetFileAttributesExW(log, GetFileExInfoStandard, &d))
            last = (time_t)((((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime) - 116444736000000000ull) / 10000000);
    }
    if (!last) {
        snprintf(view.played, sizeof view.played, Tr("Not yet"));
        snprintf(view.played_time, sizeof view.played_time, Tr("Story is a good start"));
        return;
    }
    const time_t now = time(NULL);
    const long long days = day_number(now) - day_number(last);
    const struct tm date = *localtime(&last);
    if (days <= 0) snprintf(view.played, sizeof view.played, Tr("Today"));
    else if (days == 1) snprintf(view.played, sizeof view.played, Tr("Yesterday"));
    else if (days < 7) snprintf(view.played, sizeof view.played, Tr("%d days ago"), (int)days);
    else snprintf(view.played, sizeof view.played, Tr("%d %s"), date.tm_mday, Tr(months[date.tm_mon]));
    if (!minutes) snprintf(view.played_time, sizeof view.played_time, Tr("Welcome back!"));
    else if (minutes < 60) snprintf(view.played_time, sizeof view.played_time, minutes == 1 ? Tr("1 minute in all") : Tr("%u minutes in all"), minutes);
    else snprintf(view.played_time, sizeof view.played_time, minutes < 120 ? Tr("1 hour in all") : Tr("%u hours in all"), minutes / 60);
}

/* ---- Backups of the saves (eoh_saves.h) ---- */
static EohSaveCopy backups[EOH_SAVES_MAX];
/* "Today, 8:35 AM" or "19 December, 20:35", as this Windows writes its times. */
static void save_time(const SYSTEMTIME *when, char *out, size_t size) {
    struct tm date = {.tm_year = when->wYear - 1900, .tm_mon = when->wMonth - 1, .tm_mday = when->wDay, .tm_hour = 12, .tm_isdst = -1};
    const time_t now = time(NULL);
    const long long days = day_number(now) - day_number(mktime(&date));
    const int this_year = localtime(&now)->tm_year + 1900;
    DWORD hours24 = 1;
    char day[40], clock[16];
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_ITIME | LOCALE_RETURN_NUMBER, (LPWSTR)&hours24, sizeof hours24 / sizeof(WCHAR));
    if (days == 0) snprintf(day, sizeof day, Tr("Today"));
    else if (days == 1) snprintf(day, sizeof day, Tr("Yesterday"));
    else if (when->wYear == this_year) snprintf(day, sizeof day, Tr("%d %s"), when->wDay, Tr(months[(when->wMonth - 1) % 12]));
    else snprintf(day, sizeof day, Tr("%d %s %d"), when->wDay, Tr(months[(when->wMonth - 1) % 12]), when->wYear);
    if (hours24) snprintf(clock, sizeof clock, "%d:%02d", when->wHour % 24, when->wMinute % 60);
    else snprintf(clock, sizeof clock, "%d:%02d %s", (when->wHour + 11) % 12 + 1, when->wMinute % 60, when->wHour < 12 ? "AM" : "PM");
    snprintf(out, size, "%s, %s", day, clock);
}
/* "Today" in the middle of a sentence. */
static void inside(char *when) {
    if (*when >= 'A' && *when <= 'Z') *when += 'a' - 'A';
}
static void saves_text(void) {
    const int count = eoh_saves_list(user, backups, EOH_SAVES_MAX);
    char last[sizeof view.saves[0]];
    view.save_count = count, view.save_now = view.save_pick = -1;
    for (int i = 0; i < count; ++i) {
        save_time(&backups[i].when, view.saves[i], sizeof view.saves[i]);
        if (backups[i].now) view.save_now = i;
        else if (view.save_pick < 0) view.save_pick = i;
    }
    view.saves_dot = EOH_DOT_NONE;
    if (GetPrivateProfileIntW(L"launcher", L"backup_failed", 0, ini)) {
        view.saves_dot = EOH_DOT_WARN;
        snprintf(view.saves_line, sizeof view.saves_line, Tr("The last backup didn't work. Is the disk full?"));
    } else if (!count) snprintf(view.saves_line, sizeof view.saves_line, Tr("Backed up each time you play"));
    else {
        snprintf(last, sizeof last, "%s", view.saves[0]);
        inside(last);
        if (count == 1) snprintf(view.saves_line, sizeof view.saves_line, Tr("1 backup, from %s"), last);
        else snprintf(view.saves_line, sizeof view.saves_line, Tr("%d backups, the newest from %s"), count, last);
    }
}
/* A running program cannot be opened for writing. */
static int game_runs(void) {
    const HANDLE f = CreateFileW(probe, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    const DWORD error = GetLastError();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    return f == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION;
}
static void ask_save(void) {
    saves_text();
    if (view.save_pick < 0) {
        notice(Tr("Your saves"), Tr("Your save is backed up each time you start the game. Older ones show up here, and you can go back to one of them.\n\n"
                             "Played in shadPS4 before? You can go on from that save."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        button(Tr("From shadPS4"), EOH_ACT_BRING);
        return;
    }
    notice(Tr("Your saves"), Tr("Something wrong with your save? Pick the one you want back. The save you have now is kept as a backup too."));
    view.notice_saves = 1;
    button(Tr("Restore"), EOH_ACT_RESTORE);
    button(Tr("From shadPS4"), EOH_ACT_BRING);
    button(Tr("Cancel"), EOH_ACT_CLOSE);
}
static void restore_save(void) {
    const int pick = view.save_pick;
    char when[sizeof view.saves[0]], text[600];
    if (pick < 0 || pick >= view.save_count) return;
    if (game_runs()) {
        notice(Tr("Close the game first"), Tr("The game is still running, and it would save over the one you're putting back."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        return;
    }
    snprintf(when, sizeof when, "%s", view.saves[pick]);
    inside(when);
    const int ok = eoh_saves_restore(user, backups[pick].name);
    saves_text();
    if (ok) snprintf(text, sizeof text, Tr("The game now uses the save from **%s**.\n\nChanged your mind? The save you had until now is in the list too."), when);
    notice(ok ? Tr("Your save is back") : Tr("That didn't work"), ok ? text : Tr("The save couldn't be put back, so nothing was changed. Make sure no other program is using "
                                                                     "the user folder and the disk isn't full, then try again."));
    button(Tr("Close"), EOH_ACT_CLOSE);
}

/* ---- A save from shadPS4 (eoh_saves.h) ---- */
static wchar_t bring_from[PATH];
static SYSTEMTIME bring_when;
/* Where shadPS4 keeps saves on this PC: now by user below home, before that in savedata. The newest counts. */
static int find_shadps4(void) {
    static const wchar_t *const places[] = {L"shadPS4\\home", L"shadPS4\\savedata", L"shadPS4\\user\\savedata"};
    static wchar_t folder[PATH], found[PATH];
    wchar_t *roaming = NULL;
    FILETIME best = {0}, written;
    SYSTEMTIME when;
    bring_from[0] = 0;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_RoamingAppData, 0, NULL, &roaming))) return 0;
    for (int i = 0; i < 3; ++i) {
        if (swprintf(folder, PATH, L"%ls\\%ls", roaming, places[i]) < 0 || !exists(folder) || !eoh_saves_find(folder, found, PATH, &when) ||
            !SystemTimeToFileTime(&when, &written) || (bring_from[0] && CompareFileTime(&written, &best) <= 0)) continue;
        wcscpy(bring_from, found);
        bring_when = when, best = written;
    }
    CoTaskMemFree(roaming);
    return bring_from[0] != 0;
}
static int has_save(void) {
    wchar_t path[PATH];
    swprintf(path, PATH, L"%ls\\savedata\\1\\CUSA04909\\JOJOEOH.S", user);
    return exists(path);
}
static void ask_bring(int searched) {
    char when[sizeof view.saves[0]], text[600];
    if (!bring_from[0]) {
        notice(Tr("Use a shadPS4 save"), searched ? Tr("There's no Eyes of Heaven save in that folder. shadPS4 keeps its saves in a folder called **home** or **savedata**.")
                                              : Tr("There's no Eyes of Heaven save where shadPS4 usually keeps them. If your shadPS4 is somewhere else, choose its folder."));
        button(Tr("Choose folder"), EOH_ACT_BRING_PICK);
        button(Tr("Cancel"), EOH_ACT_CLOSE);
        return;
    }
    save_time(&bring_when, when, sizeof when);
    inside(when);
    snprintf(text, sizeof text, has_save() ? Tr("We found one from **%s**. The save you have now becomes a backup, so you can go back to it.")
                                           : Tr("We found one from **%s**. It gets copied, so shadPS4 keeps its own."), when);
    notice(Tr("Use a shadPS4 save"), text);
    button(Tr("Use it"), EOH_ACT_BRING_USE);
    button(Tr("Another folder"), EOH_ACT_BRING_PICK);
    button(Tr("Cancel"), EOH_ACT_CLOSE);
}
/* 1 when the game uses it now, else a message says why not. */
static int bring_save(void) {
    if (game_runs()) {
        notice(Tr("Close the game first"), Tr("The game is still running, and it would save over the one you're putting back."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        return 0;
    }
    const int ok = eoh_saves_bring(user, bring_from);
    saves_text();
    if (ok) return 1;
    notice(Tr("That didn't work"), Tr("The save couldn't be copied, so nothing was changed. Make sure no other program is using "
                               "the user folder and the disk isn't full, then try again."));
    button(Tr("Close"), EOH_ACT_CLOSE);
    return 0;
}

/* ---- Trophies: how many, and the next one with its picture from the player's own game ---- */
static unsigned long long big_endian(const unsigned char *p, int bytes) {
    unsigned long long n = 0;
    for (int i = 0; i < bytes; ++i) n = n << 8 | p[i];
    return n;
}
/* TROPnnn.PNG out of the game's trophy00.trp: a header of 0x60 bytes, then per file its name (32 bytes), offset and
 * size (8 each, big endian). NULL when it is not there. */
static void *trophy_picture(int id, unsigned *bytes) {
    wchar_t path[PATH];
    unsigned char head[0x60], entry[0x100];
    char want[16];
    void *png = NULL;
    swprintf(path, PATH, L"%ls\\sce_sys\\trophy\\trophy00.trp", game);
    snprintf(want, sizeof want, "TROP%03d.PNG", id);
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    if (fread(head, 1, sizeof head, f) == sizeof head && !memcmp(head, "\xdc\xa2\x4d\x00", 4)) {
        const unsigned files = (unsigned)big_endian(head + 0x10, 4), size = (unsigned)big_endian(head + 0x14, 4);
        for (unsigned i = 0; size >= 0x30 && size <= sizeof entry && i < files && i < 1000; ++i) {
            if (fread(entry, 1, size, f) != size) break;
            if (strncmp((const char *)entry, want, 32)) continue;
            const unsigned long long at = big_endian(entry + 0x20, 8), length = big_endian(entry + 0x28, 8);
            if (at > 64u << 20 || !length || length > 4u << 20 || fseek(f, (long)at, SEEK_SET)) break;
            png = malloc((size_t)length);
            if (png && fread(png, 1, (size_t)length, f) != length) { free(png); png = NULL; }
            *bytes = (unsigned)length;
            break;
        }
    }
    fclose(f);
    return png;
}
static void trophies_text(void) {
    static int pictured = -1;
    unsigned flags[4] = {0};
    wchar_t path[PATH];
    swprintf(path, PATH, L"%ls\\trophies.dat", user);
    FILE *f = _wfopen(path, L"rb");
    if (f) {
        if (fread(flags, sizeof flags, 1, f) != 1) memset(flags, 0, sizeof flags);
        fclose(f);
    }
    int next = 0; /* 0, the platinum, comes by itself at the end */
    view.trophies = 0, view.trophy_total = EOH_TROPHIES;
    for (int id = 0; id < EOH_TROPHIES; ++id) {
        if (flags[id / 32] >> id % 32 & 1) ++view.trophies;
        else if (!next) next = id;
    }
    if (view.trophies == EOH_TROPHIES) snprintf(view.trophy_next, sizeof view.trophy_next, Tr("Every single one. Well done!"));
    else snprintf(view.trophy_next, sizeof view.trophy_next, Tr("Next: %s"), Tr(eoh_trophy_texts[next][1]));
    if (pictured == next && view.trophy_picture) return;
    /* The old picture stays in memory: the window may still be reading it. */
    view.trophy_picture = trophy_picture(next, &view.trophy_bytes);
    pictured = next;
}

/* From the buttons: preparing takes a moment, so it runs beside the window. */
enum { GAME_NONE, GAME_STARTING, GAME_FAILED, GAME_OPENING, GAME_RUNNING };
static volatile LONG game_state;
static int game_online;
static char game_why[1400];
static HANDLE game_process;
static ULONGLONG game_since;
static DWORD WINAPI launch_thread(void *unused) {
    (void)unused;
    InterlockedExchange(&game_state, launch(game_online, game_why, sizeof game_why, &game_process) ? GAME_OPENING : GAME_FAILED);
    return 0;
}
static void start_game(int online) {
    if (!online) {
        /* The old "Play online.bat" opens this launcher with online play already switched on. */
        SetEnvironmentVariableA("SPARTAN_ONLINE", NULL);
        SetEnvironmentVariableA("SPARTAN_NET_ROLLBACK", NULL);
        SetEnvironmentVariableA("SPARTAN_NET_PRINTS", NULL);
    }
    game_online = online;
    game_state = GAME_STARTING;
    game_since = GetTickCount64();
    notice(online ? Tr("Starting online play") : Tr("Starting the game"), Tr("One moment, the game opens in its own window."));
    view.busy = 1;
    start_thread(launch_thread, NULL);
}
static BOOL CALLBACK find_window(HWND window, LPARAM found) {
    DWORD owner = 0;
    RECT r;
    GetWindowThreadProcessId(window, &owner);
    if (owner != GetProcessId(game_process) || !IsWindowVisible(window) || !GetClientRect(window, &r) || r.right < 320) return TRUE;
    *(int *)found = 1;
    return FALSE;
}
static int exit_code;
static void follow_game(void) {
    if (game_state == GAME_FAILED) {
        game_state = GAME_NONE;
        notice(Tr("The game couldn't start"), game_why);
        button(Tr("Close"), EOH_ACT_CLOSE);
        return;
    }
    if (game_state != GAME_OPENING && game_state != GAME_RUNNING) return;
    if (WaitForSingleObject(game_process, 0) == WAIT_OBJECT_0) {
        DWORD code = 0;
        GetExitCodeProcess(game_process, &code);
        CloseHandle(game_process);
        played(game_since);
        game_state = GAME_NONE;
        exit_code = (int)code;
        view.notice = view.busy = view.hidden = 0;
        if (code) stopped(code);
        else view.quit = 1;
        return;
    }
    if (game_state == GAME_OPENING) {
        /* The window stays until the game's own is there. Afterwards it only waits, hidden: that keeps Steam and
         * other front ends aware that the game runs. */
        int there = 0;
        AllowSetForegroundWindow(GetProcessId(game_process));
        EnumWindows(find_window, (LPARAM)&there);
        if (there || GetTickCount64() - game_since > 90000) {
            game_state = GAME_RUNNING;
            view.notice = view.busy = 0;
            view.hidden = 1;
        }
    }
}

/* ---- Setup: the game files ---- */
static const char *const item_names[EOH_ITEM_COUNT] = {"eboot.bin", "data", "sce_sys", "sce_module"};
static struct {
    wchar_t picked[PATH], verdict[2048];
    EohFound found;
    int status; /* check_folder's, or -2 when the check was not reached */
    volatile LONG done;
} job;
static int changed_copy; /* the program file differs from the known one, and the player chose to use it */
static int repaired;     /* the copy has the DLC-loader patch that prepare_game undoes */
static void fix(int dot, const char *title, const char *text) {
    view.fix_dot = dot;
    snprintf(view.fix_title, sizeof view.fix_title, "%s", title);
    snprintf(view.fix, sizeof view.fix, "%s", text);
}
static void files_reset(void) {
    view.fix_title[0] = view.folder[0] = 0;
    view.can_next = view.can_anyway = 0;
    for (int i = 0; i < EOH_ITEM_COUNT; ++i) view.item[i] = EOH_DOT_NONE;
}
static DWORD WINAPI check_thread(void *unused) {
    (void)unused;
    char narrow[PATH];
    job.status = -2;
    if (eoh_find_game(job.picked, &job.found) && job.found.have == EOH_ITEMS_ALL && narrow_path(job.found.folder, narrow, PATH))
        job.status = check_folder(job.found.folder, job.verdict, 2048);
    InterlockedExchange(&job.done, 1);
    return 0;
}
static void check_files(const wchar_t *picked) {
    if (view.checking || !picked[0]) return;
    wcsncpy(job.picked, picked, PATH - 1);
    job.done = 0;
    files_reset();
    utf8(picked, view.folder, sizeof view.folder);
    view.checking = 1;
    start_thread(check_thread, NULL);
}
static void show_missing(unsigned have) {
    char names[96] = "";
    int missing = 0;
    for (int i = 0; i < EOH_ITEM_COUNT; ++i) {
        const int there = have >> i & 1;
        view.item[i] = there ? EOH_DOT_OK : EOH_DOT_BAD;
        if (there) continue;
        snprintf(names + strlen(names), sizeof names - strlen(names), "%s%s", missing++ ? ", " : "", item_names[i]);
    }
    char title[128];
    if (missing == 1) snprintf(title, sizeof title, have & 1 ? Tr("One folder is missing: %s.") : Tr("One file is missing: %s."), names);
    else snprintf(title, sizeof title, Tr("Some parts are missing: %s."), names);
    fix(EOH_DOT_BAD, title, missing == 1
        ? Tr("It comes from the same game copy. Extract your game again with all its folders, then press Check again.")
        : Tr("They come from the same game copy. Extract your game again with all its folders, then press Check again."));
}
static void files_checked(void) {
    view.checking = 0;
    files_reset();
    if (!job.found.have) {
        utf8(job.picked, view.folder, sizeof view.folder);
        if (job.found.package)
            fix(EOH_DOT_BAD, Tr("That's a .pkg, which is still packed."),
                Tr("This port can't open .pkg files. It needs the game as an extracted folder, with the four parts below in it."));
        else
            fix(EOH_DOT_BAD, Tr("We didn't find the game in there."),
                Tr("Look for a folder with **eboot.bin** in it, and choose that one or a folder above it."));
        return;
    }
    utf8(job.found.folder, view.folder, sizeof view.folder);
    if (job.found.have != EOH_ITEMS_ALL) { show_missing(job.found.have); return; }
    for (int i = 0; i < EOH_ITEM_COUNT; ++i) view.item[i] = EOH_DOT_OK;
    char verdict[600];
    utf8(job.verdict, verdict, sizeof verdict);
    repaired = job.status == 0 && strstr(verdict, "DLC-loader");
    if (job.status == 0) {
        view.can_next = 1;
        if (repaired)
            fix(EOH_DOT_OK, Tr("Game found, and one thing repaired."),
                Tr("Your copy has a homebrew DLC-loader patch that crashes the game. The port undoes it each time you play. Your files stay as they are."));
        else
            fix(EOH_DOT_OK, Tr("That's everything."), Tr("Your game is complete and the right version."));
    } else if (job.status == 2) {
        view.item[EOH_ITEM_EBOOT] = EOH_DOT_WARN;
        view.can_anyway = 1;
        fix(EOH_DOT_WARN, Tr("This copy isn't quite the original."),
            Tr("Its eboot.bin differs from the one this port was tested with; the tool that extracted it may have changed it. It may crash. A clean copy is safest."));
    } else if (job.status == -2) {
        fix(EOH_DOT_BAD, Tr("This folder's name won't work."),
            Tr("The game can't read some letters in the path. Move it to a folder with plain letters, for example C:\\Games\\EyesOfHeaven, and choose it again."));
    } else if (job.status < 0) {
        fix(EOH_DOT_BAD, Tr("The check couldn't run."), Tr("Part of this download is missing. Extract the whole zip again, keeping its folders."));
    } else {
        view.item[strstr(verdict, "param.sfo") ? EOH_ITEM_SYS : EOH_ITEM_EBOOT] = EOH_DOT_BAD;
        char text[sizeof view.fix];
        eoh_text_filled(verdict, text, sizeof text);
        fix(EOH_DOT_BAD, Tr("This copy won't work."), text);
    }
}

/* ---- Updates: one background request at start (eoh_update.c), unless update_check=0 in launcher.ini. A newer
 * release shows at the top, and is installed when the player says so (eoh_install.c). ---- */
enum { UPDATE_WAITING, UPDATE_FAILED, UPDATE_CURRENT, UPDATE_NEWER };
static volatile LONG update_state;
static EohRelease latest;
static DWORD WINAPI update_thread(void *unused) {
    (void)unused;
    const int known = eoh_latest_release(RELEASES_REPO, &latest);
    InterlockedExchange(&update_state, !known ? UPDATE_FAILED : eoh_version_newer(latest.tag, EOH_VERSION) ? UPDATE_NEWER : UPDATE_CURRENT);
    return 0;
}
enum { INSTALL_NONE, INSTALL_DOWNLOADS, INSTALL_UNPACKS, INSTALL_ENDED };
static volatile LONG install_state;
static int install_shown, install_result;
static EohProgress install_progress;
static HANDLE install_thread_handle;
/* Held from the download to the end of the swap, so that a second launcher leaves update\ alone. Only the window's own
 * thread takes it and lets it go. */
static HANDLE update_lock = INVALID_HANDLE_VALUE;
static void unlock_update(void) {
    if (update_lock != INVALID_HANDLE_VALUE) CloseHandle(update_lock);
    update_lock = INVALID_HANDLE_VALUE;
}
static DWORD WINAPI install_thread(void *unused) {
    (void)unused;
    install_result = eoh_install_download(root, RELEASES_REPO, &latest, &install_progress);
    if (install_result == EOH_INSTALL_OK) {
        InterlockedExchange(&install_state, INSTALL_UNPACKS);
        install_result = eoh_install_unpack(root);
    }
    InterlockedExchange(&install_state, INSTALL_ENDED);
    return 0;
}
/* In a package the game program is in bin, and only a package can be replaced by another one. */
static int can_install(void) { return latest.zip[0] && file_in(root, L"bin\\Eyes of Heaven Game.exe"); }
static unsigned megabytes(unsigned bytes) { return (unsigned)((bytes + 999999ull) / 1000000); }
static void ask_update(void) {
    char title[96], text[400];
    if (update_state != UPDATE_NEWER || !can_install()) { open_url(RELEASES_W L"/releases"); return; }
    snprintf(title, sizeof title, Tr("%s is out"), view.update);
    if (*title >= 'a' && *title <= 'z') *title -= 'a' - 'A';
    snprintf(text, sizeof text, Tr("It's a download of %u MB, and the launcher opens again by itself when it's done.\n\n"
                                "Your saves, settings and mods stay as they are."), megabytes(latest.size));
    notice(title, text);
    button(Tr("Update now"), EOH_ACT_UPDATE_NOW);
    button(Tr("What's new"), EOH_ACT_WEB_RELEASES);
    button(Tr("Later"), EOH_ACT_CLOSE);
}
/* The launcher that is in the program's folder now opens, and this one closes. */
static int open_new_launcher(void) {
    wchar_t path[PATH], command[PATH + 2];
    STARTUPINFOW startup = {.cb = sizeof startup};
    PROCESS_INFORMATION process;
    swprintf(path, PATH, L"%ls\\Eyes of Heaven.exe", root);
    swprintf(command, PATH + 2, L"\"%ls\"", path);
    if (!CreateProcessW(path, command, NULL, NULL, FALSE, 0, NULL, root, &startup, &process)) return 0;
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    view.quit = 1;
    return 1;
}
/* Another launcher window has put the new version in: this program's own file is in update\old by now. */
static int updated_elsewhere(void) {
    wchar_t now[PATH];
    DWORD length = PATH;
    return QueryFullProcessImageNameW(GetCurrentProcess(), 0, now, &length) && wcsstr(now, L"\\update\\old\\");
}
static void start_update(void) {
    if (install_thread_handle) {
        /* The one that was cancelled ends at its next piece of data. */
        WaitForSingleObject(install_thread_handle, 3000);
        if (WaitForSingleObject(install_thread_handle, 0) != WAIT_OBJECT_0) {
            notice(Tr("One moment"), Tr("The download before is still stopping. Try again in a few seconds."));
            button(Tr("Try again"), EOH_ACT_UPDATE_NOW);
            button(Tr("Cancel"), EOH_ACT_CLOSE);
            return;
        }
        CloseHandle(install_thread_handle);
        install_thread_handle = NULL;
    }
    install_state = INSTALL_NONE;
    if (update_lock == INVALID_HANDLE_VALUE && !eoh_install_lock(root, &update_lock)) {
        notice(Tr("Already updating"), Tr("Another launcher window is working on an update. Let it finish, or close it and press Try again."));
        button(Tr("Try again"), EOH_ACT_UPDATE_NOW);
        button(Tr("Close"), EOH_ACT_CLOSE);
        return;
    }
    if (updated_elsewhere()) {
        unlock_update();
        if (open_new_launcher()) return;
    }
    memset((void *)&install_progress, 0, sizeof install_progress);
    install_state = INSTALL_DOWNLOADS, install_shown = INSTALL_NONE;
    install_thread_handle = CreateThread(NULL, 0, install_thread, NULL, 0, NULL);
    if (!install_thread_handle) install_result = EOH_INSTALL_DISK, install_state = INSTALL_ENDED;
}
static void update_failed(int result) {
    char text[600];
    unlock_update();
    if (result == EOH_INSTALL_NETWORK)
        notice(Tr("The download stopped"), Tr("Check your internet connection, then try again. Nothing was changed."));
    else if (result == EOH_INSTALL_IN_USE) {
        notice(Tr("Something is still open"), Tr("A file of this version is in use, so it couldn't be replaced. Close the game and any other window that uses this "
                                          "folder, then try again. Nothing was changed."));
    } else if (result == EOH_INSTALL_DISK) {
        snprintf(text, sizeof text, Tr("The update couldn't be saved. It needs %u MB of free space, and a folder that isn't read-only. Nothing was changed."),
                 megabytes(latest.size) * 4);
        notice(Tr("There's no room for the update"), text);
    } else
        notice(Tr("The update arrived damaged"), Tr("What was downloaded isn't the file we released, so it was thrown away. Nothing was changed.\n\n"
                                             "Try again. If it keeps happening, get it from the release page."));
    button(Tr("Try again"), EOH_ACT_UPDATE_NOW);
    button(Tr("Release page"), EOH_ACT_WEB_RELEASES);
    button(Tr("Close"), EOH_ACT_CLOSE);
}
/* The last step: the new version takes the place of this one, and its launcher opens. */
static void swap_update(void) {
    if (game_runs()) {
        notice(Tr("Close the game first"), Tr("The update is ready, but the game is still running. Close it, then press Try again."));
        button(Tr("Try again"), EOH_ACT_UPDATE_SWAP);
        button(Tr("Cancel"), EOH_ACT_CLOSE);
        return;
    }
    const int result = eoh_install_swap(root);
    if (result != EOH_INSTALL_OK) { update_failed(result); return; }
    unlock_update(); /* the new launcher ends the update, and needs it */
    if (!open_new_launcher()) {
        eoh_install_lock(root, &update_lock);
        eoh_install_undo(root);
        update_failed(EOH_INSTALL_WRONG);
    }
}
static void follow_update(void) {
    const LONG state = install_state;
    if (state == INSTALL_NONE) return;
    if (install_progress.stop) { /* cancelled: over when its thread is */
        if (state == INSTALL_ENDED) install_state = INSTALL_NONE, unlock_update();
        return;
    }
    if (state == INSTALL_DOWNLOADS) {
        if (install_shown != state) {
            notice(Tr("Getting the update"), Tr("You can leave this window open and do something else."));
            view.notice_bar = 1;
            button(Tr("Cancel"), EOH_ACT_CLOSE);
        }
        view.progress = install_progress.total ? (int)(install_progress.done * 1000ll / install_progress.total) : 0;
    } else if (state == INSTALL_UNPACKS && install_shown != state) {
        notice(Tr("Installing the update"), Tr("One moment, the launcher opens again by itself."));
        view.busy = 1;
    } else if (state == INSTALL_ENDED) {
        install_state = INSTALL_NONE;
        if (install_result == EOH_INSTALL_OK) swap_update();
        else update_failed(install_result);
    }
    install_shown = (int)state;
}
static int recomp_launcher(void) {
    wchar_t value[8];
    return GetEnvironmentVariableW(L"RECOMPLAUNCHER", value, 8) == 1 && value[0] == L'1';
}
/* v0.1.0-beta.5 -> beta 5; v1.0.0 -> 1.0.0. */
static void version_name(const char *tag, char *out, size_t size) {
    const char *beta = strstr(tag, "-beta.");
    if (beta) snprintf(out, size, Tr("beta %s"), beta + 6);
    else if (tag[0] == 'v' && tag[1] >= '0' && tag[1] <= '9') snprintf(out, size, Tr("version %s"), tag + 1);
    else snprintf(out, size, Tr("test build"));
}
static int is_test_build(void) { return EOH_VERSION[0] != 'v'; }

/* ---- Add to Steam (eoh_steam.c) ---- */
static void add_to_steam(void) {
    wchar_t steam[PATH], exe[PATH], sce_sys[PATH], what[1024];
    char text[1200];
    if (!eoh_steam_folder(steam, PATH)) {
        notice(Tr("Steam wasn't found"), Tr("Steam isn't installed on this PC, or has never been started."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        return;
    }
    if (eoh_steam_running()) {
        notice(Tr("Close Steam first"), Tr("Steam rewrites its list of games when it closes, so it has to be closed while we add this one.\n\n"
                                    "In Steam, click **Steam** (top left), then **Exit**. Then press Try again."));
        button(Tr("Try again"), EOH_ACT_STEAM);
        button(Tr("Cancel"), EOH_ACT_CLOSE);
        return;
    }
    if (!GetModuleFileNameW(NULL, exe, PATH)) return;
    swprintf(sce_sys, PATH, L"%ls\\sce_sys", game);
    HRSRC found = FindResourceW(NULL, MAKEINTRESOURCEW(110), RT_RCDATA); /* launcher_art/steam_band.png */
    const HGLOBAL band = found ? LoadResource(NULL, found) : NULL;
    const int r = eoh_steam_add(steam, exe, root, sce_sys, band ? LockResource(band) : NULL, found ? SizeofResource(NULL, found) : 0, what, 1024);
    utf8(what, text, sizeof text);
    notice(r <= EOH_STEAM_ALREADY ? Tr("It's in your Steam library") : Tr("Steam's list wasn't changed"), Tr(text));
    button(Tr("Close"), EOH_ACT_CLOSE);
}

/* ---- Home ---- */
static int count_files(const wchar_t *folder, const wchar_t *what) {
    wchar_t pattern[PATH];
    WIN32_FIND_DATAW found;
    int count = 0;
    swprintf(pattern, PATH, L"%ls\\%ls", folder, what);
    const HANDLE h = FindFirstFileW(pattern, &found);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do ++count;
    while (FindNextFileW(h, &found));
    FindClose(h);
    return count;
}
static void home_refresh(void) {
    char why[1024];
    const int there = eoh_game_items(game) == EOH_ITEMS_ALL;
    snprintf(view.files, sizeof view.files, "%s", !there ? Tr("Not found") : changed_copy ? Tr("Ready (changed copy)") : Tr("Ready (Europe, 1.00)"));
    view.files_dot = !there ? EOH_DOT_BAD : changed_copy ? EOH_DOT_WARN : EOH_DOT_OK;
    if (card_problem(why, sizeof why)) {
        view.picture_dot = EOH_DOT_BAD;
        snprintf(view.picture, sizeof view.picture, Tr("Driver too old or missing"));
    } else {
        view.picture_dot = EOH_DOT_NONE;
        picture_text(view.picture, sizeof view.picture);
    }
    const int mods = count_files(root, L"mods\\*.cpk"), shots = count_files(user, L"screenshots\\*.png");
    if (mods) snprintf(view.mods, sizeof view.mods, Tr("Opens the mods folder (%d inside)"), mods);
    else snprintf(view.mods, sizeof view.mods, Tr("Opens the mods folder"));
    if (shots) snprintf(view.shots, sizeof view.shots, shots == 1 ? Tr("1 picture") : Tr("%d pictures"), shots);
    else snprintf(view.shots, sizeof view.shots, Tr("None yet. Press F12 in the game."));
    snprintf(view.news, sizeof view.news, Tr("Photo Mode, in the game's own menu."));
    played_text();
    trophies_text();
    saves_text();
}
static void go_home(void) {
    home_refresh();
    view.first = 0;
    view.screen = EOH_SCREEN_HOME;
}
static void go_settings(void) {
    home_refresh();
    view.screen = EOH_SCREEN_SETTINGS;
}
/* The graphics card, and the choice that is marked: the saved one, or the best for this PC. */
static void picture_choice(void) {
    snprintf(view.card, sizeof view.card, Tr("not found"));
    if (gpu()) utf8(gpu()->name, view.card, sizeof view.card);
    view.suggested = preset_suggested();
    view.preset = exists(settings) ? preset_current() : view.suggested;
}
static int preset_before; /* Back on the Picture screen */
static void go_picture(void) {
    if (!view.first) picture_choice();
    preset_before = view.preset;
    view.screen = EOH_SCREEN_PICTURE;
}
/* The first setup's second screen, with the picture settings Play will save. */
static void go_found(void) {
    view.files_dot = changed_copy ? EOH_DOT_WARN : EOH_DOT_OK;
    snprintf(view.found, sizeof view.found, "%s", changed_copy ? Tr("Not quite the original. It may crash.")
             : repaired ? Tr("European copy, version 1.00. Its DLC patch gets undone.") : Tr("European copy,\nversion 1.00."));
    if (view.preset < 0) picture_text(view.picture, sizeof view.picture);
    else {
        const Preset p = preset(view.preset);
        picture_words(p.fps60, p.size, p.aa, view.picture, sizeof view.picture);
    }
    view.screen = EOH_SCREEN_FOUND;
}
static int save_picture(void) {
    if (view.preset < 0 || view.preset == preset_current() || preset_save(view.preset)) {
        WritePrivateProfileStringW(L"launcher", L"aa_chosen", L"1", ini);
        return 1;
    }
    notice(Tr("The settings couldn't be saved"), Tr("This folder may be read-only. Move the whole folder somewhere else, for example C:\\Games, "
                                             "and start it from there."));
    button(Tr("Close"), EOH_ACT_CLOSE);
    return 0;
}
static void use_folder(int changed) {
    wcscpy(game, job.found.folder);
    changed_copy = changed;
    WritePrivateProfileStringW(L"launcher", L"game", game, ini);
    WritePrivateProfileStringW(L"launcher", L"changed_copy", changed ? L"1" : L"0", ini);
    if (view.first) picture_choice(), go_found();
    else go_settings();
}
static void go_files(void) {
    files_reset();
    view.screen = EOH_SCREEN_FILES;
    check_files(game);
}
static void name_notice(const char *problem) {
    wchar_t account[PATH];
    swprintf(account, PATH, L"%ls\\online.ini", user);
    notice(Tr("Your online name"), view.name[0] && exists(account)
           ? Tr("A new name is a new online account. Your friends have to add you again, and you can't go back to the old name.")
           : Tr("Choose the name other players will see."));
    view.notice_input = 1;
    snprintf(view.edit_problem, sizeof view.edit_problem, "%s", problem);
    button(Tr("Save"), EOH_ACT_NAME_SAVE);
    button(Tr("Cancel"), EOH_ACT_CLOSE);
}
static int play_after_name;
static void play_online(int anyway) {
    char why[1024];
    if (card_problem(why, sizeof why)) { notice(Tr("Your graphics driver"), why); button(Tr("Close"), EOH_ACT_CLOSE); return; }
    if (!server[0]) {
        notice(Tr("The online server isn't set"), Tr("The file **server.txt** next to this program is missing or empty. It comes with the download: "
                                              "extract the zip again, over this folder. Your saves and settings stay."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        return;
    }
    if (!eoh_name_ok(view.name)) {
        play_after_name = 1;
        snprintf(view.edit, sizeof view.edit, "%s", view.name);
        name_notice("");
        return;
    }
    if (server_state == SERVER_DOWN && !anyway) {
        notice(Tr("The online server isn't answering"), Tr("Check your internet connection. If that's fine, the server may be down for a while.\n\n"
                                                    "You can still play everything offline."));
        button(Tr("Start anyway"), EOH_ACT_ONLINE_ANYWAY);
        button(Tr("Cancel"), EOH_ACT_CLOSE);
        ask_server();
        return;
    }
    start_game(1);
}
static void tick(void) {
    static const char *const server_text[] = {Tn("No server address (server.txt)"), Tn("Checking the server\xe2\x80\xa6"), Tn("Server online"), Tn("Server not answering")};
    static const int server_dot[] = {EOH_DOT_WARN, EOH_DOT_WAIT, EOH_DOT_OK, EOH_DOT_BAD};
    const LONG s = server_state;
    snprintf(view.server, sizeof view.server, "%s", Tr(server_text[s]));
    view.server_dot = server_dot[s];
    view.up_to_date = update_state == UPDATE_CURRENT && !view.test_build;
    if (update_state == UPDATE_NEWER) version_name(latest.tag, view.update, sizeof view.update);
    if (view.checking && job.done) {
        files_checked();
        if (view.first && view.can_next) use_folder(0); /* the right game: nothing to ask */
    }
    follow_game();
    follow_update();
}

static void act(EohView *v, int action, int number, const char *text) {
    static wchar_t path[PATH];
    (void)v;
    switch (action) {
    case EOH_ACT_TICK: tick(); break;
    case EOH_ACT_QUIT: view.quit = 1; break;
    case EOH_ACT_PLAY: {
        char why[1024];
        if (view.screen == EOH_SCREEN_FOUND) {
            if (!save_picture()) break;
            go_home(); /* set up: from now on Home opens */
            if (!has_save() && !recomp_launcher() && find_shadps4()) {
                char when[sizeof view.saves[0]], text[400];
                save_time(&bring_when, when, sizeof when);
                inside(when);
                snprintf(text, sizeof text, Tr("There's one from **%s**. Do you want to go on from there? It gets copied, so shadPS4 keeps its own."), when);
                notice(Tr("You have a save in shadPS4"), text);
                button(Tr("Use it and play"), EOH_ACT_BRING_PLAY);
                button(Tr("Start fresh"), EOH_ACT_PLAY);
                break;
            }
        }
        if (view.files_dot == EOH_DOT_BAD) go_files();
        else if (card_problem(why, sizeof why)) { notice(Tr("Your graphics driver"), why); button(Tr("Close"), EOH_ACT_CLOSE); }
        else start_game(0);
        break;
    }
    case EOH_ACT_ONLINE:
        if (view.files_dot == EOH_DOT_BAD) go_files();
        else play_online(0);
        break;
    case EOH_ACT_ONLINE_ANYWAY: play_online(1); break;
    case EOH_ACT_SETTINGS: go_settings(); break;
    case EOH_ACT_FILES_HELP:
        notice(Tr("Which folder is it?"),
               Tr("Your own copy of the **European** PS4 game, version **1.00**, as an extracted folder. It's usually called CUSA04909, "
               "and these four are in it:\n\n**eboot.bin** is the game itself.\n**data** has the characters, stages and sound.\n"
               "**sce_sys** has the game's information.\n**sce_module** has two small files the game needs.\n\n"
               "Not sure? Choose the folder above it. A .pkg file is still packed and won't work."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        button(Tr("Read me"), EOH_ACT_README);
        break;
    case EOH_ACT_CHANGE_FILES: go_files(); break;
    case EOH_ACT_CHANGE_PICTURE: go_picture(); break;
    case EOH_ACT_CARD_HELP: {
        char why[1024];
        card_problem(why, sizeof why);
        notice(Tr("Your graphics driver"), why);
        button(Tr("Close"), EOH_ACT_CLOSE);
        break;
    }
    case EOH_ACT_MODS:
        swprintf(path, PATH, L"%ls\\mods", root);
        CreateDirectoryW(path, NULL);
        open_url(path);
        break;
    case EOH_ACT_SHOTS:
        swprintf(path, PATH, L"%ls\\screenshots", user);
        CreateDirectoryW(path, NULL);
        open_url(path);
        break;
    case EOH_ACT_SAVES: ask_save(); break;
    case EOH_ACT_SAVE_PICK: view.save_pick = number; break;
    case EOH_ACT_RESTORE: restore_save(); break;
    case EOH_ACT_BRING:
        find_shadps4();
        ask_bring(0);
        break;
    case EOH_ACT_BRING_PICK:
        if (!choose_folder(Tr("Choose the folder of shadPS4 or of its saves"), path)) break;
        if (!eoh_saves_find(path, bring_from, PATH, &bring_when)) bring_from[0] = 0;
        ask_bring(1);
        break;
    case EOH_ACT_BRING_USE:
        number = has_save();
        if (!bring_save()) break;
        notice(Tr("Your save is here"), number ? Tr("The game goes on from it the next time you play.\n\nChanged your mind? The save you had until now is in the list of backups.")
                                           : Tr("The game goes on from it the next time you play."));
        button(Tr("Close"), EOH_ACT_CLOSE);
        break;
    case EOH_ACT_BRING_PLAY:
        if (bring_save()) act(v, EOH_ACT_PLAY, 0, "");
        break;
    case EOH_ACT_CHANGE_NAME:
        play_after_name = 0;
        snprintf(view.edit, sizeof view.edit, "%s", view.name);
        name_notice("");
        break;
    case EOH_ACT_NAME_SAVE:
        if (!eoh_name_ok(view.edit)) name_notice(Tr("Use 3 to 16 letters or numbers (- and _ are fine too)."));
        else if (!save_name(view.edit)) name_notice(Tr("It couldn't be saved. Is this folder read-only?"));
        else if (play_after_name) { play_after_name = 0; play_online(0); }
        break;
    case EOH_ACT_CLOSE:
        play_after_name = 0;
        if (install_state == INSTALL_DOWNLOADS) InterlockedExchange(&install_progress.stop, 1);
        else if (install_state == INSTALL_NONE) unlock_update(); /* it waited for the game to close */
        break;
    case EOH_ACT_SERVER: ask_server(); break;
    case EOH_ACT_STEAM: add_to_steam(); break;
    case EOH_ACT_REPORT: report(); break;
    case EOH_ACT_HELP: {
        char help[1600];
        snprintf(help, sizeof help,
               Tr("**In the game**, press F1 (R3 + L2 on a controller) for the port's own menu.\n"
               "**Your saves and settings** are in the %s folder next to this program. Keep it when you update.\n\n"
               "A free fan project, not made or endorsed by the game's owners. JoJo's Bizarre Adventure: Eyes of Heaven, its characters "
               "and its logo belong to them: \xc2\xa9 Hirohiko Araki / SHUEISHA, \xc2\xa9 LUCKY LAND COMMUNICATIONS / SHUEISHA, "
               "JoJo's Animation Project, \xc2\xa9 BANDAI NAMCO Entertainment Inc. Game by CyberConnect2.\n"
               "Uses NVIDIA DLSS and AMD FidelityFX FSR."), view.data_folder);
        notice(Tr("Help and credits"), help);
        button(Tr("Close"), EOH_ACT_CLOSE);
        button(Tr("Read me"), EOH_ACT_README);
        button(Tr("Known problems"), EOH_ACT_WEB_ISSUES);
        break;
    }
    case EOH_ACT_SAFER:
        safer_settings();
        home_refresh();
        break;
    case EOH_ACT_README:
        swprintf(path, PATH, L"%ls\\README.txt", root);
        open_url(path);
        break;
    case EOH_ACT_WEB_ISSUES: open_url(RELEASES_W L"/issues"); break;
    case EOH_ACT_UPDATE: ask_update(); break;
    case EOH_ACT_UPDATE_NOW: start_update(); break;
    case EOH_ACT_UPDATE_SWAP: swap_update(); break;
    case EOH_ACT_WEB_RELEASES: open_url(RELEASES_W L"/releases"); break;
    case EOH_ACT_PICK:
        if (!view.checking && choose_folder(Tr("Choose your Eyes of Heaven game folder, or a folder it is in"), path)) check_files(path);
        break;
    case EOH_ACT_DROPPED:
        if (view.screen == EOH_SCREEN_FILES && MultiByteToWideChar(CP_UTF8, 0, text, -1, path, PATH)) check_files(path);
        break;
    case EOH_ACT_RECHECK:
        /* What was picked, not what was found in it: the missing part may be there now, or another copy. */
        if (job.picked[0]) { wcscpy(path, job.picked); check_files(path); }
        break;
    case EOH_ACT_ANYWAY:
    case EOH_ACT_NEXT:
        if (view.checking || job.found.have != EOH_ITEMS_ALL) break;
        use_folder(action == EOH_ACT_ANYWAY);
        break;
    case EOH_ACT_PRESET: view.preset = number; break;
    case EOH_ACT_FINISH:
        if (view.first) go_found(); /* Play saves it */
        else if (save_picture()) go_settings();
        break;
    case EOH_ACT_BACK:
        if (view.checking) break;
        if (view.screen == EOH_SCREEN_FOUND) {
            files_reset();
            view.screen = EOH_SCREEN_FILES;
        } else if (view.screen == EOH_SCREEN_PICTURE && view.first) {
            view.preset = preset_before;
            go_found();
        } else if (view.screen == EOH_SCREEN_SETTINGS) go_home();
        else go_settings();
        break;
    }
}

/* The command line without the launcher's own switches: what is left goes to the game. */
static void game_arguments(const wchar_t *arguments, wchar_t *out, size_t size, wchar_t *copy, int *play_now, int *online, int *choose) {
    int window = 0;
    out[0] = copy[0] = 0;
    *play_now = *online = *choose = 0;
    if (!arguments) return;
    int count = 0;
    wchar_t **list = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; list && i < count; ++i) {
        if (!wcscmp(list[i], L"--play")) { *play_now = 1; continue; }
        if (!wcscmp(list[i], L"--play-online")) { *play_now = *online = 1; continue; }
        if (!wcscmp(list[i], L"--choose-game")) { *choose = 1; continue; }
        if (!wcscmp(list[i], L"--window")) { window = 1; continue; }
        if (!wcscmp(list[i], L"--game")) {
            if (++i < count) swprintf(copy, PATH, L"%ls", list[i]);
            continue;
        }
        const size_t used = wcslen(out);
        swprintf(out + used, size - used, L"%ls\"%ls\"", used ? L" " : L"", list[i]);
    }
    LocalFree(list);
    if (window) *play_now = 0;
}

/* The menu's language when the player chose one in the game, else the game's, else Windows'. */
static void choose_language(void) {
    char code[16] = "";
    if (!eoh_setting(settings, "ui_language", code, sizeof code) || !code[0]) setting("eoh_game_language", "", code, sizeof code);
    eoh_texts_use(eoh_texts_find(code));
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR arguments, int show) {
    (void)previous, (void)show;
    module = instance;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    DWORD length = GetModuleFileNameW(NULL, root, PATH);
    if (!length || length >= PATH) return 1;
    *wcsrchr(root, L'\\') = 0;
    SetCurrentDirectoryW(root);
    eoh_install_tidy(root); /* first: after an update that was cut off, parts may be in update */
    swprintf(probe, PATH, L"%ls\\bin\\Eyes of Heaven Game.exe", root);
    if (exists(probe)) {
        /* Up to beta 5 the game program had another name: an update extracted over the old folder leaves it behind. */
        wchar_t old[PATH];
        swprintf(old, PATH, L"%ls\\bin\\spartanport-probe.exe", root);
        DeleteFileW(old);
    } else {
        swprintf(probe, PATH, L"%ls\\spartanport-probe.exe", root);
    }
    if (!exists(probe)) {
        message(MB_ICONERROR, L"Part of the port is missing: bin\\Eyes of Heaven Game.exe.\n\nExtract the whole download again, "
                              L"keeping its folders, and start it from there (not from inside the zip). If the file keeps "
                              L"disappearing, your antivirus may be removing it.");
        return 1;
    }
    static wchar_t given[PATH], copy[PATH];
    const DWORD n = GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", given, PATH);
    if (n >= PATH) given[0] = 0;
    eoh_user_folder(root, given, user, PATH);
    snprintf(view.data_folder, sizeof view.data_folder, "%ls", wcsrchr(user, L'\\') ? wcsrchr(user, L'\\') + 1 : L"user");
    swprintf(ini, PATH, L"%ls\\launcher.ini", user);
    swprintf(settings, PATH, L"%ls\\spartanport.ini", user);
    swprintf(name_file, PATH, L"%ls\\online-name.txt", user);
    choose_language();
    CreateDirectoryW(user, NULL);
    gpu_count = eoh_gpus(gpus, EOH_GPU_MAX, &gpu_chosen);
    read_server();
    char name[64];
    if (eoh_first_line(name_file, name, sizeof name) && eoh_name_ok(name)) snprintf(view.name, sizeof view.name, "%s", name);

    int play_now = 0, online = 0, choose = 0;
    game_arguments(arguments, extra, PATH, copy, &play_now, &online, &choose);
    choose = choose || (GetKeyState(VK_SHIFT) & 0x8000);
    /* An older "Apply and restart" of an online game says --play and passes the online settings on. */
    char flag[8];
    if (play_now && !online && GetEnvironmentVariableA("SPARTAN_ONLINE", flag, sizeof flag) == 1 && flag[0] == '1') online = view.name[0] && server[0];
    GetPrivateProfileStringW(L"launcher", L"game", L"", game, PATH, ini);
    changed_copy = GetPrivateProfileIntW(L"launcher", L"changed_copy", 0, ini);
    if (copy[0]) {
        /* The copy picked in RecompLauncher, or named by a shortcut. */
        static EohFound found;
        if (eoh_find_game(copy, &found) && found.have == EOH_ITEMS_ALL) wcscpy(copy, found.folder);
        if (_wcsicmp(copy, game)) {
            wcscpy(game, copy);
            changed_copy = 0;
            WritePrivateProfileStringW(L"launcher", L"game", game, ini);
            WritePrivateProfileStringW(L"launcher", L"changed_copy", L"0", ini);
        }
    }
    const int ready = !choose && eoh_game_items(game) == EOH_ITEMS_ALL;
    int set_up = GetPrivateProfileIntW(L"launcher", L"aa_chosen", 0, ini);
    char card[1024] = "";
    if (play_now && ready && !set_up && !card_problem(card, sizeof card) && preset_first())
        set_up = WritePrivateProfileStringW(L"launcher", L"aa_chosen", L"1", ini) != 0;

    if (play_now && ready && set_up && (!online || (view.name[0] && server[0]))) {
        /* Straight to the game; the window opens only when something went wrong. */
        HANDLE process = NULL;
        DWORD code = 0;
        const ULONGLONG since = GetTickCount64();
        if (launch(online, game_why, sizeof game_why, &process)) {
            WaitForSingleObject(process, INFINITE);
            GetExitCodeProcess(process, &code);
            CloseHandle(process);
            played(since);
            if (!code) { CoUninitialize(); return 0; }
            exit_code = (int)code;
            stopped(code);
        } else {
            exit_code = 1;
            notice(Tr("The game couldn't start"), game_why);
            button(Tr("Close"), EOH_ACT_CLOSE);
        }
    }
    version_name(EOH_VERSION, view.version, sizeof view.version);
    view.test_build = is_test_build();
    /* RecompLauncher installs the updates itself, and asks that nothing else looks for them. */
    if (!recomp_launcher() && GetPrivateProfileIntW(L"launcher", L"update_check", 1, ini)) start_thread(update_thread, NULL);
    ask_server();
    view.first = !set_up;
    if (!ready || !set_up) go_files();
    else {
        go_home();
        if (!view.notice) crashed_last_time();
    }
    if (!eoh_ui_run(module, &view, act)) {
        message(MB_ICONERROR, L"The launcher's window could not be opened. Restarting the PC or updating the graphics driver may help.");
        exit_code = 1;
    }
    CoUninitialize();
    return exit_code;
}
