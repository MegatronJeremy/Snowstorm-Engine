#!/usr/bin/env python3
"""Golden compare of the isolated AO, reflection and GI buffers, with global and local tolerances (#153).

A regression in one effect can be invisible in the lit frame and obvious in its buffer. Two numbers gate
each comparison, both on the absolute per-pixel error (mean over RGB, range 0..1):

  global  the mean over the whole image: a broad shift, such as a changed AO intensity.
  local   the worst mean over any --tile x --tile block: a hot spot that the global mean averages away.

FLIP is reported and written as an error map (magma, brighter is worse). It does not gate, so the verdict
does not depend on whether flip-evaluator is installed.

    py Scripts/buffer-diff.py compare golden.npz test_ldr.npy [--map error.png]   # offline, no GPU
    py Scripts/buffer-diff.py gate                        # capture every buffer, compare to goldens
    py Scripts/buffer-diff.py gate --only ao --viewpoint floor
    py Scripts/buffer-diff.py gate --update-golden        # after LOOKING at the PNGs in Scripts/.buffer-diff

Inputs are 8-bit images: a capture's <base>_ldr.npy, or a golden .npz with an 'rgb' array.
Exit 0 pass, 1 past a tolerance, size mismatch or failed capture, 2 nothing compared for some buffer.
"""
import argparse
import importlib.util
import sys
from pathlib import Path

import numpy as np

SCRIPTS = Path(__file__).resolve().parent
DEFAULT_GLOBAL_TOL = 0.01
DEFAULT_LOCAL_TOL = 0.05
DEFAULT_TILE = 32
MAX_FRAMES = 200  # capture offset from steady state, as quality-bench's real-time techniques

# render.debugview shows the buffer itself. Each needs its effect on, or the view falls back to the lit frame.
BUFFERS = {
    # View 2 is the raw trace, whose noise rotates with the frame number since launch. 16 rays (the maximum)
    # keep that difference between two launches under the tolerances.
    "ao": {"SS_RENDER_AO_MODE": "2", "SS_RENDER_DEBUGVIEW": "2", "SS_RENDER_AO_RAYS": "16"},
    "refl": {"SS_RENDER_REFLECTIONS_MODE": "2", "SS_RENDER_DEBUGVIEW": "3"},
    # 7 is the denoised GI. View 6 is the raw 1-ray buffer, whose noise a tile tolerance would pick up.
    "gi": {"SS_RENDER_GI_MODE": "2", "SS_RENDER_DEBUGVIEW": "7"},
}


def _load_script(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), SCRIPTS / f"{name}.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


qb = _load_script("quality-bench")
write_png = _load_script("scene-capture-check").write_png


def load_image(path):
    """HxWx3 float in 0..255 from a .npy capture or a .npz golden. HDR (float) data is refused."""
    data = np.load(path)
    if isinstance(data, np.lib.npyio.NpzFile):
        data = data["rgb"]
    if data.dtype != np.uint8:
        raise ValueError(f"{path}: expected an 8-bit image, got {data.dtype} (HDR captures are not buffers)")
    if data.ndim != 3 or data.shape[2] < 3:
        raise ValueError(f"{path}: expected HxWx3 or HxWx4, got {data.shape}")
    return data[..., :3].astype(np.float64)


def tile_means(err, tile):
    """Mean of `err` (HxW) over each tile x tile block. Edge blocks average only the pixels they hold."""
    rows = np.arange(0, err.shape[0], tile)
    cols = np.arange(0, err.shape[1], tile)
    sums = np.add.reduceat(np.add.reduceat(err, rows, axis=0), cols, axis=1)
    heights = np.diff(np.append(rows, err.shape[0]))
    widths = np.diff(np.append(cols, err.shape[1]))
    return sums / np.outer(heights, widths)


def diff_stats(golden, test, tile):
    """Global and worst-tile mean absolute error of two equal-sized 0..255 RGB images, in 0..1."""
    err = np.abs(golden[..., :3] - test[..., :3]).mean(axis=2) / 255.0
    tiles = tile_means(err, tile)
    row, col = np.unravel_index(int(np.argmax(tiles)), tiles.shape)
    return {"global": float(err.mean()), "local": float(tiles[row, col]),
            "tile_xy": (int(col) * tile, int(row) * tile)}


def flip_map(golden, test):
    """(mean FLIP, HxWx3 magma error map in 0..255), or (None, None) without flip-evaluator."""
    mean = qb.flip(golden, test)  # loads (or installs) the pinned flip-evaluator
    if mean is None:
        return None, None
    fe = qb._FLIP_STATE["fn"]
    ref = np.ascontiguousarray(golden[..., :3] / 255.0, dtype=np.float32)
    cur = np.ascontiguousarray(test[..., :3] / 255.0, dtype=np.float32)
    colour, _, _ = fe.evaluate(ref, cur, "LDR")
    return mean, np.round(colour * 255.0)


def check(label, golden, test, args, map_path):
    """Compare one pair, print the numbers, write the error map. True when both tolerances hold."""
    if map_path:
        Path(map_path).unlink(missing_ok=True)  # a map from an earlier run would pass for this one
    if golden.shape != test.shape:
        print(f"  {label}: FAIL size {test.shape} != golden {golden.shape}")
        return False
    s = diff_stats(golden, test, args.tile)
    mean, colour = flip_map(golden, test)
    if colour is not None and map_path:
        Path(map_path).parent.mkdir(parents=True, exist_ok=True)
        write_png(map_path, colour)
    ok = s["global"] <= args.global_tol and s["local"] <= args.local_tol
    flip_s = f"FLIP={mean:.4f}" if mean is not None else "FLIP=n/a (no error map)"
    print(f"  {label}: {'ok' if ok else 'FAIL'}  global={s['global']:.4f} (max {args.global_tol})  "
          f"local={s['local']:.4f} (max {args.local_tol}) at tile x,y={s['tile_xy']}  {flip_s}")
    return ok


def run_compare(args):
    try:
        golden, test = load_image(args.golden), load_image(args.test)
    except (OSError, KeyError, ValueError) as e:
        print(f"SKIP: nothing compared: {e}")
        return 2
    return 0 if check(Path(args.test).name, golden, test, args, args.map) else 1


def gate_one(args, buffer, viewpoint, exe, layer_path):
    """Capture one buffer at one viewpoint. Returns 0 pass or golden written, 1 fail, 2 not compared."""
    label = f"{viewpoint}__{buffer}"
    out_dir = SCRIPTS / ".buffer-diff"
    out_dir.mkdir(exist_ok=True)
    env = {**BUFFERS[buffer], **qb.camera_env(qb.VIEWPOINTS[viewpoint])}
    img, device = qb.run_capture(env, out_dir / label, 0, exe, SCRIPTS.parent, args.timeout, layer_path,
                                 args.scene, max_frames=MAX_FRAMES)
    if img is None:
        print(f"  {label}: {'SKIP needs ray tracing' if device == qb.RT_UNSUPPORTED else 'FAIL no capture'}")
        return 2 if device == qb.RT_UNSUPPORTED else 1
    img = np.round(np.clip(img[..., :3], 0, 255))
    write_png(out_dir / f"{label}.png", img)

    golden = SCRIPTS / "buffer-golden" / qb.device_slug(device) / f"{label}.npz"
    if args.update_golden:
        golden.parent.mkdir(parents=True, exist_ok=True)
        np.savez_compressed(golden, rgb=img.astype(np.uint8))
        print(f"  {label}: golden written to {golden}")
        return 0
    if not golden.exists():
        print(f"  {label}: SKIP no golden for adapter '{device}' ({golden})")
        return 2
    return 0 if check(label, load_image(golden), img, args, out_dir / f"{label}_flip.png") else 1


def run_gate(args):
    exe = SCRIPTS.parent / args.build_dir / f"Snowstorm-Runtime/{args.config}/Snowstorm-Runtime.exe"
    if not exe.exists():
        print(f"FAIL: executable not found at {exe} (build first, or check --config)")
        return 1
    layer_path = SCRIPTS.parent / "vcpkg" / "installed" / args.triplet / "bin"
    buffers = [args.only] if args.only else list(BUFFERS)
    viewpoints = [args.viewpoint] if args.viewpoint else list(qb.VIEWPOINTS)
    codes = [gate_one(args, b, v, exe, layer_path) for v in viewpoints for b in buffers]
    code = 1 if 1 in codes else 2 if 2 in codes else 0
    print(f"=== {['PASS', 'FAIL', 'SKIP (not every buffer was compared)'][code]} ===")
    return code


def main(argv=None):
    tolerances = argparse.ArgumentParser(add_help=False)
    tolerances.add_argument("--global-tol", type=float, default=DEFAULT_GLOBAL_TOL)
    tolerances.add_argument("--local-tol", type=float, default=DEFAULT_LOCAL_TOL)
    tolerances.add_argument("--tile", type=int, default=DEFAULT_TILE, help="Local tolerance block size in pixels")

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    cmp_ap = sub.add_parser("compare", parents=[tolerances], help="Compare two image files (no GPU)")
    cmp_ap.add_argument("golden")
    cmp_ap.add_argument("test")
    cmp_ap.add_argument("--map", help="Write the FLIP error map PNG here")
    gate = sub.add_parser("gate", parents=[tolerances], help="Capture the buffers and compare to goldens")
    gate.add_argument("--only", choices=list(BUFFERS))
    gate.add_argument("--viewpoint", choices=list(qb.VIEWPOINTS))
    gate.add_argument("--scene", default=qb.DEFAULT_SCENE)
    gate.add_argument("--config", default="Debug")
    gate.add_argument("--build-dir", default="build")
    gate.add_argument("--triplet", default="x64-windows")
    gate.add_argument("--timeout", type=int, default=300)
    gate.add_argument("--update-golden", action="store_true")
    args = ap.parse_args(argv)
    if args.tile < 1:
        ap.error("--tile must be at least 1")
    return run_compare(args) if args.command == "compare" else run_gate(args)


if __name__ == "__main__":
    sys.exit(main())
