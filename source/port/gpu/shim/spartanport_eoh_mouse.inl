// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: Controls > Mouse buttons, the player's own list for a mouse with more than the usual buttons
// (spartanport_mouse_buttons.h). Included by spartanport_eoh_menu.inl, inside its namespace.

// What a mouse button can do: every action but the sticks' directions.
bool MouseCan(const BindRow& bind) { return std::strncmp(bind.button, "move_", 5) && std::strncmp(bind.button, "look_", 5); }

// "Dual Heat Attack (L1 + R1)" without its buttons, which are too long for a row; the two EX skills need theirs.
std::string ActionName(const BindRow& bind) {
    std::string name = Tr(bind.label);
    if (!std::strncmp(bind.button, "ex_", 3)) return name;
    for (const char* open : {" (", ", ", "\xEF\xBC\x88", "\xEF\xBC\x8C"}) // "Lock on, second key"; also the wide ones of Chinese
        if (const size_t at = name.find(open); at != std::string::npos && at) name.resize(at);
    return name;
}
// A side button that sends a key goes by that key: "Key 5".
std::string MouseSourceName(const std::string& source) {
    if (source.empty()) return Tr("No button yet");
    for (const char* mouse : kMouseNames)
        if (source == mouse) return source;
    return std::string(Tr("Key")) + " " + (source == "Equals" ? "=" : source == "Comma" ? "," : source);
}

void MouseButtonsPage(Items& items) {
    auto& s = SpartanSettings::Get();
    if (s.key_layout == KEY_LAYOUT_MOUSE)
        items.push_back(Slide("Mouse camera speed", s.mouse_camera_speed, 20, 300, 10,
                              "How far the camera turns when you move the mouse."));
    items.push_back(Toggle("Keep mouse in window", s.mouse_lock, "Keeps the mouse inside the game's window while you play."));
    const auto from = items.size();
    const SpartanSettings::ButtonMaps maps = SpartanSettings::GetButtonMaps();
    const MouseButtons::Slots slots = MouseButtons::Parse(SpartanSettings::MouseButtonsText());
    const BindTable keys = ReadBindings(maps.keys, true);
    static const std::vector<const BindRow*> actions = [] {
        std::vector<const BindRow*> list{nullptr}; // nothing
        for (const BindRow& bind : kBindRows)
            if (MouseCan(bind)) list.push_back(&bind);
        return list;
    }();
    for (int i = 0; i < int(slots.size()); ++i) {
        const MouseButtons::Slot& slot = slots[size_t(i)];
        int at = 0;
        for (int a = 1; a < int(actions.size()); ++a)
            if (slot.action == actions[size_t(a)]->button) at = a;
        Item item{.name = std::to_string(i + 1) + ".  " + MouseSourceName(slot.source),
                  .help = "Press confirm, then the button on your mouse. Left and right choose what it does. "
                          "If nothing happens, give that button a key in your mouse's own program first."};
        item.value = at ? ActionName(*actions[size_t(at)]) : std::string(Tr("Nothing"));
        item.action = "Set button";
        if (BindWaiting() && bind_wait.button == kMouseSlot && bind_wait.slot == i) {
            item.waiting = true;
            item.value = Tr("Press a button");
        }
        if (at && !slot.source.empty()) { // it was some other action's key
            for (const auto& [button, source] : keys) {
                if (!source.empty() || DefaultSource(button, true) != slot.source) continue;
                if (std::ranges::any_of(slots, [&](const auto& s) { return s.action == button && !s.source.empty(); })) continue;
                for (const BindRow& bind : kBindRows)
                    if (button == bind.button) item.note = std::string(Tr("Without a key now:")) + " " + ActionName(bind);
            }
        }
        item.change = [i, at](int d) {
            const int count = int(actions.size()), next = (at + d + count) % count;
            SetMouseSlot(i, {}, next ? actions[size_t(next)]->button : "");
        };
        item.press = [i] {
            bind_wait.button = kMouseSlot;
            bind_wait.slot = i;
            bind_wait.pad = false;
            bind_wait.until = ImGui::GetTime() + kBindWaitSeconds;
        };
        item.reset = [i] {
            const MouseButtons::Slot usual = MouseButtons::Parse(SpartanSettings::MouseButtonsDefault())[size_t(i)];
            SetMouseSlot(i, usual.source, usual.action, true);
        };
        items.push_back(std::move(item));
    }
    Item all{.name = Tr("Reset mouse buttons"), .help = "Puts this list back as it was."};
    all.press = [] { StoreMouseSlots(MouseButtons::Parse(SpartanSettings::MouseButtonsDefault())); };
    items.push_back(std::move(all));
    Group(items, from, "Mouse buttons");
}
