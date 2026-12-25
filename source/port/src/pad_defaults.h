/* The default host source of each PS4 button, by the names SPARTAN_PAD_MAP / SPARTAN_KEY_MAP use:
 * the settings menu's Controls > Button mapping shows them and writes only what differs from them.
 * Must match pad_map and key_map in src/runtime_pad.c (tests/test_pad_map.c checks it). A null
 * name: that map has no default for the button (the sticks are axes on a controller). */
#ifndef PAD_DEFAULTS_H
#define PAD_DEFAULTS_H

static const struct { const char *button, *key, *pad; } pad_defaults[] = {
    {"cross", "Space", "a"}, {"circle", "Left Shift", "b"}, {"square", "E", "x"}, {"triangle", "Q", "y"},
    {"l1", "1", "leftshoulder"}, {"r1", "3", "rightshoulder"},
    {"l2", "R", "lefttrigger"}, {"r2", "F", "righttrigger"},
    {"l3", "Z", "leftstick"}, {"r3", "C", "rightstick"}, {"options", "Return", "start"},
    {"touchpad_left", "Tab", 0}, {"touchpad_right", "Backspace", "back"},
    {"up", "I", "dpup"}, {"down", "K", "dpdown"}, {"left", "J", "dpleft"}, {"right", "L", "dpright"},
    {"move_up", "W", 0}, {"move_down", "S", 0}, {"move_left", "A", 0}, {"move_right", "D", 0},
    {"look_up", "Up", 0}, {"look_down", "Down", 0}, {"look_left", "Left", 0}, {"look_right", "Right", 0},
};

/* Ready-made keyboard layouts for Eyes of Heaven (Controls > Keys, spartanport.ini key_layout), as SPARTAN_KEY_MAP
 * text applied over the defaults above; the player's own key_map goes on top. Classic is the defaults themselves, a
 * copy of the controller: players from before the layouts keep it. The names that are no PS4 button (skill_1 ...)
 * are the actions of src/runtime_pad.c: one key for what takes two buttons on a controller. */
enum { KEY_LAYOUT_CLASSIC, KEY_LAYOUT_MOUSE, KEY_LAYOUT_KEYBOARD, KEY_LAYOUT_COUNT };
static const char *const key_layout_names[KEY_LAYOUT_COUNT] = {"classic", "mouse", "keyboard"};
/* The left hand is the same in both. No two keys that are pressed together belong to one finger (L1 = Q goes with all
 * the skill buttons), and nothing is on Ctrl or Alt (Alt+Shift, Alt+Space and Ctrl+Shift are Windows' own). */
#define KEY_LAYOUT_SHARED \
    "cross=Space,l1=Q,l2=Left Shift,r1=R,r2=E,l3=Z,options=Escape,touchpad_left=None,touchpad_right=B," \
    "dual_heat=T,flash_burst=X,stage_object=G,menu_yes=Return,menu_back=Backspace,"
static const char *const key_layouts[KEY_LAYOUT_COUNT] = {
    "",
    KEY_LAYOUT_SHARED
    "square=Mouse Left,triangle=Mouse Right,circle=F,r3=Mouse Middle,lock_on=Tab,"
    "skill_1=1,skill_2=2,skill_3=3,skill_4=4,ex_1=C,ex_2=V,"
    "next_target=Wheel Down,prev_target=Wheel Up,up=Up,down=Down,left=Left,right=Right,"
    "look_up=None,look_down=None,look_left=None,look_right=None",
    KEY_LAYOUT_SHARED
    "square=J,triangle=K,circle=L,r3=Tab,skill_1=U,skill_2=I,skill_3=O,skill_4=P,ex_1=N,ex_2=M,"
    "left=1,right=2,up=3,down=4",
};
/* What a layout's list of extra mouse buttons has in it until the player changes it (Controls > Mouse buttons,
 * gpu/shim/spartanport_mouse_buttons.h): Back and Forward, and the side of a mouse with twelve buttons, which sends the
 * number row (Razer Naga; 1 to 4 are the skills already). */
static const char *const mouse_buttons_defaults[KEY_LAYOUT_COUNT] = {
    "",
    ("Mouse Back>ex_1,Mouse Forward>ex_2,5>ex_1,6>ex_2,7>r1,8>flash_burst,9>dual_heat,0>touchpad_right,"
     "->stage_object,Equals>lock_on"),
    "",
};

#endif
