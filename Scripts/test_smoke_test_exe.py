#!/usr/bin/env python3
"""Unit tests for smoke-test.py's --exe/--cwd resolution (no GPU, no process launched).
Run directly (`py Scripts/test_smoke_test_exe.py`, exit 0/1) or under pytest."""
import importlib.util
import sys
from pathlib import Path
from unittest import mock

_spec = importlib.util.spec_from_file_location("smoke_test", Path(__file__).resolve().parent / "smoke-test.py")
st = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(st)

BASE = Path("/games/doom").resolve()


def test_relative_exe_and_default_cwd():
    name, exe, cwd = st.external_target("build/Debug/Snowstorm-Doom.exe", None, BASE)
    assert name == "Snowstorm-Doom"
    assert exe == BASE / "build/Debug/Snowstorm-Doom.exe"
    assert cwd == BASE


def test_cwd_relative_and_absolute():
    assert st.external_target("a.exe", "run", BASE)[2] == BASE / "run"
    abs_cwd = str(Path("/elsewhere").resolve())
    assert st.external_target("a.exe", abs_cwd, BASE)[2] == Path(abs_cwd)


def test_absolute_exe_kept():
    abs_exe = Path("/x/y/Game.exe").resolve()
    assert st.external_target(str(abs_exe), None, BASE)[1] == abs_exe


def _main(argv):
    with mock.patch.object(sys, "argv", ["smoke-test.py"] + argv):
        return st.main()


def test_exe_rejects_only_staged_and_orphan_cwd():
    assert _main(["--exe", "g.exe", "--only", "Runtime"]) == 1
    assert _main(["--exe", "g.exe", "--staged"]) == 1
    assert _main(["--cwd", "."]) == 1


def test_exe_runs_one_target_through_run_target():
    calls = []

    def fake(name, exe, cwd, frames, timeout, *rest):
        calls.append((name, exe, cwd, frames, timeout))
        return True

    with mock.patch.object(st, "run_target", fake):
        assert _main(["--exe", "/g/Game.exe", "--cwd", ".", "--frames", "7"]) == 0
    assert calls == [("Game", Path("/g/Game.exe").resolve(), Path.cwd(), 7, st.DEFAULT_TIMEOUT_OTHER)]


def test_exe_failure_propagates():
    with mock.patch.object(st, "run_target", lambda *a, **k: False):
        assert _main(["--exe", "/g/Game.exe"]) == 1


def test_sprite_atlas_target_listed_and_scene_valid():
    import json
    root = Path(__file__).resolve().parent.parent
    target = next(t for t in st.TARGETS if t[0] == "SpriteAtlas")
    assert not st.missing_scenes(root, [target])
    world = json.loads((root / target[2]).read_text())
    sprites = [e["Components"]["Snowstorm::SpriteComponent"] for e in world["Entities"]
               if "Snowstorm::SpriteComponent" in e["Components"]]
    rects = {tuple(s["Rect"]) for s in sprites}
    assert len([r for r in rects if r[2] > 0 and r[3] > 0]) >= 9
    assert any(r[2] == 0 for r in rects)
    assert any(s["FlipX"] for s in sprites) and any(s["FlipY"] for s in sprites)
    assert {s["Texture"] for s in sprites} == {"15489220767351234531"}  # RPGpack_sheet_2X.png
    assert any(r[0] + r[2] == 2560 and r[1] + r[3] == 1664 for r in rects)


def test_staged_shader_problem():
    line = "[info] Shader stages: 0 cooked, {} cached, {} compiled by dxc"
    assert st.staged_shader_problem(line.format(40, 0)) is None
    assert "2 shader stage(s)" in st.staged_shader_problem(line.format(38, 2))
    assert "could not be counted" in st.staged_shader_problem("[info] frames done")


def test_staged_cache_misses():
    log = ("[00:00:01] [info] SNOWSTORM: Asset cache miss: texture C:/s/a.jpg\r\n"
           "[00:00:01] [info] SNOWSTORM: Shader stages: 0 cooked, 40 cached, 0 compiled by dxc\n"
           "[00:00:02] [info] SNOWSTORM: Asset cache miss: mesh geometry C:/s/m.obj submesh 3\n")
    assert st.staged_cache_misses(log) == ["Asset cache miss: texture C:/s/a.jpg",
                                           "Asset cache miss: mesh geometry C:/s/m.obj submesh 3"]
    assert st.staged_cache_misses("[info] Scene ready") == []


def test_staged_order_starts_the_start_scene_targets():
    names = [t[0] for t in st.start_scene_first(st.TARGETS)]
    assert names[:2] == ["Runtime", "Pong"]
    assert names[2:] == [t[0] for t in st.TARGETS if t[0] not in ("Runtime", "Pong")]


def test_cache_misses_fail_only_a_start_scene_boot():
    assert st.boots_start_scene("Runtime", None, None)
    assert st.boots_start_scene("Pong", None, None)
    assert not st.boots_start_scene("Runtime", "a.world", None)
    assert not st.boots_start_scene("Runtime", None, "a.ssproj")
    assert not st.boots_start_scene("Editor", None, None)
    miss = "[info] Asset cache miss: texture a.png\n"
    assert not st.report_cache_misses(miss, True)
    assert st.report_cache_misses(miss, False)
    assert st.report_cache_misses("[info] Scene ready", True)


if __name__ == "__main__":
    failed = 0
    for n, f in sorted(globals().items()):
        if n.startswith("test_") and callable(f):
            try:
                f()
            except AssertionError as e:
                failed += 1
                print(f"FAIL {n}: {e!r}")
    sys.exit(1 if failed else 0)
