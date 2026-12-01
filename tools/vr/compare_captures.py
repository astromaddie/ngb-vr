#!/usr/bin/env python3
"""Measure a frozen Chapter 1 capture set; images and game data stay outside git.

Needs numpy and opencv-python. Prefixes name <prefix>-left/right.png (or .ppm)
and their .txt camera sidecars. Identity also needs <prefix>-canonical.png.
"""
import argparse
from pathlib import Path

import cv2
import numpy as np


def camera(prefix, eye):
    lines = Path(f"{prefix}-{eye}.txt").read_text().splitlines()
    return tuple(np.array([float(v) for v in next(line for line in lines if line.startswith(key + " ")).split()[1:]])
                 for key in ("fov", "pose"))


def picture(prefix, eye):
    for extension in ("png", "ppm"):
        path = Path(f"{prefix}-{eye}.{extension}")
        if path.exists():
            image = cv2.imread(str(path))
            if image is not None:
                return image
    raise ValueError(f"Missing picture: {prefix}-{eye}")


def intrinsic(fov, size):
    left, right, up, down = np.tan(fov)
    width, height = size
    fx, fy = width / (right - left), height / (up - down)
    return np.array([[fx, 0, -left * fx], [0, fy, up * fy], [0, 0, 1.]])


def rotation(pose):
    x, y, z, w = pose[:4]
    return np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                     [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                     [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])


def matches(first, second):
    sift = cv2.SIFT_create(nfeatures=16000)
    a, da = sift.detectAndCompute(first, None)
    b, db = sift.detectAndCompute(second, None)
    if da is None or db is None:
        raise ValueError("The capture has too few features")
    return np.array([(a[m.queryIdx].pt, b[m.trainIdx].pt)
                     for m, n in cv2.BFMatcher().knnMatch(da, db, k=2)
                     if m.distance < 0.65 * n.distance])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("neutral", "identity", "yaw", "pitch"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--repeat", action="append", default=[])
    args = parser.parse_args()
    cv2.setNumThreads(2)
    left, right = (picture(args.identity, eye) for eye in ("left", "right"))
    size = (left.shape[1], left.shape[0])
    canonical = cv2.resize(picture(args.identity, "canonical"), size, interpolation=cv2.INTER_LINEAR)
    delta = np.abs(left.astype(float) - canonical)
    print(f"Identity: eyes_equal={np.array_equal(left, right)} mean={delta.mean():.6f} max={delta.max():.0f}/255")

    # These regions and the common focal length describe the Chapter 1 cliff check.
    if size != (1728, 1728):
        raise ValueError("The Chapter 1 disparity regions expect 1728x1728 captures")
    common = np.array([[600., 0, 864], [0, 600., 864], [0, 0, 1.]])
    rectified = [cv2.warpPerspective(picture(args.neutral, eye),
                 common @ np.linalg.inv(intrinsic(camera(args.neutral, eye)[0], size)), size)
                 for eye in ("left", "right")]
    pair = matches(*rectified)
    disparity = pair[:, 0] - pair[:, 1]
    keep = (np.abs(disparity[:, 1]) < 1.2) & (np.abs(disparity[:, 0]) < 50)
    pair, disparity = pair[keep], disparity[keep]
    print(f"Stereo: matches={len(pair)} positive={np.mean(disparity[:, 0] > 0):.5f} vertical_rms={np.sqrt(np.mean(disparity[:, 1]**2)):.3f}px")
    for name, region in (("Near Ground", pair[:, 0, 1] > 1120),
                         ("Distant Cliffs", (pair[:, 0, 1] > 450) & (pair[:, 0, 1] < 850))):
        print(f"{name}: matches={sum(region)} median_disparity={np.median(disparity[region, 0]):.3f}px")

    axes = np.diag([1., -1., -1.])  # OpenXR camera axes to image camera axes
    for eye in ("left", "right"):
        base = picture(args.neutral, eye)
        fov, pose = camera(args.neutral, eye)
        for label, prefix in [("Yaw", args.yaw), ("Pitch", args.pitch)] + [("Repeat", p) for p in args.repeat]:
            image = picture(prefix, eye)
            new_fov, new_pose = camera(prefix, eye)
            h = intrinsic(new_fov, size) @ axes @ rotation(new_pose).T @ rotation(pose) @ axes @ np.linalg.inv(intrinsic(fov, size))
            pair = matches(base, image)
            predicted = cv2.perspectiveTransform(pair[:, 0].astype(np.float32).reshape(-1, 1, 2), h).reshape(-1, 2)
            error = np.linalg.norm(predicted - pair[:, 1], axis=1)
            keep = error < 3
            shift = np.median((pair[:, 1] - pair[:, 0])[keep], axis=0)
            print(f"{label} {eye}: exact={np.array_equal(base, image)} matches={len(pair)} inliers={sum(keep)} median={np.median(error[keep]):.3f}px p95={np.percentile(error[keep], 95):.3f}px shift=({shift[0]:.3f},{shift[1]:.3f})px fov_delta={np.max(np.abs(new_fov-fov))*180/np.pi:.5f}deg")


if __name__ == "__main__":
    main()
