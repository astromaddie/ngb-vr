#!/usr/bin/env bash
# Install and start Ninja Gaiden Black on the Steam Frame through Steam.
# Device changes and launches follow the shared booking in steam-frame-porting.
#
#   frame.sh install PACKAGE_DIR
#   frame.sh probe-install PACKAGE_DIR
#   frame.sh vr-install PACKAGE_DIR
#   frame.sh claim [MINUTES]
#   frame.sh probe-claim [MINUTES]
#   frame.sh start
#   frame.sh stop
#   frame.sh release
#   frame.sh probe-start
#   frame.sh probe-stop
#   frame.sh probe-release
#   frame.sh vr-claim [MINUTES] | vr-start | vr-stop | vr-release
#
# FRAME_HOST (default frame), FRAME_LOCK (default ~/.local/bin/frame-lock.sh),
# FRAME_SESSION (default ngb-frame), FRAME_PURPOSE.
set -euo pipefail

host="${FRAME_HOST:-frame}"
lock="${FRAME_LOCK:-$HOME/.local/bin/frame-lock.sh}"
session_default=ngb-frame
title=NGBFrame
binary_name=NinjaGaidenBlack
if [[ "${1:-}" == probe-* ]]; then
    session_default=ngb-vr-probe
    title=NGBFrameVRProbe
    binary_name=NGBFrameVRProbe
elif [[ "${1:-}" == vr-* ]]; then
    session_default=ngb-frame-vr
    title=NGBFrameVR
fi
me="${FRAME_SESSION:-$session_default}"
purpose="${FRAME_PURPOSE:-}"
dir="/home/steamos/devkit-game/$title"
binary="$dir/$binary_name"
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"

remote() { ssh -n -o ConnectTimeout=10 "$host" "$@"; }

claim() {
    local result status
    # status exits 3 when the Frame doesn't answer: say so instead of stopping silently under set -e
    status="$("$lock" status)" || { printf '%s\n' "$status" >&2; exit 1; }
    printf '%s\n' "$status"
    [[ -n "$purpose" ]] || {
        echo "Set FRAME_PURPOSE to include your messageable session name." >&2
        exit 2
    }
    if ! result="$("$lock" claim "$me" "$purpose" "${1:-20}")"; then
        printf '%s\n' "$result" >&2
        exit 1
    fi
    case "$result" in
        "CLAIMED by $me for"*) printf '%s\n' "$result" ;;
        *) printf '%s\n' "$result" >&2; exit 1 ;;
    esac
}

ours() {
    local status
    status="$("$lock" status)" || true
    case "$status" in
        "HELD by $me for"*) ;;
        *) echo "The Frame is not booked by $me: $status" >&2; exit 1 ;;
    esac
}

guard() {
    local busy recent
    busy="$(remote "ps -eo args | grep -E '[S]teamLaunch|[t]respasser-frame|[d]evkit-game/|[S]M3DL|[G]HR|[G]odHand|[S]otC|[c]elosia' || true")"
    recent="$(remote "journalctl --since '1 minute ago' --no-pager 2>/dev/null | grep -E '\\[(openxr|vr-perf)\\]' || true")"
    if [[ -n "$busy" || -n "$recent" ]]; then
        echo "The Frame has a running title or recent VR activity:" >&2
        [[ -z "$busy" ]] || printf '%s\n' "$busy" >&2
        [[ -z "$recent" ]] || printf '%s\n' "$recent" >&2
        return 1
    fi
}

appid() {
    local payload
    payload="$(base64 -w0 "$here/frame_appid.py")"
    remote "python3 -c 'import base64;exec(compile(base64.b64decode(\"$payload\"),\"frame_appid.py\",\"exec\"))' \"$title\""
}

case "${1:-}" in
probe-*)
    action="${1#probe-}"
    set -- "$action" "${@:2}"
    ;;
vr-*)
    action="${1#vr-}"
    set -- "$action" "${@:2}"
    ;;
esac

case "${1:-}" in
install)
    package="${2:?package directory required}"
    if [[ "$title" == NGBFrameVRProbe ]]; then
        [[ -x "$package/NGBFrameVRProbe" && -f "$package/lib/libopenxr_loader.so.1" &&
           -f "$package/BUILD-METADATA.json" ]] || {
            echo "Not an NGB Frame VR probe package: $package" >&2
            exit 2
        }
        shortcut_argv='["NGBFrameVRProbe"]'
    else
        [[ -x "$package/NinjaGaidenBlack" && -x "$package/LAUNCH-STEAM-FRAME.sh" &&
           -f "$package/BUILD-METADATA.json" ]] || {
            echo "Not an NGB Frame package: $package" >&2
            exit 2
        }
        shortcut_argv='["LAUNCH-STEAM-FRAME.sh"]'
    fi
    claim 15
    trap '"$lock" release "$me"' EXIT INT TERM
    guard
    running="$(remote "pgrep -f '^$binary' || true")"
    [[ -z "$running" ]] || { echo "Ninja Gaiden Black is running; stop it before installing over it: $running" >&2; exit 1; }
    rsync -a --delete "$package/" "$host:$dir/"
    if ! appid >/dev/null 2>&1; then
        parms="{\"gameid\":\"$title\",\"directory\":\"$dir\",\"force_appid\":\"\",\"argv\":$shortcut_argv,\"env\":{},\"settings\":{\"steam_play\":\"0\",\"compat_tool\":\"SteamLinuxRuntime_4-arm64\"},\"lepton_args\":\"\"}"
        remote "python3 ~/devkit-utils/steam-client-create-shortcut --parms '$parms'"
    fi
    read -r id gameid < <(appid)
    echo "Installed $title with Steam app id $id (game id $gameid)."
    remote "cd $dir && python3 -c 'import hashlib,json;m=json.load(open(\"BUILD-METADATA.json\"));bad=[f for f,h in m[\"files\"].items() if hashlib.sha256(open(f,\"rb\").read()).hexdigest()!=h];print(\"Installed files:\", \"ok\" if not bad else bad, len(m[\"files\"]), \"files\")'"
    ;;
claim)
    claim "${2:-20}"
    ;;
start)
    ours
    guard
    running="$(remote "pgrep -f '^$binary' || true")"
    [[ -z "$running" ]] || { echo "$title is already running: $running" >&2; exit 1; }
    read -r id gameid < <(appid)
    remote "printf 'steam://rungameid/%s\n' '$gameid' > ~/.steam/steam.pipe"
    echo "Started $title through Steam."
    ;;
stop)
    ours
    pids="$(remote "pgrep -f '^$binary' || true" | tr '\n' ' ')"
    if [[ -n "${pids// /}" ]]; then
        remote "kill $pids; sleep 3; pgrep -f '^$binary' >/dev/null && kill -9 $pids || true"
        echo "Stopped $title: $pids"
    fi
    ;;
release)
    "$lock" release "$me"
    ;;
*)
    sed -n '2,18p' "$0"
    exit 2
    ;;
esac
