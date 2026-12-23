// The menu's mod switch (spartanport_eoh_mods.h) on made-up files: it renames, and never replaces another file.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <fstream>
#include "spartanport_eoh_mods.h"

namespace fs = std::filesystem;

static void Put(const fs::path& p, const char* text) {
    std::ofstream(p, std::ios::binary) << text;
}
static std::string Get(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::string s;
    std::getline(f, s);
    return s;
}

int main(int argc, char** argv) {
    assert(argc == 2); // an empty folder
    const fs::path dir = argv[1];
    const std::string folder = argv[1];
    using SpartanSettings::SwitchMod;

    const std::u8string accents = u8"caf\u00e9 \u65e5\u672c.cpk"; // file names reach the menu as UTF-8
    const std::string name(accents.begin(), accents.end());
    Put(dir / accents, "one");
    assert(SwitchMod(folder, name, false));
    assert(!fs::exists(dir / accents) && Get(dir / (accents + u8".off")) == "one");
    assert(SwitchMod(folder, name, true));
    assert(Get(dir / accents) == "one" && !fs::exists(dir / (accents + u8".off")));

    // A new version beside the old one that is off: neither may replace the other.
    Put(dir / "a.cpk", "new");
    Put(dir / "a.cpk.off", "old");
    assert(!SwitchMod(folder, "a.cpk", false) && !SwitchMod(folder, "a.cpk", true));
    assert(Get(dir / "a.cpk") == "new" && Get(dir / "a.cpk.off") == "old");

    assert(!SwitchMod(folder, "gone.cpk", false)); // taken out of the folder meanwhile
    { // held by a program that does not allow renaming
        std::ifstream held(dir / accents, std::ios::binary);
        assert(!SwitchMod(folder, name, false) && Get(dir / accents) == "one");
    }
    std::puts("PASS: the menu's mod switch never loses a file and says when it cannot switch");
}
