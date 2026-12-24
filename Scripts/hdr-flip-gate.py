#!/usr/bin/env python3
"""Opt-in HDR-FLIP gate (#157), a helper beside the report-only flipHdr in quality-bench.py (which never reads it).

Compares `flipHdr` between two directories of quality-bench-format JSONs (`<viewpoint>__<technique>.json`): a
committed baseline set and a current capture set (e.g. `quality-bench.py --update-baseline` run against a scratch
copy). A technique regresses when current > baseline + tolerance (lower FLIP is better).

The tolerance is never a guess. It comes from the measured run-to-run spread written by
`hdr-flip-noise.py --json`: tolerance = max(--sigmas * stdev, range, --floor), so the gate cannot rule on a
difference its own measurement cannot resolve. Without --spread the script refuses to gate (exit 2) and only
prints the deltas; --tolerance sets an explicit absolute value instead and says so.

Exit 0 within tolerance, 1 on a regression, 2 when the gate cannot pass: nothing compared, no usable tolerance, or an
incomplete set (a baselined score with no finite current one, or an unreadable record). 1 wins over 2.

  py Scripts/hdr-flip-noise.py --ref tmp/atrium_pt --runs r1/atrium_rtgi r2/atrium_rtgi r3/atrium_rtgi --json spread.json
  py Scripts/hdr-flip-gate.py --baseline Scripts/quality-baseline/amd-radeon-rx-9070-xt --current scratch --spread spread.json
"""
import argparse
import json
import math
import sys
from pathlib import Path


def finite(value):
    """value as a finite float, or None for anything else (bool, str, NaN, inf)."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    try:
        out = float(value)
    except OverflowError:
        return None
    return out if math.isfinite(out) else None


def non_negative(value, what):
    out = finite(value)
    if out is None or out < 0:
        raise ValueError(f"{what} must be a finite number >= 0, got {value!r}")
    return out


def tolerance_from_spread(spread, sigmas=3.0, floor=0.0):
    """Absolute flipHdr tolerance: the widest of sigmas*stdev, the observed range and the floor.
    Raises ValueError on a malformed spread, or one with fewer than 2 repeats (stdev is then 0 and says nothing)."""
    if not isinstance(spread, dict):
        raise ValueError("spread is not a JSON object")
    if non_negative(spread.get("n", 0), "n") < 2:
        raise ValueError("spread needs at least 2 repeats")
    scaled = non_negative(sigmas, "sigmas") * non_negative(spread.get("stdev"), "stdev")
    tol = max(scaled, non_negative(spread.get("range"), "range"), non_negative(floor, "floor"))
    return non_negative(tol, "tolerance")


def load_set(directory):
    """{name: record} for every JSON in a directory. A file that is not a readable JSON object maps to None."""
    out = {}
    for f in sorted(Path(directory).glob("*.json")):
        try:
            record = json.loads(f.read_text())
        except (OSError, ValueError):
            record = None
        out[f.stem] = record if isinstance(record, dict) else None
    return out


def compare(base, cur, tolerance):
    """(rows, skipped, broken). rows are (name, base, cur, delta, verdict) for names holding a finite flipHdr on both
    sides, and verdict is 'regression' when delta > tolerance, 'improved' when delta < -tolerance, else 'ok'.
    skipped names have no baseline flipHdr. broken are (name, reason) pairs that leave the set incomplete."""
    rows, skipped, broken = [], [], []
    for name in sorted(set(base) | set(cur)):
        record = base.get(name, {})
        if record is None:
            broken.append((name, "unreadable baseline record"))
            continue
        if record.get("flipHdr") is None:
            skipped.append(name)
            continue
        b = finite(record["flipHdr"])
        c = finite((cur.get(name) or {}).get("flipHdr"))
        if b is None:
            broken.append((name, "baseline flipHdr is not a finite number"))
        elif c is None:
            broken.append((name, "no finite current flipHdr"))
        else:
            d = c - b
            verdict = "regression" if d > tolerance else "improved" if d < -tolerance else "ok"
            rows.append((name, b, c, d, verdict))
    return rows, skipped, broken


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--current", required=True)
    ap.add_argument("--spread", help="JSON from hdr-flip-noise.py --json; the tolerance source")
    ap.add_argument("--sigmas", type=float, default=3.0, help="stdev multiples (default 3)")
    ap.add_argument("--floor", type=float, default=0.0, help="minimum absolute tolerance")
    ap.add_argument("--tolerance", type=float, help="explicit absolute tolerance instead of a measured spread")
    args = ap.parse_args(argv)

    try:
        tol = resolve_tolerance(args)
    except (OSError, ValueError) as e:
        print(f"SKIP: unusable tolerance source: {e}")
        return 2

    rows, skipped, broken = compare(load_set(args.baseline), load_set(args.current), 0.0 if tol is None else tol)
    for name, b, c, d, v in rows:
        print(f"  {name}: base {b:.5f} cur {c:.5f} delta {d:+.5f} {v if tol is not None else '(ungated)'}")
    if skipped:
        print(f"  not compared (no baseline flipHdr): {', '.join(skipped)}")
    for name, reason in broken:
        print(f"  {name}: {reason}")
    if tol is None:
        print("SKIP: no tolerance source (--spread or --tolerance); deltas printed, nothing gated")
        return 2
    return report(rows, broken)


def resolve_tolerance(args):
    """The tolerance to gate with, or None when neither --tolerance nor --spread was given."""
    if args.tolerance is not None:
        tol = non_negative(args.tolerance, "--tolerance")
        print(f"tolerance {tol:.5f} (explicit, not measured)")
        return tol
    if not args.spread:
        return None
    tol = tolerance_from_spread(json.loads(Path(args.spread).read_text()), args.sigmas, args.floor)
    print(f"tolerance {tol:.5f} (max of {args.sigmas}*stdev, range, floor {args.floor})")
    return tol


def report(rows, broken):
    """Print the verdict and return the exit code."""
    bad = [r for r in rows if r[4] == "regression"]
    if bad:
        print(f"FAIL: {len(bad)} regression(s) in {len(rows)} compared, {len(broken)} broken")
        return 1
    if broken:
        print(f"SKIP: incomplete set, {len(broken)} broken, {len(rows)} compared")
        return 2
    if not rows:
        print("SKIP: nothing compared")
        return 2
    print(f"PASS: 0 regression(s) in {len(rows)} compared")
    return 0

if __name__ == "__main__":
    sys.exit(main())
