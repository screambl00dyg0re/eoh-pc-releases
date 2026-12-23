# Where `port/` comes from

`port/` is the God of War III PC port, **SpartanPort** by Felipe Prado
([FelipePrado0/gow3_pc](https://github.com/FelipePrado0/gow3_pc), now also published as
`FelipePrado0/SpartanPort`), copied at commit
[`01a1aa4`](https://github.com/FelipePrado0/gow3_pc/commit/01a1aa4bc49c15cf187a39963dc017e3f0ef7926)
(2026-11-03). It is GPL-2.0, like this repository. Its own README, with the full credits, is kept as
[UPSTREAM-README.md](UPSTREAM-README.md), and its license as [LICENSE](LICENSE).

It is the base for the Eyes of Heaven port: the loader (`src/probe.c`), the runtime that replaces
the PS4 system libraries (`src/runtime_*.c`), the GPU library built on shadPS4's video core
(`gpu/`), the Python scripts that prepare the game image (`run.py`, `scripts/`), tools and tests.

## Left out

The Rust and Python launchers (`launcher-rust/`, `launcher/`), `docs/`, `extras/` (mods),
the translated READMEs, the CI workflows (`.github/`), its AI-agent notes (`CLAUDE.md`),
`shell.nix` and the Linux packaging. From `launcher/` only three files the Windows build embeds
are kept: `Cinzel-Black.ttf`, its license `OFL-Cinzel.txt`, and `spartanport.ico`.

Third-party libraries are git submodules pinned to the same commits as upstream:
FSR-Vulkan, Dear ImGui, magic_enum, miniz and xbyak under `gpu/third_party/`, and LibAtrac9 under
`third_party/`.

## Still God of War III-specific

The in-game hooks (`src/*_hook.h`, used by `src/probe.c`, `src/runtime_pad.c` and `gpu/shim/`), the
patches (`patches/CUSA01623.xml`), and parts of `scripts/` and `tools/`. The hooks find their code
by God of War III byte signatures and stay off when a signature is not found, so they do nothing
for Eyes of Heaven. They are removed or replaced as the Eyes of Heaven work reaches them.

## Changes made here

- `build.sh`: on Windows, re-checks the FSR-Vulkan submodule out with LF line endings once when
  `core.autocrlf` is on, so its patches apply.
- `tests/test_savedata.c`: sets `TZ=UTC0` on Windows. The UCRT's `stat()` converts file times
  through local time, so west of UTC the test's 1970 timestamps came back as -1 and the test
  failed. The checks themselves are unchanged.
- `.gitattributes` (patches and shell scripts stay LF) and `.gitignore` (build output and local
  data, from upstream's rules).

## Eyes of Heaven additions

- `run-eoh.sh` and `play-eoh.bat`: start Eyes of Heaven (prepare, link `libc.prx` and
  `libSceFios2.prx`, content profile, loader). `run.py` is still the God of War III launcher.
- `src/import_names.inc`: 206 NIDs of Eyes of Heaven imports appended by `tools/import_names.py`
  (names from shadPS4's public symbol list). The runtime finds functions by name, so without them
  functions it already has (`sceRtcGetCurrentTick`, ...) were never reached.
- `src/runtime_eventflag.c` (new): kernel event flags, with `tests/test_eventflag.c` (standalone,
  also run on Windows).
- `src/runtime_kernel.c`: `sceKernelSleep`, `sceKernelConvertUtcToLocaltime`,
  `sceKernelConvertLocaltimeToUtc`, `sceKernelGetModuleInfoForUnwind`, `scePthreadGetthreadid`.
- `src/runtime_memory.c`: `sceKernelAvailableDirectMemorySize`, `sceKernelAvailableFlexibleMemorySize`.
- `src/runtime_file.c`: `sceKernelGetdents`, `sceKernelFchmod`.
- `src/runtime_rtc.c`: Windows FILETIME conversion, RFC 3339 and RFC 2822 parsing.
- `src/runtime_content.c`: add-on mount and queries answer "not installed".
- `src/runtime_audio.c`: `sceAudioOutSetMixLevelPadSpk` (controller speaker, accepted).
- `src/runtime_services.c`: the USB keyboard (`sceImeKeyboardOpen`, opens and sends nothing),
  `sceSystemServiceParamGetString` (system name), `sceHttpUriEscape`, NetCtl init and result, and
  offline answers for more of PSN (TUS/TSS, Score, Matching2, WordFilter, WebApi, in-game
  messages, Facebook), voice chat (VoiceQoS), Remote Play, screenshots, live streaming and
  Share Play. Online dialogs (invitation, friend list, error, game custom data, Facebook) and the
  PlayStation Store dialog now end as cancelled, so no purchase is ever reported.
- `build.sh`: runs the event flag test.
- `src/runtime_eventflag.c`: a set releases the waiters it satisfies and applies their clear at that
  moment (as on the PS4); two quick sets no longer merge into one wake-up.
- `src/runtime.c`, `src/probe.c`: `SPARTAN_WATCH` prints chosen guest values every 5 seconds.
- `tools/eoh-drive/`: scripts that drive Eyes of Heaven to a match and analyse recorded sound.
- `src/runtime_file.c`: `SPARTAN_FILE_TRACE=1` summarises how each file is read and from how many
  threads; `=2` also logs every `.cpk` read (time, thread, offset, size, duration).
- `SPARTAN_EVF_WAKE_CHECK=1`: the first event flag behaviour, for comparison.
- `play-eoh-compare.bat`: GPU readbacks off (`SPARTAN_READBACKS=0`), for comparing voice lines.
- Thread reports (`src/runtime_thread.c`, `src/probe.c`): `SPARTAN_HANG_REPORT=<s>` and
  `SPARTAN_THREAD_REPORT_TRIGGER=<file>` print what each guest thread waits on, guest code addresses
  and file names from its stack; `SPARTAN_WATCH_MS` sets the `SPARTAN_WATCH` interval.
- `src/runtime_file.c`: failed reads and short reads before the end of a file are reported
  (`Read problem:`); `SPARTAN_READ_DELAY_US` slows every game file read for timing tests.

## Building (Windows)

Needs MSYS2 with the CLANG64 packages listed in `packaging/windows/README.md` (installed on the
owner's PC at `C:\msys64`). From Git Bash or MSYS2:

```bash
cd port
bash build.sh          # builds out/spartanport-probe.exe and its helpers
bash build.sh --test   # the same, then the test suite
```
