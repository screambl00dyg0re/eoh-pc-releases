# The code of Heaven's Requiem, the Eyes of Heaven PC port

This folder is the complete source code of **v0.1.0-beta.6**, the version you can download on the [Releases](https://github.com/screambl00dyg0re/eoh-pc-releases/releases) page. It is replaced with every release. Only our own planning notes are left out.

**You don't need any of this to play.** Players only need the Windows zip from the Releases page.

No game files are in here. You need your own copy of the game.

## Where things are

| Folder | What it is |
|---|---|
| `port/src` | The part that starts the game and stands in for the PS4's system |
| `port/gpu` | Graphics (based on shadPS4), the in-game menu and online play |
| `port/packaging/windows` | The launcher, the setup and everything that makes the Windows zip |
| `port/tests` | Automatic tests |
| `port/tools` | Helper scripts |

## Building it

`.github/workflows/release.yml` in this folder is the exact recipe the released zip is built with, step by step: MSYS2 (CLANG64), the package versions, `port/build.sh --test`, then `port/packaging/windows/package_eoh.sh`. The libraries it fetches as git submodules are already in here as normal files.

## Credits and license

Who made what is in [port/ORIGIN.md](port/ORIGIN.md), [port/UPSTREAM-README.md](port/UPSTREAM-README.md) and on the [main page](https://github.com/screambl00dyg0re/eoh-pc-releases#readme). GPL v2 or later: see [LICENSE](LICENSE).
