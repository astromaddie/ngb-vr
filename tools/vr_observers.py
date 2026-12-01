#!/usr/bin/env python3
"""Add passive VR observers to build-local copies of the generated game code.

Every hook is a void call that takes guest registers and memory by value. None
of them writes guest memory or registers; the VR visibility set lives in host
storage (src/d3d/vr_visibility.inc).
"""
import pathlib
import sys

source, dest = map(pathlib.Path, sys.argv[1:])
text = source.read_text()
hooks = {
    "loc_001CAD3C: ;": "ngb_vr_map_observe(esi, edi, MEM32(ebp + 8), eax, MEM32(esp + 0x14));",
    "loc_001CB00D: ;": "ngb_vr_map_child(esi, MEM32(ebp + 8), ebx, eax);",
    "loc_001CA7D9: ;": "ngb_vr_map_frame_end();",
    "loc_00308D00: ;": "ngb_vr_map_bucket(esi, MEM32(0x954678 + 4 * esi), 0);",
    "loc_00308D2F: ;": "ngb_vr_map_bucket(esi, MEM32(0x954678 + 4 * esi), 1);",
    "loc_00308D1D: ;": "ngb_vr_map_node(MEM32(edi), MEM32(edi + 4), MEM32(edi + 8), edi);",
    "loc_00308D69: ;": "ngb_vr_map_node(MEM32(esi), MEM32(esi + 4), MEM32(esi + 8), esi);",
    "loc_0030BCA0: ;": "ngb_vr_map_mesh(MEM32(esp + 4));",
    "loc_0036E139: ;": "ngb_vr_rng_observe(eax + 0x14);",
    "loc_0036E146: ;": "ngb_vr_rng_observe(eax + 0x14);",
}
for pc in (0x1A11EA, 0x1A4D30, 0x1AAB9C, 0x1AC68F, 0x19B178, 0x1CA8D5, 0x1CAB9F, 0x1CB1A4):
    hooks[f"loc_{pc:08X}: ;"] = f"ngb_vr_native_only(0x{pc:X}, eax == 0);"
for pc in (0x19BB26, 0x1A616E, 0x1A674E, 0x24D9BD):
    hooks[f"loc_{pc:08X}: ;"] = f"ngb_vr_native_only(0x{pc:X}, (eax & 0xFFu) == 0);"
changed = 0
for anchor, call in hooks.items():
    if anchor in text:
        if text.count(anchor) != 1:
            raise SystemExit(f"Ambiguous VR observer anchor: {anchor}")
        text = text.replace(anchor, anchor + "\n    " + call)
        changed += 1
expected = {"recomp_0014.c": 8, "recomp_0016.c": 6, "recomp_0020.c": 1,
            "recomp_0028.c": 5, "recomp_0036.c": 2}
if changed != expected.get(source.name):
    raise SystemExit(f"VR observer source changed: {source.name}: {changed} anchors")
decl = """extern void ngb_vr_map_observe(unsigned, unsigned, unsigned, unsigned, unsigned);
extern void ngb_vr_map_child(unsigned, unsigned, unsigned, unsigned);
extern void ngb_vr_map_bucket(unsigned, unsigned, unsigned);
extern void ngb_vr_map_mesh(unsigned);
extern void ngb_vr_map_node(unsigned, unsigned, unsigned, unsigned);
extern void ngb_vr_map_frame_end(void);
extern void ngb_vr_rng_observe(unsigned);
extern void ngb_vr_native_only(unsigned, unsigned);
"""
dest.parent.mkdir(parents=True, exist_ok=True)
dest.write_text(decl + text)
