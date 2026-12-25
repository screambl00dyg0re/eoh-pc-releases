#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
mkdir -p out
# Windows: MSYS2 CLANG64 (packages in packaging/windows/README.md). The GPU library is static
# there and CMake links spartanport-probe.exe as well; no PGO (GCC-only flags), LTO off by default.
case $(uname -s) in
MINGW*|MSYS*)
    # shellcheck source=msys2-env.sh
    source ./msys2-env.sh
    for tool in clang cmake ninja pkg-config; do
        command -v "$tool" >/dev/null || { echo "Need $tool from MSYS2 CLANG64 (packaging/windows/README.md)." >&2; exit 1; }
    done
    if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ||
          ! -f gpu/third_party/xbyak/xbyak/xbyak.h ]]; then
        git submodule update --init --recursive
    fi
    # git apply needs the LF sources the patches were made from; core.autocrlf=true checks the
    # submodule out with CRLF. Re-check it out once with LF (the patches below are applied again).
    if [[ $(git -C gpu/third_party/fsr-vulkan config core.autocrlf) != false ]]; then
        git -C gpu/third_party/fsr-vulkan config core.autocrlf false
        git -C gpu/third_party/fsr-vulkan rm -rq --cached .
        git -C gpu/third_party/fsr-vulkan reset -q --hard
    fi
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
        fi
    done
    cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSPARTAN_PGO=off \
        -DSPARTAN_LTO="${SPARTAN_LTO:-OFF}" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
        -DEOH_VERSION="${EOH_VERSION:-dev}" >/dev/null
    echo "GPU library and loader: LTO ${SPARTAN_LTO:-OFF}"
    if ! ninja -C out/gpu spartanport-probe spartanport-gpu-capabilities spartanport-play eoh-launcher > out/gpu-build.log 2>&1; then
        grep -v '^\[' out/gpu-build.log | tail -40 >&2
        echo 'Build failed (full log: out/gpu-build.log)' >&2; exit 1
    fi
    cp out/gpu/spartanport-probe.exe out/gpu/spartanport-gpu-capabilities.exe out/gpu/spartanport-play.exe out/
    cp out/gpu/eoh-launcher.exe "out/Eyes of Heaven.exe"
    # DLSS (vk_dlss.h): NVIDIA's Streamline files next to the probe, from the Streamline SDK when present.
    streamline=${STREAMLINE_BIN:-/c/eoh-pc/deps/streamline/bin/x64}
    if [[ -f $streamline/sl.interposer.dll ]]; then
        for f in sl.interposer.dll sl.common.dll sl.dlss.dll nvngx_dlss.dll NvLowLatencyVk.dll; do cp -u "$streamline/$f" out/; done
    fi
    # The shader list goes beside the program, where the first start looks for it.
    if [[ -f shaders/CUSA04909.spm ]]; then mkdir -p out/shaders; cp -u shaders/CUSA04909.spm out/shaders/; fi
    echo "Built $PWD/out/spartanport-probe.exe"
    if [[ ${1:-} == --test ]]; then
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_services.c src/compat_win.c -lbcrypt -o out/services-test.exe
        out/services-test.exe
        # Mods: switched off and on while the game has them open, and no file is ever replaced (made-up files).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc -include src/compat_win.h tests/test_mod_switch.c \
            src/compat_win.c -lbcrypt -lonecore -o out/mod-switch-test.exe
        clang++ -std=c++23 -O1 -g -Wall -Wextra -Werror -Igpu/shim tests/test_eoh_mods.cpp -o out/eoh-mods-test.exe
        for t in mod-switch eoh-mods; do
            mods_work=$(mktemp -d)
            "out/$t-test.exe" "$(cygpath -m "$mods_work")"
            rm -rf -- "$mods_work"
        done
        # Discord status: the client against a fake Discord on a test pipe (never the real one).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_eoh_discord.c src/eoh_discord.c -o out/eoh-discord-test.exe
        out/eoh-discord-test.exe
        # "Opponents" (Cheats): stand still, guard, jump; only the other team's computer fighters.
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_eoh_cpu_still.c -o out/eoh-cpu-still-test.exe
        out/eoh-cpu-still-test.exe
        # "Damage display" (Cheats): which hits make one combo.
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_eoh_damage.c -o out/eoh-damage-test.exe
        out/eoh-damage-test.exe
        # "Button display" (Practice): which presses make a row.
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_eoh_buttons.c -o out/eoh-buttons-test.exe
        out/eoh-buttons-test.exe
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_savedata.c src/compat_win.c -lbcrypt -o out/savedata-test.exe
        out/savedata-test.exe
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_eventflag.c src/runtime_eventflag.c src/runtime_rtc.c src/compat_win.c -lbcrypt -o out/eventflag-test.exe
        out/eventflag-test.exe
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_ajm.c src/runtime_ajm.c src/compat_win.c out/gpu/libatrac9.a -lbcrypt -o out/ajm-test.exe
        out/ajm-test.exe
        # Rollback step R2: save, rewind and replay (src/runtime_r2.c), with a fake fight.
        rm -rf out/r2-test
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_r2.c src/runtime_r0.c src/runtime_r1.c src/runtime_r2.c src/runtime_undo.c -o out/r2-test.exe
        for mode in "" fast guess every "fast doubled" low slow late; do
            r2_out=$(out/r2-test.exe $mode) || { echo "$r2_out"; echo "FAIL: R2 save and rewind $mode"; exit 1; }
            tail -1 <<<"$r2_out"
        done
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_undo.c src/runtime_undo.c -o out/undo-test.exe
        out/undo-test.exe
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_watch_memory.c src/compat_win.c -lbcrypt -Wl,--disable-high-entropy-va -lonecore -o out/watch-memory-test.exe
        watch_out=$(out/watch-memory-test.exe) || { echo "$watch_out"; echo 'FAIL: R2 watched memory'; exit 1; }
        tail -1 <<<"$watch_out"
        # Rollback step R2: putting the game's sleeping threads back (src/runtime_thread.c).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_park.c src/runtime_thread.c -o out/park-test.exe
        park_out=$(out/park-test.exe) || { echo "$park_out"; echo 'FAIL: R2 sleeping threads'; exit 1; }
        tail -1 <<<"$park_out"
        # Online rollback: threads the game starts wait until their fight frame is final (src/runtime_thread.c).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_hold.c src/runtime_thread.c -o out/hold-test.exe
        hold_out=$(out/hold-test.exe) || { echo "$hold_out"; echo 'FAIL: online threads wait for their fight frame'; exit 1; }
        tail -1 <<<"$hold_out"
        # Rollback step R0's fight recorder (src/runtime_r0.c), with a fake fight.
        rm -rf out/r0-test
        # Photo Mode's camera: into the game's camera object and back, and where the controls take it.
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_eoh_photo.c -lm -o out/eoh-photo-test.exe
        out/eoh-photo-test.exe
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_r0.c src/runtime_r0.c src/runtime_r1.c src/runtime_r2.c src/runtime_undo.c -o out/r0-test.exe
        r0_out=$(out/r0-test.exe) || { echo "$r0_out"; echo 'FAIL: R0 recorder'; exit 1; }
        for want in "fight 2 IDENTICAL" "fight 3 first differs at frame 201 (random generator)" \
                    "fight 4 first differs at frame 101 (fighters only)" \
                    "round 1 start: 2 fighters player 0 team 0: position 1 2 3, health 300 (bar 300)"; do
            grep -qF "$want" <<<"$r0_out" || { echo "$r0_out"; echo "FAIL: R0 recorder (no \"$want\")"; exit 1; }
        done
        echo 'PASS: R0 recorder (identical replay matches; a disturbed frame and a fighter-only change are found)'
        python -I tools/r0_snap_diff.py out/r0-test | grep -q 'health? +0x18: p0 300->0' \
            || { echo 'FAIL: R0 snapshot finder (tools/r0_snap_diff.py)'; exit 1; }
        echo 'PASS: R0 snapshot finder (fake health and position found)'
        python -I tools/r1_report.py out/r0-test | grep -q 'direct .* 3 pages: 2 only while playing, 1 also while paused' \
            || { echo 'FAIL: R1 report (tools/r1_report.py)'; exit 1; }
        echo 'PASS: R1 report (fake memory ranges summed up)'
        # Online: opening the router's port past a VPN (PCP, NAT-PMP, direct router search).
        ninja -C out/gpu port-map-test >/dev/null
        out/gpu/port-map-test.exe
        ninja -C out/gpu peer-addr-test >/dev/null
        out/gpu/peer-addr-test.exe
        ninja -C out/gpu relay-test >/dev/null
        out/gpu/relay-test.exe
        # Online: a connection message only counts with the pair's proof.
        # Sound and the game's memory: src/runtime_audio.c, src/runtime_memory.c.
        # -mconsole: sdl3's flags say -mwindows, and a window program shows a failed assert in a box that waits for a click.
        for t in audio audio_downmix memory memory_read_backing; do
            clang -std=c11 -O1 -g -pthread $(pkg-config --cflags sdl3) -I. -Isrc -include src/compat_win.h "tests/test_$t.c" \
                src/compat_win.c $(pkg-config --libs sdl3) -mconsole -lonecore -lbcrypt -o "out/$t-test.exe" 2>out/$t-test.log ||
                { cat "out/$t-test.log" >&2; exit 1; }
            "out/$t-test.exe" >"out/$t-test.log" 2>&1 || { cat "out/$t-test.log" >&2; echo "FAIL: test_$t" >&2; exit 1; }
            grep '^SKIP' "out/$t-test.log" || true
            echo "PASS: test_$t"
        done
        ninja -C out/gpu proof-test >/dev/null
        out/gpu/proof-test.exe
        ninja -C out/gpu image-test
        out/gpu/image-test.exe
        ninja -C out/gpu graphics-settings-test player-hook-test ledge-hook-test slot-vector-test subresource-extent-test irq-controller-test \
            gpu-failure-test shader-user-data-test surface-format-test async-fetch-snapshot-test pipeline-binary-initialization-test quad-rect-tcs-test png-decode-test scene-resolution-test texture-layout-test readback-queue-test
        for t in gpu-failure shader-user-data surface-format async-fetch-snapshot pipeline-binary-initialization quad-rect-tcs png-decode scene-resolution texture-layout readback-queue; do out/gpu/$t-test.exe; done
        # The shader list and the first-start preparation (vk_shader_manifest.h, vk_shader_materialize.h).
        ninja -C out/gpu replay-inputs-test dump-index-test precompile-state-test shader-manifest-test materialize-test >/dev/null
        for t in replay-inputs dump-index precompile-state shader-manifest materialize; do out/gpu/$t-test.exe; done
        out/gpu/graphics-settings-test.exe
        out/gpu/player-hook-test.exe
        out/gpu/ledge-hook-test.exe
        out/gpu/slot-vector-test.exe
        out/gpu/subresource-extent-test.exe
        out/gpu/irq-controller-test.exe
        # The launcher's update check: version order and GitHub's reply (no network).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -Ipackaging/windows tests/test_eoh_update.c \
            packaging/windows/eoh_update.c -lwinhttp -o out/eoh-update-test.exe
        out/eoh-update-test.exe
        # The launcher's setup: the game found in nested folders, the online name, the server, settings (fake folders).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -municode -Ipackaging/windows tests/test_eoh_setup.c \
            packaging/windows/eoh_setup.c -lws2_32 -o out/eoh-setup-test.exe
        setup_work=$(mktemp -d)
        out/eoh-setup-test.exe "$(cygpath -w "$setup_work")"
        rm -rf -- "$setup_work"
        # The launcher's backups of the saves: made, thinned out and put back, also after a power cut (made-up saves).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -municode -Ipackaging/windows tests/test_eoh_saves.c \
            packaging/windows/eoh_saves.c -o out/eoh-saves-test.exe
        saves_work=$(mktemp -d)
        out/eoh-saves-test.exe "$(cygpath -w "$saves_work")"
        rm -rf -- "$saves_work"
        # The launcher's update: unpacked, checked and swapped in; a damaged, cut off or blocked one leaves the old version (made-up zips).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -municode -Ipackaging/windows tests/test_eoh_install.c \
            packaging/windows/eoh_install.c -lwinhttp -lbcrypt -l:libz.a -o out/eoh-install-test.exe
        install_work=$(mktemp -d)
        out/eoh-install-test.exe "$(cygpath -w "$install_work")"
        rm -rf -- "$install_work"
        # The launcher's Spanish, French and Italian: nothing is missing, and the names and numbers in the texts match.
        python -I tests/test_eoh_texts.py
        # Before a release: only the zip that was tested, with the right server.txt, is let through.
        python -I tests/test_check_release_zip.py
        # Every launcher screen drawn into out/launcher-screens (no window), in every language: each must draw, and its texts fit.
        ninja -C out/gpu eoh-ui-preview >/dev/null
        rm -rf out/launcher-screens
        for ui_language in en es fr it; do
            mkdir -p out/launcher-screens/$ui_language
            out/gpu/eoh-ui-preview.exe "$(cygpath -w out/launcher-screens/$ui_language)" 1 $ui_language
        done
        # The settings menu follows the player's own controller buttons, and always keeps one for yes and one for back.
        ninja -C out/gpu overlay-preview >/dev/null
        bash tests/test_menu_buttons.sh out/gpu/overlay-preview.exe "$(cygpath -m "$PWD")/out/menu-buttons"
        # Every page of that menu, drawn by the graphics card as in the game: a place for every picture.
        bash tests/test_menu_pictures.sh out/gpu/overlay-preview.exe "$(cygpath -m "$PWD")/out/menu-pictures"
        # The launcher sits outside bin, where the DLLs are: it must need none of them.
        if ldd out/gpu/eoh-launcher.exe | grep -i '/clang64/bin/'; then echo 'FAIL: the launcher needs these DLLs'; exit 1; fi
        echo 'PASS: the launcher needs no DLL of its own'
        # The launcher's "Add to Steam" on a fake Steam folder (pictures from the game folder when present).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -municode -Ipackaging/windows tests/test_eoh_steam.c \
            packaging/windows/eoh_steam.c -lole32 -lwindowscodecs -luuid -ladvapi32 -o out/eoh-steam-test.exe
        steam_work=$(mktemp -d)
        sce_sys=${EOH_GAME_DIR:-/c/eoh-pc/game/CUSA04909}/sce_sys
        if [[ -d $sce_sys ]]; then sce_sys=$(cygpath -w "$sce_sys"); else sce_sys=; fi # none on GitHub
        EOH_TEST_SCE_SYS=$sce_sys out/eoh-steam-test.exe "$(cygpath -w "$steam_work")"
        rm -rf -- "$steam_work"
        # The launcher's bug report zip (read back with Python's zip reader).
        clang -std=c11 -O2 -g -Wall -Wextra -Werror -municode -Ipackaging/windows tests/test_eoh_report.c \
            packaging/windows/eoh_report.c -l:libz.a -o out/eoh-report-test.exe
        report_work=$(mktemp -d)
        USERPROFILE='C:\Users\EohTester' out/eoh-report-test.exe "$(cygpath -w "$report_work")"
        USERPROFILE='C:\Users\EohTester' python -I tests/eoh_report_check.py "$(cygpath -w "$report_work")"
        rm -rf -- "$report_work"
        # The launcher's game check needs the player's own game folder; skipped without one.
        if [[ -f ${EOH_GAME_DIR:-/c/eoh-pc/game/CUSA04909}/eboot.bin ]]; then
            bash tests/game_check.sh
        else
            echo "SKIP: tests/game_check.sh (no game folder; set EOH_GAME_DIR)"
        fi
    fi
    exit 0
    ;;
esac
if [[ -z ${CC:-} ]]; then
    CC=$(command -v cc || command -v gcc || true)
    if [[ -z $CC ]]; then
        for candidate in /nix/store/*-gcc-wrapper-*/bin/gcc; do
            if [[ -x $candidate ]]; then CC=$candidate; break; fi
        done
    fi
fi
if [[ -z ${CC:-} ]]; then echo 'Install GCC/Clang or set CC.' >&2; exit 1; fi
# Dependencies come from pkg-config (Vulkan loader/headers, SDL3). On NixOS the
# environment is provided by shell.nix; re-enter it automatically if needed.
if ! { command -v pkg-config >/dev/null && pkg-config --exists vulkan sdl3 && command -v cmake >/dev/null && command -v ninja >/dev/null; }; then
    if [[ -z ${SPARTAN_IN_NIX_SHELL:-} ]] && command -v nix-shell >/dev/null; then
        exec env SPARTAN_IN_NIX_SHELL=1 nix-shell shell.nix --run "bash build.sh $*"
    fi
    echo 'Need pkg-config with vulkan and sdl3, cmake and ninja (see shell.nix).' >&2; exit 1
fi
read -r -a includes <<< "$(pkg-config --cflags vulkan sdl3 libavcodec libavutil libswscale)"
read -r -a libraries <<< "$(pkg-config --libs vulkan sdl3 libavcodec libavutil libswscale)"
# GPU library (shadPS4 video core + drivers), built by CMake into out/gpu/libspartanportgpu.so.
# SPARTAN_PGO: generate (instrumented build that writes pgo/ while the game runs), use, off.
# Default: use the profile in pgo/ when there is one. SPARTAN_LTO=OFF disables link-time optimization.
pgo=${SPARTAN_PGO:-}
if [[ -z $pgo ]]; then
    if [[ -n $(find pgo -name '*.gcda' -print -quit 2>/dev/null) ]]; then pgo=use; else pgo=off; fi
fi
mkdir -p pgo
# Submodules (git clone --recursive, or: git submodule update --init) and this port's changes
# to FSR-Vulkan (gpu/patches/fsr-vulkan), applied to its working tree once.
if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
    git submodule update --init --recursive
fi
for patch in gpu/patches/fsr-vulkan/*.patch; do
    if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
        git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
    fi
done
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSPARTAN_PGO="$pgo" \
    -DSPARTAN_LTO="${SPARTAN_LTO:-ON}" -DSPARTAN_PGO_DIR="$PWD/pgo" >/dev/null
echo "GPU library: PGO $pgo, LTO ${SPARTAN_LTO:-ON}"
# A failed GPU build must stop here: an older libspartanportgpu.so would otherwise be used silently.
if ! ninja -C out/gpu spartanportgpu > out/gpu-build.log 2>&1; then
    grep -v '^\[' out/gpu-build.log | tail -40 >&2
    echo 'GPU library build failed (full log: out/gpu-build.log)' >&2; exit 1
fi
# $ORIGIN/gpu: packaged copies keep the library next to the binary without patching it.
gpu=(-Lout/gpu -lspartanportgpu -Wl,-rpath,'$ORIGIN/gpu' -Wl,-rpath,"$PWD/out/gpu" -rdynamic)
runtime=(src/runtime*.c)
# Third-party decoders: compiled once, without this project's -Werror policy.
atrac9=(third_party/LibAtrac9/C/src/*.c)
if [[ ! -f out/libatrac9.a || -n $(find third_party/LibAtrac9/C/src -newer out/libatrac9.a -name '*.c') ]]; then
    rm -rf out/atrac9 && mkdir -p out/atrac9
    for source in "${atrac9[@]}"; do "$CC" -std=c99 -O2 -g -w -c "$source" -o "out/atrac9/$(basename "${source%.c}").o"; done
    ar rcs out/libatrac9.a out/atrac9/*.o
fi
# isa_emulate runs inside guest code: no XMM/YMM.
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mgeneral-regs-only -c src/isa_emulate.c -o out/isa_emulate.o
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -no-pie "${includes[@]}" -I. -Isrc src/probe.c "${runtime[@]}" src/prepare_game.c src/cpu_check.c src/vulkan_smoke.c out/isa_emulate.o src/isa_rewrite.c out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/spartanport-probe
echo "Built $PWD/out/spartanport-probe"
# GPU check for run.sh (live_resolution=auto): links only the Vulkan loader.
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -Igpu/shadps4 tools/gpu_capabilities.c "${libraries[@]}" -o out/spartanport-gpu-capabilities
if [[ ${1:-} == --test ]]; then
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_pad.c "${libraries[@]}" -o out/pad-test
    out/pad-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_runtime.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/runtime-test
    out/runtime-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_memory.c -o out/memory-test
    out/memory-test
    # Rollback step R2: save, rewind and replay (src/runtime_r2.c), with a fake fight.
    rm -rf out/r2-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_r2.c src/runtime_r0.c src/runtime_r1.c src/runtime_r2.c src/runtime_undo.c -o out/r2-test-bin
    r2_out=$(out/r2-test-bin) || { echo "$r2_out"; echo 'FAIL: R2 save and rewind'; exit 1; }
    tail -1 <<<"$r2_out"
    # Rollback step R0's fight recorder (src/runtime_r0.c), with a fake fight.
    rm -rf out/r0-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_r0.c src/runtime_r0.c src/runtime_r1.c src/runtime_r2.c src/runtime_undo.c -o out/r0-test
    r0_out=$(out/r0-test) || { echo "$r0_out"; echo 'FAIL: R0 recorder'; exit 1; }
    for want in "fight 2 IDENTICAL" "fight 3 first differs at frame 201 (random generator)" \
                "fight 4 first differs at frame 101 (fighters only)" \
                "round 1 start: 2 fighters player 0 team 0: position 1 2 3, health 300 (bar 300)"; do
        grep -qF "$want" <<<"$r0_out" || { echo "$r0_out"; echo "FAIL: R0 recorder (no \"$want\")"; exit 1; }
    done
    echo 'PASS: R0 recorder (identical replay matches; a disturbed frame and a fighter-only change are found)'
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_low_handles.c src/runtime_memory.c src/runtime_mutex.c -o out/low-handles-test
    out/low-handles-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_memory_read_backing.c -o out/memory-read-backing-test
    out/memory-read-backing-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_audio.c "${libraries[@]}" -o out/audio-test
    out/audio-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_file_mods.c -o out/file-mods-test
    out/file-mods-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_sema.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sema-test
    out/sema-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_eventflag.c src/runtime_eventflag.c src/runtime_rtc.c -o out/eventflag-test
    out/eventflag-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_ajm.c src/runtime_ajm.c out/libatrac9.a -lm -o out/ajm-test
    out/ajm-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -I. -Isrc tests/test_content.c src/runtime_content.c -o out/content-test
    out/content-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_mp3.c src/runtime_mp3.c out/libatrac9.a -lm "${libraries[@]}" -o out/mp3-test
    out/mp3-test tests/data/sine.mp3
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_videodec.c "${libraries[@]}" -o out/videodec-test
    out/videodec-test tests/data/tiny.h264
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_image.c "${libraries[@]}" -o out/image-test
    out/image-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_services.c -o out/services-test
    out/services-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_savedata.c -o out/savedata-test
    out/savedata-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mbmi -mlzcnt -mmovbe -I. -Isrc tests/test_isa_emulate.c out/isa_emulate.o -o out/isa-emulate-test
    out/isa-emulate-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -c src/isa_rewrite.c -I. -Isrc -o out/isa_rewrite.o
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mbmi -mlzcnt -I. -Isrc tests/test_isa_stub.c out/isa_rewrite.o out/isa_emulate.o -o out/isa-stub-test
    out/isa-stub-test tests/data/isa_fixture.bin
    ninja -C out/gpu graphics-settings-test slot-vector-test subresource-extent-test irq-controller-test
    out/gpu/graphics-settings-test
    out/gpu/slot-vector-test
    out/gpu/subresource-extent-test
    out/gpu/irq-controller-test
fi
