"""self-stability.py on synthetic sequences with a known answer."""
import importlib.util
import json
from pathlib import Path

import numpy as np
import pytest

_spec = importlib.util.spec_from_file_location("self_stability", Path(__file__).with_name("self-stability.py"))
ss = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ss)

H, W = 24, 32
Z = 0.95  # about 2 units from a near=0.1, far=1000 camera


def noise(seed=0, h=H, w=W):
    return np.random.default_rng(seed).random((h, w, 3)).astype(np.float32)


def motion(dx=0.0, dy=0.0, z=Z, h=H, w=W):
    mv = np.zeros((h, w, 4), dtype=np.float32)
    mv[..., 0] = dx / w
    mv[..., 1] = dy / h
    mv[..., 2] = z
    return mv


def mean_residual(prev, cur, mv, prev_mv=None):
    diff, valid = ss.residual(prev, cur, mv, mv if prev_mv is None else prev_mv)
    return float(diff[valid].mean()), valid


def test_static_sequence_is_exactly_stable():
    mean, valid = mean_residual(noise(), noise(), motion())
    assert mean == 0.0
    assert valid.all()


def test_known_shift_is_explained_by_motion():
    prev = noise()
    cur = np.roll(prev, (1, 3), axis=(0, 1))  # content moved 3 px right, 1 px down
    mean, valid = mean_residual(prev, cur, motion(dx=3, dy=1))
    assert mean < 1e-6
    assert not valid[:, :3].any() and not valid[:1].any()  # came from off screen
    assert valid[1:, 3:].all()
    # The same pair with the motion ignored is far from stable.
    assert mean_residual(prev, cur, motion())[0] > 0.05


def test_flicker_is_measured():
    base = np.full((H, W, 3), 1.0, dtype=np.float32)
    mean, _ = mean_residual(base, base * 3.0, motion())
    assert mean == pytest.approx(0.75 - 0.5, abs=1e-5)  # L/(1+L) of 3 and of 1


def test_disocclusion_is_excluded():
    prev = noise()
    cur = prev.copy()
    cur[8:16, 8:16] = noise(1)[8:16, 8:16]  # newly revealed background, further away
    prev_mv = motion()
    prev_mv[8:16, 8:16, 2] = 0.9  # an occluder was there
    mean, valid = mean_residual(prev, cur, motion(), prev_mv)
    assert mean == 0.0
    assert not valid[8:16, 8:16].any()
    assert valid.sum() == H * W - 64


def test_sky_is_excluded_and_never_lends_its_velocity():
    mv = motion(dx=2)
    mv[:, :16] = 0.0  # cleared texels: no geometry
    _, valid = mean_residual(noise(), noise(), mv)
    assert not valid[:, :16].any()
    assert (ss.closest_velocity(mv[..., :2], mv[..., 2])[:, 16, 0] == np.float32(2 / W)).all()


def test_fp16_depth_step_is_not_disocclusion():
    far_z = np.float16(0.998)  # about 50 units, where one fp16 step is over 20% of the distance
    prev_z = np.nextafter(far_z, np.float16(0))
    _, valid = mean_residual(noise(), noise(), motion(z=far_z), motion(z=prev_z))
    assert valid.all()


def test_low_resolution_colour_uses_uv_motion():
    prev = noise(h=H // 2, w=W // 2)
    cur = np.roll(prev, 1, axis=1)  # one low-res texel is two full-res pixels
    mean, _ = mean_residual(prev, cur, motion(dx=2))
    assert mean < 1e-6


def write_capture(root, colors, jitter=(0.0, 0.0), numbers=None):
    frames = []
    for i, color in enumerate(colors):
        number = i if numbers is None else numbers[i]
        rgba = np.dstack([color, np.ones(color.shape[:2])]).astype(np.float16)
        np.save(root / f"{i}_lr.npy", rgba)
        np.save(root / f"{i}_mv.npy", motion().astype(np.float16))
        frames.append({"frame": number, "jitter_ndc": list(jitter),
                       "lr": {"file": f"{i}_lr.npy"}, "mv": {"file": f"{i}_mv.npy"}})
    (root / "manifest.json").write_text(json.dumps({"format": "snowstorm-sr-dataset-v1", "frames": frames}))


def test_evaluate_skips_black_and_gapped_pairs(tmp_path):
    black = np.zeros((H, W, 3))
    write_capture(tmp_path, [black, noise(), noise(), noise()], numbers=[0, 1, 2, 7])
    result = ss.evaluate(tmp_path)
    assert [p["frame"] for p in result["pairs"]] == [2]
    assert [s["frame"] for s in result["skipped"]] == [1, 7]
    assert result["summary"]["mean"] == 0.0


def test_motion_is_reported_and_parked_pairs_are_counted(tmp_path, capsys):
    write_capture(tmp_path, [noise(0), noise(1), noise(2)])
    moving = motion(dx=3, dy=4)
    moving[:, :16] = 0.0  # sky does not dilute the mean
    np.save(tmp_path / "2_mv.npy", moving.astype(np.float16))
    out = tmp_path / "result.json"
    assert ss.main([str(tmp_path), "--json", str(out)]) == 0
    result = json.loads(out.read_text())
    assert [p["motionPx"] for p in result["pairs"]] == pytest.approx([0.0, 5.0], abs=1e-2)
    assert result["summary"]["staticPairs"] == 1
    assert result["summary"]["motionPx"] == pytest.approx(2.5, abs=1e-2)
    assert "motion: mean 2.50" in capsys.readouterr().out


def test_cli_writes_json(tmp_path, capsys):
    write_capture(tmp_path, [noise(0), noise(1)])
    out = tmp_path / "result.json"
    assert ss.main([str(tmp_path), "--json", str(out)]) == 0
    assert json.loads(out.read_text())["summary"]["mean"] > 0.05
    assert "1 frame pairs" in capsys.readouterr().out


@pytest.mark.parametrize("kwargs, why", [({"jitter": (0.01, 0.0)}, "jitter"), ({"numbers": [0, 0]}, "two captures")])
def test_cli_skips_a_capture_it_cannot_measure(tmp_path, capsys, kwargs, why):
    write_capture(tmp_path, [noise(), noise()], **kwargs)
    assert ss.main([str(tmp_path)]) == 2
    assert why in capsys.readouterr().out
