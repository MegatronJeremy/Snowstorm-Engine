#!/usr/bin/env python3
"""Tests for hdr-flip-noise.py (#157; no GPU). The end-to-end test needs flip-evaluator and skips without it."""
import importlib.util
import json
from pathlib import Path

import numpy as np
import pytest

_spec = importlib.util.spec_from_file_location("hdr_flip_noise", Path(__file__).resolve().parent / "hdr-flip-noise.py")
hfn = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(hfn)


def test_spread_stats_values():
    s = hfn.spread_stats([0.010, 0.012, 0.014])
    assert s["n"] == 3
    assert s["mean"] == pytest.approx(0.012)
    assert s["stdev"] == pytest.approx(0.002)
    assert s["range"] == pytest.approx(0.004)
    assert s["relRange"] == pytest.approx(0.004 / 0.012)


def test_spread_stats_single_value_has_zero_spread():
    s = hfn.spread_stats([0.5])
    assert s["stdev"] == 0.0 and s["range"] == 0.0


def test_spread_stats_zero_mean_does_not_divide():
    assert hfn.spread_stats([0.0, 0.0])["relRange"] == 0.0


def test_spread_stats_rejects_empty():
    with pytest.raises(ValueError):
        hfn.spread_stats([])


def test_one_repeat_is_a_skip_not_a_pass(tmp_path):
    img = np.ones((8, 8, 4), dtype=np.float32)
    np.save(tmp_path / "ref_hdr.npy", img)
    np.save(tmp_path / "a_hdr.npy", img)
    rc = hfn.main(["--ref", str(tmp_path / "ref"), "--runs", str(tmp_path / "a")])
    assert rc == 2


def test_missing_reference_fails(tmp_path):
    assert hfn.main(["--ref", str(tmp_path / "nope"), "--runs", str(tmp_path / "a"), str(tmp_path / "b")]) == 1


def run_with_stubbed_flip(tmp_path, monkeypatch, results):
    """main() over repeats whose flip_hdr returns `results`, with --json over a spread left by an earlier run."""
    scored = iter(results)
    qb = hfn.load_quality_bench()
    qb.load_hdr = lambda base: np.ones((8, 8, 4), dtype=np.float32)
    qb.flip_hdr = lambda a, b: next(scored)
    monkeypatch.setattr(hfn, "load_quality_bench", lambda: qb)
    out = tmp_path / "s.json"
    out.write_text('{"stdev": 1.0, "range": 1.0}')
    runs = [str(tmp_path / f"r{i}") for i in range(len(results))]
    return hfn.main(["--ref", str(tmp_path / "ref"), "--runs", *runs, "--json", str(out)]), out


@pytest.mark.parametrize("bad", [float("nan"), float("inf")])
def test_non_finite_score_writes_no_spread(tmp_path, monkeypatch, bad):
    rc, out = run_with_stubbed_flip(tmp_path, monkeypatch, [(0.1, {}, 0), (bad, {}, 0), (0.1, {}, 0)])
    assert rc == 2
    assert not out.exists()


def test_non_finite_values_write_no_spread(tmp_path, monkeypatch, capsys):
    rc, out = run_with_stubbed_flip(tmp_path, monkeypatch, [(0.1, {}, 0), (0.1, {}, 0), (0.9, {}, 12)])
    assert rc == 2
    assert not out.exists()
    assert "12 non-finite values" in capsys.readouterr().out


def test_clean_run_replaces_the_earlier_spread(tmp_path, monkeypatch):
    rc, out = run_with_stubbed_flip(tmp_path, monkeypatch, [(0.1, {}, 0), (0.2, {}, 0)])
    assert rc == 0
    assert json.loads(out.read_text())["range"] == pytest.approx(0.1)


def test_end_to_end_spread(tmp_path):
    pytest.importorskip("flip_evaluator")
    rng = np.random.default_rng(1)
    ref = rng.random((64, 96, 4), dtype=np.float32) * 4.0
    np.save(tmp_path / "ref_hdr.npy", ref)
    for i in range(3):
        noisy = ref * (1.0 + 0.02 * (i + 1) * rng.standard_normal(ref.shape).astype(np.float32))
        np.save(tmp_path / f"r{i}_hdr.npy", noisy.astype(np.float32))
    runs = [str(tmp_path / f"r{i}") for i in range(3)]
    assert hfn.main(["--ref", str(tmp_path / "ref"), "--runs", *runs]) == 0
