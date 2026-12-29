#!/usr/bin/env python3
"""Self temporal stability (shimmer) of a dataset.export sequence, no reference needed (#153).

Frame N-1 is reprojected into frame N by the engine's motion vectors, and the difference left on
non-disoccluded pixels is change that motion does not explain (the occlusion-masked warping error of
Lai et al., ECCV 2018). Usage, inputs and what the number covers: Scripts/README.md.

Exit: 0 measured, 2 nothing measurable (bad or missing capture). There is no threshold to fail.
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
STATIC_PX = 0.01  # a pair whose mean motion is below this did not move


def compress_luma(rgb):
    """HDR RGB to [0, 1) luminance, so a few bright texels cannot dominate the mean."""
    lum = np.maximum(np.asarray(rgb, dtype=np.float32)[..., :3] @ LUMA, 0.0)
    return lum / (1.0 + lum)


def linear_depth(z, near, far):
    """View distance from a [0, 1] perspective depth (perspectiveRH_ZO), as TemporalResolve does."""
    return near * far / np.maximum(far - np.asarray(z, dtype=np.float32) * (far - near), 1e-6)


def resample_nearest(a, h, w):
    """Nearest-texel resample. Motion vectors are in UV, so their values survive a size change."""
    if a.shape[:2] == (h, w):
        return a
    ys = ((np.arange(h) + 0.5) * a.shape[0] / h).astype(int)
    xs = ((np.arange(w) + 0.5) * a.shape[1] / w).astype(int)
    return a[ys[:, None], xs[None, :]]


def _shifted(a, dy, dx):
    """a[y + dy, x + dx] with edge clamping."""
    h, w = a.shape[:2]
    return a[np.clip(np.arange(h) + dy, 0, h - 1)[:, None], np.clip(np.arange(w) + dx, 0, w - 1)[None, :]]


def closest_velocity(velocity, z):
    """Velocity of the nearest-depth texel in each 3x3, so silhouettes reproject with the foreground.

    Depth 0 is the cleared value (no geometry), so it never wins.
    """
    depth = np.where(z > 0.0, z, np.inf)
    best_depth = depth.copy()
    best = velocity.copy()
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            d = _shifted(depth, dy, dx)
            closer = d < best_depth
            best_depth = np.where(closer, d, best_depth)
            best = np.where(closer[..., None], _shifted(velocity, dy, dx), best)
    return best


def slope(lin):
    """Per-pixel linear-depth slope (x, y): the smaller one-sided difference, so a silhouette
    neighbour cannot widen the tolerance."""
    gx = np.minimum(np.abs(_shifted(lin, 0, 1) - lin), np.abs(lin - _shifted(lin, 0, -1)))
    gy = np.minimum(np.abs(_shifted(lin, 1, 0) - lin), np.abs(lin - _shifted(lin, -1, 0)))
    return gx, gy


def depth_quantum(z, near, far):
    """Linear-depth size of one fp16 step at z: a smaller depth difference is not observable."""
    step = np.spacing(np.asarray(z, dtype=np.float16)).astype(np.float32)
    return np.abs(linear_depth(np.minimum(z + step, 1.0), near, far) - linear_depth(z, near, far))


def bilinear(img, x, y):
    """Sample a 2D array at pixel-centre coordinates that are already inside it."""
    h, w = img.shape
    x0 = np.clip(np.floor(x).astype(int), 0, max(w - 2, 0))
    y0 = np.clip(np.floor(y).astype(int), 0, max(h - 2, 0))
    x1 = np.minimum(x0 + 1, w - 1)
    y1 = np.minimum(y0 + 1, h - 1)
    fx = x - x0
    fy = y - y0
    top = img[y0, x0] * (1 - fx) + img[y0, x1] * fx
    bottom = img[y1, x0] * (1 - fx) + img[y1, x1] * fx
    return top * (1 - fy) + bottom * fy


def residual(prev_color, color, mv, prev_mv, near=0.1, far=1000.0, depth_tol=0.02):
    """Per-pixel |luma(N) - luma(N-1 reprojected)| and the mask of pixels where that is meaningful.

    color and prev_color are (h, w, 3+) linear HDR. mv and prev_mv are (H, W, 3+) with .xy =
    curr_uv - prev_uv and .z = depth. A pixel is excluded when it has no geometry, reprojects off
    screen, or its depth disagrees with frame N-1 (disocclusion).
    """
    h, w = color.shape[:2]
    mv = resample_nearest(np.asarray(mv, dtype=np.float32), h, w)
    prev_z = resample_nearest(np.asarray(prev_mv, dtype=np.float32), h, w)[..., 2]
    z = mv[..., 2]
    velocity = closest_velocity(mv[..., :2], z)

    ys, xs = np.mgrid[0:h, 0:w].astype(np.float32)
    px = xs - velocity[..., 0] * w
    py = ys - velocity[..., 1] * h
    # A thousandth of a texel of slack keeps float noise from rejecting the border of a static frame.
    valid = (px >= -1e-3) & (px <= w - 1 + 1e-3) & (py >= -1e-3) & (py <= h - 1 + 1e-3)
    px = np.clip(np.nan_to_num(px), 0, w - 1)
    py = np.clip(np.nan_to_num(py), 0, h - 1)

    near_x = np.rint(px).astype(int)
    near_y = np.rint(py).astype(int)
    hist_z = prev_z[near_y, near_x]
    lin = linear_depth(z, near, far)
    gx, gy = slope(lin)
    tolerance = (depth_tol * lin + gx * np.abs(velocity[..., 0]) * w + gy * np.abs(velocity[..., 1]) * h
                 + depth_quantum(z, near, far) + depth_quantum(hist_z, near, far))
    valid &= (z > 0.0) & (hist_z > 0.0) & (np.abs(lin - linear_depth(hist_z, near, far)) <= tolerance)

    diff = np.abs(compress_luma(color) - bilinear(compress_luma(prev_color), px, py))
    valid &= np.isfinite(diff)
    return np.where(valid, diff, 0.0), valid


def motion_px(mv, h, w):
    """Mean motion in colour pixels over the geometry pixels, which the mask of residual() includes."""
    mv = resample_nearest(np.asarray(mv, dtype=np.float32), h, w)
    length = np.hypot(mv[..., 0] * w, mv[..., 1] * h)[mv[..., 2] > 0.0]
    return float(length[np.isfinite(length)].mean())


def load_sequence(root):
    """Manifest frames in capture order. Raises ValueError on a capture this cannot measure."""
    path = Path(root) / "manifest.json"
    if not path.is_file():
        raise ValueError(f"no manifest.json in {root}")
    frames = json.loads(path.read_text()).get("frames", [])
    if len(frames) < 2:
        raise ValueError("need at least two frames")
    indices = [f["frame"] for f in frames]
    if len(set(indices)) != len(indices):
        raise ValueError("the manifest holds two captures (repeated frame numbers): export into an empty directory")
    if any(any(abs(j) > 0.0 for j in f.get("jitter_ndc", (0.0, 0.0))) for f in frames):
        raise ValueError("colour is jittered, so the residual would measure the jitter: capture with dataset.jitter=0")
    return sorted(frames, key=lambda f: f["frame"])


def evaluate(root, near=0.1, far=1000.0, depth_tol=0.02):
    """Residual statistics for every adjacent pair of the capture, plus their means."""
    root = Path(root)
    frames = load_sequence(root)

    def load(frame):
        return tuple(np.load(root / frame[key]["file"]).astype(np.float32) for key in ("lr", "mv"))

    pairs = []
    skipped = []
    previous = load(frames[0])
    for before, frame in zip(frames, frames[1:]):
        current = load(frame)
        (prev_color, prev_mv), (color, mv) = previous, current
        previous = current
        index = frame["frame"]
        if index != before["frame"] + 1 or color.shape != prev_color.shape:
            skipped.append({"frame": index, "why": "not adjacent to the previous frame at the same size"})
            continue
        # The engine emits black frames before the first present, which would read as perfectly stable.
        if not prev_color[..., :3].any() or not color[..., :3].any():
            skipped.append({"frame": index, "why": "black frame"})
            continue
        diff, valid = residual(prev_color, color, mv, prev_mv, near, far, depth_tol)
        if not valid.any():
            skipped.append({"frame": index, "why": "no comparable pixel"})
            continue
        values = diff[valid]
        pairs.append({"frame": index, "motionPx": motion_px(mv, *color.shape[:2]), "mean": float(values.mean()), "p95": float(np.percentile(values, 95)),
                      "coverage": float(valid.mean())})
    if not pairs:
        raise ValueError("no frame pair could be measured")
    summary = {key: float(np.mean([p[key] for p in pairs])) for key in ("mean", "p95", "coverage", "motionPx")}
    summary["staticPairs"] = sum(p["motionPx"] < STATIC_PX for p in pairs)
    summary["worstFrame"] = max(pairs, key=lambda p: p["mean"])["frame"]
    return {"near": near, "far": far, "depthTol": depth_tol, "summary": summary, "pairs": pairs, "skipped": skipped}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dataset", help="a dataset.export directory (holds manifest.json)")
    ap.add_argument("--near", type=float, default=0.1, help="camera near plane (default: Sponza.world)")
    ap.add_argument("--far", type=float, default=1000.0, help="camera far plane (default: Sponza.world)")
    ap.add_argument("--depth-tol", type=float, default=0.02,
                    help="relative depth difference counted as disocclusion (default: render.rt.depth_reject)")
    ap.add_argument("--json", help="also write the result to this file")
    args = ap.parse_args(argv)

    try:
        result = evaluate(args.dataset, args.near, args.far, args.depth_tol)
    except (ValueError, KeyError, OSError) as error:
        print(f"SKIP: {error}")
        return 2

    s = result["summary"]
    print(f"{len(result['pairs'])} frame pairs, {len(result['skipped'])} skipped, "
          f"{s['coverage']:.1%} of pixels compared")
    print(f"shimmer (compressed luma, 0..1): mean {s['mean']:.5f}  p95 {s['p95']:.5f}  worst frame {s['worstFrame']}")
    print(f"motion: mean {s['motionPx']:.3f} px per pair, {s['staticPairs']} pairs with none")
    if args.json:
        Path(args.json).write_text(json.dumps(result, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
