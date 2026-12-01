#!/bin/sh
# Steam Frame launcher for Ninja Gaiden Black. Steam starts this inside
# Steam Linux Runtime 4 (arm64); saves and installed game files live outside
# the install folder so package updates keep them.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
: "${XDG_DATA_HOME:=$HOME/.local/share}"
state="$XDG_DATA_HOME/NGBFrame"
mkdir -p "$state/logs" "$state/shaders"
log="$state/logs/run.log"
[ ! -f "$log" ] || mv -f "$log" "$state/logs/run.previous.log"

export NGB_SAVE_DIR="$state"
export NGB_CONFIG_DIR="$state"
export NV2A_SHADER_CACHE="$state/shaders"
export NGB_NO_ICON=1

# One-shot diagnostics for an unattended run (fps log, captures, a scripted
# pad through RECOMP_PAD_HOST): read once, then deleted, so the next launch
# from the library is a normal one. NGB_FRAME_SECONDS stops that run on its own.
if [ -f "$state/diag.env" ]; then
    . "$state/diag.env"
    rm -f "$state/diag.env"
fi

set --
if [ ! -f "$state/game/default.xbe" ] && [ ! -f "$here/game/default.xbe" ]; then
    disc="${NGB_FRAME_DISC:-}"
    if [ -z "$disc" ] && [ -r "$state/disc-path.txt" ]; then
        IFS= read -r disc < "$state/disc-path.txt" || true
    fi
    if [ -z "$disc" ] && [ -f "$HOME/Downloads/NinjaGaidenBlack.iso" ]; then
        disc="$HOME/Downloads/NinjaGaidenBlack.iso"
    fi
    if [ -z "$disc" ]; then
        {
            echo "The game files have not been installed yet."
            echo "Put the disc image path in $state/disc-path.txt and launch again."
            echo "The path must be readable inside Steam Linux Runtime 4."
        } > "$log"
        exit 1
    fi
    if [ ! -f "$disc" ] || [ ! -r "$disc" ]; then
        {
            echo "The disc image path is not a readable file: $disc"
            echo "Update $state/disc-path.txt and launch again."
        } > "$log"
        exit 1
    fi
    set -- "$disc"
fi

cd "$here"
if [ -n "${NGB_FRAME_SECONDS:-}" ]; then
    exec timeout -k 10 "$NGB_FRAME_SECONDS" "$here/NinjaGaidenBlack" "$@" > "$log" 2>&1
fi
exec "$here/NinjaGaidenBlack" "$@" > "$log" 2>&1