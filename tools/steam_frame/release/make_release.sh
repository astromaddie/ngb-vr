#!/usr/bin/env bash
# Put the Steam Frame release together from the two packages build.sh made:
#
#   tools/steam_frame/release/make_release.sh VERSION FLAT_PACKAGE_DIR VR_PACKAGE_DIR OUT_DIR
#
# OUT_DIR gets NinjaGaidenBlackVR-v<VERSION>-SteamFrame-install.zip (the flat package as NGBFrame/, the VR one
# as NGBFrameVR/, the installer, steam_shortcut.py, the icon and README.txt) and SHA256SUMS. The packages hold
# the recompiled game code but nothing from the disc, and this adds nothing from it either.
set -euo pipefail

version="${1:?version, like 0.1.0}"
flat="$(cd -- "${2:?flat package dir}" && pwd)"
vr="$(cd -- "${3:?VR package dir}" && pwd)"
out="${4:?output dir}"
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
for p in "$flat" "$vr"; do
    [[ -f "$p/NinjaGaidenBlack" && -f "$p/BUILD-METADATA.json" ]] || { echo "not a package: $p" >&2; exit 2; }
    python3 -c 'import json,sys; m=json.load(open(sys.argv[1])); sys.exit(m["source_state"] != "clean")' "$p/BUILD-METADATA.json" ||
        { echo "built from a tree with changes: $p" >&2; exit 2; }
done
[[ -f "$vr/lib/libopenxr_loader.so.1" ]] || { echo "not a VR package: $vr" >&2; exit 2; }
revision=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["source_revision"])' "$vr/BUILD-METADATA.json")
flat_revision=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["source_revision"])' "$flat/BUILD-METADATA.json")
[[ "$revision" == "$flat_revision" ]] || { echo "the packages come from different commits" >&2; exit 2; }

name="NinjaGaidenBlackVR-v$version-SteamFrame"
mkdir -p -- "$out"
out="$(cd -- "$out" && pwd)"
stage="$out/stage"
rm -rf -- "$stage"
mkdir -p -- "$stage/$name/steam"
cp -r -- "$flat" "$stage/$name/NGBFrame"
cp -r -- "$vr" "$stage/$name/NGBFrameVR"
cp -- "$here/install-ngb-vr.sh" "$stage/$name/"
cp -- "$here/steam_shortcut.py" "$stage/$name/steam/"
cp -- "$here/../../../packaging/appimage/ngb.png" "$stage/$name/steam/icon.png"
sed -e "s/@VERSION@/$version/" -e "s/@REVISION@/$revision/" "$here/README.txt" > "$stage/$name/README.txt"
chmod +x "$stage/$name/install-ngb-vr.sh"
for t in NGBFrame NGBFrameVR; do
    chmod +x "$stage/$name/$t/NinjaGaidenBlack" "$stage/$name/$t/LAUNCH-STEAM-FRAME.sh"
done
bash -n "$stage/$name/install-ngb-vr.sh"

# Nothing from the disc: no image, no XBE, no unpacked game files, no generated C.
if find "$stage" \( -iname '*.iso' -o -iname '*.xbe' -o -iname '*.afs' -o -iname '*.xpr' -o -iname '*.c' \
        -o -iname 'game' -o -iname 'game_files' -o -iname 'disc*' \) -print | grep .; then
    echo "something from the disc is in the release" >&2; exit 1
fi

zip="$out/$name-install.zip"
rm -f -- "$zip"
(cd "$stage" && python3 - "$zip" "$name" <<'PY'
import os, sys, zipfile
zip_path, top = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for directory, dirs, files in os.walk(top):
        dirs.sort()
        for f in sorted(files):
            z.write(os.path.join(directory, f))   # keeps the unix modes (exec bits)
PY
)
rm -rf -- "$stage"
(cd "$out" && sha256sum -- "$name-install.zip" > SHA256SUMS)
ls -la -- "$out"
cat -- "$out/SHA256SUMS"
