#!/bin/sh
# The VR title shares installed game files, with its own saves and settings.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
: "${XDG_DATA_HOME:=$HOME/.local/share}"
state="$XDG_DATA_HOME/NGBFrameVR"
mkdir -p "$state/logs" "$state/shaders"
log="$state/logs/run.log"
[ ! -f "$log" ] || mv -f "$log" "$state/logs/run.previous.log"
export NGB_SAVE_DIR="$state" NGB_CONFIG_DIR="$state"
export NV2A_SHADER_CACHE="$state/shaders" NGB_NO_ICON=1 NGB_NO_SETTINGS=1
export NGB_VR=1 NGB_RENDERER=d3d NGB_D3D_THREAD=1
export NGB_GAME_DIR="${NGB_GAME_DIR:-$XDG_DATA_HOME/NGBFrame/game}"
if [ -f "$state/diag.env" ]; then
    . "$state/diag.env"
    rm -f "$state/diag.env"
fi
if [ ! -r "$NGB_GAME_DIR/default.xbe" ]; then
    echo "Install the game with NGBFrame first, or set NGB_GAME_DIR to its installed files." > "$log"
    exit 1
fi
cd "$here"
if [ -n "${NGB_FRAME_SECONDS:-}" ]; then
    # The host closes its session first; timeout is only a stuck-process guard.
    export NGB_VR_SECONDS="$NGB_FRAME_SECONDS"
    exec timeout -k 5 "$((NGB_FRAME_SECONDS + 10))" "$here/NinjaGaidenBlack" > "$log" 2>&1
fi
exec "$here/NinjaGaidenBlack" > "$log" 2>&1
