#!/usr/bin/env bash
# Installs Ninja Gaiden Black and Ninja Gaiden Black VR on a Steam Frame as ordinary Steam library entries.
#
#   bash install-ngb-vr.sh [--disc /path/to/NinjaGaidenBlack.iso]
#                         on the Frame itself (Desktop Mode terminal or SSH)
#   bash install-ngb-vr.sh --frame steamos@frame.local [--disc /path/to/NinjaGaidenBlack.iso]
#                         from a computer that can SSH to the Frame: copies this folder (and your
#                         disc image, if you give one) over and runs it there
#   bash install-ngb-vr.sh --uninstall
#                         takes both library entries and ~/Games/NinjaGaidenBlack away again (your
#                         saves, settings and installed game files stay)
#
# What it does on the Frame:
#   - puts both titles in ~/Games/NinjaGaidenBlack (running it again upgrades them in place)
#   - adds "Ninja Gaiden Black" (flat) and "Ninja Gaiden Black VR" to the Steam library, run in
#     Steam Linux Runtime 4 (arm64). Steam restarts once for this, so don't run it while you're playing.
#   - with --disc, tells the flat game where your disc image is. The flat game installs the game
#     files from it the first time it starts, and the VR one uses those same files.
#
# You need your own Ninja Gaiden Black disc image: the USA Xbox release (title 5443000D).
# Nothing from the game is in this download.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
folder="${NGB_FOLDER:-NinjaGaidenBlack}"
name="${NGB_NAME:-Ninja Gaiden Black}"
# Only for a test install next to a real one: the titles then keep their saves and game files in
# NGB_DATA_HOME instead of ~/.local/share.
data_home="${NGB_DATA_HOME:-}"
install_dir="$HOME/Games/$folder"
steam_root="$HOME/.local/share/Steam"

say() { printf '%s\n' "$*"; }
die() { printf 'install-ngb-vr: %s\n' "$*" >&2; exit 1; }

disc=""
mode="install"
target=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --frame) target="${2:-}"; [[ -n "$target" ]] || die "--frame needs the Frame's SSH address, like steamos@frame.local"; shift 2 ;;
        --disc) disc="${2:-}"; [[ -f "$disc" ]] || die "--disc needs your disc image (.iso), and $disc isn't a file"; shift 2 ;;
        --uninstall) mode="uninstall"; shift ;;
        -h|--help) sed -n '2,21p' "$0"; exit 0 ;;
        *) die "I don't know $1 (try --help)" ;;
    esac
done

# ---- from a computer: run it on the Frame ------------------------------------
if [[ -n "$target" ]]; then
    tty=(-n)
    [[ -t 0 ]] && tty=(-t)
    tmp="/tmp/ngb-vr-install-$$"
    remote_disc=""
    if [[ -n "$disc" ]]; then
        size=$(( $(wc -c < "$disc") / 1024 / 1024 / 1024 ))
        say "Copying your disc image to $target (${size} GB, this takes a while) ..."
        to="$(printf %q "${data_home:-.local/share}/NGBFrame")"
        ssh -n "$target" "mkdir -p $to"
        scp -q "$disc" "$target:$to/NinjaGaidenBlack.iso.part"
        ssh -n "$target" "mv -f $to/NinjaGaidenBlack.iso.part $to/NinjaGaidenBlack.iso"
        remote_disc="--disc $to/NinjaGaidenBlack.iso"
    fi
    say "Copying the installer to $target ..."
    ssh -n "$target" "mkdir -p $tmp"
    scp -q -r "$here"/. "$target:$tmp/"
    args="$remote_disc"
    [[ "$mode" == "uninstall" ]] && args="--uninstall"
    status=0
    ssh "${tty[@]}" "$target" "NGB_FOLDER=$(printf %q "$folder") NGB_NAME=$(printf %q "$name") NGB_DATA_HOME=$(printf %q "$data_home") bash $tmp/install-ngb-vr.sh $args" || status=$?
    ssh -n "$target" "rm -rf $tmp"
    exit $status
fi

[[ "$(uname -m)" == "aarch64" && -d "$steam_root" ]] \
    || die "run this on the Steam Frame (or use --frame steamos@<your Frame> from a computer)"

state_root="${data_home:-$HOME/.local/share}"
flat_state="$state_root/NGBFrame"
vr_state="$state_root/NGBFrameVR"
options=""
[[ -z "$data_home" ]] || options="XDG_DATA_HOME=$data_home %command%"

game_running() { pgrep -f '[r]eaper SteamLaunch' >/dev/null 2>&1; }

# Steam reads its library entries only when it starts, so both are changed with Steam stopped
# and it comes back once afterwards.
restart_steam=0
stop_steam() {
    pgrep -x steam >/dev/null 2>&1 || return 0
    say "Stopping Steam for a moment ..."
    if systemctl --user is-active -q steam.service; then
        systemctl --user stop steam.service
        restart_steam=1
    else
        steam -shutdown >/dev/null 2>&1 || true
    fi
    for _ in $(seq 60); do
        pgrep -x steam >/dev/null 2>&1 || return 0
        sleep 1
    done
    die "Steam didn't stop"
}
start_steam() {
    if (( restart_steam )); then
        systemctl --user start steam.service && say "Steam started again."
        restart_steam=0
    fi
}
trap start_steam EXIT

# ---- uninstall ---------------------------------------------------------------
if [[ "$mode" == "uninstall" ]]; then
    game_running && die "a game is running; quit it first (Steam restarts to drop the entries)"
    shortcut="$install_dir/steam/steam_shortcut.py"
    [[ -f "$shortcut" ]] || shortcut="$here/steam/steam_shortcut.py"
    stop_steam
    python3 "$shortcut" remove "$name" --keep-steam
    python3 "$shortcut" remove "$name VR" --keep-steam
    rm -rf "$install_dir"
    start_steam
    say "Ninja Gaiden Black is gone from the library. Your saves, settings and game files are still in"
    say "$flat_state and $vr_state."
    exit 0
fi

for t in NGBFrame NGBFrameVR; do
    [[ -f "$here/$t/NinjaGaidenBlack" && -f "$here/$t/BUILD-METADATA.json" ]] || die "no $t folder next to this script"
done
game_running && die "a game is running; quit it first (Steam restarts once during the install)"
[[ -d "$steam_root/steamapps/common/SteamLinuxRuntime_4-arm64" ]] \
    || say "Heads up: Steam Linux Runtime 4 (arm64) isn't in steamapps/common yet. Steam fetches it the first time you start the game."

# ---- files -------------------------------------------------------------------
say "Installing to $install_dir ..."
mkdir -p "$HOME/Games"
rm -rf "$install_dir.new"
mkdir -p "$install_dir.new/steam/art"
cp -r "$here/NGBFrame" "$here/NGBFrameVR" "$install_dir.new/"
cp "$here/steam/steam_shortcut.py" "$install_dir.new/steam/"
cp "$here/steam/icon.png" "$install_dir.new/steam/art/icon.png"
for t in NGBFrame NGBFrameVR; do
    chmod +x "$install_dir.new/$t/NinjaGaidenBlack" "$install_dir.new/$t/LAUNCH-STEAM-FRAME.sh"
    (cd "$install_dir.new/$t" && python3 - <<'EOF'
import hashlib, json, os, sys
m = json.load(open("BUILD-METADATA.json"))
bad = [f for f, h in m["files"].items() if hashlib.sha256(open(f, "rb").read()).hexdigest() != h]
if bad:
    sys.exit("these files didn't copy right: " + ", ".join(bad))
print("%s: checked %d files." % (os.path.basename(os.getcwd()), len(m["files"])))
EOF
    )
done
rm -rf "$install_dir"
mv "$install_dir.new" "$install_dir"

# ---- the disc image -----------------------------------------------------------
mkdir -p "$flat_state" "$vr_state"
installed=0
[[ -f "$flat_state/game/default.xbe" ]] && installed=1
if [[ -n "$disc" ]]; then
    disc="$(readlink -f "$disc")"
    if (( installed )); then
        say "The game files are installed already, so I've left your disc image alone."
    else
        if [[ "$disc" != "$HOME"/* ]]; then
            # The game runs inside Steam Linux Runtime 4, which sees your home folder for sure.
            say "Copying your disc image to $flat_state ..."
            cp "$disc" "$flat_state/NinjaGaidenBlack.iso.part"
            mv -f "$flat_state/NinjaGaidenBlack.iso.part" "$flat_state/NinjaGaidenBlack.iso"
            disc="$flat_state/NinjaGaidenBlack.iso"
        fi
        printf '%s\n' "$disc" > "$flat_state/disc-path.txt"
        free_gb=$(( $(df -Pk "$flat_state" | awk 'NR == 2 { print $4 }') / 1024 / 1024 ))
        (( free_gb >= 7 )) || say "Heads up: only $free_gb GB is free there, and the game files take about 6.5 GB."
    fi
fi

# ---- the library entries ---------------------------------------------------------
say "Adding $name and $name VR to the Steam library ..."
stop_steam
for t in NGBFrame NGBFrameVR; do
    entry="$name"
    [[ "$t" == NGBFrameVR ]] && entry="$name VR"
    python3 "$install_dir/steam/steam_shortcut.py" add "$entry" "$install_dir/$t/LAUNCH-STEAM-FRAME.sh" "$install_dir/$t" \
        --icon "$install_dir/steam/art/icon.png" --art "$install_dir/steam/art" --compat SteamLinuxRuntime_4-arm64 \
        --options "$options" --keep-steam
done
start_steam

say ""
say "Done. Both are in your Steam library."
if (( installed )); then
    say "Your game files are installed already. Start $name VR."
elif [[ -s "$flat_state/disc-path.txt" ]]; then
    cat <<EOF

Start $name (the flat one) once first. It installs the game files from your disc image
the first time it starts, and then $name VR uses them too. Once that's done you can delete
the disc image if you like.
EOF
else
    cat <<EOF

One more thing: the game needs your disc image (Ninja Gaiden Black, USA Xbox, title 5443000D).
Put it at

    ~/Downloads/NinjaGaidenBlack.iso

or run this again with --disc /path/to/your.iso
(from a computer: --frame steamos@<your Frame> --disc /path/to/your.iso).
Then start $name (the flat one) once. It installs the game files from the disc image,
and $name VR uses them too.
EOF
fi
say ""
say "Saves, settings and logs: $flat_state and $vr_state"
