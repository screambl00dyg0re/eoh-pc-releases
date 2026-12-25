/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's window: what it shows (EohView, filled by eoh_launcher.c) and what the player did (an
 * action). Drawn with Dear ImGui on Direct3D 11, which every Windows 10 and 11 has: the launcher must open,
 * and explain, on a PC whose Vulkan driver is missing. All text is UTF-8. */
#ifndef EOH_UI_H
#define EOH_UI_H
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { EOH_SCREEN_HOME, EOH_SCREEN_FILES, EOH_SCREEN_FOUND, EOH_SCREEN_PICTURE, EOH_SCREEN_SETTINGS };
enum { EOH_DOT_NONE, EOH_DOT_WAIT, EOH_DOT_OK, EOH_DOT_WARN, EOH_DOT_BAD };
enum {
    EOH_ACT_TICK, /* before every frame, and a few times a second while hidden */
    EOH_ACT_QUIT, EOH_ACT_PLAY, EOH_ACT_ONLINE, EOH_ACT_SETTINGS, EOH_ACT_FILES_HELP, EOH_ACT_CHANGE_FILES, EOH_ACT_CHANGE_PICTURE, EOH_ACT_CARD_HELP,
    EOH_ACT_MODS, EOH_ACT_CHANGE_NAME, EOH_ACT_SERVER, EOH_ACT_STEAM, EOH_ACT_REPORT, EOH_ACT_HELP, EOH_ACT_UPDATE,
    EOH_ACT_PICK, EOH_ACT_DROPPED /* text: a path */, EOH_ACT_RECHECK, EOH_ACT_ANYWAY, EOH_ACT_NEXT,
    EOH_ACT_PRESET /* number */, EOH_ACT_FINISH, EOH_ACT_BACK,
    EOH_ACT_CLOSE, EOH_ACT_NAME_SAVE, EOH_ACT_ONLINE_ANYWAY, EOH_ACT_WEB_ISSUES, EOH_ACT_README, EOH_ACT_SAFER,
    EOH_ACT_SHOTS, EOH_ACT_SAVES, EOH_ACT_SAVE_PICK /* number */, EOH_ACT_RESTORE,
    EOH_ACT_BRING /* a save from shadPS4 */, EOH_ACT_BRING_PICK, EOH_ACT_BRING_USE, EOH_ACT_BRING_PLAY,
    EOH_ACT_UPDATE_NOW, EOH_ACT_UPDATE_SWAP, EOH_ACT_WEB_RELEASES, EOH_ACT_THEME
};

typedef struct { char label[40]; int action; } EohButton;
typedef struct {
    int screen, first;            /* first: the first-time setup, else a change from Settings */
    int hidden, quit;             /* set by the launcher: the game runs; the window's end */
    char version[64], update[64]; /* update: a newer version's name, or "" */
    int up_to_date, test_build;
    char data_folder[64];         /* the folder of the saves and settings: "user", or RecompLauncher's */
    /* Home and Settings */
    char files[96], picture[96], mods[48], server[64], name[17];
    int files_dot, picture_dot, server_dot;
    char shots[48];               /* the player's screenshots */
    char saves_line[80];          /* the backups of the saves, in a few words */
    int saves_dot;
    char saves[10][40];           /* when each was saved, newest first */
    int save_count, save_now, save_pick; /* save_now: the one the game uses, or -1; save_pick: the marked one */
    char played[40], played_time[48]; /* the last time, and the time in all */
    int trophies, trophy_total;
    char trophy_next[176];        /* what to do for the next one */
    char news[96];                /* what is new in this version, in a word or two */
    int theme;                    /* 0: the eight JoJos, 1: DIO */
    int tab;                      /* the one marked at home, from the left; the window moves it */
    /* Game files */
    int item[4];                  /* EOH_DOT_*: NONE while nothing was checked */
    char folder[1024];            /* the folder being used, or "" */
    char fix_title[128], fix[640];
    int fix_dot;                  /* EOH_DOT_BAD, _WARN or _OK (a green note) */
    int checking, can_next, can_anyway;
    /* Found, and Picture */
    char found[96], card[256];    /* what was found; the graphics card */
    int suggested, preset;        /* preset: 0..3, or -1 for the player's own settings */
    char edit[17];                /* the name being typed */
    /* A message over the screen */
    int notice, notice_input;     /* notice_input: with the name box */
    int notice_saves;             /* with the list of backups */
    int busy;                     /* a message that cannot be closed */
    int notice_bar, progress;     /* with a bar of how far it is, 0 to 1000 */
    char notice_title[96], notice_text[1600], edit_problem[96];
    EohButton buttons[3];         /* the first is the main one */
    int button_count;
} EohView;
typedef void (*EohAction)(EohView *view, int action, int number, const char *text);

/* Runs the window until view->quit. 0 when Windows could not open one. */
int eoh_ui_run(HINSTANCE instance, EohView *view, EohAction act);
/* The window, as the owner of Windows' own dialogs. */
HWND eoh_ui_window(void);
/* For tests/eoh_ui_preview.c: draws the view without showing a window (Direct3D's software renderer) into a PNG
 * file. Returns how many of the launcher's own texts did not fit their place, or touch an edge or each other (it
 * prints which), or -1. */
int eoh_ui_picture(HINSTANCE instance, EohView *view, float scale, const wchar_t *png);
#ifdef __cplusplus
}
#endif
#endif
