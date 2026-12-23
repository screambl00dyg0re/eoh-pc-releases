// SPDX-License-Identifier: GPL-2.0-or-later
// Switching a mod on or off: X.cpk <-> X.cpk.off in the mods folder. The loader (src/probe.c eoh_mods_install) skips
// .off files at the next start; src/runtime_file.c opens mods so that they can be renamed while the game uses them.
#pragma once
#include <filesystem>
#include <string>
#include <system_error>

namespace SpartanSettings {
/// name: the mod's file name without .off. False when nothing changed: Windows refused, or a file with the new
/// name is already there (an updated mod beside the old one that is off), which a rename would replace.
inline bool SwitchMod(const std::string& dir, const std::string& name, bool on) {
    namespace fs = std::filesystem;
    const auto path = [](const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); };
    const fs::path base = path(dir) / path(name);
    fs::path off = base;
    off += ".off";
    const fs::path& to = on ? base : off;
    std::error_code error;
    if (fs::exists(to, error) || error) {
        return false;
    }
    fs::rename(on ? off : base, to, error);
    return !error;
}
} // namespace SpartanSettings
