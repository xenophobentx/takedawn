#!/usr/bin/env bash
# Wraps the staged Steam Frame package (tools/frame/build.sh package, which
# leaves build-frame/package/Takedawn) into the install zip.
#
#   tools/frame-release/make-release.sh PACKAGE_DIR OUT_DIR [VERSION]
#
# Writes OUT_DIR/TakedawnVR-v<VERSION>-SteamFrame-install.zip and OUT_DIR/SHA256SUMS.
# The package holds the built game (its recompiled code is inside the burnout3
# program, as in Takedawn's own releases), the launcher and the libraries the
# Frame's runtime lacks. Refuses anything that looks like disc data or a save.
set -euo pipefail
src="${1:?package dir (build-frame/package/Takedawn)}"; out="${2:?output dir}"; ver="${3:-0.1.0}"
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
src="$(cd "$src" && pwd)"; mkdir -p "$out"; out="$(cd "$out" && pwd)"
[[ -x "$src/burnout3" && -x "$src/LAUNCH-STEAM-FRAME.sh" ]] || { echo "$src is not a package (no burnout3 / LAUNCH-STEAM-FRAME.sh)" >&2; exit 1; }
file "$src/burnout3" | grep -q 'ARM aarch64' || { echo "burnout3 is not a Linux ARM64 program" >&2; exit 1; }

work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
top="TakedawnVR-v$ver-SteamFrame"
mkdir -p "$work/$top/app" "$work/$top/steam"
cp -R "$src/." "$work/$top/app/"
rm -f "$work/$top/app"/run-*.txt
cp "$repo/LICENSE" "$repo/THIRD_PARTY_NOTICES.md" "$work/$top/app/"
cp "$here/steam_shortcut.py" "$work/$top/steam/"
cp "$here/install-takedawn.sh" "$work/$top/"; chmod +x "$work/$top/install-takedawn.sh"
cp "$here/README.txt" "$work/$top/README.txt"
{
    echo "Takedawn VR $ver for the Steam Frame"
    echo "game commit:    $(git -C "$repo" rev-parse HEAD)"
    echo "toolkit commit: ${TOOLKIT_COMMIT:-unknown}"
    echo "built:          $(date -u +%Y-%m-%dT%H:%MZ)"
} > "$work/$top/app/BUILD-INFO.txt"

# no disc data, saves, generated source or disc images
bad="$(find "$work/$top" -type f \( -iname '*.xbe' -o -iname '*.xbx' -o -iname '*.xpr' -o -iname '*.xwb' -o -iname '*.xsb' \
    -o -iname '*.iso' -o -iname '*.xiso' -o -iname '*.bik' -o -iname '*.wma' -o -iname '*.dat' -o -iname '*.c' -o -iname '*.cpp' \
    -o -iname '*.h' -o -iname '*.sav' -o -iname '*.dmp' \))"
[[ -z "$bad" ]] || { echo "game data, saves or source in the package:" >&2; echo "$bad" >&2; exit 1; }

zip="$out/TakedawnVR-v$ver-SteamFrame-install.zip"
rm -f "$zip"
(cd "$work" && zip -qr -X "$zip" "$top")
(cd "$out" && shasum -a 256 "$(basename "$zip")" > SHA256SUMS)
echo "$zip"
