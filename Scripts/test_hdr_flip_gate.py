#!/usr/bin/env python3
"""Tests for hdr-flip-gate.py (#157; no GPU, no flip-evaluator)."""
import importlib.util
import json
from pathlib import Path

import pytest

_spec = importlib.util.spec_from_file_location("hdr_flip_gate", Path(__file__).resolve().parent / "hdr-flip-gate.py")
g = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(g)


def put(d, name, **rec):
    d.mkdir(exist_ok=True)
    (d / f"{name}.json").write_text(json.dumps(rec))


def test_tolerance_is_widest_of_sigma_range_floor():
    s = {"n": 3, "stdev": 0.002, "range": 0.004}
    assert g.tolerance_from_spread(s) == pytest.approx(0.006)
    assert g.tolerance_from_spread(s, sigmas=1) == pytest.approx(0.004)
    assert g.tolerance_from_spread(s, floor=0.01) == pytest.approx(0.01)


def test_tolerance_rejects_single_repeat():
    with pytest.raises(ValueError):
        g.tolerance_from_spread({"n": 1, "stdev": 0.0, "range": 0.0})


def test_compare_verdicts_and_skips():
    base = {"a": {"flipHdr": 0.10}, "b": {"flipHdr": 0.10}, "c": {"flipHdr": 0.10}, "d": {}}
    cur = {"a": {"flipHdr": 0.105}, "b": {"flipHdr": 0.12}, "c": {"flipHdr": 0.05}, "d": {"flipHdr": 0.1}}
    rows, skipped = g.compare(base, cur, 0.01)
    assert {r[0]: r[4] for r in rows} == {"a": "ok", "b": "regression", "c": "improved"}
    assert skipped == ["d"]


def test_nan_is_skipped():
    rows, skipped = g.compare({"a": {"flipHdr": float("nan")}}, {"a": {"flipHdr": 0.1}}, 0.01)
    assert rows == [] and skipped == ["a"]


def run(tmp_path, base, cur, *extra):
    return g.main(["--baseline", str(tmp_path / "base"), "--current", str(tmp_path / "cur"), *extra])


def test_regression_exits_1_and_within_exits_0(tmp_path):
    put(tmp_path / "base", "x", flipHdr=0.10)
    put(tmp_path / "cur", "x", flipHdr=0.13)
    assert run(tmp_path, 0, 0, "--tolerance", "0.01") == 1
    assert run(tmp_path, 0, 0, "--tolerance", "0.05") == 0


def test_no_tolerance_source_never_passes(tmp_path):
    put(tmp_path / "base", "x", flipHdr=0.10)
    put(tmp_path / "cur", "x", flipHdr=0.10)
    assert run(tmp_path, 0, 0) == 2


def test_nothing_compared_is_a_skip(tmp_path):
    put(tmp_path / "base", "x", psnr=30)
    put(tmp_path / "cur", "x", psnr=30)
    assert run(tmp_path, 0, 0, "--tolerance", "0.01") == 2


def test_spread_file_drives_tolerance(tmp_path):
    put(tmp_path / "base", "x", flipHdr=0.10)
    put(tmp_path / "cur", "x", flipHdr=0.102)
    sp = tmp_path / "s.json"
    sp.write_text(json.dumps({"n": 3, "stdev": 0.001, "range": 0.002}))
    assert run(tmp_path, 0, 0, "--spread", str(sp)) == 0
    sp.write_text(json.dumps({"n": 3, "stdev": 0.0005, "range": 0.001}))
    assert run(tmp_path, 0, 0, "--spread", str(sp)) == 1
