#!/usr/bin/env python3
"""Does a pixel-perfect 2D camera shimmer while it pans? (#340)

Flies PixelPan.world's camera along camera-paths/pixel-pan.json (a quarter texel per frame in x, an eighth
in y, fixed 60 Hz step), captures consecutive frames headlessly and checks the two halves of the claim:

  1. every reference texel is one flat scale x scale block of screen pixels;
  2. each frame is the previous one translated by exactly the whole texels the snapped camera moved.

    py Scripts/pixel-pan-check.py                        # capture with the Release Runtime, then check
    py Scripts/pixel-pan-check.py --config Debug
    py Scripts/pixel-pan-check.py --width 1366 --height 768   # letterboxed
    py Scripts/pixel-pan-check.py --check-only <dir>     # re-check an earlier capture, no GPU

Frames (.npy), the pose manifest and PNGs of the first two go to Scripts/.pixel-pan/.
Exit 0 pass, 1 shimmer or failed capture, 2 no Runtime build.
"""
import argparse
import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
SCENE = "Projects/Sandbox/assets/scenes/PixelPan.world"
ROUTE = "Projects/Sandbox/assets/camera-paths/pixel-pan.json"
PIXELS_PER_UNIT = 16
REFERENCE_W, REFERENCE_H = 320, 180
BASENAME = "pan"


def texel_image(frame):
    """The reference-resolution image inside an upscaled capture, and how many of its blocks are not flat."""
    h, w = frame.shape[:2]
    scale = min(w // REFERENCE_W, h // REFERENCE_H)
    if scale < 1:
        raise ValueError(f"{w}x{h} is smaller than the {REFERENCE_W}x{REFERENCE_H} reference")
    bw, bh = REFERENCE_W * scale, REFERENCE_H * scale
    # The engine floors the letterbox offset from the displayed bottom, so the top bar takes the odd row.
    left, top = (w - bw) // 2, h - bh - (h - bh) // 2
    blocks = frame[top:top + bh, left:left + bw, :3].reshape(REFERENCE_H, scale, REFERENCE_W, scale, 3)
    texels = blocks[:, 0, :, 0]
    uneven = np.any(blocks != texels[:, None, :, None], axis=(1, 3, 4))
    return texels, int(uneven.sum())


def camera_texel(pose):
    # The reference extents are even, so the camera snaps to whole texels.
    return int(np.floor(pose[0] * PIXELS_PER_UNIT + 0.5)), int(np.floor(pose[1] * PIXELS_PER_UNIT + 0.5))


def mismatched_texels(prev, cur, dx, dy):
    """Texels of `cur` that differ from `prev` seen by a camera moved dx right and dy up (rows run downwards)."""
    h, w = prev.shape[:2]
    ys, xs = slice(max(dy, 0), h + min(dy, 0)), slice(max(-dx, 0), w - max(dx, 0))
    moved = prev[max(-dy, 0):h - max(dy, 0), max(dx, 0):w + min(dx, 0)]
    return int(np.any(cur[ys, xs] != moved, axis=2).sum())


def check_frame_range(indices, first, count):
    """The capture exits 0 even when it dropped frames, so compare what it wrote with what was asked."""
    if list(indices) == list(range(first, first + count)):
        return []
    return [f"asked for {count} frames from {first}, the manifest has {len(indices)}: {list(indices)}"]


def check_sequence(frames):
    """`frames` is [(route frame, camera position, HxWx3+ image)]. Returns the failures, empty on a pass."""
    failures = []
    prev = None
    moved = [0, 0]
    for index, pose, image in frames:
        texels, uneven = texel_image(image)
        if uneven:
            failures.append(f"frame {index}: {uneven} texels are not one flat block")
        cam = camera_texel(pose)
        if prev is not None:
            prev_index, prev_cam, prev_texels = prev
            if index != prev_index + 1:
                failures.append(f"frames {prev_index} and {index} are not consecutive")
            else:
                dx, dy = cam[0] - prev_cam[0], cam[1] - prev_cam[1]
                moved = [moved[0] + abs(dx), moved[1] + abs(dy)]
                # A blank capture matches any translation, so a camera step must also change the image.
                if (dx, dy) != (0, 0) and not mismatched_texels(prev_texels, texels, 0, 0):
                    failures.append(f"frame {index}: the camera moved ({dx}, {dy}) but the image did not change")
                wrong = mismatched_texels(prev_texels, texels, dx, dy)
                if wrong:
                    failures.append(f"frame {index}: {wrong} texels differ from frame {prev_index} "
                                    f"shifted by ({dx}, {dy})")
        prev = (index, cam, texels)
    if 0 in moved:
        failures.append(f"the camera moved {moved} texels over the sequence: nothing was tested on a still axis")
    return failures


def load_frames(out_dir):
    manifest = json.loads((out_dir / f"{BASENAME}_poses.json").read_text())["frames"]
    return [(int(e["frame"]), e["camera"], np.load(out_dir / f"{BASENAME}_f{int(e['frame']):06d}_ldr.npy"))
            for e in sorted(manifest, key=lambda e: e["frame"])]


def capture_command(exe, out_dir, first, count, width, height):
    return [str(exe), "--config.ignore", f"--startup.scene={SCENE}",
            f"--render.resolution.width={width}", f"--render.resolution.height={height}",
            "--camera.path", "--camera.path.fixed", f"--camera.path.file={ROUTE}",
            "--quality.capture.frames=1",  # unused by a sequence, but must be > 0 to arm the capture
            "--quality.capture.at_path_frames=" + ",".join(str(f) for f in range(first, first + count)),
            f"--quality.capture.path={out_dir / BASENAME}"]


def write_pngs(out_dir, frames):
    spec = importlib.util.spec_from_file_location("scc", Path(__file__).resolve().parent / "scene-capture-check.py")
    scc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(scc)
    for index, _, image in frames[:2]:
        scc.write_png(out_dir / f"{BASENAME}_f{index:06d}.png", image)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--config", default="Release")
    parser.add_argument("--first", type=int, default=60, help="first route frame captured")
    parser.add_argument("--count", type=int, default=64, help="consecutive frames captured")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--check-only", type=Path, help="check the capture in this directory")
    args = parser.parse_args()

    out_dir = args.check_only or ROOT / "Scripts" / ".pixel-pan"
    if not args.check_only:
        exe = ROOT / "build" / "Snowstorm-Runtime" / args.config / "Snowstorm-Runtime.exe"
        if not exe.exists():
            print(f"SKIP: {exe} is not built")
            return 2
        out_dir.mkdir(parents=True, exist_ok=True)
        for stale in out_dir.glob(f"{BASENAME}_*"):
            stale.unlink()
        cmd = capture_command(exe, out_dir, args.first, args.count, args.width, args.height)
        print(subprocess.list2cmdline(cmd))
        try:
            code = subprocess.run(cmd, cwd=ROOT, env={**os.environ, "SS_VALIDATION_NONFATAL": "1"},
                                  timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            print(f"FAIL: the capture did not finish in {args.timeout}s")
            return 1
        if code != 0:
            print(f"FAIL: the Runtime exited with {code}")
            return 1

    if not (out_dir / f"{BASENAME}_poses.json").exists():
        print(f"FAIL: no pose manifest in {out_dir}")
        return 1
    frames = load_frames(out_dir)
    write_pngs(out_dir, frames)
    failures = check_sequence(frames)
    if not args.check_only:
        failures += check_frame_range([index for index, _, _ in frames], args.first, args.count)
    for failure in failures:
        print(f"FAIL: {failure}")
    if not failures:
        print(f"PASS: {len(frames)} frames, flat texel blocks and whole-texel translation only ({out_dir})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
