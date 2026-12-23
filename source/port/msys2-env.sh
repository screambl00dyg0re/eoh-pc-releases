# Sourced by the Windows build/run scripts: puts the MSYS2 CLANG64 toolchain first on PATH.
# MSYS2_ROOT overrides the default C:/msys64.
msys2_root=${MSYS2_ROOT:-/c/msys64}
# Already inside an MSYS2 shell (/clang64 is its own root's): use that MSYS2, not one at C:\msys64.
# Two MSYS2 runtimes mixed on one PATH break each other's tools (GitHub's Windows runners have one
# preinstalled at C:\msys64 besides the one setup-msys2 installs). Git Bash has no /clang64.
if [[ -z ${MSYS2_ROOT:-} && -x /clang64/bin/clang.exe ]]; then msys2_root=""; fi
if [[ -d $msys2_root/clang64/bin ]]; then
    export PATH="$msys2_root/clang64/bin:$msys2_root/usr/bin:$PATH"
    export MSYSTEM=CLANG64
fi
# MSYS2's bash, started from Git Bash (as happens once the PATH above is in place), arrives without
# TMP/TEMP, and native tools such as clang then cannot create temporary files. Give them one.
if [[ -z ${TMP:-} ]] && command -v cygpath >/dev/null; then
    TMP=$(cygpath -w "${TMPDIR:-/tmp}")
    export TMP
fi
if [[ -z ${TEMP:-} && -n ${TMP:-} ]]; then export TEMP=$TMP; fi
