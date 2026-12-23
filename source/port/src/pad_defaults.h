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

#endif
