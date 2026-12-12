#!/usr/bin/env python3
"""Opt-in HDR-FLIP gate (#157), a helper beside the report-only flipHdr in quality-bench.py (which never reads it).

Compares `flipHdr` between two directories of quality-bench-format JSONs (`<viewpoint>__<technique>.json`): a
committed baseline set and a current capture set (e.g. `quality-bench.py --update-baseline` run against a scratch
copy). A technique regresses when current > baseline + tolerance (lower FLIP is better).

The tolerance is never a guess. It comes from the measured run-to-run spread written by
`hdr-flip-noise.py --json`: tolerance = max(--sigmas * stdev, range, --floor), so the gate cannot rule on a
difference its own measurement cannot resolve. Without --spread the script refuses to gate (exit 2) and only
prints the deltas; --tolerance sets an explicit absolute value instead and says so.

Exit 0 within tolerance, 1 on a regression, 2 when nothing was compared or no tolerance source was given.

  py Scripts/hdr-flip-noise.py --ref tmp/atrium_pt --runs r1/atrium_rtgi r2/atrium_rtgi r3/atrium_rtgi --json spread.json
  py Scripts/hdr-flip-gate.py --baseline Scripts/quality-baseline/amd-radeon-rx-9070-xt --current scratch --spread spread.json
"""
import argparse
import json
import sys
from pathlib import Path


def tolerance_from_spread(spread, sigmas=3.0, floor=0.0):
    """Absolute flipHdr tolerance: the widest of sigmas*stdev, the observed range and the floor.
    Raises ValueError when the spread has fewer than 2 repeats (stdev is then 0 and says nothing)."""
    if spread.get("n", 0) < 2:
        raise ValueError("spread needs at least 2 repeats")
    return max(sigmas * spread["stdev"], spread["range"], floor)


def load_set(directory):
    """{name: record} for every JSON in a directory."""
    out = {}
    for f in sorted(Path(directory).glob("*.json")):
        try:
            out[f.stem] = json.loads(f.read_text())
        except (OSError, ValueError):
            continue
    return out


def compare(base, cur, tolerance):
    """Rows (name, base, cur, delta, verdict) for names holding a finite flipHdr on both sides, plus the names skipped.
    verdict is 'regression' when delta > tolerance, 'improved' when delta < -tolerance, else 'ok'."""
    rows, skipped = [], []
    for name in sorted(set(base) | set(cur)):
        b = base.get(name, {}).get("flipHdr")
        c = cur.get(name, {}).get("flipHdr")
        if not isinstance(b, (int, float)) or not isinstance(c, (int, float)) or b != b or c != c:
            skipped.append(name)
            continue
        d = c - b
        verdict = "regression" if d > tolerance else "improved" if d < -tolerance else "ok"
        rows.append((name, b, c, d, verdict))
    return rows, skipped


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--current", required=True)
    ap.add_argument("--spread", help="JSON from hdr-flip-noise.py --json; the tolerance source")
    ap.add_argument("--sigmas", type=float, default=3.0, help="stdev multiples (default 3)")
    ap.add_argument("--floor", type=float, default=0.0, help="minimum absolute tolerance")
    ap.add_argument("--tolerance", type=float, help="explicit absolute tolerance instead of a measured spread")
    args = ap.parse_args(argv)

    tol = None
    if args.tolerance is not None:
        tol = args.tolerance
        print(f"tolerance {tol:.5f} (explicit, not measured)")
    elif args.spread:
        try:
            tol = tolerance_from_spread(json.loads(Path(args.spread).read_text()), args.sigmas, args.floor)
        except (OSError, ValueError, KeyError) as e:
            print(f"SKIP: unusable spread file: {e}")
            return 2
        print(f"tolerance {tol:.5f} (max of {args.sigmas}*stdev, range, floor {args.floor})")

    rows, skipped = compare(load_set(args.baseline), load_set(args.current), 0.0 if tol is None else tol)
    for name, b, c, d, v in rows:
        print(f"  {name}: base {b:.5f} cur {c:.5f} delta {d:+.5f} {v if tol is not None else '(ungated)'}")
    if skipped:
        print(f"  not compared (no flipHdr on one side): {len(skipped)}")
    if tol is None:
        print("SKIP: no tolerance source (--spread or --tolerance); deltas printed, nothing gated")
        return 2
    if not rows:
        print("SKIP: nothing compared")
        return 2
    bad = [r for r in rows if r[4] == "regression"]
    print(f"{'FAIL' if bad else 'PASS'}: {len(bad)} regression(s) in {len(rows)} compared")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
