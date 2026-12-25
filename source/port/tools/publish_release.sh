#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Puts a finished release build on the public releases repository as a DRAFT (only the owner sees
# it until they click Publish on GitHub). Uses the signed-in GitHub CLI; no token is stored.
#   bash tools/publish_release.sh vX.Y.Z[-beta.N] notes.md
# The notes start from packaging/release-template.md; one with a blank ({{...}}) still in it is refused.
# Takes the artifact of the newest successful "Release build" run for that tag in this repository
# (.github/workflows/release.yml), or of the run EOH_RELEASE_RUN names (its number), checks the SHA-256 sums and that the player zip holds no game
# files, downloads the sources of the bundled GPL/LGPL libraries (the "third-party sources" that README.txt
# promises with every release, about 150 MB), then creates the draft (a pre-release, which no launcher offers,
# when it is a -test version).
set -euo pipefail
tag=${1:?usage: publish_release.sh vX.Y.Z notes.md}
notes=${2:?write the notes first, from packaging/release-template.md}
[[ -s $notes ]] || { echo "No notes in $notes." >&2; exit 1; }
if grep -n '{{' "$notes" >&2; then echo "The notes still have blanks to fill in (above)." >&2; exit 1; fi
grep -qF "$tag" "$notes" || { echo "The notes never name $tag: are they for another version?" >&2; exit 1; }
source_repo=${EOH_SOURCE_REPO:-screambl00dyg0re/eoh-pc}
public_repo=${EOH_RELEASES_REPO:-screambl00dyg0re/eoh-pc-releases}
if [[ -n ${EOH_RELEASE_RUN:-} ]]; then # a build started by hand, or not the newest one of the tag
    run=$(gh run view "$EOH_RELEASE_RUN" --repo "$source_repo" --json databaseId,conclusion,workflowName \
        --jq 'select(.conclusion=="success" and .workflowName=="Release build") | .databaseId')
    [[ -n $run ]] || { echo "Run $EOH_RELEASE_RUN is not a successful Release build." >&2; exit 1; }
else
    run=$(gh run list --repo "$source_repo" --workflow release.yml --branch "$tag" --status success --limit 1 \
        --json databaseId --jq '.[0].databaseId')
fi
[[ -n $run ]] || { echo "No successful Release build for $tag in $source_repo (push the tag first)." >&2; exit 1; }
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
gh run download "$run" --repo "$source_repo" --name "release-$tag" --dir "$work"
(cd "$work" && sha256sum -c SHA256SUMS.txt)
zip="$work/EyesOfHeaven-PC-$tag-Windows-x64.zip"
[[ -f $zip && -f $work/EyesOfHeaven-PC-$tag-source.zip ]] || { echo "Artifact is missing a zip." >&2; exit 1; }
forbidden=$(unzip -Z1 "$zip" | tr '\\' '/' | grep -iE '(^|/)(eboot\.bin|sce_module|sce_sys|user)(/|$)|\.(prx|sprx|pkg|trp)$' || true)
[[ -z $forbidden ]] || { echo "The zip holds files that must not ship:" >&2; echo "$forbidden" >&2; exit 1; }
# The exact zip that played its matches (run.sh --zip), with the right server.txt; never another build of the same version.
python -I "$(dirname "$0")/check_release_zip.py" "$zip" "${EOH_ZIP_CHECKS:-$(dirname "$0")/../out/zip-checks.txt}" \
    "$(dirname "$0")/../gpu/netshim/spartanport_server_keys.h" >&2
# No home address, key or user name in either zip (beta 5's source had one) or in the notes.
python -I "$(dirname "$0")/check_private.py" "$zip" "$work/EyesOfHeaven-PC-$tag-source.zip" "$notes" >&2
# The sources of exactly the DLLs in the zip, from the package list in it. No sources, no release.
third=EyesOfHeaven-PC-$tag-third-party-sources
unzip -p "$zip" '*/licenses/msys2-packages.txt' >"$work/msys2-packages.txt"
bash "$(dirname "$0")/../packaging/windows/third_party_sources.sh" --from "$work/msys2-packages.txt" --fetch "$work/$third"
python -I "$(dirname "$0")/../packaging/windows/make_zip.py" "$work/$third" "$work/$third.zip"
(cd "$work" && sha256sum "$third.zip" >>SHA256SUMS.txt)
# Betas are normal releases: RecompLauncher and GitHub's "latest" skip pre-releases (owner's plan, 2026-12-22).
prerelease=()
[[ $tag == *-test* ]] && prerelease=(--prerelease)
gh release create "$tag" --repo "$public_repo" --draft "${prerelease[@]}" --title "Eyes of Heaven PC port $tag" \
    --notes-file "$notes" "$zip" "$work/EyesOfHeaven-PC-$tag-source.zip" "$work/$third.zip" \
    "$work/SHA256SUMS.txt"
echo "Draft created: https://github.com/$public_repo/releases (open it and click Publish when ready)"
