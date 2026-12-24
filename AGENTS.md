# AGENTS.md: Snowstorm Engine

3D game engine with an abstraction over the rendering backend. Currently Vulkan-only (DirectX 12
planned). Windows-only for now. Public domain (`UNLICENSE.txt`). The engine is Hazel-inspired
(`Ref`/`Scope`, `Layer`/`LayerStack`, `SS_*` macros, instrumentation profiler) but has grown its
own EnTT-based ECS, a Systems/Singletons/Services architecture, a Vulkan RHI, an asset system, and
an ImGui editor.

> This repo is consumed as a git **submodule** of `MegatronJeremy/RG2`, but it has its own
> independent history and `master` branch. Develop it as a standalone project. The working language
> here is **English** for everything: code, comments, commit messages, issues, and chat. (The RG2
> parent asks for Serbian commits and chat; that governs RG2's own contents, not this repo.)

## Agent collaboration

How to work in this repo. These rules live here rather than in a personal config so that a clone on
any machine, driven by any agent, behaves the same.

- **Every change goes on a feature branch and reaches `master` through a pull request.** Never commit
  to `master` directly and never push to it, including a fast-forward of work that was already
  reviewed in chat: the PR is the durable record of what changed and why, and it is where CI actually
  runs the gates (lint, tests, shader occupancy). Branch names are `feat/<topic>`, `fix/<topic>` or
  `chore/<topic>`. Open the PR with `gh pr create`, let the checks finish, and leave the merge itself
  to a human. A PR whose branch has diverged gets `master` merged INTO it and the conflicts resolved
  on the branch, never the reverse. The pre-push hook refuses a direct push to `master`, so this is
  enforced rather than remembered, but the hook is opt-in per clone
  (`git config core.hooksPath .githooks`) and the rule holds whether or not it is armed.
- **Review in chat before push, and push is gated on explicit approval.** For every change, show the
  diff or the key snippets with enough surrounding context to read like a real PR: what changed, why
  it was done that way, the tradeoffs, non-obvious invariants, and what remains unverified. A local
  commit before that review is fine; the gate is on `git push`. The same gate applies to anything
  else outward-facing or hard to reverse (issue comments, remote branches, force pushes).
- **One increment per step.** Each step leaves the repo building and runnable. Small reviewable
  changes beat big batches.
- **A change to a showcased feature updates its page.** `docs/showcase/` pages carry measured numbers and images for a feature; the PR that changes the feature updates the page, its numbers (GPU, commit, date) and its images in the same PR.
- **Prefer a short plan before touching a risky surface**: descriptor/binding layouts, serialization
  formats, shared or global state, public APIs. Two minutes of planning catches the class of bug that
  otherwise only surfaces after a full build and test cycle.
- **Verify NUMBERS, not just actions.** Never state a measurement, benchmark, or quantitative result
  that was not actually produced. If a measurement is unfinished, say so; a fabricated number is
  worse than "not measured yet". Every summary separates what was built, run, and measured from what
  is inference, and marks the inference as such.
- **Flag conflicts of interest.** When reviewing work you produced earlier (your own code against an
  external PR, your own benchmark against someone's claim), say so, so the verdict can be weighted.
- **Assume deep fundamentals.** The reader is a graphics/systems engineer, so skip tutorial framing
  on C++, Vulkan, and rendering basics. Terse and correct beats verbose and hedged.

### Writing: comments, docs, commits, issues

- **Maximal information, minimal text.** Cut every word that adds none: no throat-clearing, no
  filler, no restating the obvious. Keep the quantitative (numbers, names, counts) and the
  qualitative (why, tradeoff), and cut the connective overhead between them.
- **Committed artifacts state durable facts, not status.** No work log, no TODO, no "as of this
  change" framing. Ephemeral status belongs in the issue tracker, where it is meant to change; in a
  file it rots and forces a churn commit to correct it.
- **Comments: default to none.** Names carry WHAT. Comment only a non-obvious WHY that the code
  cannot express: a hidden constraint, a load-bearing invariant or ordering, a workaround, or domain
  encoding a reader cannot derive from the code (wire-format bit ops, protocol field numbers, bit
  layouts). Cold-reader test: would a competent reader who does not already hold this domain in their
  head be lost here? Prefer a structural fix (named constant, better name, small helper) over a
  comment. Never restate the signature, narrate the line, or reference a ticket or a caller.
- **No em-dashes, anywhere.** The glyph is not the whole problem: the tell is clauses joined by
  adjacency instead of by a stated relationship, so deleting the character alone relocates the habit
  into comma splices and stacked parentheticals. Name the relationship instead. Use a colon if the
  second half explains the first, "although" or "since" if it qualifies, parentheses for a genuine
  aside, a semicolon between two independent clauses. A plain hyphen dash is fine.
- **Revise, do not just constrain.** Run a second pass over your own draft: with the whole clause in
  context the connective can match how the sentence actually ended, which an upfront ban cannot do.
  Strip the other AI-writing tells on that pass (the "not just X, but Y" antithesis, rule-of-three
  lists, hollow puffery).
- **Keep contributor workflow out of consumer-facing docs.** `README.md` is for someone using the
  engine; build, test, and release process lives next to the code it concerns.

## Build & run

Toolchain: **CMake + vcpkg**, generating a Visual Studio 2022 solution (toolset `v143`).
Everything is driven by `Scripts/Generate-Solution.py` (bootstraps vcpkg under `vcpkg/`, installs
all packages, configures CMake into `build/`):

```
# from repo root (or double-click Scripts/Generate-Solution.bat, which cd's up a level first):
py Scripts/Generate-Solution.py                 # default triplet x64-windows -> build/Snowstorm.sln
py Scripts/Generate-Solution.py --clean         # wipe build/ first
py Scripts/Generate-Solution.py --fresh         # also wipe vcpkg installed/buildtrees (full reinstall)
```

**MSVC toolset is detected, not hardcoded.** vcpkg and CMake pick a toolset by different rules
(vcpkg takes the latest installed minor version; a bare `-T v143` takes the VS instance default),
and when they diverge Catch2 fails to link with LNK2019 on vectorized-STL symbols. The script
resolves the latest installed toolset once via `vswhere` and gives the same version to both: CMake
via `-T v143,version=<ver>`, vcpkg via the overlay triplet in `Scripts/vcpkg-triplets/` (a copy of
stock `x64-windows` plus `VCPKG_PLATFORM_TOOLSET_VERSION`, read from `SS_MSVC_TOOLSET_VERSION`). It
also pins `CMAKE_GENERATOR_INSTANCE` so a multi-VS box can't resolve the version against a different
install. Override with `SS_MSVC_TOOLSET=<ver>`; detection failure falls back to a bare `-T v143`
with a warning. Because the triplet feeds vcpkg's ABI hash, **changing the resolved toolset
invalidates installed packages**: re-run with `--fresh` when a toolset change forces a rebuild.

Then open `build/Snowstorm.sln` and build. **Snowstorm-Editor** is the default startup project;
the debugger working directory is the repo root, so relative `Engine/...` and `Projects/...` paths
resolve. Vulkan
validation layers are wired via the `VK_ADD_LAYER_PATH` env var (set by the script and in the VS
debugger environment) pointing at the vcpkg `bin` dir.

The first run is slow: vcpkg compiles every dependency from source.

### New box (one time)

A clone plus these commands reproduces the full workflow. There is deliberately no setup script:
this is six commands, and each is documented in its own section below.

```
git clone https://github.com/MegatronJeremy/Snowstorm-Engine && cd Snowstorm-Engine
git config core.hooksPath .githooks              # arms the pre-push hook: format check + no direct master pushes
pip install clang-format==22.1.5 numpy flip-evaluator==1.7
py Scripts/Generate-Solution.py                  # bootstraps vcpkg; the first run compiles every dependency
cmake --build build --config Debug
py Scripts/smoke-test.py
```

Requires Windows and Visual Studio 2022 (`Generate-Solution.py` detects the exact `v143` toolset
version). No Vulkan SDK installation is needed: loader, headers, and validation layers all come from
vcpkg. `Generate-Solution.py` runs `vcpkg integrate install`, a machine-global MSBuild side effect
outside the repo.

The Python packages serve the gates, not the engine: `clang-format` at the pinned version for the
pre-push lint hook, `numpy` as a hard requirement of `quality-bench.py`, `flip-evaluator` for the
perceptual metric (optional, although its absence is now reported rather than silently skipped).

**The golden-file gates start empty on a new machine.** Perf and RGA baselines are keyed by adapter
and ASIC, and quality baselines are captured against a path trace on the local GPU, so none of the
committed sets apply until this box captures its own:

```
py Scripts/perf-bench.py --update-baseline       # only if this adapter has no committed set
py Scripts/cook-shaders.py --variants rt,base    # both permutations, matching what CI cooks
py Scripts/rga-occupancy.py --spv-dir Engine/cache/shaders-cook
```

Until a baseline exists, those gates exit **2** (SKIP), never 0, so an unmeasured machine cannot
report a pass. Commit a new adapter's perf and RGA baselines. Quality baselines are the exception:
they are committed but not device-keyed by path, so on a different GPU the gate reports SKIP and
`--update-baseline` would overwrite the existing machine's set. Re-capture locally, keep it out of
the commit, or move the reference machine deliberately.

## Smoke test (run after non-trivial changes)

`Scripts/smoke-test.py` boots each executable headlessly and checks it doesn't crash or log
errors. The example game is one of those executables, which is what keeps it from rotting: a target in
`TARGETS` may name a scene it needs, and `Pong` boots `Pong.world` so it runs actual gameplay rather
than whatever the startup project points at. It launches every app with `SS_SMOKE_FRAMES` set (the engine then runs that many frames
and exits cleanly), captures stdout/stderr, enforces a per-app wall-clock timeout (a hang/deadlock
becomes a failure instead of blocking), checks the exit code, and scans the log for error markers
(`[error]`/`[critical]`, Vulkan validation, assertion text). Exit 0 = all pass.

```
py Scripts/smoke-test.py                 # 120 frames, 180s timeout/app (Editor 480s: it pays the cold cook), Debug build
py Scripts/smoke-test.py --frames 300    # longer soak
py Scripts/smoke-test.py --only Editor   # single target (Editor | Runtime | Pong | Reflections | AlphaBlend | Sprites)
py Scripts/smoke-test.py --only Runtime --project Projects/Pong/Pong.ssproj   # boot a non-Sandbox project the way Play Standalone does
py Scripts/smoke-test.py --warnings-fail # treat [warning] lines as failures too
py Scripts/smoke-test.py --from-exe-dir  # working directory = the exe's folder, as a double-click launches it
py Scripts/smoke-test.py --staged        # run the PACKAGE in build/stage/<config>, not the build tree
py Scripts/smoke-test.py --strict        # enable deeper Vulkan validation (see below)
```

`--exe <path> [--cwd <dir>]` smoke-tests one executable built outside this repository (a game consuming the engine as a submodule, such as Snowstorm-Doom): same environment, settle rule, timeout, `--frames`, `--strict`, `--headless`, `--scene`/`--project` and log scan as a built-in target, named after the exe's stem. A relative `--exe` and `--cwd` resolve against the directory the script is run from, which is also the default working directory, since a game resolves its own `Projects/...` against its root. Validation layers still come from this repository's vcpkg tree (`--triplet`). It excludes `--only` and `--staged`. `Scripts/test_smoke_test_exe.py` covers the resolution and flag rules GPU-free; a real run of an external game is unverified.

`--scene` and `--project` skip `Pong`, which boots its own project: forcing a Sandbox scene on it resolves the scene's handles against Pong's registry and fails with "mesh handle not found".

`--project <.ssproj>` passes `--startup.project=` to each target it runs, the hand-off *Play Standalone* makes. Use it with `--only Runtime` and a project other than Sandbox; the settle rule below then fails on that project's assets that never resolve. `StandalonePlayTests` pin the full argument list GPU-free. The settle check's behaviour on a project's unresolved assets is unverified on a GPU.

`--strict` sets `SS_VALIDATION_EXTRA=1`, which enables **synchronization validation** (barrier/
semaphore/fence hazards) and **best-practices** (perf/usage foot-guns) via `VkValidationFeaturesEXT`.
These are off by default since they add overhead and best-practices is advisory/noisy. Strict findings
are logged at `[warning]` level and shown as **notes**, not failures (a strict run still PASSes on
them); add `--warnings-fail` to gate on them. Genuine validation **errors** are always `[error]`
level and fail the run in either mode. **GPU-assisted validation** is separate and much heavier
(it instruments shaders to catch out-of-bounds descriptor/buffer access at execution time): it sits
behind its own `validation.gpu` CVar (`SS_VALIDATION_GPU=1`), off by default and not implied by
`--strict`.

**Run it after any change substantial enough to affect runtime behavior** (engine/render/ECS/asset
code, the frame loop, anything touching Vulkan), and not for docs/comment/build-script-only edits.
Build first (`cmake --build build --config Debug`), then smoke-test. It needs a **real GPU/display**
(Vulkan), so it is a **local** gate that cannot run on hosted CI; the GitHub `build` workflow
compiles and runs the GPU-free unit tests (`ctest --test-dir build -C Debug --output-on-failure`),
nothing that needs a device. The harness sets `VK_ADD_LAYER_PATH` itself so validation layers load.

The harness also sets `SS_VALIDATION_NONFATAL=1`: by default the Vulkan validation messenger
asserts (and the process dies) on the first ERROR, so you only see one error per run. With this env
var set, every validation error is logged and the app keeps running, so a single smoke run surfaces
**all** of them at once: the harness then detects failures by scanning the log, not the exit code.
Set it yourself when debugging validation interactively. GPU resources are also named via
`SetVulkanObjectName` (`VK_EXT_debug_utils`), so validation/RenderDoc report e.g. `Swapchain[0]`
instead of a raw `VkImage 0x...` handle.

`Reflections` and `AlphaBlend` are the Runtime booted on the testbed scenes of the same names (`AlphaBlend` with `SS_RENDER_TRANSPARENT=1`), so a scene or flag that stops loading fails the gate (#282). A target whose scene file is missing fails before anything launches; `--scene` overrides every target's scene. Neither has run on a GPU yet.

**Headless mode (`SS_HEADLESS=1`, or `--headless` on `smoke-test.py` and `perf-bench.py`) needs no unlocked desktop.** The `headless` CVar creates the GLFW window hidden (ImGui's GLFW backend and input still get a window handle), creates no `VkSurfaceKHR` or swapchain, and makes `VulkanContext` own four offscreen BGRA8 images in the swapchain's place. `BeginFrame` signals the image-available semaphore with an empty submit instead of acquiring, and the end of the frame consumes the render-finished semaphore with an empty wait-only submit instead of presenting. Device and queues, the frame graph, asset streaming and the settle check run as before. Both scripts print `Mode:` as `HEADLESS` or `windowed`. Headless perf numbers skip present, so capture committed perf baselines windowed.

**A hung GPU must not take the machine with it.** The harness kills the process tree when the app prints nothing for `--stall-timeout` seconds (default 60; 0 = off) as well as at the wall-clock `--timeout`, and `VK_ERROR_DEVICE_LOST` / "device lost" anywhere in the log fails the run. On AMD a hung submission can end in a Windows bugcheck (0x133) instead of a device reset, so the earliest sign has to stop the run. `Scripts/test_smoke_test_watchdog.py` covers the watchdog and the marker GPU-free.

**Cached SPIR-V is validated before use.** `Engine/cache/shaders/<stem>_<key>.spv` has a sidecar `.spv.key` (key, size, content hash). `ValidateCachedSpirv` (`Render/SpirvBlobValidation.hpp`, `SpirvBlobValidationTests`) rejects a blob with a bad magic, a version outside 1.0-1.5, a size or hash that differs from its stamp, a stamp for another key, or no stamp; `VulkanShader` then deletes it and recompiles with dxc. A cache from before the sidecar existed is recompiled once, so a build shipping a warm cache without dxc must ship the sidecars too. A rejected blob is deleted even when dxc is missing, so that call then fails. Deletion happens only under the per-path compile lock; the unlocked pre-check never removes. The compiler publishes the stamp before renaming the blob into place, so a blob is never visible without its stamp. Unverified on a GPU.

**A run passes only once assets settle.** After the frame budget the app keeps running until
`AssetManagerSingleton::PendingLoadCount() == 0` and no bindless slot is still the placeholder
(`UnsettledReason`, reached through `Layer::SmokeUnsettled`), until `smoke.settle.seconds` have passed since process start
(the harness sets it to `--timeout` minus 10); otherwise it logs `[error]` and fails. A stuck cook
used to pass because only the frame count was checked. `--cold --scene <Sponza.world>` covers the
cook path, and needs a generous `--timeout`.

**Smoke and perf-bench do not cover the unit tests.** Both boot the app and watch it behave, so
neither notices a broken exact-string expectation: `PerfBenchTests` asserts the JSON the benchmark
writes, character for character. Run `ctest --test-dir build -C Debug --output-on-failure` (or the
`Snowstorm-Tests` target) before pushing any change to a serialization or report format, since CI
runs it and a green smoke run says nothing about it.

## Scene capture gate (does it LOOK right)

Smoke proves a scene boots and settles; it cannot see a frame that is all magenta (the Runtime shown only a magenta sky on 2026-10-19 passed it). `Scripts/scene-capture-check.py` captures Sponza, Reflections, AlphaBlend and Pong headlessly and fails on two things: an error frame (one colour, magenta or black over most of the frame; no golden needed) and a FLIP above `--threshold` (0.10) against the committed golden `Scripts/scene-golden/<adapter-slug>/<scene>.npz`. A missing golden is exit 2 (SKIP), never a pass, though the error-frame check still runs. Each run writes PNGs to `Scripts/.scene-captures/`; `--update-golden` records new goldens, only after looking at those PNGs. `Scripts/test_scene_capture_check.py` covers the detector GPU-free. The gate has not run on a GPU yet and no golden is committed.

**A PR that changes rendering attaches before and after captures from the Z2** (the PNGs above, same scene, same adapter), and a showcase page shows a real capture of its scene, not a debug buffer.

**The Runtime resolves `startup.project` and `startup.scene` against the working directory first, then the engine root** (`ResolveStartupPath`), so a double-click works. A project, registry or scene it cannot load logs `[error]`, shows a message box (headless runs only log) and exits; it never renders an engine default sky over an empty world.

## GPU perf benchmark (run before/after any render-path change)

`Scripts/perf-bench.py` is the GPU analogue of the smoke test: a golden-file microbenchmark gate.
It runs the Editor headlessly once per **RT-effect config** (via `perf.bench.frames` /
`SS_PERF_BENCH_FRAMES`), each of which averages the render graph's per-pass GPU timings over a fixed
frame budget and writes a JSON (`PerfBench.hpp` builds it; `Application::Run` drives it past a detected
steady state, which also covers the 1-frame timestamp lag; see "Warmup is detected, not assumed" below).
The script parses each JSON, prints a per-pass
table, and **diffs against a committed baseline** in `Scripts/perf-baseline/`, failing (exit 1) if any
pass regresses beyond **both** `--threshold` (default 15%) and `--abs-threshold` (default 0.10 ms).
Both apply because a percentage alone is meaningless on a sub-ms pass: back-to-back runs of the same
binary move `TemporalResolve` by ~0.08 ms, which reads as +50% on a 0.16 ms pass. The absolute floor
keeps those passes gated against a real regression rather than excluding them outright.

```
py Scripts/perf-bench.py                    # run the matrix, diff vs baseline, PASS/FAIL
py Scripts/perf-bench.py --update-baseline  # capture current results as the new baseline
py Scripts/perf-bench.py --only +gi         # one config (rt-off | shadows | +ao | +refl | +gi | ssgi | shadows-stoch)
py Scripts/perf-bench.py --frames 300       # more frames = less noise WITHIN a run
py Scripts/perf-bench.py --repeat 5         # more independent runs = less noise BETWEEN runs (default 3)
py Scripts/perf-bench.py --compare-exe <ref-exe>   # interleaved A/B vs another build (measure a CHANGE)
py Scripts/perf-bench.py --compare-exe <base-exe> --pairs 3 --gate   # same, exit 1 on a resolved regression
py Scripts/perf-bench.py --canary-pass Editor      # normalise out a global clock shift
py Scripts/perf-bench.py --gpu 5070         # pin the adapter on a multi-GPU box
```

The config matrix (`rt-off → shadows → +ao → +refl → +gi`) enables one RT effect at a time, so the
**Forward-pass ms delta between adjacent configs is that effect's cost**: the RT effects are inline in
the Forward pass, so this A/B *is* the per-effect timing (there's no separate GPU scope per effect, by
design: shadows, AO, GI and reflections are branches of one DefaultLit fragment shader, so a timestamp pair cannot separate them without splitting the draw). `Forward` carries nested rows (`depth` 1 in the JSON): `ForwardOpaque` (the batch flush, where the inline RT work lives), `Sky` and `Transparent`. A new row reads as a new pass to the gate until a baseline is re-captured. Two trailing configs sit outside that ladder, each repeating one rung with a different
producer for the same effect: `ssgi` repeats `+gi` with the screen-space GI producer (so it diffs
against `+refl`), and `shadows-stoch` repeats `shadows` with the stochastic aggregate pass
(MegaLights-lite) instead of one inline ray per light (so it diffs against `rt-off`). Read the
shadow pair as one point on a curve, not a verdict: inline cost grows per light while stochastic is
constant, so the ranking flips with light count and a fixed scene cannot show that.

**The stochastic producer is EXPERIMENTAL and off by default; inline RT is the supported path.** It
is more temporally stable on the gate (tFLIP 0.0131 against inline's 0.0154) and constant in light
count, but it shows artifacts under camera motion where two point lights overlap, consistent with
per-pixel light selection differing between neighbouring pixels, and it leans on the shadow a-trous
to hide them (#170). Neither the gate nor perf-bench found this, because the route never renders the
lit side aisles (#169). Treat its numbers as characterising a prototype, not a shipping technique. It also flips on
`render.shadows.specular.demodulated`, which the rung leaves at its shipping default (on) and which
adds a second denoise chain (the `ShadowSpec*` rows) the inline path has no analogue for. At Sponza's
light count, in ms over `rt-off` from the committed baselines: 9070 XT inline 2.272, stochastic 1.723
with that chain and 0.895 without; 5070 inline 1.294, stochastic 3.362 and 2.109. So the ranking
inverts across vendors rather than across configs: on AMD stochastic wins outright, on NVIDIA inline
wins by 2.6x. The spec chain alone is 0.828 ms on the 9070 XT and 1.253 ms on the 5070. Sub-0.05 ms
passes are ignored (timestamp noise).

**`StochasticOverlap.world` plus `camera-paths/stochastic-overlap.json` is the repro for #170.** A 16 m
corridor lit only by two shadow-casting point lights 3 m apart (range 9, so their falloffs overlap
over the whole mid-section), with six columns on the camera side and three crates behind, so each
occluder throws two crossing shadows and every penumbra edge sits in the overlap. The route strafes
past both lights at 1 m/s, 1.8 m from the back wall. Sponza's aisle route (#169) reaches the overlap
at one probe with the lights 7.2 m apart. Look at the raw estimator, since the a-trous masks the defect:

```
Snowstorm-Runtime --startup.scene=Projects/Sandbox/assets/scenes/StochasticOverlap.world \
  --camera.path --camera.path.file=Projects/Sandbox/assets/camera-paths/stochastic-overlap.json \
  --render.shadows.mode=2 --render.shadows.stochastic --render.shadows.denoise.iterations=0
```

Drop `--render.shadows.stochastic` for the inline control, which should show no seams. The scene has no
baselines and is not wired into `quality-motion.py`. It was authored without a GPU and has not been
rendered: that the artifact is visible in it is unconfirmed.

**Warmup is detected, not assumed.** Sampling begins once the rolling 30-frame GPU-time window's
peak-to-peak spread drops below `perf.bench.warmup.epsilon` (default 5%) of its mean, capped by
`perf.bench.warmup.maxframes` (600, after which the run proceeds and logs that it is NOT from a steady
state). The old fixed 15-frame warmup was ~0.25s and measured on Sponza takes **53 frames** to actually
settle, so every run before this averaged part of the GPU clock ramp, with the result depending on how
warm the machine already was and no way to tell from the JSON.

**The dominant noise source is run-level, not frame-level.** Three identical back-to-back runs on an RX
9060 XT spread **8-12% on every pass**, while each pass's *minimum* moved only ~3%: the GPU still reaches
peak briefly in every run but spends progressively more frames throttled, which is a DVFS/thermal
signature rather than workload variance (every pass moving by the same factor is a clock change, not a
code change). More `--frames` cannot average that out because it is drift BETWEEN launches, so the script
runs each config `--repeat` times (default 3) and takes the **median**, which rejects a single throttled
outlier as a mean cannot. Each pass carries a quartile **interval** (`q1Ms`/`q3Ms`) alongside the median, and the gate compares
INTERVALS rather than a point delta against a fixed percentage: disjoint with the current run higher is a
regression, overlapping means the runs do not separate whatever the point delta says, and that reads
**INCONCLUSIVE** rather than PASS. A gate must not rule on a difference below its own measurement error.
Baselines predating the interval fields (or `--repeat 1`, which cannot produce one) fall back to the
threshold plus a range check. **Check what else is using the GPU before believing any number.** A remote-desktop session
(Parsec/RDP/Steam Link) hardware-encodes the framebuffer on the same adapter, and its load tracks screen
content and network conditions, which reproduces exactly this signature. So does a browser or Discord with
GPU acceleration on. Benchmark from the console with the streamer stopped, or accept that only a paired
A/B is trustworthy.

**Interval separation is not a magnitude test, so a regression must also clear `--abs-threshold`.** With a
`--repeat 5` baseline the intervals get tight enough that any reproducible sub-1% difference separates
cleanly: without the floor, a baseline re-gated minutes later against the binary that captured it fails on
both adapters, on differences as small as 0.000 ms. Separation below the floor still prints, as `separated
but under floor`, so a small real shift stays visible without failing the run.

**`rt-off` on the 9070 XT is noise-dominated and its absolute numbers are not portable.** It is the only
config light enough (~2 ms/frame) to leave the GPU idle between frames in a Debug build, so the adapter
downclocks and every pass inflates together. Measured: 8.3% run spread at `--repeat 5` against 0.2-2.2% for
every other config, and the same config on the 5070 spreads 2.8%. A ~20% swing there is the config, not the
change, and an interleaved `--compare-exe` A/B is the only way to read it; the golden-baseline path cannot.

**To measure a CHANGE, use the paired A/B, not the golden baseline.** `--compare-exe <ref-exe>` runs two
builds interleaved (A,B,A,B,...) in one session and reports the median per-pair delta with the pair-to-pair
spread. A stored baseline cannot be corrected for drift: it carries whatever clock, thermal and contention
state existed when it was captured. Alternating inside one session puts both arms under the same
conditions, so common-mode noise cancels in the difference. A median delta smaller than the spread means
the pairs disagree and prints `inconclusive`. This needs no baseline, so it also works on an adapter that
has none. The golden-file path answers a different question ("did this drift from the committed numbers")
and stays the right tool for regression gating.

**On a machine that cannot pin clocks, the A/B against the base build is the gate; stored baselines are
references.** A re-run of the baseline's own commit on the Z2's 8060S fails with disjoint IQRs between
sittings, so the stored-baseline gate cannot be trusted there. `--compare-exe <base-exe> --pairs 3 --gate`
adds a verdict after the report: a config fails when the TOTAL or any pass is resolved (at least 2 pairs,
median paired delta larger than the pair-to-pair spread) AND over `--threshold` AND over `--abs-threshold`.
An inconclusive result passes, because the A/B could not show a regression. Exit 1 on a resolved
regression or a failed run. Without `--gate` the A/B stays an instrument and exits non-zero only when a run
fails, so a green exit then means "the runs completed", never "perf is fine". It prints one `VERDICT`
line per config and a closing PASS/FAIL. A failed run ends the log with `FAIL: a run failed during the A/B in: <config> (pair N A|B (exe), exit <code>|timeout <s>s|no JSON written)`, so the cause survives a truncated log tail.

**The two readouts use different verdict rules on purpose.** `compare` gates, so a finding must clear
`--abs-threshold` as well as the statistical test: materiality. `print_ab` measures, so it asks only
whether the pairs agree on size and sign: resolution. Giving the A/B a materiality floor would delete what
it exists to find. d74cb76's stride tradeoff is +0.034 ms on GIDenoise0 and -0.047 ms on GIDenoise2, both
under a 0.10 ms floor, and those two numbers ARE the finding; the full-res chains that survive such a
floor needed no A/B to see. Both readouts do share the 0.05 ms `NOISE_FLOOR_MS`, below which a percentage
means nothing either way.

`--canary-pass <name>` is the golden path's remaining correction: it scales the run by how much a pass
the change CANNOT affect moved against the baseline, cancelling a global clock shift that path has no
other way to see. It has no default on purpose, since naming a pass the change does affect silently
rescales away the result, and only the caller knows which is safe. It corrects a multiplicative shift
hitting everything alike, not contention landing unevenly.

Removing the noise at its source still beats averaging over it: a **stable power state** (AMD via the
Radeon Developer Tool Suite, NVIDIA via `nvidia-smi --lock-gpu-clocks`) is the real fix where the hardware
and tooling allow it.
`--pin-clocks` does it for NVIDIA: it locks the adapter selected by `--gpu` to its max graphics clock
(`--pin-clocks-mhz` lowers it if that throttles thermally) with `nvidia-smi --lock-gpu-clocks`, which needs an
elevated shell, and resets on exit including failure and Ctrl-C. AMD on Windows has no scriptable
mechanism, so there the flag prints `UNPINNED` in the header and changes nothing. Each JSON records
`clocksPinned`, and a diff against a baseline captured in the other state warns that the absolute numbers are
not comparable (a baseline predating the field counts as unpinned). `Scripts/test_perf_bench_pin.py` covers
the pure parts. Like
smoke, it needs a **real GPU** (Vulkan timestamps) so it's a **local** gate, not CI; on a device
without timestamp support the JSON sets `timestampsSupported:false` and the run counts as a SKIP
(exit **2**), never a pass and never a false FAIL.

**Baselines are keyed by adapter**: `Scripts/perf-baseline/<device-slug>/<config>.json`, where the slug
comes from the device name the run reports. GPU differences make ms non-comparable, so a run only ever
diffs against the set captured on the adapter it is running on, and a box with two cards keeps two
independent sets (the repo holds `amd-radeon-rx-9070-xt` and `nvidia-geforce-rtx-5070`, plus sets from other machines:
`amd-radeon-rx-7900-xtx`, which predates the resolution/pose stamping below and so has an unknown viewpoint,
and `amd-radeon-rx-9060-xt` and `amd-radeon-tm-8060s-graphics`, stamped at 1717 wide). Cross-vendor comparison is then a deliberate read
across two directories rather than an accidental mixture inside one set, which would turn every
cross-config delta into effect-cost plus hardware difference. Missing set = the gate prints the raw
numbers and exits **2** (SKIP), which is not a pass: it compared nothing, so it cannot claim one.
On a multi-GPU machine `SS_CONFIG_IGNORE` also discards the persisted
`render.gpu` pick, so selection falls back to auto and the adapter is whatever the driver enumerates
first; `--gpu` pins it, taking a short all-digits value as a candidate **index** and anything else
(including a model number like `9070`) as a case-insensitive name substring. Re-baseline deliberately
(with a commit) when a change *intends* to shift perf, never to paper over an unexplained regression.

**A baseline is keyed by resolution and viewpoint, and the script pins both.** `BENCH_CAMERA` feeds
`camera.override` and `BENCH_RESOLUTION` (1920x1080) feeds `render.resolution.width/height`, so both
live in the repo rather than in per-machine state. Every JSON still stamps `width`, `height` and the
6-value `camera`, and a mismatch is a SKIP (exit **2**) rather than a diff, since a different render
size moves *every* pass by roughly the same factor and reads as a global regression.

Resolution had to be pinned because nothing else pins it: the Editor renders at whatever size the
local ImGui dock layout gives its viewport panel, so a committed baseline silently stopped matching
when someone rearranged their editor, and the gate then compared nothing while still looking like it
ran. The committed sets had drifted to three different resolutions by accident of layout (1915x1064,
1717x979, 1677x999). `render.resolution.width/height` forces the render target size on both hosts
(0 = follow the window/panel, the default); the target is offscreen, so forcing a size needs no window
that big and the editor panel just displays the result scaled.

Changing `BENCH_CAMERA` or `BENCH_RESOLUTION` invalidates every baseline, so re-capture all adapters
in the same commit. A baseline predating these fields carries none of them and is compared without the
check; the `amd-radeon-rx-7900-xtx` set is in that state. The `amd-radeon-rx-9060-xt` and
`amd-radeon-tm-8060s-graphics` sets carry a 1717-wide stamp from before the pin, so they SKIP until re-captured.

**Nondeterministic GPU numbers across runs point at the shader cache first.** Clear
`Engine/cache/shaders/*.spv` and re-run before trusting any before/after comparison; a stale cache
means the run measured a mixture of old and new shaders. If the numbers still move after a clean
cache, that is a real race and a genuine finding.

## Shader occupancy gate (RGA, static)

`Scripts/rga-occupancy.py` is the static analogue of perf-bench: a golden-file gate on shader
register/LDS pressure and spills, the determinants of GPU occupancy. It needs no GPU run. It feeds
every compiled SPIR-V module in `Engine/cache/shaders/` through the Radeon GPU Analyzer offline
compiler for a target ASIC (default `gfx1100`, the RX 7900 XTX; `--asic gfx1200` for RDNA4), parses the per-shader stats CSV
(USED_VGPRs/SGPRs, USED_LDS_BYTES, VGPR/SGPR spills, SCRATCH_MEM, ISA_SIZE), collapses each shader's
permutations to the worst case keyed by base name (so a source edit re-compares the same logical
shader, not a churning content hash), and diffs against `Scripts/rga-baseline/occupancy-<asic>.json`.

```
py Scripts/rga-occupancy.py                    # analyse cache, diff vs baseline, PASS/FAIL
py Scripts/rga-occupancy.py --update-baseline  # capture current results as the new baseline
py Scripts/rga-occupancy.py --only Reflection  # one shader (base-name substring)
py Scripts/rga-occupancy.py --livereg --only GIDenoise  # pinpoint the peak live-VGPR instruction
py Scripts/rga-occupancy.py --dry-run          # print planned RGA invocations, don't run RGA
```

`--livereg` is an investigation mode (not gated): it runs RGA live-VGPR analysis and prints the
instruction holding the most live registers, the actionable target for cutting a shader's VGPR count
(e.g. GIDenoise.comp peaks at 184 live VGPRs around a `v_cndmask` block).

The **primary gate is VGPR-limited occupancy**: RGA's CLI has no occupancy column, so the script
derives waves/SIMD from the VGPR count, per architecture family, verified against AMD's docs. RDNA3
(`gfx11`) and RDNA4 (`gfx12`) desktop parts share a 1536-VGPR (192 KB) file and 16 wave slots, so both
reach full occupancy at <=96 VGPRs, but allocation granularity differs (12 vs 24), which moves where
the wave count steps: they disagree at 36 of the 256 possible VGPR counts, so neither model stands in
for the other. An unmodelled architecture yields no occupancy figure rather than a wrong one, which
disables the primary gate, so add a model before targeting a new family. It fails (exit 1) when
occupancy drops (fewer waves), a spill appears (0 to >0, hard fail), or LDS/ISA rises beyond
`--threshold` (default 10%). Raw VGPR% is intentionally not gated -- a VGPR rise that doesn't cross a
wave boundary costs nothing. The occupancy is *theoretical* and VGPR-only (LDS occupancy needs the
workgroup size RGA offline reports as 0); measure achieved occupancy with RGP. Baselines are committed
for `gfx1100` (RX 7900 XTX), `gfx1200` (RX 9060 XT) and `gfx1201`. On `gfx1200` exactly two of 52 shaders are
occupancy-limited, `DefaultLit.frag[inlineshadow]` (130 VGPRs, 10/16) and `GI.comp[restir]` (103, 12/16);
every other shader hits 16/16 and none carries scratch. `GIDenoise.comp` was the worst offender at 191 VGPRs / 8 waves until d74cb76 rolled its outer
a-trous loop.

**Occupancy is defined once, in `vgpr_occupancy()` here, and imported by anything else that needs it.**
`Scripts/shader-stats.py` briefly carried its own copy with an 8-VGPR granularity, which disagreed with
this model (12 on gfx11, 24 on gfx12) and scored `DefaultLit.frag[inlineshadow]` 12/16 against the gate's
10/16. Two tools disagreeing about the same hardware is worse than either being wrong on its own, and a
count near an allocation boundary is exactly where it shows: on gfx12 a shader past `5*24 = 120` VGPRs drops from 12 to 10 waves.

**RGA is AMD-only**, so this gate cannot cover NVIDIA: its target list is `gfx11xx`/`gfx12xx` and
nothing else. The Vulkan-native equivalent is `VK_KHR_pipeline_executable_properties`
(`vkGetPipelineExecutableStatisticsKHR` reports register count and spills once pipelines are created
with `VK_PIPELINE_CREATE_2_CAPTURE_STATISTICS_BIT_KHR`), which both vendors' drivers implement. That
is a *runtime* query needing the real device and driver, not a static offline pass, so it would be a
separate GPU-gated harness rather than an extension of this one, trading CI coverage for numbers that
reflect the shipping compiler.
Stage per module is read from the SPIR-V `OpEntryPoint` execution model, not
the filename, so the stage-less `IBL*.hlsl` shaders resolve correctly. RGA is **pinned** to a version
+ SHA-256 in the script (its stats columns and compiler drift between versions, like the clang-format
pin) and **auto-bootstraps**: if not found via `--rga` / `SS_RGA` / PATH it downloads the pinned
Windows build into `Tools/rga/` (~238MB, one-time, cached, gitignored), so a fresh box is fully
headless. The one honest limit: this gates *theoretical* register/occupancy, not *achieved* occupancy
/ bandwidth / stalls (measure those with RGP, runtime capture, headless via `RadeonDeveloperPanelCLI`),
and the offline compiler can differ slightly from the live driver. Re-baseline deliberately (with a
commit) when a change intends to shift register pressure.

It exits **2** (SKIP), not 0, whenever a shader was never actually compared: no baseline for this
ASIC, a shader new since the baseline, or a baselined shader missing from the analysed SPIR-V. That
last case is the runtime-cache trap below, and it is the common one: an editor run only caches the
shaders it used, so the default invocation silently skipped 14 of the baselined shaders and still
printed PASS before the exit code was split. `--only` narrows the baseline to the same filter, so a
spot check compares its one shader and stays a genuine pass.

**Input SPIR-V (two sources, one baseline).** Locally the gate reads `Engine/cache/shaders/`,
populated by any editor build+run. But a clean checkout / CI has no cache and no GPU, so
`Scripts/cook-shaders.py` compiles every shader offline with the engine's exact dxc flags
(`Tools/ShaderCook` includes `Render/ShaderCompile.hpp`, the same command-line builder the runtime
calls; the script builds it on first use with plain CMake. Profiles `vs/ps/cs_6_5`, entry `main`, `SS_RAYTRACING`/`SS_FP16` permutations)
into `Engine/cache/shaders-cook/`. The cook reproduces the runtime-cache numbers **bit-for-bit**, so
both paths gate against the same committed baseline; the baseline is generated from the cook so it
also covers shaders never exercised in a run (`Metrics.comp`, the `Neural*.comp` passes). The
baseline holds the worst case across **both** permutations, so reproduce it the way CI does, with
both variants and the cook directory:

```
py Scripts/cook-shaders.py --variants rt,base
py Scripts/rga-occupancy.py --spv-dir Engine/cache/shaders-cook
```

Cooking the default `rt` variant alone drops the `base` permutation from every entry, so any shader
whose worst case lives there is re-baselined to a weaker number and the local gate stops agreeing
with CI. Pointing the gate at the runtime cache (`Engine/cache/shaders`, its default) is the other
trap: a `--update-baseline` from there deletes the entries for shaders no editor run exercises. Call-site
and dynamic permutations live in `Scripts/shader-permutations.txt`: add a line there when a call site
starts passing a new define. The flags need no sync, since the runtime and the cook share
`BuildDxcCommandLine`; `py Scripts/cook-shaders.py --dry-run` prints the planned command lines
without dxc. The runtime cache key (`ComputeShaderKey`, flags tag `v5_...`) length-prefixes and chains its fields, so define order matters and a repeated define cannot cancel; the dxc version is not in it yet, so clear `Engine/cache/shaders` after upgrading `Tools/dxc`. `cook-shaders.py` also replaced the stale `check_shaders.py` (which still
expected the old `#type` split and silently compiled nothing).

**This gate runs in CI** (`.github/workflows/shaders.yml`): unlike smoke-test and perf-bench, RGA is
static and needs no GPU, so hosted CI cooks the shaders and runs the occupancy gate on every shader
change. RGA is cached across runs (actions/cache) so only the first pays the download.

### Compiler feedback on shader PRs (information, not a gate)

`py Scripts/shader-feedback.py report --asic gfx1151,gfx1200 --spv-dir Engine/cache/shaders-cook --out head.json` writes RGA's per-shader numbers as JSON (VGPRs, SGPRs, LDS, scratch, spills, ISA bytes, ISA instruction count, theoretical waves/SIMD; worst case over permutations) per ASIC; `diff base.json head.json --markdown c.md` lists what changed. `.github/workflows/shader-feedback.yml` cooks base and head on every PR that touches `Engine/Shaders` and posts the diff as one updating comment. It is a static proxy for shortlisting ideas, never a merge gate; confirm a candidate with `perf-bench.py --compare-exe`. gfx1151 (the Z2's 8060S) reuses the gfx11 occupancy model; that RGA 2.14.2 compiles for gfx1151, and that RDNA3.5 shares the 1536-VGPR file, are unverified: an ASIC RGA rejects is listed under `errors` in the report. `Scripts/test_shader_feedback.py` covers the pure logic; the RGA runs and the ISA instruction parse have not run on real RGA output.

### Reading an RGP capture without the GUI

`rgp-capture.py` writes a `.rgp` only RGP's GUI can open. `py Scripts/rgp-read.py capture.rgp -o out.json` reads the legacy SQTT container (layout: AMD's MIT-licensed `sqtt_file_format.h`, GPUOpen-Drivers/pal, spec 1.6) into JSON: chunk inventory, ASIC info (offsets verified by compiling the header's struct), API info, clock calibration, PSO names, and per-frame GPU time summed from the queue-event submits (`gpuMs`, converted with the ASIC chunk's timestamp frequency). `--diff base.json cur.json` compares median frame GPU ms (percent and `--abs-threshold` floor, exit 1 on a rise). The SQTT_DATA token stream (achieved occupancy, instruction timing) has no public decoder and is listed but not decoded. An RDF-container file (RGP 2.x) exits 2 as unsupported. `Scripts/test_rgp_read.py` uses synthetic captures built from the documented layout: no real `.rgp` has been read, and whether the pinned RDTS build writes the legacy or the RDF container is unverified.

### Cross-vendor shader statistics (driver-reported; `--gate` is local and opt-in)

RGA is the *Radeon* GPU Analyzer, so the occupancy gate is structurally AMD-only and cannot see half of a
cross-vendor comparison. `Scripts/shader-stats.py` is the other half: `VK_KHR_pipeline_executable_properties`
asks whichever driver actually compiled the pipeline for its own statistics.

```
py Scripts/shader-stats.py --compare 9070 5070   # capture both adapters, cross-vendor table
py Scripts/shader-stats.py --gpu 5070            # one adapter
py Scripts/shader-stats.py --json <path>         # report an existing capture, no GPU run
py Scripts/shader-stats.py --compare 9070 5070 --frames 400 --update-baseline
```

**Coverage is what the run built, not the shader set.** Pipelines are created lazily, so a capture holds
only what the app compiled: two identical back-to-back runs on the 9070 XT gave 21 and 22 executables,
the second additionally creating DefaultLit's `[noinlineshadow]` permutation. RGA cooks every shader and
permutation offline and is deterministic, so **RGA stays the authority for AMD coverage and for anything
gated**; use this for NVIDIA, where no offline analyser exists, and for the cross-vendor comparison on
shaders present in both. `--frames 400` reliably builds the RT and denoise pipelines; the 90 default
leaves `GI.comp` and `Reflection.comp` out entirely.

`py Scripts/shader-stats.py --gate` (#168) diffs a capture, or `--json <path>`, against that baseline: exit 1 when a spill appears (0 to >0) or a register rise costs occupancy (AMD: fewer waves by `rga-occupancy.py`'s model; NVIDIA: over `--threshold` and at least 8 registers, an upper-bound model), exit 2 when nothing was compared. Withheld columns are never gated (so NVIDIA spills are not, today), and coverage drift is reported, not failed. Permutations share a (pipeline, stage) key and pair by sorted register count. `Scripts/test_shader_stats_gate.py` covers the pure logic; the gate has not run against a fresh GPU capture.

`Scripts/shader-stats-baseline/<device-slug>.json` is the committed, citable record. Without it these
numbers exist only in a gitignored `Engine/cache` file, which no reader can check.

Driven by the `shader.stats` CVar, which gates both the device extension and
`VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR`; that bit makes the driver retain compiler metadata and
slows pipeline creation, so a normal run never sets it and is unaffected (verified: perf `+gi` PASSes
unchanged). It needs the device, so it is local, and it does **not** replace RGA, which is static, gated,
and runs in CI on no GPU.

**Vendors report different things, and only registers survive the comparison.** AMD gives
`numUsedVgprs`/`numUsedSgprs`/`ldsUsageSizeInBytes`/`scratchMemUsageInBytes`; NVIDIA gives `Register
Count`/`Binary Size`/`Local Memory Size`/`Stack Size`. Only the register count and the spill indicator
mean the same thing, so only those are put side by side.

**A driver statistic can be wrong, so the tool classifies before reporting.** Constant-and-zero across
every executable is a real result (nothing spilled) and is noted. Constant-and-non-zero carries no
information. Constant non-zero HIGH 32 bits with varying low bits is a 32-bit value written into the
64-bit union without clearing the upper half, which the RTX 5070 does for `Local Memory Size`: every
value is `0x10_00000000 + {0,16,32,48}`. The low half is very likely the real spill size, and the column
is still **withheld** rather than masked, because the mask is inference and a plausible fabricated number
is worse than a missing one.

## Image-quality gate vs the path tracer (run after any change to a lighting technique)

`Scripts/quality-bench.py` is the correctness counterpart to perf-bench: perf-bench answers "how
fast", this answers "how close to ground truth". Per viewpoint it captures the **converged path
tracer** as the reference, then each real-time technique, and reports **FLIP** (perceptual, lower is
better), **PSNR** and **SSIM** of technique vs reference, diffing against
`Scripts/quality-baseline/<viewpoint>__<technique>.json` and failing (exit 1) past `--threshold`
(default 10%). This is how real-time GI/denoiser work is measured in the literature (SVGF, ReSTIR,
NVIDIA FLIP).

```
py Scripts/quality-bench.py                    # capture ref + all techniques, diff vs baseline
py Scripts/quality-bench.py --update-baseline  # capture current metrics as the new baseline
py Scripts/quality-bench.py --only ssgi        # a single technique
py Scripts/quality-bench.py --ref-frames 400   # PT accumulation frames (reference convergence)
py Scripts/quality-bench.py --fresh-ref        # ignore the cached PT reference and re-capture
```

Both sides tonemap through the same LDR chain, so toggling `render.pathtrace` is an apples-to-apples
A/B: the engine's headless quality-capture (`quality.capture.frames`) dumps the final present to
`<path>_ldr.npy` and the script computes the metrics offline. The reference runs **unbiased**
(`pathtrace.clamp` and `pathtrace.weightclamp` both 0).

- **Runtime, not Editor.** Captures run `Snowstorm-Runtime` (no editor panels), and every capture
  forces `render.resolution.width/height` to **1920x1080** (`CAPTURE_RESOLUTION`, the override perf-bench
  pins), so the render size never follows the window (1177x649 and 1817x1009 were both observed in
  one session before #162). Metrics are still computed after a bilinear downscale to **1024x576**
  for cost, and as a safety net against a host that ignores the override. The cached PT references
  are keyed with `_REF_CACHE_VERSION` (bumped to 2 with this change), so captures made at window
  size are not reused. Committed quality baselines were captured at window size: re-capture them
  with `--update-baseline` on each reference machine; until then expect small metric shifts.
  `quality-motion.py` pins the same resolution for its route frames (and has its own cache version,
  3), so its committed motion baselines need the same re-capture.
- **Three Sponza viewpoints** (`atrium`, `floor`, `gallery`) share one position and vary orientation,
  covering content that stresses AO, GI and reflections differently. Two further candidate
  orientations were dropped as degenerate (yaw+pi was 99.7% dark; the side yaw 78.7% dark, 0%
  bright). Averaging across viewpoints is what `Scripts/quality-tune.py` minimizes, so a tuned
  parameter does not overfit one frame.
- **LPIPS is reported, not gated.** When `torch` and `lpips` are importable (`pip install torch lpips`),
  each technique line also prints LPIPS-AlexNet against the reference; otherwise a note says it is
  skipped. It is never auto-installed and not stored in the baselines, since it varies with the torch
  build and the weights download. In-engine LPIPS (#112) is not built: this is the offline path.
- **HDR-FLIP is reported, not gated (#157).** When a capture leaves `<path>_hdr.npy` (linear scene radiance
  from `v.SceneColor`, RGBA f2/f4, pre-exposure, so after TAA but before tonemap/FXAA/CAS), the script prints
  `HDR-FLIP` next to LDR FLIP and, with `--update-baseline`, stores `flipHdr` and the exposure range FLIP
  derived from the reference (`flipHdrParams`). Baselines without `flipHdr` are unaffected and the gate
  never reads it. LDR-FLIP stays: it is the image the user sees, including FXAA/CAS, which HDR excludes.
  Non-finite radiance is counted and zeroed with a warning. The HDR reference is cached beside the LDR one
  (`_REF_CACHE_VERSION` 3); a reference cached without HDR is re-captured once after an engine rebuild, in case
  the new build writes it. `Scripts/test_quality_bench_hdr.py` covers the metric plumbing on synthetic
  arrays. The engine writes `_hdr.npy` (next bullet) but it has not run on a GPU, so no
  HDR-FLIP number exists and the ordering against LDR-FLIP is unmeasured.
- **HDR-FLIP run-to-run spread (#157).** `py Scripts/hdr-flip-noise.py --ref <ref base> --runs <repeat bases...>` scores N repeat captures of one technique against one reference and prints the mean, stdev and range of `flipHdr`. That spread is the floor for any HDR-FLIP gate threshold; the script picks none and writes no baseline. `Scripts/test_hdr_flip_noise.py` covers it on synthetic arrays; no GPU capture has been measured with it.
- **HDR-FLIP under motion (#157).** `quality-motion.py` reports `flipHdr` per probe frame and as a mean (`HDR-FLIP ... (not gated)`), pairing each moving frame's `_f<N>_hdr.npy` with the HDR twin of its frozen-frame reference (`motion-f<N>__<key>_hdr.npy` in `Scripts/.quality-ref-cache`, written when the reference is captured). A reference cached before HDR capture has no twin and reads n/a until `--fresh-ref`. `flipHdr` is stored in the motion baseline JSON but never compared. `Scripts/test_quality_motion_hdr.py` covers the plumbing with stubbed metrics; no HDR number from a GPU run exists.
- **HDR capture (#157).** With capture on, the engine also writes `<path>_hdr.npy` beside `_ldr.npy` (motion frames: `_f<N>_hdr.npy`): `v.SceneColor` as the tonemap chain receives it, linear pre-exposure radiance, HxWx4, top-down, `<f2` for the RGBA16F real-time path and `<f4` for the RGBA32F path tracer. `render.exposure` is logged with it, not applied. It is a 1:1 copy into a texture the capture effect owns (`TransferSrc` on no hot target, no cost when capture is off) read back in the same pass as the LDR present, so the pair is one frame. It excludes everything after `SceneColor`: FXAA and CAS (TAA and the upscaler are included), so it cannot replace the LDR numbers. Not run on a GPU as of its PR; the pure format rules are `QualityCaptureFormat.hpp`, tested in `QualityCaptureFormatTests`.
- **`render.pathtrace.sampler` (#156) changes only the PT's low-sample error.** 0 (default) is PCG white noise seeded with the frame counter; 1 is Owen-scrambled 2D Sobol padded per decision (`Include/PtSampler.hlsli`, mirrored in `Render/QmcSampler.hpp` and tested by `QmcSamplerTests`), seeded per pixel only, so a Reset replays the same sequence. Fixed pair ids per decision keep an early-terminated path from shifting later dimensions. Every decision draws from it (pixel jitter, sun/point/spot/env NEE, lobe choice, BSDF, Russian roulette); `QmcSamplerTests` also fail when an integer constant in the shader copy is missing from the C++ mirror. The estimator and pdfs are unchanged, so the converged reference (and every committed quality baseline) is unaffected while the default stays 0; switching it restarts accumulation. Not yet run on a GPU, and the fixed-spp error ratio against PCG (the stop rule in the design) is unmeasured. `py Scripts/pt-convergence.py` produces it: per viewpoint, PT captures at N accumulated spp (1/4/16/64, `render.pathtrace.spp=1`, exact window of N frames) for each sampler, scored (FLIP, MSE) against the cached converged sampler-0 reference of `quality-bench.py`, with the PCG/Sobol ratio, the MSE log-log slope, a converged-equality read (mean-luma difference at the reference length, heuristic 0.5% tolerance) and the stop rule (FLIP ratio >= 1.5 at 4 and 16 spp). It gates nothing and writes no baseline. `Scripts/test_pt_convergence.py` covers the pure parts; the script has not run on a GPU.
- **`render.pathtrace.validreflection` (#155) keeps the specular reflection above the geometric surface.** `ResolvePbrHit` already bends `Ns` into the view hemisphere (`dot(Ns, V) > 0`, the black-rim fix); that does not stop `R = 2 (Ns.V) Ns - V` from dipping below `Ng` at grazing glossy edges. On (default off), `SpecularNormal` returns Cycles' `ensure_valid_reflection(Ng, V, Ns)` (`intern/cycles/kernel/closure/bsdf_util.h`, Schussler 2017): when `dot(Ng, R)` is under `min(0.9 dot(Ng, V), 0.01)`, solve the quadratic in `N'.z^2` for the smallest rotation of `Ns` towards `Ng` that meets it, pick the valid root closest to `Ns`, and return `Ng` if none is valid. One deviation from Cycles: squaring admits a root with the wrong sign of `Ix`, so a root is accepted only when the reflection it produces actually clears the threshold. `EvalBsdf`, `BsdfPdf` and the GGX half-vector sampling use `Nr` for the specular lobe; the diffuse lobe, env-NEE and the `NoL` rejection test keep `Ns`, as Cycles applies the fix per glossy closure only. `Nr` is recomputed at each call site, since a `Hit` field stays live across the bounce loop and cost `PathTrace.comp` a wave step (108 to 111 VGPRs, 14 to 12 waves/SIMD on gfx1100); the price is ISA size (+14% on gfx1100/1200/1201, in the baselines). Off, `Nr == N` and every term is arithmetically identical, so the converged reference and the committed quality baselines are unchanged. Where `dot(Nr, L) <= 0` the specular term is 0 while the pdf stays that of the sampler, so the estimator is unbiased for the BSDF as defined. `ValidReflection.hpp` is the CPU mirror, `ValidReflectionTests` check unit length, coplanarity with `Ns` and `Ng`, and the threshold over 20000 random grazing cases (a standalone build of the mirror held over 1.2M). Not run on a GPU: no grazing-glossy image compares on against off yet, so whether the artifact is visible in a scene is unconfirmed.
- **Eleven techniques**: `raster`, `ssao`, `rtao`, `ssr`, `rtrefl`, `ssgi`, `rtgi`, `all-rt`, plus the
  shadow A/B `rtshadow`, `megalights` and `megalights-nospec`. Each is a full real-time render with that
  one technique on, TAA enabled; only `all-rt` and the shadow entries override the shadow mode.
- **FLIP is pinned** to `flip-evaluator==1.7` (a perceptual metric that drifts between versions makes
  a committed baseline meaningless, same reasoning as the clang-format and RGA pins). It is optional:
  without the package the gate still runs on PSNR/SSIM, although it then reports the primary metric
  as ungated (exit 2) rather than passing on the two secondary ones. **numpy is required.**
- The PT reference is cached under `Scripts/.quality-ref-cache/` (gitignored, per-machine). The cache
  key does **not** track engine/shader edits, so use `--fresh-ref` after a change that could move the
  reference itself. Real-time captures are frame-capped by `--tech-maxframes` (default 200) since
  they never converge; the reference is uncapped because it does.
- Needs a **real GPU** (Vulkan + the path tracer), so this is a **local** gate, not CI. **Baselines
  are keyed by adapter**, `Scripts/quality-baseline/<device-slug>/<viewpoint>__<technique>.json`, the
  same scheme perf-bench uses. The reference is a path trace on the local adapter, so a baseline
  captured on a different GPU measures hardware difference on top of technique error: a second card
  gets its own directory, and `--update-baseline` there cannot overwrite the first one's committed
  numbers. A missing set exits **2** (SKIP) and refuses to gate, as does a directory hand-copied from
  another machine (each JSON also records its device, checked against the running one).
- **THIS gate needs a static camera.** Leave `camera.path` out of any run whose numbers are compared
  against another run of *this* script: it moves the camera while the gate is waiting for a converged
  fixed point that a moving image never reaches. The fixed viewpoints (`camera.override`,
  `SS_CAMERA_OVERRIDE`) exist for that reason and pin an arbitrary interior pose headlessly. Both
  hosts honour it: the Runtime applies it when it builds the authored camera, the Editor when it opens
  a scene, outranking the `<scene>.world.editor` sidecar. Measuring UNDER motion is a different gate
  with a different protocol, `quality-motion.py` below; it is not this one with the path switched on.

**`Reflections.world` is the testbed for reflection changes.** Sponza cannot register any reflection
change (#171): one low-contrast specular floor moves only 0.3% of pixels by more than 2/255. The scene
puts the reflected signal where a metric can see it: a polished floor (roughness 0.04, metallic 0.9)
and a mirror wall (0.02, 1.0) facing saturated and checker-textured pillars, a black pillar and a
white one beside a bright procedural sky, a five-cube roughness ladder (0.05 to 0.7) for the
roughness cutoff and roughness-driven kernels, and the girl mesh for a non-box silhouette. Only
existing assets and per-entity overrides are used, so it needs no registry rows. It has no committed
baselines and no emissive surfaces (a material override cannot set emissive).

Every run sets `SS_CONFIG_IGNORE=1`, so a capture is code defaults plus the technique's overrides and
never this machine's persisted `SnowstormConfig.cfg`. Note that only `all-rt` and the
three shadow entries override `render.shadows.mode`: every other technique renders with the default
shadow map, so shadowing is a constant across them rather than something they measure.

## Image-quality gate UNDER MOTION (run after any change to TAA, a denoiser, or reprojection)

`Scripts/quality-motion.py` is the temporal counterpart to `quality-bench.py`. A static viewpoint is
the wrong test for anything temporal: TAA, the SVGF-style denoisers and the stochastic shadow pass
all exist to exploit motion, and their characteristic failures (ghosting, disocclusion trails,
history rejection, boiling) appear only while the camera moves. This gate flies a committed camera
route and measures the frames rendered along it.

```
py Scripts/quality-motion.py                    # all techniques, diff vs baseline
py Scripts/quality-motion.py --update-baseline  # capture current metrics as the new baseline
py Scripts/quality-motion.py --only rtgi        # one technique
py Scripts/quality-motion.py --probes strafe    # one probe point
py Scripts/quality-motion.py --fresh-ref        # ignore cached PT references
```

**Protocol** (BMFR's, Koskela et al. TOG 2019: an animated sequence with a converged per-frame
reference, metrics averaged over it). One headless Runtime run per technique flies `camera.path` with
`quality.capture.at_path_frames` set, writing those route frames plus a `_poses.json` manifest of the
pose each was taken at. Ground truth for each captured frame is then a **separate path trace of the
world replayed to that frame and held there** (`sim.freeze_frame`), which is forced rather than
chosen: the path tracer resets accumulation on any view-projection change, so a moving path trace is
a one-sample noise image that never converges.

Freezing has to stop the whole world, not just pin the camera. `camera.override` holds the viewpoint
while animated props keep spinning through a 1200-frame accumulation, so the reference converges to a
smear of every angle they passed rather than the state the captured frame had. For the same reason
the reference cache is keyed on the ROUTE FRAME, never the pose: the route parks at its end, so
frames 900 and 901 share a pose while the props sit at different angles.

**The scene is `Sponza-Motion.world`**, Sponza plus four rotating props at eye height between the
route and the colonnade. The static gates keep plain `Sponza.world` deliberately: animating props
there would invalidate every committed quality-bench and perf baseline. A frame cap below the freeze
point silently breaks the control, since reaching route frame N means rendering N frames first.

**Frames come in adjacent pairs** (N, N+1), because averaging per-frame FLIP over a sequence provably
cannot separate stable distortion from flicker: two techniques with identical mean spatial error rank
the same whether one is steady and the other strobes. Four probes name route phases rather than
spacing evenly, since each breaks reconstruction differently: `dolly` (forward translation, mostly
history length), `strafe` (lateral motion past the colonnade, the canonical disocclusion generator),
`reversal` (the U-turn; rapid direction change is a documented pathological case), and `static` (past
the end of the open route, where it parks, so convergence once motion stops is measured too).

**Metrics.** Per-frame FLIP/PSNR/SSIM against that frame's reference, plus **tFLIP**, gated. tFLIP is
tLP's construction (Chu et al., TecoGAN, TOG 2020) with FLIP substituted for LPIPS: it compares how
much the technique changed between consecutive frames against how much the **reference** changed over
the same interval. The subtraction is the point, and it is measurable: on Sponza's dolly probe the
reference itself moves by FLIP 0.0932 between consecutive frames, so a naive frame-difference metric
reports 0.1151 as instability when the technique's actual excess is 0.0219, over 4x too high, and it
would rank a blurrier laggier result as more "stable". Report it as tFLIP, never as tLP: substituting
FLIP is a deliberate deviation that keeps torch out of the gate.

**ColorVideoVDP** (Mantiuk et al., TOG 2024) is reported when importable, never gated. It is the one
metric here that models temporal contrast sensitivity directly rather than inferring it, so it is the
one worth citing, but it needs torch. It is **not on PyPI**:

```
pip install git+https://github.com/gfxdisp/ColorVideoVDP.git
```

It is evaluated **per probe pair**, never over all captured frames at once. The probes sit far apart
on the route, so concatenating them hands the metric three enormous scene cuts which it reads as real
temporal content: measured, that inflates `all-rt` by 0.627 JOD, and the paper puts 1 JOD at roughly a
75% population preference. Two frames is thin temporal context, and thin beats fabricated.

**The two temporal metrics disagree, usefully.** On the 9070 XT baseline `rtgi` has the best tFLIP
(0.0078 vs `all-rt`'s 0.0126) while `all-rt` has the best JOD (5.090 vs 4.099). No contradiction:
tFLIP isolates temporal excess alone, ColorVideoVDP is spatio-temporal and `all-rt` is far more
accurate spatially. Read tFLIP for stability and JOD for overall perceived quality.

**The per-frame FLIP/PSNR/SSIM here are a SPATIAL gate measured under motion, not a temporal one.**
Measured across the technique matrix, this gate's mean FLIP correlates **+0.995** with quality-bench's
static FLIP: it is almost entirely re-measuring spatial accuracy. That is inherent to the reference,
not a bug in it. A converged per-frame path trace is a sequence of independent stills with no temporal
structure, so error against it has no temporal component to carry. The construction itself is the
field standard (BMFR, NoiseBase and Arm NSS all use per-frame converged references for animated
sequences, and freezing the world at state N to accumulate is identical to rendering frame N at high
spp when no shutter is modelled). What the canonical papers do NOT do is call it a temporal result:
SVGF and A-SVGF both report quality against a reference AND, separately, a reference-free temporal
number measured with a STATIC camera. k-DOP Clipping (Ikkala et al., SIGGRAPH Asia 2024) states the
conflation outright, that a supersampled reference "would introduce a constant error by also comparing
general TAA quality against supersampling".

So read the three families separately: FLIP/PSNR/SSIM for accuracy, **tFLIP** for stability,
**motionPenalty** for lag. Only the last two carry information the static gate does not.

**Naive frame-difference temporal metrics reward blur, and this is verified twice over.** SVGF says it
of its own results: EAW has the lowest temporal error while losing significant detail. TecoGAN
measures it, with ground truth scoring WORSE on T-diff (5.184) than bicubic upsampling (3.152), and
calls low T-diff from smooth output "an easy, but undesirable avenue for achieving coherency". That is
exactly why tFLIP subtracts the reference's own inter-frame change, and TecoGAN explicitly licenses
substituting a different perceptual metric into that construction (they swapped LPIPS for PieAPP and
got near-identical results), which is what tFLIP is.

**Ghosting has no published metric.** A-SVGF's headline contribution is "a significant reduction of
lag and ghosting" and the paper contains no lag or ghosting number anywhere; AMD, NVIDIA and Intel all
describe ghosting qualitatively. motionPenalty is therefore closer to a ghosting number than anything
shipped, which is a reason to report it carefully rather than confidently.

**Coverage is the weakest part of this gate, by a published standard.** ITU-T P.910 asks for at least
four source sequences spanning the SI/TI plane plus variety beyond it. This gate is one scene, one
route (two since #169) and four adjacent frame pairs, against SVGF's 5 scenes, A-SVGF's 4, BMFR's
7x60 frames and CG-VQD's 15 scenes. Finding an artifact off-route is the predicted consequence, not
bad luck.

**Do not rank the probes by comparing their scores to each other.** Each probe looks at different
content, so an absolute FLIP or JOD difference between two probes is mostly a difference in what is
on screen, not in how hard the motion is. JOD ranks `strafe` worst on every technique, and that is
NOT evidence that strafing is the hardest motion. Attributing error to motion needs a static control
at the identical pose, and measured that way (the moving frame against a static capture at the same
recorded pose, `all-rt`) the order is different: dolly 0.0887, strafe 0.1377, **reversal 0.1656**.
The `raster` row makes the trap explicit, since its `reversal` FLIP is the BEST of its four probes
while its motion penalty is the worst.

Velocity REVERSAL is therefore the costliest motion here, and it is not explained by speed or by
angular rate: arc-length reparameterisation holds translation at 0.0333-0.0340 units/frame across
every moving probe, and `strafe` carries 24x the yaw rate of `dolly` while costing less than the
reversal. What is special about the U-turn is that the velocity vector changes sign, which is the
documented pathological case for history rejection (FSR2 tracks high-velocity ghosting as its own
bug class). The `static` probe is the control that makes all of this readable: its penalty is an order
of magnitude below every moving probe (`all-rt` 0.0244 against 0.0887-0.1656), so the moving probes are
reporting motion rather than a protocol artifact.

**The `static` probe does NOT read zero, and should not be expected to.** Two reasons, both measured.
The camera parks but `Sponza-Motion.world`'s props keep rotating, so the world is still moving there
while the control freezes it. And the control accumulates while frozen whereas the parked capture only
recently stopped, which is worth ~0.002 of the residual: sweeping the control's accumulation over
25/100/400 frames moves `raster`'s static penalty 0.0132 -> 0.0152 -> 0.0156, saturating. Treat the
residual as the metric's noise floor, not as a validity check that must hit 0.

Baselines are keyed by adapter (`Scripts/quality-motion-baseline/<device-slug>/<technique>.json`) for
the same reason the static ones are: the reference is a path trace on the local card. Exit 0 within
threshold, 1 on a regression, **2** when nothing was compared. Needs a real GPU, so it is a local
gate, not CI.

**Every technique must fly the identical route**, or its frames and the cached references are
different viewpoints. The script re-checks each technique's manifest against the first one's and
hard-fails on any divergence rather than trusting it, because that determinism is the single
assumption the whole protocol rests on.

### Tuning against motion, and why the objective matters

`quality-tune.py --motion` flies the route and scores the probe frames instead of the static
viewpoints, searching `MOTION_PARAM_SPACE`: the denoiser and temporal-blend knobs the static
objective is measured blind to. `--objective jod` (default) minimises negated ColorVideoVDP;
`--objective flip` is kept for comparison and is measurably the wrong choice.

**FLIP is not a usable objective for a denoiser.** Tuning `all-rt`'s temporal knobs against motion
FLIP boundary-clamped four of six knobs, pinning both `ao.denoise.iterations` and
`reflections.denoise.iterations` at ZERO. Moving the camera does not fix that: FLIP rewards removing
blur either way. This is the repo's own DLSS-selection lesson one metric up, where PSNR favours the
blurry image so LPIPS decides; here FLIP favours the sharp noisy one, so a perceptual spatio-temporal
metric decides. Never optimise **motion penalty** either: it is the moving frame measured against this
renderer's own still, so an optimiser can drive it to zero by degrading the still.

**Its absolute scale is protocol-dependent, so never mix numbers across a capture-protocol change.**
60d154d clears temporal history on entering steady state whenever `quality.capture.frames > 0`, and
`run_motion_capture` sets that to 1 purely to arm sequence mode, so the clear applies to the moving
capture too. Before it, those frames inherited TAA and denoiser accumulation built up while assets were
still streaming, which made them artificially smooth and therefore artificially close to a converged
still; the penalty was suppressed roughly 4-10x as a result (`raster` dolly 0.0114 against 0.1197
after). The frozen control was unaffected, since it converges over 400 held frames either way. The
ORDERING across probes and techniques survived the rescale unchanged, which is what the metric is read
for; the absolute values did not.

**A scene without object motion cannot answer the denoiser question at all.** Measured on GI a-trous
iterations by JOD, on static geometry versus with animated occluders:

| iterations | Sponza.world | Sponza-Motion.world |
|---|---|---|
| 0 | 5.0809 | 4.2897 |
| 3 (default) | **5.0905** | 4.3072 |
| 5 | 5.0742 (turns over) | **4.3181** (ceiling) |

On static content the curve peaks at the shipped default and degrades past it; with object
disocclusion it climbs. So the filter earns its keep precisely where the old scene had nothing to
measure, and a tuning run on static geometry would have deleted it.

Swept the full 0..5 range on the animated scene, the curve **plateaus at 4** (4 and 5 differ by
0.0002 JOD), so it does not keep climbing and the ceiling was never the binding constraint. Going
3 -> 5 buys 0.0076 JOD for 0.221 ms of extra dispatches, +2.2% frame time against a metric where 1
JOD is roughly a 75% population preference. **The default stays 3.**

`kMaxDenoiseIterations` lives in `EngineCVars.hpp` because `GIDenoisePass`'s per-frame
descriptor/uniform pool must have one slot per pass. They were separately-written 5s; raising only
the CVar clamp made iterations 6+ assert at runtime rather than fail to build.

### Why AO and reflections behave differently from GI

They clamp to 0 for unrelated reasons, and only one of them is a defect.

There is only **one** a-trous shader. `GIDenoise.comp.hlsl` filters all three signals through the
shared `Denoiser`, guided by the **receiver's** geometric normal and depth from G-buffer attachment 0.

**AO is a non-event.** Its only differentiator is `HitDistPhi`, fed by `render.ao.denoise.hitdist`,
which defaults to 0, so `wH` is identically 1 and AO's filter is bit-identical to GI's. The signal is
a distance-weighted visibility integral (smooth by construction) that already passes through temporal
accumulation at 0.97 and a depth/normal bilateral upsample, so the a-trous has nothing left to
remove. Measured: 0 vs 5 iterations moves the image only 59 dB (GI moves it 42-49 dB) and leaves mean
FLIP unchanged. The 0..5 JOD span is 0.0054, which is noise, so the optimiser is picking between
indistinguishable options.

**Reflections is a real defect.** The span is monotonic and 10x AO's, and inside the filter's own
footprint (the top 5% of pixels it changes) error against the reference *rises* from 23.327 at 0
iterations to 24.103 at 5. The cause is structural: reflected radiance is view-dependent, so on a
flat reflective surface the receiver's normal and depth are constant, `wN` and `wD` are both 1, and
the kernel is wide open exactly where reflected detail lives. The code states the false premise
outright, that "reflection edges are receiver-surface edges".

**Two fixes were tried and both measured flat.** `render.reflections.denoise.variance` swept 0..8 is
non-monotonic with a 0.0013 JOD span, so the luminance term is not the lever. `Reflection.comp` does
trace hit distance into `.a`, and AO is handed a real hit guide for precisely this reason while
reflections passed the G-buffer as an "(ignored) hit guide", so `render.reflections.denoise.hitdist`
now wires the real one: swept 0..4 it moves 0.0002 JOD, which is noise. The obvious explanation, that
1 ray/pixel makes the guide too noisy to steer anything, does not survive either: at
`render.reflections.rays` 8 the span is still 0.0002. Hit-distance guidance is not the lever here.

**What is measurable is that the pass should probably not run.** On the animated scene, `all-rt` with
`render.reflections.denoise.iterations` 0 versus the default 3: FLIP 0.1742 vs 0.1746, PSNR 21.7513
vs 21.7047, SSIM 0.6473 vs 0.6419, JOD 4.7933 vs 4.7728, with tFLIP and motion penalty unchanged. All
four spatial metrics improve, SSIM included, which is what separates this from metric gaming: the
blur-removal signature is FLIP and PSNR improving while SSIM DROPS. It is also 1.115 ms, 13.5% of the
frame at the `+refl` rung, since the reflection a-trous is full-res and unlike GI's has no upsample
after it. The default is unchanged pending eyes-on, because every number here is whole-image and a
metric can underweight noise that reads badly in motion.

A roughness-driven kernel (the NRD ReBLUR model, using the roughness sitting unread in G-buffer `.z`)
remains the structurally right fix, but note the bar it now has to clear: filter-off is already
ahead, so a smarter kernel has to beat OFF, not beat 3.

### The benchmark camera route

`camera.path.file` names a JSON route (`Projects/Sandbox/assets/camera-paths/sponza-bench.json`)
flown as a Catmull-Rom spline with arc-length reparameterisation, so world speed and therefore
motion-vector magnitude stay uniform regardless of waypoint spacing. Empty falls back to the legacy
circular orbit, which suits an open scene and nothing else: in Sponza that orbit is outside the clear
nave for 86.7% of its loop and outside the atrium walls entirely for 58.1%, at a height that
intersects the upper arcade. Its closest approach to geometry is 0.239 m, inside the west arcade; the
committed route's worst is 0.967 m.

A waypoint carries a position **and a look-at target**, and both are splined, so orientation comes out
C1 from the same curve. Interpolating orientations directly instead is C0: angular velocity jumps at
every waypoint, putting a discontinuity into the motion vectors, in a route whose whole purpose is to
exercise motion-vector-driven reprojection.

An **open** route parks at its final waypoint once distance exceeds arc length. That is load-bearing,
not incidental: with a constant world speed there is no other way to express a hold, and it is what
gives the `static` probe something to measure.

`CameraRouteTests` samples the **curve**, not the waypoints, against the measured interior of the
nave. Catmull-Rom overshoots outside its control points at a direction reversal and this route has
one, so checking only the authored points would not prove containment. Changing the route invalidates
every motion baseline, exactly like `BENCH_CAMERA` does for perf: re-capture in the same commit.

### Selecting a learned technique (denoiser, upscaler)

Two selection traps, both of which produced a wrong verdict here before being caught:

- **Select on held-out full frames, never on training crops.** A model can improve crop PSNR while
  losing on the full frame it will actually run on.
- **PSNR structurally favours the blurry baseline**, so it is the wrong selection metric for anything
  whose job is detail: a spatial refiner cannot beat bilinear on PSNR because the detail it must
  recover is temporal, not present in the input frame. Select on a perceptual metric (LPIPS here,
  which is also what DLSS is tuned against). Under LPIPS selection and LPIPS training, the temporal
  network beats bilinear by 0.0314; under PSNR selection the same network looks like a loss.

Report both anyway. The point is which one decides.

### Speed tuning (cost-aware)

`Scripts/speed-tune.py --technique <rtgi|rtao|rtrefl|megalights|all-rt>` minimises perf-bench's `totalGpuMs` (median of `--repeat` runs of the matching rung) over the cost knobs `quality-tune.py` leaves out (rays, internal scale, denoise iterations), subject to quality under motion: JOD within `--jod-margin` (0.02) and tFLIP within `--tflip-margin` (0.001) of the engine defaults, measured in the same session against the same cached references. Search is differential evolution with Deb's feasibility rules, seeded, member 0 is the defaults. Output is a proposed settings diff with its measurements (and `--out` JSON), never a change to a default; a Perf PR built from it still needs a resolved `perf-bench.py --compare-exe <base-exe> --gate` result and green quality gates. Needs a GPU and ColorVideoVDP; the pure parts are covered by `Scripts/test_speed_tune.py`. It has not run on a GPU.

## Best-practices notes (#81)

`--strict` logs two recurring notes. Small host-mapped buffers are already pooled (`SmallBufferPool.hpp`, #78); a note that remains comes from a device-local or readback buffer, or a driver that requires a dedicated allocation. The eager `UNDEFINED -> SHADER_READ_ONLY` transition in `VulkanTextureView::CreateImageView` is load-bearing for Sampled render targets: temporal history is read before any pass writes it, and the bindless descriptor declares `SHADER_READ_ONLY`, so skipping it trades the note for a layout error. `vulkan.diag.alloc` names the buffers and textures behind each note; run it with `--validation.extra` on a GPU before changing either path.

## Descriptor sets

Non-bindless `DescriptorSet`s allocate from `VulkanDescriptorAllocator`: pools shared by layout shape
(descriptor-type counts, not layout identity), 64 sets doubling to 1024 per pool, `FREE_DESCRIPTOR_SET_BIT`,
one retry on a fresh pool after OUT_OF_POOL_MEMORY/FRAGMENTED_POOL. Sets are freed `kRetireFrames` (3) frames
after destruction by `BeginFrame` (same call site as `VulkanBindlessManager::AdvanceFrame`), so destroying a
set no longer stalls the device. Pools live until `Shutdown`. The policy arithmetic is backend-free in
`DescriptorPoolPolicy.hpp` (Catch2-tested); bindless keeps its own pool.

## Shader and acceleration-structure tuning CVars

All of these are `ReadOnly` (startup-only) and default to today's behaviour; `Scripts/speed-tune.py` searches them through `SS_*` env. None has run on a GPU.

- `render.shaders.opt` (default -1): dxc `-O0..-O3`; -1 passes no flag (dxc's own -O3). Keyed into the `.spv` cache only when set, so default cache entries stay valid. `Scripts/cook-shaders.py --opt N` mirrors it so an RGA run can see the same SPIR-V. Ignored under `render.shaders.debug`.
- `render.fp16` (default on): off forces the fp32 path (no `SS_FP16`, fp32 neural weights) on fp16-capable devices. Gated in `VulkanRendererAPI::IsFloat16Supported`, so the permutation and the weight packing cannot disagree. `cook-shaders.py --no-fp16` mirrors it.
- `render.as.prefer_fast_build` (default off): BLAS and TLAS build with `PREFER_FAST_BUILD` instead of `PREFER_FAST_TRACE`.
- `render.as.compaction` (default off): BLAS builds add `ALLOW_COMPACTION`, read the compacted size back and copy into a smaller allocation when it is strictly smaller (`ShouldCompactAs`). One extra synchronous submit per BLAS. The TLAS is not compacted. The flag and decision rules are `Render/AccelerationStructureBuild.hpp`, tested in `AccelerationStructureBuildTests`.

- `render.wg.ao`, `render.wg.gi`, `render.wg.reflection`, `render.wg.shadow` (default 8): square compute tile side, 4, 8 or 16 (anything else is 8). The GI family is GI, GITemporal, GISpatialReuse and GIDenoise. The shaders say `[numthreads(SS_WG_X, SS_WG_Y, 1)]` with the default in `Include/Workgroup.hlsli`; `Render/WorkgroupSize.hpp` (`ClampWorkgroupSide`, `WorkgroupCount`, `AppendWorkgroupDefines`) feeds both the define and the C++ dispatch math, so they cannot drift. The default emits no define, so its `.spv` key, its cooked variant and the RGA baselines are unchanged (adding `Workgroup.hlsli` re-keys the include-header hash once). A non-default side is a new permutation that compiles at runtime; it is not in `shader-permutations.txt`. None of the shaders has `groupshared` memory or reads `SV_GroupThreadID`, which is what makes the size free to change; check that before extending the knob to another shader. The other `numthreads` shaders (SSAO, SSR, SSGI, Neural*, IBL*, PathTrace, Metrics, Pick, OmmBake) are not a knob yet. Unverified on a GPU: nothing here has run, and a larger tile can cost occupancy on the RT passes.

## Texture block compression

`cook.textures.compress` block-compresses cooked textures, **on by default** after eyes-on confirmation on
Sponza (the metrics below cannot settle it: block artifacts on gradients are exactly what whole-image
numbers underweight, so the default was held off until someone looked). Turn it off to cook exact RGBA8
when a texture must not be quantized. Everything below was measured on Sponza's 72 textures, RX 9070 XT,
Debug.

**Encoding is chosen by ROLE, not by one global format.** Role is derived from the material slot a
texture is referenced through (`AssetManagerSingleton::RebuildTextureRoles`), rebuilt at registry load
rather than stored per asset, so it costs no registry migration. Two materials disagreeing about one
texture leaves it Unknown and the conservative colour encoding wins.

| role | format | why |
|---|---|---|
| albedo, opaque | BC1, 4 bpp (BC7 at `cook.textures.quality=1`) | 8:1, and what Unreal/Unity/Godot all default to |
| albedo, alpha | BC3, 8 bpp (BC7 at `cook.textures.quality>=1`) | BC1's 1-bit alpha decodes transparent black and bleeds halos; BC3 encodes in seconds where exhaustive BC7 takes minutes per 2K texture |
| tangent normal | **BC5**, 8 bpp | two independent 8-bit planes; z reconstructed in the shader |
| metallic-roughness, AO | BC1, 4 bpp | measured adequate, see below |
| sprite | RGBA8, one level, whatever `cook.textures.compress` and `.quality` say | exact texels; see the 2D render path |

**Mips are filtered in the colour space of the role** (`MipSpaceFor`, `Render/TextureCook.cpp`): albedo in
linear light (sRGB EOTF LUT, exact OETF on write), normals and masks as plain byte averages, alpha always
linear. A role-Unknown texture follows the caller's `srgb` flag. The cache blob header carries role, mip
space, compress flag with quality tier, and an encoder revision; a mismatch re-cooks.

**BC7 is an opt-in quality tier, not the default.** It is 8 bpp, the same as BC3 and double BC1, so
`cook.textures.quality=1` promotes opaque albedo to BC7 (51 MB -> 102 MB on Sponza, half the saving
given back) and colour with alpha from BC3 to BC7. The default tier encodes alpha as BC3 (squish
`kDxt5`): DirectXTex's default BC7 search is exhaustive and took minutes per 2K alpha texture, which
stalled Sponza's load at 91/94. BC7 therefore runs with `TEX_COMPRESS_BC7_QUICK` unless
`quality>=2`. The encoder is DirectXTex (MIT, vcpkg `directxtex`), CPU, called without
`TEX_COMPRESS_PARALLEL` because cook workers are already the parallelism. libsquish keeps BC1/BC3/BC5.
The quality tier is global; a per-texture override waits for `.meta` sidecars. The tier is part of
`TextureCookKey`, so flipping it re-cooks; the FLIP delta of `quality=1` is not measured yet.

**Normals are what the role split is for.** BC1 pushes a unit vector through one shared RGB565 line:
3.47 degrees of mean angular error against BC5's 1.13, over the 22 maps measured. The slot alone
cannot be trusted, so `IsTangentSpaceNormalMap` checks content (mean vector length <= 1.1, <= 5% of texels
with z<0) and falls back to colour encoding with a warning when it fails. Sponza's lion-head and shield
decals (mat23, mat3) are genuine normal maps whose padding is the (0,255,0) fill, which decodes to
(-1,+1,-1); the check skips that corner, so they encode as BC5. Before that skip they measured length 1.2-1.3
with 26-40% z<0 and warned.

**Masks stay BC1, measured rather than assumed.** On the channels the shader actually reads
(`mr.g` roughness, `mr.b` metallic) BC1 gives 44.7 dB and 44.0 dB, against normals' 31 dB that needed
fixing. The unused R channel has a source std of 1.2, so it is constant. Any 8 bpp alternative doubles
mask storage for a signal already fine, and a two-channel BC5 would be 8 bpp against BC1's 4, so BC1 is
also the efficient choice here, not merely the adequate one.

**What compression buys, both halves measured.** Cache 390 MB -> 69 MB. VMA allocation
**1373.3 -> 1074.8 MiB, 298.5 MiB less**, reproducible to the byte across runs. Interleaved A/B on one
binary with only the cache swapped puts the **Forward pass at 0.376 -> 0.292 ms on its per-run minimum,
-22%**, per-run ranges of 0.005 and 0.003 and no overlap, all four paired deltas sharing sign. The
bandwidth argument for BCn is therefore measured here, not inferred: block-compressed texels stay
compressed in VRAM and are decoded in the texture unit.

**What it costs.** Whole-frame FLIP against uncompressed is 0.026-0.028 across three viewpoints. For
scale, `all-rt` sits 0.103 from the path tracer, so this is not free; it was 0.045 before the role split
and the encoder-quality fix.

**Use the encoder's best fit.** The cook asks squish for `kColourIterativeClusterFit`, not
`kColourRangeFit` (its own header calls that one "very fast, low quality"), which is worth +2 dB across
every role at byte-identical output. A cook runs offline and should buy the quality.

**BC5 carries no third channel**, so every shader that samples a normal map decodes through
`DecodeTangentNormal` in `Engine/Shaders/Include/NormalEncode.hlsli`, discriminating on a raw blue below
0.5 (a stored tangent normal has z>0, which always encodes above it). That header declares no resources
on purpose: two of its three callers do not include `Engine.hlsli`, and a resource declared there is
emitted into every shader that includes it. **The path tracer decodes through the same helper**, since it
is the reference the quality gates compare against.

Sampling a BCn image requires `textureCompressionBC` **enabled**, not merely supported. It is requested
in `VulkanContext`; without that the cooked textures are invalid usage that desktop drivers happen to
accept and validation does not flag.

## Directional shadows

`render.shadow.directionals` (default 1) is how many directionals get a raster shadow map. The primary (first
enabled) keeps the dedicated sun map; up to 3 more get scene-fit tiles of one `DirAtlas` (2x2, each
`render.shadow.resolution`), selected by `SelectShadowDirectionals` in registry order and over-budget lights
render unshadowed with a one-shot warning. `GPUDirectionalLight::ShadowSlot` carries the choice to the shader
(-1 none, 0 sun map, s >= 1 `DirShadows[s - 1]`). Ray-traced shadows ignore the budget: every casting
directional traces. Secondary directionals still light the scene but are invisible to GI, reflections, the
path tracer, the sky disc and IBL, which read `Lights[0]` only. Each secondary costs one full scene depth pass.

`Render/ShadowAtlasMath.hpp` holds the pure tile math `ShadowRenderer` renders through for the directional, spot and point atlases (row-major `ShadowAtlasTileRect`; a directional with `ShadowSlot` s uses tile s-1; point face f of slot s uses tile s*6+f). `ShadowAtlasMathTests` pin it GPU-free, beside the slot rules in `PrimaryDirectionalTests`.

`Render/CascadeMath.hpp` holds the pure cascade math for a future sun CSM (#58): practical split scheme, slice corners, sphere fit and texel-snapped ortho matrix. `CascadeMathTests` cover it. `LightingSystem` runs `CascadeMath::ComputeFit` per frame for the primary directional behind `render.shadow.cascades.fit` (default off; `.count`, `.lambda`), using the primary perspective camera's unjittered view-projection, and hands the result to `RendererService::GetSunCascadeFit`. `render.shadow.cascades.render` (default off, needs `.fit`) adds a `CascadeShadows` pass that draws every caster into a 2x2 `CascadeAtlas` (`render.shadow.resolution` per tile, tile i = cascade i, `CascadeMath::AtlasTile`/`AtlasUvRect`), one depth pass per cascade without per-cascade culling, and publishes the atlas bindless index through `RendererService::GetCascadeAtlasIndex`. `render.shadow.cascades.shade` (default off, needs `.render`) appends a cascade block to FrameCB (`CascadeViewProj[4]`, `CascadeAtlasRect[4]`, `CascadeSplits`, `CascadeBiasScale`, `CascadeViewDepthRow`, `CascadeCount`, `CascadeAtlasIndex`; `MakeShading` packs it, offsets static_asserted) and `SampleSunShadow` then picks the first cascade whose split exceeds the fit camera's view depth (`SelectCascade` is the tested mirror), scales depth bias and normal offset by `CascadeBiasScale`, and shades from the atlas through `SampleShadowFactor`. Selection is hard: no blend band, no distance fade, and fragments past the last split are unshadowed. With it off the single sun map is used and the block is zero. Only the primary directional's `ShadowSlot == 0` path changes; RT shadows ignore it. Not run on a GPU: seam placement, bias and cost are unmeasured.

## Play modes

`SimulationStateSingleton::Mode` is `Edit`, `Play` or `PlayGame`. `Play` is the in-editor run where the editor camera and selection stay live (Unreal's Simulate; the toolbar entry is "In Editor (Simulate)"); Standalone (#67) launches `Snowstorm-Runtime` and leaves the editor world untouched. `PlayGame` is reserved for possessed play-in-editor (#68: the game's camera and input replace the editor's) and nothing selects it yet. `IsPlaying()` is true for both play modes, so the snapshot/restore and the `RunsInEditMode()` gate cover them alike; `IsPossessing()` is true only in `PlayGame`. The toolbar's *In Editor (Possess)* starts `PlayGame` with `InputStateSingleton::GameCaptured` set: editor-only bindings gate on `EditorKeysBlocked()`, the editor fly camera stands down and the cursor locks. `StepPlayInput` (`Input/PlayInputRouting.hpp`, pure, `PlayInputRoutingTests`) decides capture: Escape or Shift+F1 releases, Escape again stops, a viewport click recaptures, and an active text field keeps its own keys. Not yet in place: the game view target (the editor camera still renders) and a PlayerStart spawn, so the viewport shows the editor camera. Cursor lock and key routing are unverified on a GPU. The remaining steps are planned in the shared workspace's `design/68-play-in-editor.md`.

## Audio

`AudioService` (miniaudio) owns the device and the mixer; `AudioSystem` turns `AudioSourceComponent`
into playing voices and pushes the `AudioListenerComponent` pose. miniaudio was chosen over OpenAL Soft
on licence: it is `Unlicense OR MIT-0`, OpenAL Soft is LGPL, and this repo is public domain.

**The service is main-thread-only, with exactly two documented exceptions**, both on the same grounds:
they touch a stream's own lock-free ring or a single atomic inside its handle, never the instance table.
`StreamWrite`/`StreamWritableFrames` are callable from ONE producer thread, and `StreamFlush` from any
thread. Everything else (create, destroy, play, the per-instance setters) is main thread. Doom is what
forced the rule: it triggers sounds from its own unjoinable thread, so its effects are marshalled through
a command queue instead of calling in.

**A stream flush runs on the consumer, not the caller.** `ma_pcm_rb`'s two cursors are updated by
load-compute-exchange with no CAS, so only the thread that reads may move the read cursor. `StreamFlush`
therefore just sets an atomic and the mixer callback does the discard on its next pull. Calling
`ma_pcm_rb_reset` or `seek_read` from a game thread does not merely lose a flush: it can leave the write
cursor an arbitrary distance ahead of the read cursor, and the reader treats what lies between as PCM.

The ring, flush and underrun rules live in `Audio/StreamRing` (miniaudio hidden behind a pimpl), which needs no device; `StreamRingTests` pin them GPU-free and device-free. `AudioService` stream calls forward to it.

**Pan law is per instance and defaults to miniaudio's balance.** `PanLaw::Balance` attenuates only the
channel you pan away from, so a centred sound is 6 dB louder than a hard-panned one; `PanLaw::ConstantSum`
moves energy across and keeps L+R fixed, which is what a mono point source needs and what Doom's own
backend does. ConstantSum reaches a gain of 2 at hard pan, the only place a single sound exceeds its own
volume setting, so a caller opting in leaves the headroom (Doom does, by scaling its 0..127 volume by
1/255 rather than 1/127, which reproduces the SDL_mixer gains exactly). Unreal makes this a project
setting and miniaudio makes it per sound; per instance follows the backend and lets Doom's voices differ
from a future UI or music source.

**Starting a voice at runtime is a request on the component.** `PlayRequested`/`StopRequested` are set
by the editor's transport buttons or by a script and consumed by `AudioSystem` the same frame. They are
deliberately absent from `AudioSourceComponent.cpp`'s RTTR registration, and that omission is the whole
mechanism keeping them transient: that one property list is simultaneously the serialization set and the
inspector set, so registering them to get a checkbox would write `"PlayRequested": true` into the
`.world` file and re-trigger the sound on every load.

The per-source decision (play, stop, latch, drop-and-clear with no instance) and the sweep predicate are the pure `DecideAudioSource`/`KeepAudioVoice` in `Systems/AudioSourceRule.hpp`, tested by `AudioSourceRuleTests`. Stop runs before Play and latches `Started`, so `PlayOnStart` never undoes a stop.

Voices are owned by `AudioSystem`, never by the entity: entity deletion, scene load and the editor's
Play/Stop snapshot restore all destroy components without notice, so a per-entity id would strand a
playing sound nothing can reach. `Execute` sweeps voices whose entity is gone.

## Games

`Games/` holds games built on the engine, not parts of it. The engine has no knowledge of anything
there; a host opts in by linking a game and calling its one registration function, and both
`Snowstorm-Editor` and `Snowstorm-Runtime` link both games so either scene can be authored and played.

**`Games/Pong` is the example.** It is the whole of what building on
Snowstorm takes: two components (`PongComponents.cpp`, registered exactly as an engine component is),
one system in `SystemPhase::Logic` with `RunsInEditMode() == false` so the scene stays still while it
is authored, a `RegisterPongSystems(World&)` seam, a hand-authored `Pong.world`, and a ~25-line
executable over `GameLayer`. No third-party dependency, no build flag, no licence carve-out. It
self-plays (an unattended paddle tracks the ball), which is what makes it verifiable headlessly: a
`SS_SMOKE_FRAMES` run logs rallies and scores with no keyboard attached.

Doom runs on the engine too, but from [its own repository](https://github.com/MegatronJeremy/Snowstorm-Doom),
which consumes Snowstorm as a submodule. It lives there rather than here because doomgeneric is GPL-2.0
against this project's public domain, and because it is a poor teaching artifact: most of its 1550 lines
are emulator plumbing rather than engine API.

**A host must link a game `WHOLE_ARCHIVE` even if it never calls into it.** Component registrations are
static initializers in TUs nothing references, and the failure is silent in every direction: the
component vanishes from the inspector, `SceneSerializer` skips it with a bare `continue`, and the next
save deletes the block from the `.world`. That is why the editor links both games, not just the one it
is running. `GameRegistrationTests` asserts a game's components survived, and was verified to fail
without the flag.

**A game adds GPU work with `RendererService::EnqueueGraphPass`**, from any phase before Render. The pass
joins that frame's render graph after the texture uploads and ahead of IBL, shadows and every viewport,
once per frame. A texture it writes that a material samples through bindless goes in the pass's `PublishSampled`: the graph
transitions it to Sampled right after the pass (graphics queue only), since it transitions only declared
accesses and a bindless read is undeclared. `PublishSampled` counts as a write in `BuildDependencies`, so a
declared reader still orders after the writer; the ordering of an undeclared bindless reader (the material
draw in `Forward`) still rests on graphics passes keeping their order. `RenderGraphScheduleTests` pin the
edge; the transition itself has not run on a GPU.

## Reference closure

`Assets/ReferenceClosure.hpp` computes what a set of scenes reaches (#354): meshes, materials, textures with the role they cook as, audio and fragment shaders. A handle is any decimal string in the scene JSON that the registry knows, so a new component with an asset handle needs no table edit. `ComputeProjectClosure(assetDir, registryFile, scenes, closure)` runs it over a project on disk with no device and no active `Project` (`/Game/x` resolves to `<assetDir>/x`); a scene or material that cannot be read lands in `Unresolved`. `FormatClosureReport` prints a sorted, diffable listing. `ReferenceClosureTests` pin Sandbox's Sponza closure (25 meshes, 25 materials). Not yet wired into a tool: the `Tools/AssetCook` CLI, the CPU producers and the stage step are later PRs of the #354 plan. Built and run only by CI.

## Staging a runnable build

`cmake --build build --config Debug --target stage` produces `build/stage/<config>/`: a directory the
executables run out of with no engine tree present.

```
cmake --build build --config Debug --target stage
cd build/stage/Debug && ./Snowstorm-Pong.exe --startup.scene=Projects/Sandbox/assets/scenes/Pong.world
```

A GAME adds its own executable and project through two functions the engine exposes, which is what
makes `stage` package a game rather than only this repository's sample:

```cmake
snowstorm_stage_executable(Snowstorm-Doom)
snowstorm_stage_project("${CMAKE_CURRENT_SOURCE_DIR}/Projects/Doom")
```

Functions rather than a list the engine reads, because a consuming game's targets and project only
exist AFTER `add_subdirectory(Snowstorm-Engine)`, so nothing evaluated there could name them. This
repository declares its own contributions the same way, guarded on being the top-level project so a
game packaging itself does not find the engine's editor, Pong and 54 MB sample project in its build.

The stage is added to, never pruned (`copy_directory_if_different` does not remove), so content deleted
from the source lingers until `build/stage` is deleted.

**Cooking has an editor surface, packaging deliberately does not.** *File > Cook Assets* runs
`CookAllRegistryAssets`, the same function `--cook.assets` runs, so the two cannot disagree. Producing a
stage stays a CMake target: it copies build output, so a button for it would have to guess which build
directory produced the running executable and shell out to a generator that may not be installed.
Unreal can offer *File > Package Project* because UAT is a first-class shipped tool; nothing here is.

**Gate the package, not just the build**: `py Scripts/smoke-test.py --staged` runs the executables out
of the stage with the stage as the working directory. It is the only check that the PACKAGE works. The
bug that motivated it built, linked and passed every other gate: stale stamps left a stage with an empty
`Projects/`, and it failed only when run from there. Verified to catch exactly that, by removing
`Projects/` from a stage and watching the gate go FAIL.

**Not part of the default build, on purpose.** The payload is ~140 MB and packaging is a step you ask
for, the way Unreal stages on package rather than on compile. It also leaves every existing path alone,
so smoke, perf and quality keep finding executables where they always have.

**What makes it self-contained is `GetEngineRoot`'s rule 2**: it walks up from the executable for
`Engine/Shaders`, finds it in the stage, and never consults the source tree. That is why the layout
mirrors the repo instead of flattening it, and it is what retires rule 3 (the baked configure-time
path) for a shipped build. Verified rather than assumed: a staged run writes its cache into the STAGE's
`Engine/cache` and leaves the source tree's untouched, and since that path is `GetEngineRoot()/Engine/
cache`, it is proof of which root won.

`Engine/cache` is deliberately NOT staged: it is generated, and the stage must stay writable so a cold
run populates it in place.

**Each executable's whole output directory is copied**, not the exe plus `$<TARGET_RUNTIME_DLLS>`. That
generator expression names only DLLs of directly linked imported targets and misses assimp's transitive
dependencies (minizip, pugixml, poly2tri, zlib), which vcpkg's applocal deployment is what actually puts
next to the exe. Staging 7 of 18 DLLs produced a stage whose executables would not start.

The content copy hangs off a stamp file rather than a `POST_BUILD` command, because `POST_BUILD` only
fires when its target RELINKS: editing a scene and rebuilding would stage the old one.

## Material shader parameters

A custom surface shader names the floats it packs into `PerInstanceCustomData` with `// @param` lines:
`// @param Zoom float slot=2 default=3 min=0.5 max=4` (types `float float2 float3 float4 int color3 color4`;
`slot` is the first vec4 component, default first free). HLSL packing cannot be named by SPIR-V reflection,
so the declaration is the contract. `ParseShaderParams`/`PackShaderParams` (`Render/ShaderParams.hpp`) are
the pure core; the material inspector draws one row per parameter (right-click resets), edits land in the
sparse `ShaderParams` map of the `.ssmat`, and `AssetManagerSingleton` packs them into the instance at
build time. A controller system that writes `SetPerInstanceCustomData` per frame still overrides them.

## Alpha mode

`MaterialAsset::Alpha` is `Opaque`, `Mask` or `Blend`, persisted as `"AlphaMode"` in `.ssmat` (the legacy boolean
`"AlphaMask"` is read, never written). The GPU layouts carry only the mask flag, set when the mode is `Mask`, so
`Blend` is opaque in every shader consumer (shadow maps, RT acceleration structure, path tracer) and is told apart
only on the CPU, by pipeline.

`render.transparent` (default off, #82) draws `Blend` materials in a sorted pass; off, `Blend` renders as opaque as before.
On, `MaterialInstance::IsSortedTransparent` (CVar on, Blend, blend pipeline built) routes an instance through
`RendererService::DrawMeshTransparent` instead of a batch, and the camera depth prepass, DepthNormal and velocity passes skip it.
The prepass skip is required for correctness: glass depth there would reject everything behind it in the forward
`LessOrEqual` test. `AssetManagerSingleton` builds the per-shader blend variant (`GetOrCreatePipeline(frag, Blend)`: blend on, depth write off,
destination alpha kept; cached beside the opaque one) and stores it on the `Material` (`GetBlendPipeline`).

`AddForwardPass` ends with the transparent flush: after the opaque `Flush` and the sky (the sky only fills uncovered
pixels), in the same render pass. Before it the GI, AO, reflection, sun-shadow and demodulated-specular indices are
zeroed, since those screen-space buffers describe the opaque surface behind the glass; the pane falls back to the
analytic terms. `FlushTransparent` sorts far-first with `SortTransparentDraws` (view-axis depth of the world-space bounds centre, ties by
submission order, `TransparentSortTests`) and merges adjacent runs of one (mesh, material) into a single instanced draw,
under a `Transparent` GPU scope that appears only when something is drawn. Sorting is per instance: it cannot order faces within one
mesh or between intersecting meshes. Blend writes no velocity, so TAA and the neural upscaler smear glass over a moving background. Shadow maps
and RT still treat glass as a solid caster. `quality-bench` compares against the path tracer, which renders `Blend` as
opaque, so keep `Blend` out of scenes with committed quality baselines.

**`AlphaBlend.world` is the testbed for the transparent pass.** Three overlapping half-alpha panes at distinct depths
(red near, green mid, blue far) in front of an opaque cube, a low-alpha blend cube, and a `Mask` pane (`Sponza_mat0`) with a
blend pane in front and one behind it. Run it with `--render.transparent`: every pane tints the ones behind it in depth order;
without the flag the panes are solid and occlude. Alpha mode is an asset property, not an override, so the scene adds one
material, `materials/AlphaBlend.ssmat` (`"AlphaMode": "Blend"`), and varies colour and alpha per entity through
`BaseColor` overrides. It has no baselines. Not yet run on a GPU: the sorted pass is unverified by smoke, perf-bench or eyes.

`Render/EmissiveLightMath.hpp` holds the pure math for emissive-surface next-event estimation in the path tracer (#154): uniform triangle sampling, area-to-solid-angle pdf, the balance weight and a power CDF. `EmissiveLightMathTests` cover it. `render.pathtrace.emissivenee` (default off, #154) wires it into `PathTrace.comp`: `TlasBuildSystem` builds an `EmissiveLightList` (world-space triangles of every instance with a non-black emissive factor, CDF over area times factor luminance, 64-byte `GpuTriangle` records read by device address; `Mesh` keeps a CPU copy of positions and indices on RT devices for it) and stamps each `GeometryRecord.EmissiveFirstTriangle`. Each hit samples one triangle uniformly and balance-weights it against the BSDF-continuation emissive hit (whose light pdf is found from `EmissiveFirstTriangle - 1 + prim`), so camera rays keep full weight and the converged image is unchanged. Emission is two-sided, visibility is a hard occlusion test, textured emitters are picked by their factor only, and over `kMaxTriangles` (2^20) the list is dropped (warning, BSDF-only emission). Toggling it restarts accumulation and rebuilds the TLAS. Adds `PT_SLOT_EMISSIVE_*` Sobol slots, so sampler-1 streams for bounces after the first differ from earlier builds. `EmissiveLightListTests` pin the record layout and CDF packing; the shader compiles and was RGA-analysed offline but has not run on a GPU. `PathTrace.comp` worst case moved 107 to 108 VGPRs (gfx1100, same occupancy) and 95 to 100 (gfx1200/1201, 16 to 12 waves/SIMD), ISA +21%; the baselines carry the new figures.

## 2D render path

`CameraComponent::RenderPath` is `Scene3D` (default) or `Canvas2D` (#338), the Bevy `Camera2d` / Unity URP 2D Renderer
model: one ECS and one `TransformComponent` for both, separate render paths. A `Canvas2D` viewport runs `RenderCanvas2D`
and none of the Scene3D chain (no prepass, lighting, tonemap or TAA): one `Sprites` pass draws every
`SpriteComponent` into the present target, cleared to the camera's `BackgroundColor` through a second `RenderTarget`
object over the same image. It uses the unjittered `ViewProjection`. The frame-global IBL bake and shadow maps are skipped when no rendering viewport uses `Scene3D` (`NeedsSceneGlobalPasses`, `FrameGlobalPassGateTests`, #344); one Scene3D viewport next to a Canvas2D one keeps them. Frame-time effect on a 2D-only scene is unmeasured, and the gate has not run on a GPU.

Sprites outside the camera's x/y clip planes are dropped before the sort (`SpriteIntersectsView`, conservative: all four corners outside one plane; a corner behind the eye keeps the sprite; depth is not tested). The gather stays a serial loop, not `ParallelGather`: it reads components through the registry and the per-sprite test is a few mat4 ops, unmeasured on a GPU or stress scene.

Draw order is `Layer`, then `Order`, then entity id, never z (`SortSpriteDraws`, `SpriteBatchTests`). `Size` is in world
units times the transform's scale; a flip mirrors about `Pivot`. Sprites are unlit and straight-alpha blended with the
destination alpha kept, since ImGui blends the viewport image by it. `Filter` picks a per-sprite point or linear sampler.
`OrthographicSize` is the full view height, not the half height.

`Rect` is a texel sub-rectangle (x, y, width, height; origin top-left, the order rows are stored): sprite sheets and tilesets
(Unity Sprite Editor slices, Bevy `TextureAtlas`). A zero width or height draws the whole texture. `SpriteUvRect`
(`SpriteBatch.hpp`, `SpriteBatchTests`) clamps it to the texture and maps it to the offset and scale carried in
`SpriteInstance::UvRect`, which `Sprite.vert` applies to the quad's UV; a rect outside the texture falls back to the whole texture.
`Size` is not derived from `Rect`, and packing and slicing UI are out of scope. A flip mirrors the quad, so it flips the cell.
The `Linear` filter samples across the cell edge with no padding, so bleed from neighbouring cells is possible; `Nearest` is exact.

`SpriteResolveSystem` resolves `Texture` to the runtime `View`. With `Texture` at 0 the system leaves `View` alone, which is
how a game binds a texture it writes; `ResolvedFrom` records which views the system set, so clearing `Texture` drops only
those. The sprite shaders include no `Engine.hlsli` and keep their resources in set 1, so they never touch the shared sets
0 and 2. All viewports' instances for a frame share one buffer per frame in flight, uploaded by the first sprite pass to
execute, with a push-constant base instance per viewport.

**Sprite textures cook as `TextureRole::Sprite`** (#339, Unity's Sprite texture type, Unreal's Paper2D texture
settings): `GetSpriteTextureViewAsync` requests the role rather than deriving it, and `PlanTextureCook` gives it one exact
sRGB level, never block-compressed, so the compress setting never re-cooks a sprite. The blob is `<handle>.sprite.sstex`
and the view sits in its own cache, so a texture used by a sprite and a material keeps both cooks and both GPU images.
With one level, a sprite drawn much smaller than its texture aliases; mips and compression per asset wait for `.meta`.
`cook.assets` walks the registry, which cannot know scene usage, so sprite variants cook on first use.

The editor's Scene view takes the scene's Primary camera's render path and background on open (#341). A Canvas2D scene also
opens the **2D Scene view** (Unity's Scene-view 2D toggle, Godot's 2D editor): `CameraControllerRuntimeComponent::View2D` on the
editor camera, flipped by the viewport's "2D" button or the `2` key. `CameraControllerSystem` applies the transition (saving
the 3D pose and restoring it on the way out), then runs `Execute2D`: orthographic, rotation locked at zero, middle or right drag
pans, the wheel zooms about the cursor (`ViewportInteractionComponent::CursorUv`), right-held WASD pans, and F / Shift+F frame
the selected sprite / every sprite (`FrameEditorCamera2D`, `SpriteLocalAABB`). The maths is `Math/Scene2DView.hpp`
(`Scene2DViewTests`). Opening a non-2D scene leaves the mode and discards the saved pose. Sprites are not pickable by click yet
and the translate gizmo's behaviour under the ortho camera has not run on a GPU.
`quality.capture` also captures a Canvas2D viewport: `RenderCanvas2D` runs the same capture effect after the `Sprites` pass, with the same settle rule, writing `<path>_ldr.npy` from the present target. `_hdr.npy` is skipped (no linear scene colour; the log says so). Not run on a GPU: that `Sprites.world` captures headlessly and matches a window capture is unconfirmed.

**Pixel-perfect camera (#340, PR 1).** `CameraComponent::PixelsPerUnit` > 0 on an orthographic `Canvas2D` camera (0, the default, is off) derives the view height from the viewport: `PixelPerfectScale` takes the largest integer at which `ReferenceResolution` fits (an axis of 0 does not constrain; no reference means 1; never below 1), and `PixelPerfectOrthographicSize` makes `OrthographicSize = viewportH / (PixelsPerUnit * scale)`, so one texel spans exactly `scale` screen pixels. The camera translation is snapped to the texel grid (`SnapToTexel`) in `CameraRuntimeUpdateSystem`; rotation is not handled. Unity's Pixel Perfect Camera and Godot's `viewport` stretch mode also render into a reference-size target and letterbox; here the sprites still draw straight at present resolution, so the remainder is stretched, not letterboxed, and sprites keep `Nearest` filtering for the exact mapping. `PixelPerfectTests` cover the math; the system wiring and the shimmer-free pan are unverified on a GPU.

**`Sprites.world` is the testbed**, booted by smoke as `Sprites` (its camera is pixel-perfect at 16 PPU, 320x180 reference): a 64x64 checkerboard magnified with `Nearest` and with
`Linear`, a layer -1 logo 2 units nearer the camera that still draws under them, two layer 1 logos over them (one `FlipX`,
tinted at 0.7 alpha), and a rotated layer 1, order 1 checker over the logo it overlaps, and `Checker Rect`, the top-left 32x32 texels of the checker at 2x2 units. The `Rect` path (shader UV offset and scale, instance layout) has not run on a GPU.

## Subgroup size

`render.subgroup.size` (32 or 64, default 0 = driver's choice) and `render.subgroup.overrides` (`GIDenoise=32,Reflection=64`, substring of the shader path, first match wins, beats the global) set `requiredSubgroupSize` on every compute pipeline stage through Vulkan 1.3 `subgroupSizeControl`. Both are read at pipeline creation, so they apply at launch. A size outside the device's `[minSubgroupSize, maxSubgroupSize]`, or on a device without compute `requiredSubgroupSizeStages`, is dropped silently per pipeline (`ResolveRequiredSubgroupSize`, `SubgroupSizePolicyTests`). No shader uses wave intrinsics, so the size changes scheduling and occupancy only. A/B with `perf-bench.py --compare-exe`, passing the CVar through the environment of one arm; no result exists yet, and the build and run were not done on a GPU.

## Neural upscaler tail fusion

`neural.fuse` (default off) replaces the last conv layer and the residual add with one `NeuralConvAdd.comp.hlsl` dispatch when the last layer has 3 output channels (else the unfused chain runs): one dispatch, one barrier and one descriptor set fewer, and the residual map is never written to memory. It is a naive per-pixel loop at both precisions. `Conv2DResidualReference` is the CPU reference for the fused math (`NeuralMathTests` pins it to hand-computed values); it does not exercise the shader. Not run on a GPU: no unfused-vs-fused ms or output comparison exists yet. `NeuralConvAdd.comp` is RGA-baselined at 13 VGPRs, no spills, on every ASIC (#101). `Conv2DPairReference` is the oracle for the next fusion, two consecutive convs with the intermediate recomputed over the second layer's footprint and zero (not first(padding)) outside the image; no shader uses it yet. For the shipped 3/8 -> 16 -> 16 -> 3 model the candidate is the 16 -> 16 hidden layer into the 16 -> 3 tail: 9x recompute of the first layer's MACs per pixel against a 16-channel map no longer written or read, so it only pays if the pass is bandwidth-bound, which needs a GPU measurement.

## Shader hot-reload

`ShaderReloadSystem` (AssetSync phase) never compiles on the main thread. A source edit found by `ShaderLibrary::ReloadAll` and a DefaultLit permutation flip (`RequestRecompile`) both queue `Shader::Recompile()` on a JobSystem worker. The shader keeps its previous SPIR-V until the new result is published as one `CompiledShader` snapshot, and a failed compile publishes nothing, so the old pipeline keeps rendering. `CompileGate` coalesces overlapping requests into at most one live chain whose last run reads the latest inputs. `Shader::IsCompiling()` is true from queueing until `Recompile()` returns.

A permutation swap is tracked by `LitSwapState` (`Systems/ShaderReloadRule.hpp`, `ShaderReloadRuleTests`): `BeginLitSwap` records the version at the first request (a superseding request keeps it), `PollLitSwap` reports `Pending` while compiling, then `Succeeded` (version advanced: the pipeline sweep runs) or `Failed` (no version change: logged at `[error]`, old pipeline kept), once. `Pipeline::Reload` still drains the device (#11), which is now the remaining hitch. Not run on a GPU: the worker swap and the failure path are unverified outside the unit tests.

## IBL invalidation

The IBL bake is keyed on the environment block and on the sun (`Lights[0]`, the source `IBLBakePass` bakes).
`Render/IBLInvalidation.hpp` holds the pure rule: `SunNeedsRebake` compares against the last BAKED sun, re-baking
when its direction moves past `render.ibl.sun_quantum_deg` (default 2) or its colour*intensity changes by more
than 5%, or when the sun appears or disappears. A re-bake is still the full monolithic bake with a `WaitIdle`;
`IBLInvalidationTests` cover the rule (#149). Only the first bake computes the environment-independent BRDF LUT and reads back for the `.ssibl` cache (`PlanIBLBake`); re-bakes skip both, so a sun sweep writes one cache file. Per-dispatch UBOs, sets and face views go into a `RetireQueue` freed `GetFramesInFlight()+1` frames later (`IBLBakePass::AdvanceFrame`), where they used to accumulate for the session; they are still allocated per bake. Not run on a GPU. Each re-bake after the first logs its `WaitIdle` stall, trigger and sun angle (`IBLRebakeStats`); unobserved on a GPU.

`Lighting/LightPacking.hpp` is the pure encoding of light components into the GPU rows (`PackDirectionalLight`, `PackPointLight`, `PackSpotLight`: normalized direction, cone cosines with outer clamped to inner, the per-array caps); `LightPackingTests` pin it GPU-free.

A directional light that also has a `RotatorComponent` and a `TransformComponent` is turned by that transform (`LightingSystem`: authored `Direction` rotated by the entity's rotation), so `RotatorSystem` can sweep a sun; every consumer (raster and RT shadows, sky disc, IBL bake via `Lights[0]`) sees the rotated direction. Without a Rotator, `Direction` is used as authored.

**`SunSweep.world` plus `camera-paths/sun-sweep.json` is the repro for #149's re-bake.** An open ground plane with six columns and three crates under the Sponza procedural sky, and one shadow-casting sun (`Direction` -x, slightly down) rotating about Z at 6 deg/s: dusk to noon in 15 s, setting after 30 s. At the default 2 degree quantum that is about three re-bakes a second, each a full monolithic bake with a `WaitIdle`, so frame-time spikes at that cadence are the symptom. The route is a 15 s lateral pass 4 m in front of the props at 1 m/s. Run with `--startup.scene=Projects/Sandbox/assets/scenes/SunSweep.world --camera.path --camera.path.file=Projects/Sandbox/assets/camera-paths/sun-sweep.json`, and compare `--render.ibl.sun_quantum_deg=10`. No baselines, and it has not been rendered or run on a GPU, and neither has the Rotator-driven sun path.

## Device capability dump

`vulkan.caps` (+ `vulkan.caps.path`) logs and writes what the driver advertises for `VK_KHR_cooperative_matrix` (every M/N/K, type and scope shape), shader float16/int8 and subgroup size control (`VulkanDeviceCaps`). It queries the physical device without enabling any extension, so it describes the adapter, not the engine's choices. `py Scripts/vulkan-caps.py --gpu <name>` runs it per adapter and prints the table; `Scripts/test_vulkan_caps.py` covers the formatting. Unrun on a GPU as of its PR, and no engine path uses cooperative matrix.

## Console variables (CVars)

Engine flags go through a small CVar registry (`Snowstorm/Utility/CVar.hpp`) instead of ad-hoc
`std::getenv`. Declare engine-wide CVars in `Snowstorm/Core/EngineCVars.{hpp,cpp}`; each
self-registers and is resolved once at startup by `CVarRegistry::Initialize(argc, argv)` (called in
`EntryPoint.hpp`) from, in increasing priority: **default → `<project>/Saved/Settings.cfg` →
`SnowstormStartup.cfg` → environment → CLI**. The project settings file is per project (a switch
never clobbers another project's tuning), gitignored, auto-saved by the editor on shutdown and holds
persistent CVars only. It loads once the project is active (`LoadProjectSettings`), not in
`Initialize`, because `startup.project` is itself a CVar; CVars set by the startup file, env or CLI
are skipped by that load so the order above holds. A project without one migrates once from the
legacy root `SnowstormConfig.cfg`. `SnowstormStartup.cfg` is hand-authored, never written by
the app, and can carry any CVar, so it is the safe place for machine-local toggles the auto-save
cannot clobber. `config.ignore` (`SS_CONFIG_IGNORE=1`) skips both files, which is what the benchmark
harnesses set so a run depends on code defaults plus its own overrides, never on local settings.

A CVar named `validation.extra` is set by env `SS_VALIDATION_EXTRA` **or** CLI `--validation.extra`
(dots→`_`, uppercased, `SS_` prefix for env). Bools accept presence (`--flag`, or env set to
anything but `0`/`false`/`off`/`no`). Run any executable with `--list-cvars` (or `--help`) to print
every CVar with its value, type, env name, and description. `EngineCVars.cpp` declares them
(rendering technique modes, denoiser knobs, path tracer, benchmark hooks, validation); treat
`--list-cvars` as the authoritative list rather than any enumeration here. Startup resolution runs
once, but CVars can also be **edited live at runtime** from the editor's *Debug > Console Variables*
panel (`CVarPanelSystem`): it lists every CVar with a type-appropriate widget (checkbox/int/float)
plus a `name value` command line, via typed accessors on `ICVar` (`GetKind`/`Get*`/`Set*`). Most
engine CVars are read per-frame through `.Get()` (shadows, IBL, exposure, shadow quality), so edits
take effect immediately, and those marked `CVarFlags::Persist` are written back to
`<project>/Saved/Settings.cfg` on shutdown.

## Editor project selection

The editor keeps a per-user recent-projects list in `%APPDATA%/Snowstorm/RecentProjects.json`
(`RecentProjects.hpp`: newest first, capped at 10, written whenever a project opens). Boot order,
decided by the pure `RecentProjects::DecideBoot`: an explicit `startup.project` (CLI/env/cfg, anything
but the default) wins; else `--editor.picker` shows the start screen; else the most recent project that
still exists opens directly; else the start screen shows. The start screen is a modal over the
default project (recent list, New, Open, Continue); *File > Recent Projects* offers the same list.
The Runtime keeps its implicit CWD project, and the Editor still falls back to one when the
.ssproj is unreadable, so `Project::GetActive()` is non-null before the picker is dismissed.

Opening a scene places the Scene-view camera from the first of: `camera.override`, the
`<scene>.world.editor` sidecar (rewritten on scene close), the scene's Primary camera pose
(`FindScenePrimaryCamera`), a fit to the renderable bounds. The bounds fit stays last because in a scene whose floor spans the bounds it can land
at floor height, leaving the floor edge-on and invisible.

## Layout

```
Snowstorm-Core/      # STATIC library: all engine code (the only place most work happens)
  Source/Snowstorm/  #   platform-independent engine (Core, ECS, Render, Systems, ...)
  Source/Platform/   #   Vulkan/ (RHI implementation, ~28 files) and Windows/
Snowstorm-Editor/    # Editor EXECUTABLE, links Core; ImGui dockspace, panels, viewport
Snowstorm-Runtime/   # Editor-free player EXECUTABLE; a ~25-line shell over GameLayer
Snowstorm-Tests/     # Catch2 unit tests (GPU-free; run by ctest, gated in CI)
Games/Pong/          # the small example GAME: what building on the engine actually takes, ~300 lines
Engine/              # engine-owned runtime data: Shaders/, Fonts/, and the gitignored cache/
Projects/Sandbox/    # the sample project: assets/ (scenes, meshes, materials, textures, registry)
Dataset/             # gitignored capture output + trained weights
Scripts/             # build, smoke, perf, quality, shader-occupancy tooling + committed baselines
Tools/dxc/           # DirectX Shader Compiler (HLSL -> SPIR-V)
```

Core builds to a static lib holding code shared by multiple apps; executables (currently the Editor)
link Core and add it to their include path. All targets are **C++20** (the root `CMakeLists.txt`
sets C++17 globally, although every target overrides to 20, so treat the project as C++20).

**Keep the in-editor shortcut reference current.** The editor has a *Help > Keyboard & Mouse
Shortcuts* window (`EditorMenuSystem::DrawShortcutsWindow`) that documents every keyboard/mouse
binding. It draws the data table in `Snowstorm-Editor/Source/Singletons/ShortcutTable.cpp`.
Whenever you add, remove, or change a shortcut (camera controls, gizmo keys, framing, save,
selection, hierarchy actions, …), edit that table in the same change; `ShortcutTableTests` pins
unique chords per section and the presence of the bindings the editor handles. It is the single source of truth users
see, so treat it as part of the feature, not an afterthought.

## Architecture (Core)

- **Game bootstrap:** `Core/GameLayer.hpp` is the layer a non-editor host pushes. It builds the `World`,
  boots the active project, calls `RegisterCoreSystems`, loads the startup scene, and makes the viewport
  and camera. A game passes its own `void(World&)` registration to the constructor, which runs
  immediately after `RegisterCoreSystems` so its systems land behind every engine system in the same
  phase. It is engine code rather than one executable's private layer because every shipping game needs
  exactly this bootstrap; `Snowstorm-Runtime` and `Snowstorm-Doom` are both thin shells over it.
- **Entry point:** clients define `Snowstorm::CreateApplication()`; `Core/EntryPoint.hpp` provides
  `main` (inits logging, wraps `Run()` in profiler sessions). `Application` owns the window, the
  `LayerStack`, the `EventBus`, and the `ServiceManager` (singleton via `Application::Get()`).
- **ECS:** EnTT-backed. `World`/`Entity` (`World/`), components in `Components/`, behavior in
  `Systems/` (managed by `SystemManager`), cross-cutting state in `Singletons/` (`SingletonManager`),
  and `Service/` for longer-lived services. Components self-register for reflection via **RTTR** plus
  the editor/serializer registry from a per-component static initializer (`RTTR_REGISTRATION { ... }` +
  `AUTO_REGISTER_COMPONENT(T)` in each `Components/*.cpp`; see `Components/ComponentRegistry.hpp`).
  Core is a static lib, so the executables link it `WHOLE_ARCHIVE` to keep those initializer TUs.
- **Data-parallelism is a first-class option for systems: always consider it.** When adding a new
  system (or extending/reworking one), explicitly ask whether its per-entity work is *pure and
  independent* (each entity reads/writes only its OWN components, no shared accumulator, no renderer/
  asset-manager/singleton calls, no `TrackedRegistry` mutation APIs in the loop) and would benefit from
  running across `JobSystem` workers. If so, use the existing primitives instead of a hand-rolled serial
  loop: `System::ParallelForEach<Read<T>/Write<T>...>` for in-place per-entity updates (the DOTS
  IJobEntity model; RotatorSystem is the reference), or `JobSystem::ParallelGather<T>(count, body, emit)`
  for parallel filter/collect into a list (VisibilitySystem's frustum cull is the reference). Both take
  a grain size, degrade to an inline serial pass for small N (parallel only when it pays), gate on the
  `ecs.parallel` CVar for a pure serial-vs-parallel A/B, and preserve deterministic (bit-identical)
  output so `ChangedView`/draw order stay stable. Most systems will NOT qualify (they submit to the
  renderer, touch singletons, run scripts, or scatter into shared state), and those stay serial on plain
  `System`, and that's the correct call, not a missed optimization. The point is to make the
  parallel-vs-serial decision *consciously* each time, not default to serial by habit. Note the current
  ceiling: the O(n) post-barrier change-mark (#91) caps end-to-end speedup at scale even when the
  compute parallelizes near-linearly, so measure with `--ecs.benchmark` rather than assuming a win.
- **System access declarations:** every core system overrides `System::DeclareAccess(SystemAccess&)` with the
  components and resources (Singletons, Services, and the `TrackingMapResource` pseudo-resource for tracked
  mutators and `Init/Changed/FiniView`) it reads and writes, plus `Structural()` when it emplaces, removes or
  destroys. Undeclared means exclusive and main-thread-only. `SystemManager::DeclaredAccess()` lists them and
  `SystemAccess::ConflictsWith` is the pairwise rule, and `BuildSchedule` (`ECS/SystemSchedule.hpp`) layers one phase into stages from it; `ecs.schedule` (default off) makes
  `SystemManager` run each phase in `ScheduleOrder` (stage by stage, still serial, edit-mode skips applied before
  staging); nothing runs in parallel yet (#85). A new core system needs a declaration (`SystemAccessTests` fails otherwise).
- **Cluster grid math:** `Render/LightClusterMath.hpp` is the pure, GPU-free core of the planned clustered light cull (#66): exponential depth slices, analytic view-space cluster bounds, sphere-AABB overlap and a CPU reference cull (ascending index, fixed stride, overflow dropped). Nothing renders from it yet.
`AssignClusterLights` builds fixed-stride per-cluster lists from it; `render.lights.cluster` (default off) runs it per frame for the presented view (point and spot range spheres) and publishes `RendererService::GetClusterStats()`. `render.lights.cluster.shade` (default off, implies the assignment) uploads the lists (`PackClusterLightLists`: counts, then fixed-stride indices) to a per-frame-in-flight storage buffer that DefaultLit reads through its device address (`vk::RawBufferLoad`, no descriptor change; address, grid and `ClusterViewDepthRow` ride a FrameCB tail). DefaultLit visits only the cluster's point and spot lights, in the same ascending order as the full loops, so pixels match unless a cluster overflows `render.lights.cluster.max`. Only the presented camera at a scene-target size equal to the viewport uses the lists (`render.scale != 1` and every other pass loop over all lights); `ClusterIndexFromPixel` is the tested mirror of the shader's cluster lookup. Not yet measured on a GPU.
- **Rendering:** backend-agnostic interfaces in `Render/` (`RendererAPI`, `Renderer`, `Pipeline`,
  `Shader`, `Buffer`, `Texture`, `Material`, `RenderGraph`, ...). The concrete implementation lives
  in `Platform/Vulkan/` (volk + Vulkan Memory Allocator + spirv-reflect; shaders compiled to SPIR-V
  via `Tools/dxc`).
- **Scenes:** serialized to/from JSON (`World/SceneSerializer.hpp`, nlohmann_json).
  Every component serializes through its reflected properties (`JsonUtils.hpp`); the serializer holds no
  type names. A shape that is not the property list sets `SerializeFn`/`DeserializeFn` in
  `ComponentRegisterOptions` (`MaterialOverridesComponent`), `Structural` keeps a component in the entity
  header (`IDComponent`, `TagComponent`), and property metadata `JsonAlias` names the key older files used.
- **Render graph scheduling is CPU-testable:** `RenderGraph::BuildDependencies` and `BuildSchedule(swapchain)` need no
  device (`RenderGraphScheduleTests`); only `Execute` (fork/join, ownership transfers) needs a GPU.
- **Events:** `Events/` hierarchy dispatched through `EventBus`; input bridged in `Input/`.

### Conventions

- Namespace `Snowstorm`. Smart-pointer aliases `Ref<T>` (shared) / `Scope<T>` (unique) with
  `CreateRef` / `CreateScope`. Use these, not raw `std::shared_ptr`/`make_unique`, in engine code.
- Macros from `Core/Base.hpp`: `SS_ASSERT` / `SS_CORE_ASSERT`, `BIT(x)`, `SS_BIND_EVENT_FN(fn)`,
  `SS_DEBUGBREAK()`. Logging is `SS_CORE_*` / `SS_*` (spdlog). Asserts compile out unless `SS_DEBUG`;
  use `SS_VERIFY` / `SS_CORE_VERIFY` for checks that must survive release builds.
- Platform code goes behind `SS_PLATFORM_WINDOWS` (see `Core/PlatformDetection.hpp`); the engine
  currently `#error`s on non-Windows.
- Headers are `.hpp`, translation units `.cpp`. Core globs all sources recursively, so a new file
  under `Snowstorm-Core/Source/` is picked up after re-running CMake (re-generate the solution).
- **Formatting (format-on-touch):** the repo has a `.clang-format`. The `lint` CI checks the C++
  files changed by a push/PR and **fails if any touched file isn't fully clang-format-clean**, so the
  codebase formats gradually as files are edited. Pinned to **`clang-format==22.1.5`** (match it
  locally, since version drift changes output). Run `clang-format -i <files>` (or enable format-on-save
  against the repo config) before committing. `Scripts/check-format.py` predicts this gate locally:
  default mode checks the files changed vs `master` + uncommitted (the same set CI gates on), `--all`
  scans the whole project (surfaces the legacy backlog CI does *not* gate on), `--fix` reformats in
  place. A tracked `pre-push` hook (`.githooks/pre-push`) runs the default mode so a lint-failing push
  is blocked before it leaves the machine. **Enable it once per clone** with
  `git config core.hooksPath .githooks` (bypass a single push with `git push --no-verify`).
- **Shared-header shader bindings are global: mind `space1` collisions (learned from #60).** A
  resource declared in `Engine/Shaders/Include/Engine.hlsli` is emitted into *every* shader that
  includes it, and with `-fspv-preserve-bindings` (always on) it survives even when unused, so it
  lands in the reflected layout of every pipeline, including the full-screen post passes
  (Fxaa/Sharpen/TemporalResolve), which pair their frag with `Fullscreen.vert` (also includes the
  header) and **park their own cbuffers/textures high in `space1` (bindings 3/4/5/6) to dodge the
  material bindings 0/1/2**. Adding a new binding to the shared header at one of those slots silently
  collides with a post pass's resource of a *different* descriptor type in the same pipeline (a
  validation error, not a compile error: it only shows in smoke). If a binding is used by only one
  shader family (e.g. the shadow comparison sampler is DefaultLit-only), declare it in that shader's
  `.frag`, NOT the shared header, and gate any C++ that binds it on the reflected layout actually
  having that binding (custom-shader materials like Mandelbrot won't).

## Dependencies (vcpkg, x64-windows)

assimp, EnTT, fmt, glew, glfw3, glm, imgui (vulkan+glfw bindings, docking), imguizmo, rttr, spdlog,
stb, Vulkan SDK, vulkan-memory-allocator, volk, spirv-reflect, nlohmann-json, catch2, tracy, libsquish,
miniaudio. The canonical list
is `PACKAGES` in `Scripts/Generate-Solution.py`; the linkage is in `Snowstorm-Core/CMakeLists.txt`.
Keep those two in sync when adding a dependency.

## Git hygiene

Work on a branch, merge through a pull request; see the branch/PR rule under Agent collaboration.
`.gitignore` excludes everything generated: `build/`, `vcpkg/`, `.vs/`, `Engine/cache`, the local
config files (`Projects/*/Saved/`, `SnowstormConfig.cfg`, `SnowstormStartup.cfg`), captures and weights (`Dataset/`,
`*.npy`, `*.ssnn`), downloaded tooling (`Tools/rga/`, `Tools/rdts/`), the PT reference cache
(`Scripts/.quality-ref-cache/`), and all solution/project files (`*.sln`, `*.vcxproj*`, `*.cmake`,
`CMakeCache.txt`, `ALL_BUILD.*`, `ZERO_CHECK.*`, `Makefile`). The committed baselines under
`Scripts/{perf,rga,quality}-baseline/*.json` are re-included explicitly, so they survive those rules.
Never commit generated or compiled artifacts. Commit messages in English.

## Think like a real engine

**Always** check how a serious production engine (Unreal, Unity, Godot, modern in-house) does it
*before* proposing or implementing any design. This is a required step, not an optional prompt.
Name the reference model concretely (e.g. "Unity Clear Flags", "Unreal SkyAtmosphere actor", "Godot
WorldEnvironment Background Mode"), state how that engine actually structures the feature, and only
then deliberately decide how far to go for *this* project. If you're unsure how the reference engines
do it, research it (web search / docs) rather than guessing: a vague "engines usually…" is not
acceptable. The point is to anchor every design decision in a proven pattern so today's choice is a
known subset of the real thing, not an accidental invention.

**Lead with the more rigid, long-term-correct option.** When choosing between a quick patch and the
structurally sound design, *propose the sound one first* and recommend it by default (even if it is
more work), and only fall back to the shortcut when there is a concrete reason (time-box, throwaway
code, the right design needs infra that doesn't exist yet). Don't offer the lazy option as the
headline and the good one as an afterthought. Vuk's stated preference: this should feel like a
professional engine, so bias toward the design that a production codebase would actually ship. A
worked example: when per-entity material overrides needed an editor, the rigid choice was to replace
the fixed `mask + one-field-per-property` struct with a *sparse list of named, typed overrides*
(Unity `MaterialPropertyBlock` / Unreal MID) rather than just bolting a picker onto the old shape:
the latter would have had to be ripped out the moment a third override type appeared. The point is not
to build AAA infrastructure (this is a thesis platform), but to make the simplification a *conscious* choice with the real shape
in view, so today's shortcut is a known subset of the right design rather than an accidental dead
end. Call out which parts are intentionally deferred and why, and prefer shortcuts that are a
*smaller version of* the real thing (so they extend later) over ones that would have to be ripped
out. When the "real" way is genuinely cheap, just do it the real way.

**Counterweight, and actively guard against bloat.** "Long-term-correct" is NOT "more layers." Before
adding any new abstraction, base class, wrapper, config knob, or indirection, ask out loud: *does this
earn its keep, or is it speculative?* An abstraction with one caller/subclass, a wrapper that only
saves a few lines, a second way to do something the codebase already does: these are bloat, not
rigor. Prefer the load-bearing primitive over sugar layered on top of it; prefer one clear way to do a
thing over two. On every new feature/implementation, explicitly weigh whether it *adds* surface area
(a concept a future reader must learn, a decision they must make) against what it removes, and say so.
When a proposed piece optimizes the rare case while taxing the common case, that's backwards, so cut it.
The bias toward the production-grade design (above) and the bias against bloat are the same instinct:
build the real shape, but only the parts that are actually load-bearing. When in doubt, leave it out:
re-adding a thin wrapper later is cheap; ripping out an entangled one that grew callers is not. A
worked example: a CRTP `EntitySystem` base was built to wrap the `ParallelForEach` primitive for
single-query systems, then cut. It had one subclass, only fit the one-query case (multi-loop systems
drop back to the primitive anyway), and added a "which base do I derive?" decision to every new
system, all to save ~5 lines. The primitive was the real abstraction; the wrapper was bloat.

Worked example, the **asset pipeline** (the engine's biggest deliberate simplification):

- **Real engines separate source assets from cooked runtime assets.** The file you drop in
  (`.obj`/`.png`/`.fbx`) is the *source*; an *importer* cooks it once into a GPU-ready artifact
  (mesh → packed vertex/index buffers; texture → BC7/ASTC + mips; shader → SPIR-V/DXIL) plus a
  sidecar `.meta` holding a stable GUID + import settings (cf. Unity's `foo.fbx.meta`). Scenes
  reference the **GUID**, never the path, so moving/renaming a file never breaks references.
- An **asset database** maps `GUID → (source, cooked, dependencies, content hash)`; a **file
  watcher** re-cooks only what changed (and its dependents) and hot-reloads it; the runtime
  **streams** cooked assets asynchronously under a memory budget; builds cook only the transitive
  closure of what scenes actually reference (no dead content shipped).
- **What Snowstorm does instead, deliberately:** `Import` adds a `handle → path` row to a JSON registry,
  where the path is a mounted name (`/Game/...`) rather than wherever the file sat on the authoring
  machine. There IS a cook step now: meshes, textures, shaders and IBL cook to artifacts under
  `Engine/cache`, keyed on a **content hash** (mtime is only a cheap gate), driven by `--cook.assets` or
  *File > Cook Assets*. What is still missing is the `.meta` sidecar, hot-reload, async streaming, and a
  GUID separate from the path. The honest upgrade path from here: `.meta` sidecars (which is also what
  would let a texture's compression role be overridden per asset rather than derived from material
  slots) → a file watcher → async streaming. Treat `AssetRegistry` / `AssetManagerSingleton` as the seam
  where that grows.

  **`AssetManagerSingleton::ImportFile` is the one way a file enters the project** (*File > Import Asset*).
  It dispatches on `AssetTypeFromPath`; non-mesh types go through `PlanImport` into `<assets>/<type>/`
  (`DefaultImportFolder`), never overwriting (a different file at the same name takes `_N`, an identical
  one is reused), and meshes go through `ImportModelAssets` (copy, `.ssmat` generation, registry rows; no entities).
  `InstantiateImportedModel` spawns the entities and runs only when `ImportFile(path, true)` asks (*Import Asset* and
  the `--scene.bake` path through `ImportModel`); a Content Browser drop imports assets only, like Unity, Unreal and Godot.
  It does not save the registry.

  **An asset's identity is `AssetRegistry`'s `Canonicalize`, and it has exactly one spelling.** A path
  arrives mounted, absolute, or in the legacy project-relative form, and all three must key to one
  handle. When they did not, every content-browser scan re-imported every asset under a fresh handle and
  the registry grew by its own size per run, with no error and no crash: it reads as an ordinary content
  change and gets committed by a routine `git add`. `AssetIdentityTests` pins it.

  **A save of an unchanged registry is byte-identical.** `AssetRegistry::Serialize` writes rows sorted by
  path, since the handle map is unordered and every scene save rewrites the file. The Content Browser
  auto-imports every file under a project's `assets/`, so editor-owned content lives under `Engine/`
  (the light-icon atlas is `Engine/Icons/icons.png`), never in a project. `AssetRegistrySerializeTests`
  pins both, and fails on a committed registry that is not in sorted form.

**Cache eviction.** `MeshLibrary`, `ShaderLibrary` and `AssetManagerSingleton`'s handle caches are swept
by `AssetManagerSingleton::EvictUnreferenced()` on Open Scene, after the old entities are cleared: an entry
goes when its `shared_ptr` has no owner besides the caches (components, pipelines and in-flight compiles
count as owners). Evicted objects wait `GetFramesInFlight()+1` frames in a `RetireQueue` before their GPU
buffers are released. Textures are not swept yet.

## Verify before claiming

- This is graphics code: "renders/looks correct" can only be confirmed by **building and running**
  on a machine with a GPU/display. Headless verification is not possible, so say so when you can't run it.
- After non-trivial runtime changes, **build then run `Scripts/smoke-test.py`** (see Smoke test
  above): it catches crashes, hangs, and Vulkan validation/assertion errors that compilation can't.
  A clean smoke run is the minimum bar before claiming a runtime change works.
- Confirm behavior against the actual source/build, not from names. Mark unverified statements as
  assumptions.

### Build verification (learned the hard way)

- **Check the build exit code, not a grepped log.** `cmake --build ... | grep -i error` can miss the
  real failure (MSBuild error formatting varies) and report success on a broken build. Always inspect
  `${PIPESTATUS[0]}` / the actual exit status. A failed compile leaves the **previous** exe in place,
  so the app keeps running stale code and every downstream test is meaningless.
- **Confirm the exe was actually rebuilt** before testing behavior: check the binary's timestamp
  (`ls -l build/Snowstorm-Editor/Debug/Snowstorm-Editor.exe`) is newer than your edit. If a "rebuild"
  didn't update the timestamp, the build failed silently, so fix that first. This is the #1 cause of
  "my change isn't taking effect."
- **A running editor locks the exe.** `LNK1168: cannot open ... for writing` means a previous instance
  is still alive; `taskkill //IM Snowstorm-Editor.exe //F` before rebuilding. A leftover process also
  means you may be looking at an old build.
- Strip all temporary debug probes (logs, on-screen text) before committing, and `git diff` each
  touched file to catch leftovers, since incremental edits during debugging are easy to forget.

### Don't turn the user into your debugger

- Prefer verification you control: headless runs (`SS_SMOKE_FRAMES=N`), startup-time logging, and
  reading source/state. Reserve "please click X and tell me what you see" for genuine final visual
  confirmation, not for diagnosing logic: a manual launch/click/report loop burns the user's time
  and stalls on build/timing artifacts.
- **Keep effort proportional.** Time-box cosmetic/nice-to-have features; if one can't be made to work
  and verified in a couple of clean attempts, drop it rather than rabbit-holing. Commit the larger
  body of working, verified changes promptly instead of leaving it uncommitted while chasing a detail.

### How to debug effectively (don't guess in a loop)

- **Use the instrumentation that already exists BEFORE writing ad-hoc probes.** This engine already has
  rich, always-on timing/state readouts. Check them first instead of scattering `SS_CORE_WARN` probes:
  - The editor's **Performance panel** (`Snowstorm-Editor/Source/System/SceneHierarchySystem.cpp`) shows
    per-phase + per-**system** CPU ms, per-**pass GPU** ms (timestamp scopes), draw/batch/instance/
    triangle counts, and cull stats, smoothed and heat-colored. A "which part of the frame is slow"
    question is usually answered by reading this, not by instrumenting.
  - `SystemManager::GetSystemTimingsMs()` / `GetPhaseTimingsMs()`: per-system/phase CPU time (the same
    data the panel draws), queryable in code.
  - `CommandContext::BeginGpuScope`/`CollectGpuScopes` (`RendererService::GetGpuPassTimes()`): per-pass
    GPU timestamps.
  - The **frame-time watchdog** (`debug.max_frame_ms` CVar / `--max-frame-ms` smoke flag) turns a
    per-frame stall into a headless `[error]` naming the exact frame + duration.
  - The **profiler** (`SS_PROFILE_SCOPE` / `SS_PROFILE_FUNCTION`) for a full cross-thread timeline. Two
    back-ends behind the same macros: **Tracy** (primary, live; connect the Tracy GUI to a running Debug
    build over the network; `TRACY_ENABLE` is on in Debug) and a **headless JSON fallback**
    (`profile.capture_frames` / `profile.capture_path` CVars dump a chrome://tracing / Perfetto file with
    no GUI, for automated/offline trace analysis). Instrumented spots: frame-loop phases, every ECS system,
    and JobSystem worker tasks. One `SS_PROFILE_SCOPE` per lexical scope (it declares a fixed-name RAII
    object, so two in the same block is a redefinition; nest them).
  Per-pass GPU scopes also reach Tracy as GPU zones (one context per queue, `VulkanTracyGpuZones`), so
  GPU passes sit under the CPU timeline once a Tracy GUI is connected.
  A whole debugging session was once burned scattering probes to find a load spike that the Performance
  panel would have pinned to `RenderSystem`/shadow-fit in one glance (and the fix, reading the panel, was
  already built). If the existing readouts genuinely don't cover the spot, ADD a permanent, toggleable
  diagnostic there (extend the panel / add a scope / a CVar-gated log) rather than a throwaway probe;
  see "Build the engine to be debuggable" below. Reserve ad-hoc probes for gaps the standing tools can't
  reach, and strip them before committing.
- **Bisect, don't guess.** When behavior contradicts the code, the bug is somewhere between "what I
  believe is true" and "what's observed." Add a probe that splits that gap in half and *prove* which
  side is wrong, rather than changing code speculatively and re-running. One well-placed probe beats
  five hopeful edits.
- **One assumption per probe; isolate the variable.** Each test should answer exactly one yes/no
  question. If a result is paradoxical (e.g. "metadata valid at registration but absent at render"),
  do not theorize further: put *both* readings in a *single build/run* and compare. Contradictions
  across separate runs usually mean the runs differed (stale exe, different selection), not that the
  code is haunted.
- **Verify the harness before the hypothesis.** Before concluding "the code is wrong," confirm the
  test itself is valid: right binary (timestamp), build actually succeeded, the probe code path is
  even reached. Most "impossible" bugs are a broken test, not broken code.
- **Make the probe observable without a human.** Favor startup-time logs and `SS_SMOKE_FRAMES` runs
  whose output you can read directly. An on-screen-only probe that requires a click is a last resort
  and is itself a debuggability smell (see below).
- **When stuck after ~2 failed attempts, change altitude.** Stop poking the same spot: re-read the
  full function (not a snippet), question the premise, or check the layer above/below (build system,
  RTTR registration, ImGui ID/widget state). Repeating a variant of a failed approach is the signal
  to step back, not to try harder.

### Debugging rendering bugs specifically (lead with observation, not code)

A plausible cause is not a proven cause. On a flickering-texture bug the obvious-looking culprits
(missing mipmaps, near-plane z-fighting, depth precision) were all *wrong*: each was "fixed" before
being proven, wasting three rounds. What actually found it: the user's observations + visual probes.

- **Ask "when does it NOT happen?" before reading code.** Which scene only? Which material only?
  Static camera or only in motion? Each answer eliminates a whole class of causes in one sentence.
- **Static vs motion is the big discriminator.** Garbage/flicker *while the camera is static* ⇒ data
  changing per-frame: a race, sync gap, or undefined behaviour (e.g. non-uniform descriptor indexing).
  Shimmer *only under motion* ⇒ aliasing / mip-LOD / depth precision. Pin this first; it splits the
  search space in half immediately.
- **Bisect with temporary shader probes, not theory.** Force a flat color (geometry vs sampling),
  force texture index 0 (slot vs index), output a value as RGB (index magnitude, `SV_InstanceID`),
  force a mip level (`SampleLevel`). Each probe is one yes/no that halves the space; 4 to 5 pin it. This
  is "bisect, don't guess" applied to the GPU. Strip every probe before committing.
- **Don't "fix" before the probe proves the cause.** Prove with one probe, *then* change code.
- **Bindless + instancing red flag:** when one draw renders many objects with *different*
  descriptor-array indices, the index is not dynamically uniform → wrap in `NonUniformResourceIndex()`
  and enable the matching `shader*ArrayNonUniformIndexing` device feature. Silent garbage/flicker
  otherwise; it "works" pre-instancing only because each object was its own draw.
- **A wrong fix that's independently useful can stay.** Misdiagnoses (mipmaps, near plane) were real
  improvements on their own, so keep them; don't revert good changes just because they missed this bug.
- **Color/hue/gamma bug → suspect the color space and pipeline STAGE before the formula.** On a color
  bug, if two fixes fail in the *same category*, stop tweaking the math and ask: wrong color space
  (linear vs display/sRGB, HDR vs tonemap-compressed, RGB vs signed-chroma like YCoCg) or wrong pipeline
  stage (before vs after tonemap)? Several correct-looking diagnoses that all trace to one structural
  fact = that fact is the bug. Worked example (#44): an in-resolve TAA sharpen corrupted edge colors
  through five formula rewrites (signed-chroma clamp, then dark-biased low-pass, then pre-tonemap hue
  shift), all one root cause: **sharpening in linear HDR before the per-channel ACES tonemap**, which curves
  R/G/B differently and turns any overshoot into a hue shift. This is the "change altitude after ~2
  failed attempts" rule applied to color: interrogate placement, not parameters.

**Pipeline-stage invariant (learned from #44).** The **temporal resolve runs in linear HDR and does
accumulation only**. Perceptual / display-space operations (**sharpening, CAS, contrast, any
per-channel curve**) belong **after** tonemap (a post-tonemap pass, like FXAA on the LDR present
target), NEVER inside the resolve or any pre-tonemap linear-HDR stage: an overshoot that's a neutral
brightness change in linear becomes a **hue shift** once ACES curves each channel. One pass = one
responsibility: don't bolt a display-space effect onto a linear-HDR pass.

### Build the engine to be debuggable

The deeper fix for "I couldn't verify without the user" is to make state inspectable in code:

- **Expose state to headless inspection.** If you can only confirm a feature by looking at the screen,
  add a non-visual path to read the same truth: a startup/CVar-gated dump, a query function, or a log.
  The inspector's reflection (RTTR) and the `smoke.frames` hook already make a lot of state reachable
  without a GPU, so prefer wiring new state through those.
- **Prefer pure, testable cores.** Logic that maps data→data (name formatting, layout math, value
  conversions, asset-handle resolution) should live in free functions that a Catch2 test or a headless
  run can exercise directly, not be entangled in an ImGui draw call that only runs on a click.
- **Fail loud, not silent.** Silent fallbacks (a missing asset resolving to null, an unread metadata
  key, a default value) hide bugs and force interactive spelunking. Log once at `[error]`/`[warn]`
  when an expectation is violated, the way `ResolveAssetName` / the unresolved-handle path do.
- **Name things for diagnosis.** Vulkan objects via `SetVulkanObjectName`, ImGui widgets with stable
  unique IDs, components with reflected type names, so logs, validation, and RenderDoc say
  `Swapchain[0]` / `DIRECTIONAL LIGHT`, not an opaque handle.
- **Treat "I had to add a temporary on-screen probe" as a missing feature.** It usually means that
  state should be permanently visible (a debug overlay / stats panel / CVar dump). Consider promoting
  the probe into a real, toggleable diagnostic instead of deleting it.

## Settled questions

Open questions live in GitHub issues. These were investigated and turned out false, recorded here so
they are not raised again.

- Reflections.world (#282) did not regress in the 2026-10-15/16 window. Its IBL disk cache had been
  written all zero by a readback that was mapped before its fence retired, and every later run loaded
  it. #535 fixed the race and makes `IBLCacheIO` refuse an all-zero file.
- The jitter sign (#439) is not wrong. GI, AO and reflections render with the jittered
  view-projection and are sampled at plain screen UV, so no compensation is applied. `FrameCB.JitterUv`
  is written and read by no shader. Only the old comments claimed otherwise.
- `render.pathtrace.validreflection` (#371) does not brighten the path tracer. An A/B that showed a
  1.2-1.4x gain ran its first arm right after a build that changed `PathTrace.comp`, so the compile
  landed inside the capture window. With a warm cache the means agree to 1.0000. Before #542 any capture
  taken straight after a shader change could do this.
- Editor Play Standalone (#281) works on master. The likely earlier cause, the Runtime booting without
  `--startup.project`, was fixed by #280.
