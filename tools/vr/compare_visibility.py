#!/usr/bin/env python3
"""Check a frozen visibility A/B set and the actual guest audit records.

Run with --run <capture-directory>. The guest proof is paired: inside the
widened run every VR hook snapshots the guest state it could touch on entry
and compares it on exit (guest-audit.txt), and each emission writes its
before and after rows (.native, .wide). --flat and --flat2 only report where
independent runs part ways; they diverge flat against flat too.
sequence.txt lists yaw, pitch, native/wide, then a left sidecar path. Regression
rows contain yaw, pitch, identity, FOV delta, test, then the sidecar path.
Images stay outside Git. Requires numpy and opencv-python.
"""
import argparse
from pathlib import Path

import cv2
import numpy as np

from compare_captures import camera, intrinsic, picture


def metadata(prefix):
    lines = Path(f"{prefix}-left.txt").read_text().splitlines()
    retained = next(x for x in lines if x.startswith("retained ")).split()[1]
    native = tuple(x for x in lines if x.startswith("native "))
    return retained, native


def audit(path):
    """Per-frame rows: frame, eight counters (the last is the RNG hash), effect
    hash, render-list hash, candidates, extras, paired-check flag, checks and
    changes, then each observed RNG address:value."""
    rows = [x.split() for x in path.read_text().splitlines()]
    on = [r for r in rows if r[13] == "1"]
    frames = [int(r[0]) for r in on]
    checks = sum(int(r[14]) for r in on)
    changes = sum(int(r[15]) for r in rows)
    extras = sum(int(r[12]) for r in on)
    print(f"Paired Guest Audit: {len(on)} game frames {min(frames)}..{max(frames)}, {checks} hook boundaries, "
          f"{extras} VR-only draws, {changes} changed")
    assert on and changes == 0, "A VR hook changed guest state"
    return {int(r[0]): r for r in rows}


def independent(flat, wide):
    """Independent runs: the first game frame where any audited field differs."""
    a, b = audit_rows(flat), audit_rows(wide)
    first = next((f for f in sorted(set(a) & set(b)) if a[f][1:11] != b[f][1:11]), None)
    print(f"Independent runs: {len(set(a) & set(b))} common frames, first difference at frame {first}")
    return first


def audit_rows(path):
    return {int(x.split()[0]): x.split() for x in path.read_text().splitlines()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--flat", type=Path, help="per-frame audit of an independent NGB_VR_VISIBILITY=0 run")
    parser.add_argument("--flat2", type=Path, help="a second independent flat run, to show run-to-run divergence")
    args = parser.parse_args()
    cv2.setNumThreads(2)
    rows = []
    for line in (args.run / "sequence.txt").read_text().splitlines():
        fields = line.split()
        prefix = args.run / "cap" / Path(fields[-1]).name.removesuffix("-left.txt")
        rows.append((fields[:-1], str(prefix)))
    pairs = [row for row in rows if row[0][2] in ("native", "wide")]
    assert len(pairs) == 14, "Expected seven native/wide angle pairs"
    for (label, native), (other, wide) in zip(pairs[::2], pairs[1::2]):
        assert label[:2] == other[:2] and label[2] == "native" and other[2] == "wide"
        assert metadata(native) == metadata(wide), "A/B used different retained/native cameras"
        for eye in ("left", "right"):
            a, b = picture(native, eye), picture(wide, eye)
            assert all(np.array_equal(x, y) for x, y in zip(camera(native, eye), camera(wide, eye))), "A/B pose or FOV changed"
            delta = np.abs(a.astype(np.int16) - b.astype(np.int16))
            print(f"Yaw {label[0]} Pitch {label[1]} {eye}: changed={np.any(delta,axis=2).sum()} "
                  f"mean={delta.mean():.6f} max={delta.max()}/255")
    tests = [row for row in rows if row[0][-1] == "test"]
    assert len(tests) == 6, "Expected four alternating-FOV and two identity captures"
    for eye in ("left", "right"):
        for first, repeat in ((0, 2), (1, 3)):
            a, b = tests[first][1], tests[repeat][1]
            assert metadata(a) == metadata(b)
            assert np.array_equal(picture(a, eye), picture(b, eye)), "Same-FOV replay changed pixels"
        a, b = tests[0][1], tests[1][1]
        af, ap = camera(a, eye)
        bf, bp = camera(b, eye)
        assert np.array_equal(ap, bp), "Alternating-FOV pose changed"
        image = picture(a, eye)
        size = image.shape[1], image.shape[0]
        h = intrinsic(bf, size) @ np.linalg.inv(intrinsic(af, size))
        points = np.array([[[size[0] * .25, size[1] * .25], [size[0] * .75, size[1] * .75]]], dtype=np.float32)
        expected = np.linalg.norm(cv2.perspectiveTransform(points, h)-points, axis=2)
        print(f"Alternating FOV {eye}: repeats exact; expected quarter-frame motion {expected.max():.3f}px")
    for _, prefix in tests[4:]:
        left, right = picture(prefix, "left"), picture(prefix, "right")
        assert np.array_equal(left, right), "Identity eyes differ"
        canonical = cv2.resize(picture(prefix, "canonical"), (left.shape[1], left.shape[0]), interpolation=cv2.INTER_LINEAR)
        delta = np.abs(left.astype(np.int16)-canonical.astype(np.int16))
        print(f"Identity: eyes exact, canonical mean={delta.mean():.6f}, max={delta.max()}/255")
        assert delta.max() <= 1, "Identity differs from canonical beyond sampling rounding"
    native = args.run / "guest-audit.txt.native"
    wide = args.run / "guest-audit.txt.wide"
    if native.exists():
        assert native.read_bytes() == wide.read_bytes(), "VR emission changed observed guest state"
        lines = native.read_text().splitlines()
        assert lines, "No extra draw was audited"
        print(f"Emission Guest Parity: {len(lines)} identical boundaries over {len({x.split()[0] for x in lines})} game frames")
    if (args.run / "guest-audit.txt").exists():
        audit(args.run / "guest-audit.txt")
    if args.flat:
        independent(args.flat, args.run / "guest-audit.txt")
        if args.flat2:
            independent(args.flat, args.flat2)

if __name__ == "__main__":
    main()
