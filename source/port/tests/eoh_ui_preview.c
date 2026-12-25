/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Draws every screen of the launcher (packaging/windows/eoh_ui.cpp) with example contents into PNG files in the
 * folder given, without showing a window. Fails when one cannot be drawn or a text does not fit its place.
 *   eoh-ui-preview FOLDER [SCALE [LANGUAGE]]    LANGUAGE: es, fr or it */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/eoh_trophy_texts.h"
#include "eoh_texts.h"
#include "eoh_ui.h"

static EohView v;
static const wchar_t *folder;
static float scale = 1;
static int failures, pictures;
static void draw(const wchar_t *name) {
    wchar_t path[1024];
    swprintf(path, 1024, L"%ls\\%ls.png", folder, name);
    const int misfits = eoh_ui_picture(GetModuleHandleW(NULL), &v, scale, path);
    ++pictures;
    if (misfits) {
        ++failures;
        if (misfits < 0) printf("FAIL: %ls could not be drawn\n", name);
        else printf("FAIL: %ls: %d texts do not fit\n", name, misfits);
    }
}
/* The texts of a screen are given in English; what fills them in too. */
#define SET(field, text) snprintf(v.field, sizeof v.field, "%s", Tr(text))
#define FILL(field, format, ...) snprintf(v.field, sizeof v.field, Tr(format), __VA_ARGS__)
static const char *filled(const char *format, const char *with) {
    static char text[1600];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
    snprintf(text, sizeof text, Tr(format), with);
#pragma clang diagnostic pop
    return text;
}
/* A backup's time. day 0: today, 1: yesterday (below 0: the same inside a sentence), a year, or a day of September. */
static const char *when(int day, const char *at) {
    static char text[64];
    const int recent = day == 0 || day == -1 ? 1 : day == 1 || day == -2 ? 2 : 0;
    const char *const time = eoh_texts_language() ? "22:58" : at;
    if (recent) snprintf(text, sizeof text, "%s, %s", recent == 1 ? Tr("Today") : Tr("Yesterday"), time);
    else {
        char date[48];
        if (day > 31) snprintf(date, sizeof date, Tr("%d %s %d"), 28, Tr("September"), day);
        else snprintf(date, sizeof date, Tr("%d %s"), day, Tr("September"));
        snprintf(text, sizeof text, "%s, %s", date, time);
    }
    if (day < 0) *text += 'a' - 'A';
    return text;
}
static void picture(const char *size, const char *smoothing) { snprintf(v.picture, sizeof v.picture, "%s%s", size, Tr(smoothing)); }
static void home(void) {
    memset(&v, 0, sizeof v);
    FILL(version, "beta %s", "7");
    v.up_to_date = 1;
    SET(files, "Ready (Europe, 1.00)");
    picture("60 FPS, 1440p", " with DLSS");
    FILL(mods, "Opens the mods folder (%d inside)", 12);
    SET(server, "Server online");
    SET(name, "YourName");
    FILL(shots, "%d pictures", 12);
    SET(played, "Yesterday");
    FILL(played_time, "%u hours in all", 14u);
    FILL(trophy_next, "Next: %s", Tr("Complete Chapter 3 of Story Mode."));
    SET(news, "Practice mode");
    v.trophies = 9, v.trophy_total = 46;
    FILL(saves_line, "%d backups, the newest from %s", 4, when(-1, "8:35 AM"));
    v.save_count = 4, v.save_now = 0, v.save_pick = 1;
    SET(saves[0], when(0, "8:35 AM")), SET(saves[1], when(1, "10:14 PM")), SET(saves[2], when(1, "7:02 PM")), SET(saves[3], when(28, "11:48 PM"));
    v.files_dot = v.server_dot = EOH_DOT_OK;
}
static void files(const int *items) {
    memset(&v, 0, sizeof v);
    v.screen = EOH_SCREEN_FILES;
    v.first = 1;
    for (int i = 0; i < 4; ++i) v.item[i] = items ? items[i] : EOH_DOT_NONE;
}
static void found(void) {
    memset(&v, 0, sizeof v);
    v.screen = EOH_SCREEN_FOUND;
    v.first = 1;
    v.files_dot = EOH_DOT_OK, v.suggested = v.preset = 3;
    SET(data_folder, "user");
    SET(found, "European copy,\nversion 1.00.");
    picture("60 FPS, 1440p", " with DLSS");
    SET(card, "NVIDIA GeForce RTX 5070 Ti");
}
static void message(const char *title, const char *text) {
    v.notice = 1;
    SET(notice_title, title);
    SET(notice_text, text);
}
static void button(const char *label) { snprintf(v.buttons[v.button_count++].label, sizeof v.buttons[0].label, "%s", Tr(label)); }

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    folder = argv[1];
    if (argc > 2) scale = (float)_wtof(argv[2]);
    char language[8] = "en";
    if (argc > 3) snprintf(language, sizeof language, "%ls", argv[3]);
    eoh_texts_use(eoh_texts_find(language));
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    home();
    draw(L"1-home");
    v.tab = 1;
    draw(L"1-home-online");
    v.name[0] = 0;
    draw(L"1-home-online-no-name");
    home();
    static const wchar_t *const tabs[] = {L"1-home-dio", L"1-home-dio-online", L"1-home-dio-settings", L"1-home-dio-mods", L"1-home-dio-quit"};
    v.theme = 1;
    for (v.tab = 0; v.tab < 5; ++v.tab) draw(tabs[v.tab]);
    home();
    FILL(update, "beta %s", "8");
    SET(name, "WWWWWWWWWWWWWWWW"); /* the widest name */
    SET(files, "Ready (changed copy)");
    picture("60 FPS, 1440p", ", no smoothing");
    SET(server, "Server not answering");
    SET(shots, "None yet. Press F12 in the game.");
    FILL(played, "%d %s", 28, Tr("September"));
    SET(played_time, "Story is a good start");
    FILL(trophy_next, "Next: %s", Tr("Finish off all opponents with a DHA in a single battle.")); /* the longest */
    v.trophies = 45;
    v.files_dot = EOH_DOT_WARN, v.server_dot = EOH_DOT_BAD;
    draw(L"2-home-update");
    FILL(saves_line, "%d backups, the newest from %s", 10, when(28, "10:58 PM")); /* the longest */
    v.screen = EOH_SCREEN_SETTINGS;
    draw(L"21-settings-update");
    home();
    v.name[0] = 0;
    SET(picture, "Driver too old or missing");
    v.picture_dot = EOH_DOT_BAD;
    v.saves_dot = EOH_DOT_WARN;
    SET(saves_line, "The last backup didn't work. Is the disk full?");
    draw(L"3-home-driver");
    v.screen = EOH_SCREEN_SETTINGS;
    draw(L"22-settings-driver");
    home();
    v.screen = EOH_SCREEN_SETTINGS;
    draw(L"20-settings");

    const int ok = EOH_DOT_OK, bad = EOH_DOT_BAD;
    files(NULL);
    draw(L"4-files-first");
    files((const int[]){ok, ok, ok, bad});
    SET(folder, "D:\\Games\\PlayStation 4\\Eyes of Heaven\\CUSA04909\\CUSA04909\\CUSA04909");
    v.fix_dot = bad;
    FILL(fix_title, "One folder is missing: %s.", "sce_module");
    SET(fix, "It comes from the same game copy. Extract your game again with all its folders, then press Check again.");
    draw(L"5-files-missing");
    v.item[1] = v.item[2] = bad;
    FILL(fix_title, "Some parts are missing: %s.", "data, sce_sys, sce_module");
    SET(fix, "They come from the same game copy. Extract your game again with all its folders, then press Check again.");
    draw(L"6-files-missing-more");
    files((const int[]){ok, ok, ok, ok});
    SET(folder, "C:\\Games\\CUSA04909");
    v.fix_dot = ok, v.can_next = 1, v.first = 0;
    SET(fix_title, "That's everything.");
    SET(fix, "Your game is complete and the right version.");
    draw(L"7-files-ready");
    files((const int[]){EOH_DOT_WARN, ok, ok, ok});
    v.fix_dot = EOH_DOT_WARN, v.can_anyway = 1;
    SET(fix_title, "This copy isn't quite the original.");
    SET(fix, "Its eboot.bin differs from the one this port was tested with; the tool that extracted it may have changed it. It may crash. A clean copy is safest.");
    draw(L"8-files-changed");
    files((const int[]){bad, ok, ok, ok});
    v.fix_dot = bad;
    SET(fix_title, "This copy won't work.");
    /* prepare_game.c's longest answer. */
    eoh_text_filled("This folder holds JoJo's Bizarre Adventure: Eyes of Heaven (CUSA02765). The port supports only the European PS4 release of "
                    "JoJo's Bizarre Adventure: Eyes of Heaven, CUSA04909. Other regions are not supported yet.", v.fix, sizeof v.fix);
    draw(L"9-files-region");
    files(NULL);
    v.fix_dot = bad;
    SET(folder, "D:\\Downloads\\EP0700-CUSA04909_00-JOJOEYESOFHEAVEN.pkg");
    SET(fix_title, "That's a .pkg, which is still packed.");
    SET(fix, "This port can't open .pkg files. It needs the game as an extracted folder, with the four parts below in it.");
    draw(L"10-files-pkg");
    files(NULL);
    v.checking = 1, v.first = 0;
    SET(folder, "D:\\\xe3\x82\xb2\xe3\x83\xbc\xe3\x83\xa0\\CUSA04909");
    draw(L"11-files-checking");

    found();
    draw(L"12-found");
    SET(found, "European copy, version 1.00. Its DLC patch gets undone.");
    picture("30 FPS, 1080p", " with FXAA");
    SET(card, "AMD Radeon(TM) Graphics");
    SET(data_folder, "recompdata"); /* RecompLauncher's */
    v.preset = 1;
    draw(L"13-found-repaired");
    found();
    SET(found, "Not quite the original. It may crash.");
    v.files_dot = EOH_DOT_WARN, v.preset = -1;
    draw(L"14-found-changed");

    found();
    v.screen = EOH_SCREEN_PICTURE;
    draw(L"15-picture");
    v.first = 0, v.preset = -1;
    draw(L"15-picture-own");
    v.suggested = v.preset = 0;
    SET(card, "Intel(R) UHD Graphics 620");
    draw(L"15-picture-low");

    home();
    message("Starting the game", "One moment, the game opens in its own window.");
    draw(L"16-starting");
    home();
    message("The game stopped", filled("Your graphics card stopped responding, so the game had to close.\n\n**What to try:** %s\n\nA report helps us fix it.", Tr("simpler edge smoothing (SMAA). Your other settings stay as they are. The newest graphics driver can help too.")));
    button("Use SMAA"), button("Make a report"), button("Close");
    draw(L"17-stopped");
    home();
    message("The game stopped last time", filled("Your graphics card stopped responding, so the game had to close.\n\n**What to try:** %s\n\nA report helps us fix it.", Tr("the Fast settings, which are the easiest on your card: 30 FPS at 1080p. The newest graphics driver can help too.")));
    button("Use Fast"), button("Make a report"), button("Close");
    draw(L"17-stopped-last-time");
    home();
    message("Your online name", "A new name is a new online account. Your friends have to add you again, and you can't go back to the old name.");
    v.notice_input = 1;
    SET(edit, "J");
    SET(edit_problem, "Use 3 to 16 letters or numbers (- and _ are fine too).");
    button("Save"), button("Cancel");
    draw(L"18-name");
    home();
    v.screen = EOH_SCREEN_SETTINGS;
    message("Your saves", "Something wrong with your save? Pick the one you want back. The save you have now is kept as a backup too.");
    v.notice_saves = 1;
    button("Restore"), button("From shadPS4"), button("Cancel");
    draw(L"23-saves");
    for (int i = 4; i < 10; ++i) SET(saves[i], when(i < 9 ? 28 : 2025, "10:58 PM"));
    v.save_count = 10, v.save_now = 3, v.save_pick = 6;
    draw(L"24-saves-many");
    home();
    v.screen = EOH_SCREEN_SETTINGS;
    message("Your save is back", filled("The game now uses the save from **%s**.\n\nChanged your mind? The save you had until now is in the list too.", when(-2, "10:14 PM")));
    button("Close");
    draw(L"25-saves-restored");
    home();
    v.screen = EOH_SCREEN_SETTINGS;
    message("Your saves", "Your save is backed up each time you start the game. Older ones show up here, and you can go back to one of them.\n\n"
                          "Played in shadPS4 before? You can go on from that save.");
    button("Close"), button("From shadPS4");
    draw(L"26-saves-none");
    message("Use a shadPS4 save", filled("We found one from **%s**. The save you have now becomes a backup, so you can go back to it.", when(28, "10:58 PM")));
    v.button_count = 0, button("Use it"), button("Another folder"), button("Cancel");
    draw(L"27-shadps4-found");
    message("Use a shadPS4 save", "There's no Eyes of Heaven save where shadPS4 usually keeps them. If your shadPS4 is somewhere else, choose its folder.");
    v.button_count = 0, button("Choose folder"), button("Cancel");
    draw(L"28-shadps4-none");
    message("Your save is here", "The game goes on from it the next time you play.\n\nChanged your mind? The save you had until now is in the list of backups.");
    v.button_count = 0, button("Close");
    draw(L"29-shadps4-done");
    home();
    message("You have a save in shadPS4", filled("There's one from **%s**. Do you want to go on from there? It gets copied, so shadPS4 keeps its own.", when(28, "10:58 PM")));
    button("Use it and play"), button("Start fresh");
    draw(L"30-shadps4-first");

    home();
    FILL(update, "beta %s", "8");
    char title[96];
    snprintf(title, sizeof title, Tr("%s is out"), v.update);
    if (*title >= 'a' && *title <= 'z') *title -= 'a' - 'A';
    char size[600];
    snprintf(size, sizeof size, Tr("It's a download of %u MB, and the launcher opens again by itself when it's done.\n\n"
                                   "Your saves, settings and mods stay as they are."), 104u);
    message(title, size);
    button("Update now"), button("What's new"), button("Later");
    draw(L"31-update");
    message("Getting the update", "You can leave this window open and do something else.");
    v.button_count = 0, button("Cancel");
    v.notice_bar = 1, v.progress = 420;
    draw(L"32-update-downloads");
    v.notice_bar = v.button_count = 0;
    message("Installing the update", "One moment, the launcher opens again by itself.");
    draw(L"33-update-installs");
    static const char *const wrong[][2] = {
        {"The download stopped", "Check your internet connection, then try again. Nothing was changed."},
        {"Something is still open", "A file of this version is in use, so it couldn't be replaced. Close the game and any other window that uses this folder, "
                                    "then try again. Nothing was changed."},
        {"The update arrived damaged", "What was downloaded isn't the file we released, so it was thrown away. Nothing was changed.\n\n"
                                       "Try again. If it keeps happening, get it from the release page."}};
    button("Try again"), button("Release page"), button("Close");
    for (int i = 0; i < 3; ++i) {
        message(wrong[i][0], wrong[i][1]);
        draw((const wchar_t *const[]){L"34-update-network", L"35-update-in-use", L"36-update-damaged"}[i]);
    }
    home();
    message("Help and credits", filled("**In the game**, press F1 (R3 + L2 on a controller) for the port's own menu.\n"
            "**Your saves and settings** are in the %s folder next to this program. Keep it when you update.\n\n"
            "A free fan project, not made or endorsed by the game's owners. JoJo's Bizarre Adventure: Eyes of Heaven, its characters "
            "and its logo belong to them: \xc2\xa9 Hirohiko Araki / SHUEISHA, \xc2\xa9 LUCKY LAND COMMUNICATIONS / SHUEISHA, "
            "JoJo's Animation Project, \xc2\xa9 BANDAI NAMCO Entertainment Inc. Game by CyberConnect2.\nUses NVIDIA DLSS and AMD FidelityFX FSR.", "recompdata"));
    button("Close"), button("Read me"), button("Known problems");
    draw(L"19-help");
    files(NULL);
    message("Which folder is it?", "Your own copy of the **European** PS4 game, version **1.00**, as an extracted folder. It's usually called CUSA04909, "
            "and these four are in it:\n\n**eboot.bin** is the game itself.\n**data** has the characters, stages and sound.\n"
            "**sce_sys** has the game's information.\n**sce_module** has two small files the game needs.\n\n"
            "Not sure? Choose the folder above it. A .pkg file is still packed and won't work.");
    button("Close"), button("Read me");
    draw(L"19-help-folder");
    /* Every trophy can be the next one: all of them fit the home screen's card. */
    for (int i = 0; i < EOH_TROPHIES; ++i) {
        home();
        FILL(trophy_next, "Next: %s", Tr(eoh_trophy_texts[i][1]));
        const int before = failures;
        draw(L"37-trophies");
        if (failures != before) printf("  trophy: %s\n", v.trophy_next);
    }
    CoUninitialize();
    if (!failures) printf("PASS: launcher window (%s, %d screens drawn, every text fits)\n", language, pictures);
    return failures != 0;
}
