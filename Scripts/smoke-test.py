#!/usr/bin/env python3
"""Smoke-test the Snowstorm executables.

Launches each app with SS_SMOKE_FRAMES set, so it boots, runs a fixed number of
frames (init -> per-frame update -> shutdown), and exits on its own. Captures the
app's stdout/stderr, enforces a wall-clock timeout (a hang -> failure rather than a
forever-stuck process), checks the process exit code, and scans the log for error
markers (spdlog '[error]'/'[critical]', Vulkan validation messages, assertion text).

This needs a real GPU + display (Vulkan), so it is a LOCAL check, not a CI job.
Run it after a build to catch runtime regressions that compilation can't.

Usage (from repo root or anywhere):
    py Scripts/smoke-test.py                 # default 120 frames, 180s timeout each (Editor 480s)
    py Scripts/smoke-test.py --frames 300    # run more frames
    py Scripts/smoke-test.py --timeout 90    # per-app wall-clock budget (seconds)
    py Scripts/smoke-test.py --config Release # test the Release build instead of Debug
    py Scripts/smoke-test.py --only Editor    # run a single target
    py Scripts/smoke-test.py --warnings-fail  # treat [warning] lines as failures too
    py Scripts/smoke-test.py --scene Projects/Sandbox/assets/scenes/Sponza.world   # boot a specific scene
    py Scripts/smoke-test.py --cold --scene Projects/Sandbox/assets/scenes/Sponza.world  # wipe cook caches first

After the frame budget the app also waits for asset streaming to drain (PendingLoadCount() == 0)
and for every bindless texture slot to leave the placeholder; if that does not happen within
timeout-10 seconds the engine logs an [error] and the run fails. Use --cold with --scene for a
heavy scene so the cook path is covered, and raise --timeout (a cold Sponza cook is slow).

Exit code: 0 if every target passed, 1 otherwise.

The --cold flag deletes the cooked-asset caches (Engine/cache/mesh, Engine/cache/texture,
Engine/cache/ibl)
before running, so the run exercises the expensive first-import path (Assimp parse + stb
decode + async cook) instead of the fast warm path. This catches cold-only regressions
(e.g. a cook step that re-parses per-submesh and thrashes the worker pool) that a warm run
hides. Pair it with --scene to point at a heavy scene like Sponza, and give it a generous
--timeout since a cold cook is legitimately slower than a warm load.
"""
import argparse
import os
import re
import subprocess
import sys
import threading
import time
from datetime import datetime, timezone
from pathlib import Path

# Targets: (display name, path under build/ to the exe, scene, extra env).
# Working dir is the repo root so relative Assets/... paths resolve (matches the VS
# debugger working-directory setting).
# The scene is what this target needs in order to do anything, or None to boot whatever its startup
# project names. Editor, Runtime and Pong are None: a game executable that needs its scene named on the
# command line is not really shipping a game. --scene overrides every target except OWN_PROJECT_TARGETS.
# The testbed targets run the Runtime on a scene no other target boots, so a scene that stops loading
# (#282) or a feature flag that stops working fails a gate instead of waiting for someone to open it.
# The extra env turns on the CVar the scene exists to exercise (CVar `a.b` is env `SS_A_B`).
# Targets that boot their own project. A Sandbox scene or project forced on them resolves its asset handles
# against the wrong registry, so --scene and --project skip them.
OWN_PROJECT_TARGETS = {"Pong"}
# Targets that boot a staged project's StartScene, which is what the stage cooks meshes and textures for. The
# other targets run scenes it does not cover, and the Editor reads assets no scene references. A staged run
# starts these first, since any earlier app cooks what it misses into the same cache and hides it from them.
START_SCENE_TARGETS = {"Runtime", "Pong"}

TARGETS = [
    ("Editor", "Snowstorm-Editor/{config}/Snowstorm-Editor.exe", None, {}),
    ("Runtime", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe", None, {}),
    ("Pong", "Games/Pong/{config}/Snowstorm-Pong.exe", None, {}),
    ("Reflections", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/Reflections.world", {}),
    ("AlphaBlend", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/AlphaBlend.world", {"SS_RENDER_TRANSPARENT": "1"}),
    ("Sprites", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/Sprites.world", {}),
    ("SpriteAtlas", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/SpriteAtlas.world", {}),
    ("SpritesLit", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/Sprites-Lit.world", {}),
    ("LavaWall", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/Lava-Wall.world", {"SS_RENDER_LIGHTS2D_GI": "1"}),
    ("LavaWallNative", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/Lava-Wall-Native.world", {"SS_RENDER_LIGHTS2D_GI": "1"}),
    ("Emitters", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/Emitters.world",
     {"SS_RENDER_PATHTRACE": "1", "SS_RENDER_PATHTRACE_EMISSIVENEE": "1"}),
    ("GrazingGlossy", "Snowstorm-Runtime/{config}/Snowstorm-Runtime.exe",
     "Projects/Sandbox/assets/scenes/GrazingGlossy.world",
     {"SS_RENDER_PATHTRACE": "1", "SS_RENDER_PATHTRACE_VALIDREFLECTION": "1"}),
]

# Default per-app budget in seconds when --timeout is not given. In a build-tree run the Editor boots first, so it pays the
# cold cook of Sponza's 94 assets; its Debug texture encodes (BC3/BC7 on 2K images, CPU, unoptimised) leave
# 7-9 textures on workers past 170 s on the Z2, while Runtime and Pong then settle against the warm cache.
# Editor + Runtime + Pong at their worst stay inside the PC check's 15 minute step.
DEFAULT_TIMEOUT = {"Editor": 480}
DEFAULT_TIMEOUT_OTHER = 180

# Substrings that mark a failure in captured output. Case-insensitive.
# The log pattern is "[HH:MM:SS] [level] LOGGER: msg". A genuine Vulkan validation ERROR is logged
# by the messenger at [error] level, so "[error]"/"[critical]" already catch it precisely. We do NOT
# match the bare string "vulkan validation": best-practices and synchronization findings (only seen
# in --strict) are logged at [warning] level and are advisory, not failures — matching the substring
# would wrongly fail strict runs. Use --warnings-fail to treat advisory validation warnings as fatal.
ERROR_MARKERS = [
    "[error]",
    "[critical]",
    "validation failed",
    "assertion failed",
    "assert failed",
    "terminate called",
    "unhandled exception",
    # A lost device is a failure even when the process exits 0 afterwards. On AMD a hung GPU can end in a
    # Windows bugcheck (0x133) instead of a device reset, so the earliest sign must stop the run.
    "vk_error_device_lost",
    "device lost",
    "device_lost",
]
WARNING_MARKERS = ["[warning]"]


def find_repo_root(script_dir: Path) -> Path:
    return script_dir.parent


def scan_output(text: str, markers: list[str]) -> list[str]:
    hits = []
    for line in text.splitlines():
        low = line.lower()
        if any(m in low for m in markers):
            hits.append(line.rstrip())
    return hits


def missing_scenes(repo_root: Path, targets) -> list[str]:
    """Scene paths named by targets that do not exist, so a rename fails fast instead of as a boot error."""
    return [t[2] for t in targets if t[2] and not (repo_root / t[2]).is_file()]


def external_target(exe_arg: str, cwd_arg: str | None, base: Path) -> tuple[str, Path, Path]:
    """(name, exe, cwd) for --exe: a game built outside this tree. A relative exe or cwd is taken against
    `base` (the caller's working directory); with no --cwd the game runs from `base`, since a consuming
    repository resolves its own Projects/... against its root, not against the exe's build directory."""
    exe = Path(exe_arg)
    exe = exe if exe.is_absolute() else base / exe
    cwd = Path(cwd_arg) if cwd_arg else base
    cwd = cwd if cwd.is_absolute() else base / cwd
    return exe.stem, exe, cwd


def clear_cook_caches(repo_root: Path) -> None:
    """Delete the cooked-asset caches so the next run exercises the cold first-import path."""
    import shutil
    for rel in ("Engine/cache/mesh", "Engine/cache/texture", "Engine/cache/ibl"):
        d = repo_root / rel
        if d.is_dir():
            shutil.rmtree(d, ignore_errors=True)
            print(f"  cold: cleared {rel}")


# Seconds without a single byte of output before the app is treated as hung and killed. The engine logs
# steadily while frames run, and a GPU hang freezes the log first; killing early limits how long a stuck
# submission can sit on the driver. 0 disables it.
DEFAULT_STALL_SECONDS = 60


def run_with_watchdog(cmd: list[str], cwd: str, env: dict[str, str], timeout: int, stall: int):
    """Run cmd capturing merged output; kill the process tree on wall-clock timeout or an output stall.
    Returns (returncode or None, output, reason or None)."""
    proc = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace")
    lines: list[str] = []
    last = [time.monotonic()]

    def pump():
        for line in proc.stdout:
            lines.append(line)
            last[0] = time.monotonic()

    t = threading.Thread(target=pump, daemon=True)
    t.start()
    start = time.monotonic()
    reason = None
    while proc.poll() is None:
        now = time.monotonic()
        if now - start > timeout:
            reason = f"timed out after {timeout}s (likely a hang/deadlock)"
        elif stall > 0 and now - last[0] > stall:
            reason = f"no output for {stall}s (likely a GPU or driver hang)"
        if reason:
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"], capture_output=True)
            else:
                proc.kill()
            break
        time.sleep(0.25)
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        pass
    t.join(timeout=5)
    return proc.returncode, "".join(lines), reason


def is_crash_code(returncode: int | None) -> bool:
    """True for a Windows exception status (0xC0000005 and the like), as opposed to an exit code the app chose."""
    return returncode is not None and returncode >= 0xC0000000


def parse_crash_site(events: str, exe_name: str) -> str | None:
    """Module, exception and offset of the first 'Application Error' entry about exe_name in wevtutil's text output."""
    for event in re.split(r"^Event\[\d+\]", events, flags=re.MULTILINE):
        fields = [line.strip() for line in event.splitlines()]
        if not any(f.startswith(f"Faulting application name: {exe_name},") for f in fields):
            continue
        wanted = ("Faulting module name:", "Exception code:", "Fault offset:")
        site = [f.split(", version:")[0] for f in fields if f.startswith(wanted)]
        return ", ".join(site) or None
    return None


def crash_site(exe_name: str, since: datetime) -> str | None:
    """Where Windows says exe_name crashed after `since`: the only trace of a crash that logged nothing."""
    if os.name != "nt":
        return None
    query = f"*[System[(EventID=1000) and TimeCreated[@SystemTime>='{since:%Y-%m-%dT%H:%M:%S}.000Z']]]"
    try:
        result = subprocess.run(["wevtutil", "qe", "Application", f"/q:{query}", "/rd:true", "/c:5", "/f:text"],
                                capture_output=True, text=True, errors="replace", timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return parse_crash_site(result.stdout, exe_name)


def print_tail(output: str) -> None:
    tail = "\n".join(output.splitlines()[-15:])
    if tail:
        print("  --- last output ---")
        print(tail)


def run_target(name: str, exe: Path, cwd: Path, frames: int, timeout: int,
               warnings_fail: bool, layer_path: Path | None, strict: bool,
               scene: str | None, max_frame_ms: int, vsync_stress: int,
               extra_env: dict[str, str], project: str | None = None,
               stall: int = DEFAULT_STALL_SECONDS, require_cooked_shaders: bool = False) -> bool:
    print(f"\n=== {name} :: {exe.name} ===")
    if not exe.exists():
        print(f"  FAIL: executable not found at {exe}")
        print("        (build first, or check --config)")
        return False

    env = os.environ.copy()
    env["SS_SMOKE_FRAMES"] = str(frames)
    # After the frame budget the app waits (up to this long) for asset streaming to drain and for no
    # texture slot to remain a placeholder, and logs [error] otherwise. Without it a load that never
    # finishes passes. Kept under the wall-clock timeout so the engine reports the reason first.
    env["SS_SMOKE_SETTLE_SECONDS"] = str(max(1, timeout - 10))
    # Don't assert-and-die on the first Vulkan validation error; log them all and keep running so a
    # single smoke run surfaces every error at once. We detect failures by scanning the log below.
    env["SS_VALIDATION_NONFATAL"] = "1"
    # --strict enables deeper validation (synchronization + best-practices). Off by default: it adds
    # overhead and best-practices is advisory/noisy, so it's opt-in rather than part of every run.
    if strict:
        env["SS_VALIDATION_EXTRA"] = "1"
    # Frame-time watchdog: any single frame over this many ms logs [error] -> fails the run. Catches
    # per-frame stalls (hitches/freezes) that plain N-frames smoke sails past — a single multi-second
    # frame still counts as "a frame" and passes otherwise. 0 = off.
    if max_frame_ms and max_frame_ms > 0:
        env["SS_DEBUG_MAX_FRAME_MS"] = str(max_frame_ms)  # CVar debug.max_frame_ms
    # VSync-toggle stress: flip VSync every N frames to force swapchain recreation. Surfaces present/
    # acquire-semaphore reuse bugs that steady-state running never triggers (see debug.vsync_stress). 0 = off.
    if vsync_stress and vsync_stress > 0:
        env["SS_DEBUG_VSYNC_STRESS"] = str(vsync_stress)  # CVar debug.vsync_stress
    # Boot directly into a chosen scene (matches the CVar/env the editor reads). Lets the smoke
    # harness exercise a heavy scene (Sponza) headlessly instead of the default startup world.
    if scene:
        env["SS_STARTUP_SCENE"] = scene
    env.update(extra_env)
    # Point Vulkan at the vcpkg validation layers, matching Generate-Solution.py and the
    # VS debugger environment. Without this the loader can't find the layers the engine
    # requests, and init crashes instead of running -> false failures.
    if layer_path and layer_path.is_dir():
        env["VK_ADD_LAYER_PATH"] = str(layer_path)
    else:
        print(f"  note: validation layer path not found ({layer_path}); running without layers.")

    started = datetime.now(timezone.utc)
    returncode, output, reason = run_with_watchdog(
        [str(exe)] + ([f"--startup.project={project}"] if project else []), str(cwd), env, timeout, stall)
    if reason:
        print(f"  FAIL: {reason}.")
        if require_cooked_shaders:
            report_cache_misses(output, boots_start_scene(name, scene, project))
        print_tail(output)
        return False

    ok = True
    if returncode != 0:
        print(f"  FAIL: exit code {returncode}")
        if is_crash_code(returncode):
            print(f"  FAIL: crash site: {crash_site(exe.name, started) or 'no Windows crash entry found'}")
        print_tail(output)
        ok = False

    error_hits = scan_output(output, ERROR_MARKERS)
    if error_hits:
        print(f"  FAIL: {len(error_hits)} error marker(s) in output:")
        for h in error_hits[:20]:
            print(f"    {h}")
        ok = False

    warn_hits = scan_output(output, WARNING_MARKERS)
    if warn_hits:
        label = "FAIL" if warnings_fail else "note"
        print(f"  {label}: {len(warn_hits)} warning(s):")
        for h in warn_hits[:20]:
            print(f"    {h}")
        if warnings_fail:
            ok = False

    if require_cooked_shaders:
        problem = staged_shader_problem(output)
        if problem:
            print(f"  FAIL: {problem}")
            ok = False
        if not report_cache_misses(output, boots_start_scene(name, scene, project)):
            ok = False

    if ok:
        print(f"  PASS: ran {frames} frames, assets settled, exit 0, no error markers.")
    return ok


def staged_shader_problem(output: str) -> str | None:
    """Why this log does not show a package that started without compiling a shader, or None."""
    counts = re.findall(r"Shader stages: \d+ cooked, \d+ cached, (\d+) compiled by dxc", output)
    if not counts:
        return "no 'Shader stages:' line, so shader compiles could not be counted"
    if int(counts[-1]):
        return f"the package compiled {counts[-1]} shader stage(s) with dxc (the stage cook misses them)"
    return None


def staged_cache_misses(output: str) -> list[str]:
    """The meshes and textures a run cooked itself because the cache did not hold them."""
    return re.findall(r"Asset cache miss: [^\r\n]*", output)


def boots_start_scene(name: str, scene: str | None, project: str | None) -> bool:
    """True when this run of a target opens a staged StartScene: --scene and --project send it elsewhere."""
    return name in START_SCENE_TARGETS and not scene and not project


def report_cache_misses(output: str, fail: bool) -> bool:
    """Print a run's mesh and texture cache misses. False when they fail it."""
    misses = staged_cache_misses(output)
    if not misses:
        return True
    print(f"  {'FAIL' if fail else 'note'}: {len(misses)} mesh or texture cache miss(es), first: {misses[0]}")
    for miss in misses[1:10]:
        print(f"    {miss}")
    return not fail


def start_scene_first(targets: list) -> list:
    """The targets in the order a staged run takes them (see START_SCENE_TARGETS)."""
    return sorted(targets, key=lambda t: t[0] not in START_SCENE_TARGETS)


def headless_mode(flag: bool) -> bool:
    """True when the engine runs headless (hidden window, no surface/swapchain/present). `--headless` sets
    SS_HEADLESS=1 for every child process; an SS_HEADLESS already in the environment counts too."""
    if flag:
        os.environ["SS_HEADLESS"] = "1"
    return os.environ.get("SS_HEADLESS", "").strip().lower() not in ("", "0", "false", "off", "no")


def main() -> int:
    ap = argparse.ArgumentParser(description="Smoke-test the Snowstorm executables.")
    ap.add_argument("--frames", type=int, default=120, help="Frames to run per app (default 120)")
    ap.add_argument("--timeout", type=int, default=None,
                    help="Per-app wall-clock timeout in seconds (default 180; Editor 480, since it pays the cold cook)")
    ap.add_argument("--config", default="Debug", help="Build config dir under build/ (default Debug)")
    ap.add_argument("--build-dir", default="build", help="Build directory (default build)")
    ap.add_argument("--triplet", default="x64-windows", help="vcpkg triplet for the validation-layer path (default x64-windows)")
    ap.add_argument("--only", default=None, help="Run only this target by name (e.g. Editor | Runtime | Pong | Reflections | AlphaBlend | Sprites | SpriteAtlas | SpritesLit | LavaWall | LavaWallNative | Emitters | GrazingGlossy)")
    ap.add_argument("--warnings-fail", action="store_true", help="Treat [warning] lines as failures")
    ap.add_argument("--strict", action="store_true", help="Enable extra Vulkan validation (synchronization + best-practices)")
    ap.add_argument("--staged", action="store_true",
                    help="Run the executables from build/stage/<config> instead of the build tree, with "
                         "the stage as the working directory. Checks that the PACKAGE works, which no "
                         "other gate does. Build the 'stage' target first.")
    ap.add_argument("--scene", default=None, help="Boot directly into this scene (sets SS_STARTUP_SCENE), e.g. Projects/Sandbox/assets/scenes/Sponza.world")
    ap.add_argument("--project", default=None,
                    help="Boot with --startup.project=<path> (the hand-off Editor > Play Standalone makes), e.g. "
                         "Projects/Pong/Pong.ssproj. Pair with --only Runtime; the settle check then fails on "
                         "assets of that project that never load.")
    ap.add_argument("--from-exe-dir", action="store_true",
                    help="Run each app with its own folder as the working directory, the way a double-click does. "
                         "Startup paths are repo-relative, so this catches a player that only boots from the repo root.")
    ap.add_argument("--exe", default=None,
                    help="Smoke-test this one executable from another repository (a game consuming the engine as "
                         "a submodule) instead of the built-in targets: same environment, settle rule, timeout and "
                         "log scan. Validation layers still resolve to this repository's vcpkg tree. Not with "
                         "--only or --staged.")
    ap.add_argument("--cwd", default=None,
                    help="Working directory for --exe (default: the directory the script is run from)")
    ap.add_argument("--cold", action="store_true", help="Delete cooked-asset caches first, to exercise the cold first-import path")
    ap.add_argument("--stall-timeout", type=int, default=DEFAULT_STALL_SECONDS,
                    help="Kill the app when it prints nothing for this many seconds (0 = off); a frozen log is the first sign of a GPU hang")
    ap.add_argument("--max-frame-ms", type=int, default=0, help="Fail if any single frame exceeds this many ms (0 = off). Catches per-frame stalls/freezes.")
    ap.add_argument("--vsync-stress", type=int, default=0, help="Toggle VSync every N frames (0 = off) to exercise swapchain recreation. Best with --strict; catches present-semaphore reuse bugs.")
    ap.add_argument("--headless", action="store_true",
                    help="Run with SS_HEADLESS=1: hidden window, no surface/swapchain/present, so a locked or absent desktop does not matter (also on when SS_HEADLESS is set)")
    args = ap.parse_args()
    headless = headless_mode(args.headless)

    script_dir = Path(__file__).resolve().parent
    repo_root = find_repo_root(script_dir)
    build_dir = (repo_root / args.build_dir).resolve()
    layer_path = (repo_root / "vcpkg" / "installed" / args.triplet / "bin").resolve()

    if args.exe and (args.only or args.staged):
        print("FAIL: --exe runs one external executable; it cannot be combined with --only or --staged")
        return 1
    if args.cwd and not args.exe:
        print("FAIL: --cwd only applies to --exe")
        return 1

    targets = TARGETS
    if args.exe:
        targets = []
    elif args.only:
        targets = [t for t in TARGETS if t[0].lower() == args.only.lower()]
        if not targets:
            print(f"No target named '{args.only}'. Known: {[t[0] for t in TARGETS]}")
            return 1

    if not args.scene:
        missing = missing_scenes(repo_root, targets)
        if missing:
            print(f"FAIL: target scene(s) not found: {missing}")
            return 1

    print(f"Repo root : {repo_root}")
    print(f"Build dir : {build_dir}  (config: {args.config})")
    budget = f"{args.timeout}s" if args.timeout else "180s (Editor 480s)"
    print(f"Mode      : {'HEADLESS (no window, surface, swapchain or present)' if headless else 'windowed (needs an unlocked desktop)'}")
    print(f"Frames    : {args.frames}   Timeout: {budget}/app   Strict: {args.strict}")

    if args.cold:
        clear_cook_caches(repo_root)

    # A staged run is a different thing from a build-tree run and worth gating separately: it is the only
    # check that the PACKAGE works. The empty-Projects/ bug (stale stamps left a stage with no content)
    # produced executables that built, linked and passed every other gate, and failed only when run out
    # of the stage.
    stage_dir = build_dir / "stage" / args.config
    if args.staged:
        if not stage_dir.is_dir():
            print(f"  FAIL: no stage at {stage_dir}")
            print("        (build the 'stage' target first)")
            return 1
        print(f"Stage dir : {stage_dir}")
        targets = start_scene_first(targets)

    results = {}
    if args.exe:
        name, exe, cwd = external_target(args.exe, args.cwd, Path.cwd())
        if not cwd.is_dir():
            print(f"FAIL: --cwd {cwd} is not a directory")
            return 1
        timeout = args.timeout or DEFAULT_TIMEOUT.get(name, DEFAULT_TIMEOUT_OTHER)
        results[name] = run_target(name, exe, cwd, args.frames, timeout,
                                   args.warnings_fail, layer_path, args.strict, args.scene, args.max_frame_ms,
                                   args.vsync_stress, {}, args.project, args.stall_timeout)
    for name, rel, default_scene, extra_env in targets:
        if args.staged:
            # The stage is flat, and the working directory has to be the stage itself: a package resolves
            # Projects/... against the CWD, so running it from the repo root would silently read the
            # source tree's content and prove nothing about the package.
            exe = stage_dir / Path(rel.format(config=args.config)).name
            cwd = stage_dir
        else:
            exe = build_dir / rel.format(config=args.config)
            cwd = exe.parent if args.from_exe_dir else repo_root
        own = name in OWN_PROJECT_TARGETS
        scene = default_scene if own else args.scene or default_scene
        timeout = args.timeout or DEFAULT_TIMEOUT.get(name, DEFAULT_TIMEOUT_OTHER)
        results[name] = run_target(name, exe, cwd, args.frames, timeout,
                                   args.warnings_fail, layer_path, args.strict, scene, args.max_frame_ms,
                                   args.vsync_stress, extra_env, None if own else args.project, args.stall_timeout,
                                   require_cooked_shaders=args.staged)

    print("\n=== Summary ===")
    all_ok = True
    for name, ok in results.items():
        print(f"  {name}: {'PASS' if ok else 'FAIL'}")
        all_ok = all_ok and ok

    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
