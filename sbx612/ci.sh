#!/bin/bash
# #612: every CI run since the test-name/timeout changes landed, and the pinned Tracy's exit path.
cat > /tmp/ci.py <<'P'
import json,urllib.request,datetime as dt
B="https://api.github.com/repos/MegatronJeremy/Snowstorm-Engine"
get=lambda u: json.load(urllib.request.urlopen(B+u,timeout=30))
runs=[]
for p in range(1,4):
    r=get(f"/actions/runs?per_page=100&page={p}&created=%3E%3D2026-12-28T05:50:00Z")["workflow_runs"]; runs+=r
    if len(r)<100: break
from collections import Counter
print(len(runs),"runs",Counter((r["name"],r["conclusion"]) for r in runs))
def mins(r): f=lambda s:dt.datetime.fromisoformat(s.replace("Z","+00:00")); return (f(r["updated_at"])-f(r.get("run_started_at") or r["created_at"])).total_seconds()/60
odd=[r for r in runs if r["conclusion"] not in ("success","skipped",None)]
for r in odd[:40]: print(r["id"],r["name"],r["conclusion"],r["head_branch"],r["head_sha"][:8],f"{mins(r):.0f}m",r["run_attempt"])
P
true
cat >> /tmp/ci.py <<'P'
b=[r for r in runs if r["name"]=="build"]
print("build runs",len(b),"rerun attempts",[(r["id"],r["run_attempt"],r["conclusion"]) for r in b if r["run_attempt"]>1])
print("longest successful build (min)",sorted((round(mins(r)) for r in b if r["conclusion"]=="success"),reverse=True)[:5])
for r in b:
    if r["conclusion"] in ("failure","cancelled"):
        for j in get(f"/actions/runs/{r['id']}/jobs")["jobs"]:
            print(r["id"],r["head_sha"][:8],j["conclusion"],[(s["name"],s["conclusion"]) for s in j["steps"] if s["conclusion"] in ("failure","cancelled")])
P
python3 -I /tmp/ci.py | sed -n '/^build runs/,$p'
exit 0
