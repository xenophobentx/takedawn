#!/usr/bin/env bash
# Installs Takedawn VR (Burnout 3: Takedown in VR) on a Valve Steam Frame as an
# ordinary Steam library entry.
#
#   ./install-takedawn.sh                         on the Frame itself (a terminal or SSH)
#   ./install-takedawn.sh --frame steamos@frame.local
#                                                 from a computer that can SSH to the Frame
#   ./install-takedawn.sh --uninstall             removes the library entry and the install folder
#                                                 (your game files, saves and settings stay)
#
# Options (before or after --frame):
#   --dir PATH     install folder (default ~/Games/TakedawnVR)
#   --title NAME   library title (default "Takedawn VR")
#   --disc DIR     copy your own unpacked disc into the game's data folder right away
#                  (the folder that holds default.xbe; read on the Frame)
#
# The game needs your own copy of the North America (NTSC-U) retail Burnout 3: Takedown
# disc for the original Xbox, unpacked to a folder. No game files are in this download.
# Put the folder at
#   ~/.local/share/TakedawnVR/Burnout 3 Takedown      (default.xbe directly inside)
# or pass --disc. Saves, settings and logs are Takedawn's own, in ~/.local/share/takedawn.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
name="Takedawn VR"
install_dir="$HOME/Games/TakedawnVR"
steam_root="$HOME/.local/share/Steam"
data_dir="${XDG_DATA_HOME:-$HOME/.local/share}/TakedawnVR"
disc=""
uninstall=0
xbe_sha1="2b25b18c759f72386917b711291cf2fb79da5d5c"

say() { printf '%s\n' "$*"; }
die() { printf 'install-takedawn: %s\n' "$*" >&2; exit 1; }

# ---- from a computer: run it on the Frame --------------------------------------
if [[ "${1:-}" == "--frame" ]]; then
    target="${2:-}"
    [[ -n "$target" ]] || die "--frame needs the headset's SSH address, like steamos@frame.local"
    shift 2
    tmp="/tmp/takedawn-install-$$"
    say "Copying the package to $target ..."
    ssh -n "$target" "mkdir -p $tmp"
    scp -q -r "$here"/. "$target:$tmp/"
    args=""
    for a in "$@"; do args+=" $(printf '%q' "$a")"; done
    status=0
    ssh -t "$target" "bash $tmp/install-takedawn.sh$args" || status=$?
    ssh -n "$target" "rm -rf $tmp"
    exit $status
fi

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dir) install_dir="${2:?--dir needs a path}"; shift 2 ;;
        --title) name="${2:?--title needs a name}"; shift 2 ;;
        --disc) disc="${2:?--disc needs the folder with default.xbe}"; shift 2 ;;
        --uninstall) uninstall=1; shift ;;
        *) die "unknown option $1" ;;
    esac
done
# a path typed as ~/x or $HOME/x reaches here unexpanded when sent over --frame
for v in install_dir disc; do
    p="${!v}"; p="${p/#\~/$HOME}"; p="${p/#\$HOME/$HOME}"; printf -v "$v" '%s' "$p"
done

[[ "$(uname -m)" == "aarch64" && -d "$steam_root" ]] \
    || die "run this on the Steam Frame (or use --frame steamos@<headset> from a computer)"

game_running() { pgrep -f '[r]eaper SteamLaunch' >/dev/null 2>&1; }
helper="$install_dir/steam/steam_shortcut.py"
[[ -f "$helper" ]] || helper="$here/steam/steam_shortcut.py"

# ---- uninstall -----------------------------------------------------------------
if [[ $uninstall -eq 1 ]]; then
    game_running && die "a game is running; quit it first (Steam restarts to drop the entry)"
    appid="$(python3 "$helper" appid "$name" 2>/dev/null || true)"
    python3 "$helper" remove "$name"
    if [[ -n "$appid" ]]; then
        # SteamVR keeps its own copy of its settings and rewrites it while it runs: leave it then
        if ! pgrep -x vrserver >/dev/null 2>&1; then
            python3 - "$appid" <<'PY'
import json, os, sys
app = sys.argv[1]
path = os.path.expanduser("~/.config/openvr/config/steamvr.vrsettings")
try:
    text = open(path).read()
    data = json.loads(text)
    if data.pop("steam.app." + app, None) is not None:
        json.dump(data, open(path, "w"), indent=3)
except (OSError, ValueError):
    pass
PY
        fi
        for f in "$HOME"/.config/openvr/config/openxr/steam.app."$appid"_*_binding.json; do
            [[ -e "$f" ]] && rm -f "$f"
        done
    fi
    rm -rf "$install_dir"
    rmdir "$(dirname "$install_dir")" 2>/dev/null || true
    say "$name is gone from the library. Your game files, saves and settings are still in $data_dir and ~/.local/share/takedawn."
    exit 0
fi

[[ -x "$here/app/burnout3" ]] || die "no app/burnout3 next to this script"
game_running && die "a game is running; quit it first (Steam restarts once during the install)"
command -v python3 >/dev/null || die "python3 is needed"

# ---- your disc, checked before anything is changed -----------------------------
if [[ -n "$disc" ]]; then
    [[ -f "$disc/default.xbe" ]] || die "no default.xbe in $disc (point --disc at the unpacked disc folder)"
    have="$(sha1sum "$disc/default.xbe" | cut -d' ' -f1)"
    [[ "$have" == "$xbe_sha1" ]] || die "that default.xbe is not the North America retail one (sha1 $have)"
fi

# ---- files ---------------------------------------------------------------------
say "Installing to $install_dir ..."
mkdir -p "$install_dir"
# replace the game's files in place; the disc files, saves and settings live elsewhere
rm -rf "$install_dir/burnout3" "$install_dir/lib" "$install_dir/LAUNCH-STEAM-FRAME.sh" "$install_dir/start-takedawn.sh" "$install_dir/steam"
for item in burnout3 lib README.txt LICENSE THIRD_PARTY_NOTICES.md BUILD-INFO.txt; do
    [[ -e "$here/app/$item" ]] && cp -r "$here/app/$item" "$install_dir/$item"
done
# the launcher gets its own name: the devkit title runs a file called LAUNCH-STEAM-FRAME.sh, and
# Steam Input can tie an entry to that one by name and stop at a controller layout prompt
cp "$here/app/LAUNCH-STEAM-FRAME.sh" "$install_dir/start-takedawn.sh"
cp -r "$here/steam" "$install_dir/steam"
chmod +x "$install_dir/burnout3" "$install_dir/start-takedawn.sh"

# ---- your disc -----------------------------------------------------------------
disc_dest="$data_dir/Burnout 3 Takedown"
if [[ -n "$disc" ]]; then
    say "Copying your disc files to $disc_dest (about 2.3 GB) ..."
    mkdir -p "$disc_dest"
    cp -r "$disc"/. "$disc_dest"/
elif [[ -f "$disc_dest/default.xbe" ]]; then
    say "Using the game files already in $data_dir."
else
    say "Next: put your own unpacked North America Burnout 3 disc (default.xbe directly inside) at"
    say "  $disc_dest"
    say "(or run this again with --disc /path/to/the/folder)."
fi

# ---- the library entry ---------------------------------------------------------
say "Adding $name to the Steam library (Steam restarts for a moment) ..."
python3 "$install_dir/steam/steam_shortcut.py" add "$name" "$install_dir/start-takedawn.sh" "$install_dir" \
    --vr --compat SteamLinuxRuntime_4-arm64 --refresh 120 --eye 2160

cat <<EOF

Done. Start "$name" from your Steam library; it opens in VR.
Game files: $disc_dest
Saves and settings: ~/.local/share/takedawn
Log of the last run: $install_dir/run-stdout.txt
EOF
