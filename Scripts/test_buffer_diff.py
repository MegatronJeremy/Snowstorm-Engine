#!/usr/bin/env python3
"""buffer-diff.py on synthetic images (no GPU): tolerances, file loading, error map and gate exit codes."""
import importlib.util
from pathlib import Path

import numpy as np
import pytest

_spec = importlib.util.spec_from_file_location("bd", Path(__file__).resolve().parent / "buffer-diff.py")
bd = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bd)


def _grey(value=128, h=96, w=128):
    return np.full((h, w, 3), value, dtype=np.uint8)


def _save(path, img):
    np.save(path, np.dstack([img, np.full(img.shape[:2], 255, dtype=np.uint8)]))
    return str(path)


def test_identical_images_have_zero_error():
    s = bd.diff_stats(_grey().astype(float), _grey().astype(float), 32)
    assert s["global"] == 0.0 and s["local"] == 0.0


def test_hot_spot_passes_global_and_fails_local(tmp_path):
    test = _grey()
    test[32:64, 64:96] += 20
    s = bd.diff_stats(_grey().astype(float), test.astype(float), 32)
    assert s["global"] <= bd.DEFAULT_GLOBAL_TOL
    assert s["local"] > bd.DEFAULT_LOCAL_TOL
    assert s["local"] == pytest.approx(20 / 255)
    assert s["tile_xy"] == (64, 32)
    assert bd.main(["compare", _save(tmp_path / "g.npy", _grey()), _save(tmp_path / "t.npy", test)]) == 1


def test_a_stale_error_map_is_removed(tmp_path):
    stale = tmp_path / "error.png"
    stale.write_bytes(b"old")
    golden = _save(tmp_path / "g.npy", _grey())
    assert bd.main(["compare", golden, _save(tmp_path / "small.npy", _grey(h=48)), "--map", str(stale)]) == 1
    assert not stale.exists()


def test_edge_tiles_average_only_their_own_pixels():
    err = np.zeros((5, 7))
    err[4, 6] = 1.0  # alone in the bottom-right block of one pixel
    assert bd.tile_means(err, 2).max() == 1.0


def test_compare_exit_codes(tmp_path):
    golden = _save(tmp_path / "golden.npy", _grey())
    spot = _grey()
    spot[:16, :16] = 255
    assert bd.main(["compare", golden, golden]) == 0
    assert bd.main(["compare", golden, _save(tmp_path / "spot.npy", spot), "--global-tol", "1"]) == 1
    assert bd.main(["compare", golden, _save(tmp_path / "shift.npy", _grey(132)), "--local-tol", "1"]) == 1
    assert bd.main(["compare", golden, _save(tmp_path / "small.npy", _grey(h=48))]) == 1
    assert bd.main(["compare", golden, str(tmp_path / "missing.npy")]) == 2


def test_compare_reads_an_npz_golden_and_refuses_hdr(tmp_path):
    np.savez_compressed(tmp_path / "golden.npz", rgb=_grey())
    assert bd.main(["compare", str(tmp_path / "golden.npz"), _save(tmp_path / "t.npy", _grey())]) == 0
    np.save(tmp_path / "hdr.npy", np.zeros((96, 128, 4), dtype=np.float16))
    assert bd.main(["compare", str(tmp_path / "golden.npz"), str(tmp_path / "hdr.npy")]) == 2


def test_error_map_is_written_and_localised(tmp_path):
    pytest.importorskip("flip_evaluator")
    test = _grey().astype(float)
    test[:32, :32] = 255
    mean, colour = bd.flip_map(_grey().astype(float), test)
    assert mean > 0 and colour.shape == (96, 128, 3)
    assert colour[8:24, 8:24].sum(axis=2).mean() > colour[64:, 96:].sum(axis=2).mean()
    spot = test.astype(np.uint8)
    out = tmp_path / "maps" / "error.png"
    bd.main(["compare", _save(tmp_path / "g.npy", _grey()), _save(tmp_path / "s.npy", spot), "--map", str(out)])
    assert out.read_bytes().startswith(b"\x89PNG")


def _fake_capture(monkeypatch, tmp_path, image, device="Test GPU"):
    seen = []

    def run_capture(env, *_args, **_kwargs):
        seen.append(env)
        return image, device

    monkeypatch.setattr(bd.qb, "run_capture", run_capture)
    monkeypatch.setattr(bd, "SCRIPTS", tmp_path / "Scripts")
    exe = tmp_path / "build" / "Snowstorm-Runtime" / "Debug" / "Snowstorm-Runtime.exe"
    exe.parent.mkdir(parents=True)
    exe.write_bytes(b"")
    (tmp_path / "Scripts").mkdir()
    return seen


def test_gate_skips_without_golden_then_passes_and_fails(monkeypatch, tmp_path):
    image = _grey().astype(float)
    seen = _fake_capture(monkeypatch, tmp_path, image)
    assert bd.main(["gate", "--viewpoint", "atrium"]) == 2
    assert [e["SS_RENDER_DEBUGVIEW"] for e in seen] == ["2", "3", "7"]
    assert seen[0]["SS_RENDER_AO_RAYS"] == "16"
    assert bd.main(["gate", "--viewpoint", "atrium", "--update-golden"]) == 0
    assert bd.main(["gate", "--viewpoint", "atrium"]) == 0
    image[:32, :32] = 0
    assert bd.main(["gate", "--viewpoint", "atrium", "--only", "ao"]) == 1


def test_gate_without_ray_tracing_is_a_skip(monkeypatch, tmp_path):
    _fake_capture(monkeypatch, tmp_path, None, bd.qb.RT_UNSUPPORTED)
    assert bd.main(["gate", "--only", "gi"]) == 2
