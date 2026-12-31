#pragma once

#include "Snowstorm/Utility/CVar.hpp"

#include <glm/vec3.hpp>

#include <cstdint>
#include <string>

// Central declaration of engine-wide console variables. Defined in EngineCVars.cpp so there is a
// single instance of each. Add new engine flags here rather than reading std::getenv ad hoc.
namespace Snowstorm::CVars
{
	// Where the engine's own assets (Engine/Shaders, Engine/cache, Tools/dxc) live. Empty = derive it
	// from the executable's location, which is right whenever the engine is built in place. A game
	// consuming Snowstorm from its OWN repo sets this, because there the exe is not under the engine
	// tree. See Utility/EnginePaths.hpp.
	extern CVar<std::string> EngineRoot;

	// Force every asset in the registry through its cook, then exit. See GameLayer.
	extern CVar<bool> CookAssets;

	// Main-thread time per frame for uploading async-loaded meshes and textures.
	extern CVar<float> AssetFinalizeBudgetMs;

	// Block-compress cooked textures. See TextureCache.
	extern CVar<bool> CompressTextures;
	extern CVar<int> TextureQuality;
	// Upper bound on every denoiser's a-trous pass count, and the size of GIDenoisePass's per-frame
	// descriptor/uniform pool, which is why it lives here rather than as a literal in either: the pool
	// must have a slot per pass, and when the two numbers drifted apart the extra passes asserted at
	// runtime instead of failing to build.
	//
	// 5 is measured, not arbitrary. Sweeping GI iterations 0..8 against ColorVideoVDP on the animated
	// scene, the curve rises to 4 and then flattens (4 and 5 differ by 0.0002 JOD), so nothing above it
	// is worth the extra dispatches. Raising this grows the pool automatically; the reason to raise it
	// would be evidence the curve still climbs at 5, which there is not.
	inline constexpr int kMaxDenoiseIterations = 5;

	// Run this many frames then exit cleanly (0 = run until the window closes). Used by the smoke
	// test to drive the app headlessly.
	extern CVar<int> SmokeFrames;
	extern CVar<int> SmokeSettleSeconds;

	// Headless GPU perf benchmark (local regression gate, GPU analogue of smoke.frames). When > 0, run
	// this many frames accumulating per-pass GPU timings (RendererService::GetGpuPassTimes) past warmup,
	// write an averaged JSON to perf.bench.path, then exit. Scripts/perf-bench.py drives configs + diffs a
	// committed baseline. CLI/env-only (not persisted), like smoke.frames.
	extern CVar<int> PerfBenchFrames;
	extern CVar<std::string> PerfBenchPath;
	extern CVar<std::string> PerfBenchConfig;

	// Authored camera route (JSON) the camera.path benchmark flies: waypoints, speed and loop. Empty keeps
	// the legacy circular orbit, which only suits an open scene. Loaded once by CameraPathSystem.
	extern CVar<std::string> CameraPathFile;

	// Renderer frame the fixed-step route waits for, so that runs share their noise seeds. 0 = no wait.
	extern CVar<int> CameraPathStartFrame;

	// Perf-bench warmup is DETECTED, not assumed: sampling starts once the GPU frame time stops moving
	// (rolling peak-to-peak spread under this fraction of the mean), so a run cannot average part of the
	// clock ramp. 0 skips detection and uses the minimum warmup only.
	extern CVar<float> PerfBenchWarmupEpsilon;
	// Hard cap on the warmup wait. A machine that never settles (background GPU load) still produces a run,
	// reported as not-settled rather than silently treated as clean.
	extern CVar<int> PerfBenchWarmupMaxFrames;

	// Headless quality capture (local image-quality gate, #153 increment 2). When > 0, let the frame render
	// this many times (so a static camera accumulates the reference path tracer / warms the real-time path),
	// then copy the final present (LDR sRGB) + HDR scene color to disk as .npy and exit. Scripts/quality-bench.py
	// drives (viewpoint x technique) runs and diffs FLIP/PSNR/SSIM against a committed baseline. CLI/env-only.
	// Override the resolved viewport camera pose at startup: "px,py,pz,rx,ry,rz" (world position + Euler
	// rotation in radians), empty = off. Lets a headless harness (quality-bench, #158) pin a deterministic
	// viewpoint without editing the scene. Applied by RuntimeLayer::ConfigureSceneCamera and, in the editor,
	// by EditorLayer::ApplyCameraOverride, where it outranks the per-scene sidecar.
	extern CVar<std::string> CameraOverride;

	// Replay scripted motion (camera route AND animated objects) to this route frame, then hold. -1 = off.
	// This is what lets a MOVING frame have a path-traced reference at all: the path tracer needs a still
	// scene to accumulate, so the reference run replays to frame N and stops. Freezing only the camera
	// would leave animated props smeared across the accumulation.
	extern CVar<int> SimFreezeFrame;

	// Parse a camera.override value ("px,py,pz,rx,ry,rz") into a pose. False (leaving the outputs
	// untouched) if the string is empty or not 6 comma-separated floats. Shared by the runtime and the
	// editor so both honour one wire format: a benchmark that pins a pose must get the same viewpoint
	// whichever host it runs on.
	[[nodiscard]] bool ParseCameraOverride(const std::string& value, glm::vec3& position, glm::vec3& rotation);

	// Whether scripted motion advances by a fixed step instead of the wall clock. ENGINE-WIDE, not a
	// camera thing: every source of motion a capture depends on has to agree, or frame N shows the camera
	// where the harness expects and the animated props somewhere else. Same model as Unreal's
	// -UseFixedTimeStep and Unity's Time.captureDeltaTime.
	//
	// The governing CVar is still named camera.path.fixed because it is Persist and renaming it would
	// silently discard everyone's saved setting; it predates having a second consumer.
	[[nodiscard]] bool FixedSimulationStep();

	// Seconds to advance scripted motion this frame: the fixed benchmark step when the above is on,
	// otherwise the wall-clock delta passed in.
	[[nodiscard]] float SimulationStepSeconds(float wallClockSeconds);

	// Headless quality capture (local image-quality gate, #153 increment 2). Two modes. With
	// at_path_frames empty it renders until the image CONVERGES and writes one .npy: what a static viewpoint
	// allows. With route frames listed it writes each of them plus a pose manifest, because a moving image
	// never converges, so its ground truth is a separate static path trace pinned to the captured pose.
	// Scripts/quality-bench.py drives (viewpoint x technique) runs and diffs FLIP/PSNR/SSIM against a
	// committed baseline. CLI/env-only.
	extern CVar<int> QualityCaptureFrames;               // MIN settle frames after streaming before convergence can trigger
	extern CVar<bool> QualityCaptureExact;               // capture at a fixed offset from steady state, not on convergence
	extern CVar<int> QualityCaptureMaxFrames;            // hard safety cap on total frames (capture anyway + warn if hit)
	extern CVar<float> QualityCaptureEpsilon;            // converged when the mean per-channel present delta (/255) drops below this
	extern CVar<std::string> QualityCaptureAtPathFrames; // motion capture: route frames to write (empty = converged single shot)
	extern CVar<std::string> QualityCapturePath;         // output basename; writes <path>_ldr.npy

	// Toggle VSync every N frames (0 = off). A test hook: recreating the swapchain repeatedly under
	// validation surfaces present/acquire-semaphore reuse bugs that steady-state running never triggers.
	extern CVar<int> VSyncStress;

	// Profiler capture (headless-driveable). When > 0, capture this many frames of the chrome-tracing
	// timeline starting a few frames in (past one-time warmup), write it to profile.capture.path, then
	// keep running. Lets the profiler be exercised without the editor button (e.g. the smoke harness can
	// produce a trace for offline/automated analysis). 0 (default) = capture only on demand from the editor.
	extern CVar<int> ProfileCaptureFrames;

	// Output path for the profile.capture_frames trace (chrome://tracing / Perfetto JSON).
	extern CVar<std::string> ProfileCapturePath;

	// Frames to skip before the headless capture starts, so startup asset streaming doesn't contaminate
	// the steady-state per-system averages (streaming is done when AssetLoadSystem's per-frame cost -> 0).
	extern CVar<int> ProfileCaptureDelay;

	// Data-parallel ECS toggle. When true (default), systems that opt into System::ParallelForEach split
	// their per-entity loop across JobSystem workers; when false they run the identical loop serially on
	// the main thread. Same build, one flag: the before/after switch for measuring the parallel win and a
	// kill-switch if a parallel path ever misbehaves.
	extern CVar<bool> EcsParallel;
	extern CVar<bool> EcsSchedule;

	// GPU analogue of ecs.parallel. Off runs AsyncCompute passes inline on the graphics queue in the same
	// order, producing identical images, so one build gives the before/after for measuring the overlap and
	// a kill-switch for a cross-queue hazard. No effect without a dedicated compute family.
	extern CVar<bool> AsyncCompute;

	// Frames of render-graph dependency dumps remaining, decremented as each is emitted. Reports the
	// producer/consumer edges the graph derives and how far each pass could legally move, which is the
	// prerequisite for trusting any reordering. Non-zero only on demand: one frame is a full picture.
	extern CVar<int> GraphDumpDeps;

	// Reorder render-graph passes into a dependency-derived schedule rather than running them in
	// declaration order. Off reproduces the declaration order exactly, so the two are an A/B on one build.
	//
	// Default off: grouping the RT compute chains also pushes the raster upsamples together, which costs the
	// incidental overlap the interleaved order gave the depth prepass (measured: CameraDepthPrepass 0.004 ms
	// to 0.106 ms on an RX 9060 XT, total within run-to-run noise). The grouping only pays once that compute
	// block moves to the async queue, so it stays opt-in until it does.
	extern CVar<bool> GraphReorder;

	// Let the RT chain's output be consumed one frame late, so the forward pass samples the previous frame's
	// upscaled result instead of waiting on this frame's trace and denoise. That is what gives an async batch
	// something to overlap: without it the forward pass depends on the chain and the queues serialize anyway.
	// Costs a frame of latency on the affected signal, which the temporal denoisers already reproject.
	extern CVar<bool> RtCrossFrame;

	// Resample the GI hemisphere samples instead of averaging them (ReSTIR GI, Ouyang et al. HPG 2021). The
	// gather keeps ONE sample chosen by RIS and carries its unbiased contribution weight, which is what lets a
	// later increment reuse the sample a pixel kept last frame or a neighbour kept this one. On its own it is
	// the same estimator cost with higher per-frame variance, so it only pays once reuse is wired up.
	extern CVar<bool> GiReSTIR;
	extern CVar<bool> GiReSTIRTemporal;
	extern CVar<bool> GiReSTIRSpatial;
	extern CVar<float> GiReSTIRSpatialRadius;
	extern CVar<int> GiReSTIRSpatialCount;
	extern CVar<bool> GiReSTIRSpatialVisibility;

	// Frames of VMA allocation dumps remaining, decremented as each is emitted. Prices the render graph's
	// transient-aliasing case: aliasing can only recover memory that transient targets actually hold, and
	// descriptors alone do not show that because VMA sub-allocates from larger blocks.
	extern CVar<int> MemoryDump;
	// Number of bare Transform+Rotator entities the stress bake ("scene.bake stress") spawns, on top of
	// the renderable fields. These carry no mesh/material, so they load only RotatorSystem's per-entity
	// loop: the heavy, pure workload for the parallel-ECS before/after benchmark (#85). 0 (default) = none.
	extern CVar<int> StressRotators;

	// Number of unique-material cubes the stress bake spawns. Each gets a distinct BaseColor override ->
	// a unique MaterialInstance -> it can't batch, so it becomes its own vkCmdDrawIndexed. The worst case
	// for the serial draw-recording path; used to measure whether draw submission ever becomes the frame
	// bottleneck (the parallel-command-recording go/no-go). 0 (default) = none.
	extern CVar<int> StressUniqueDraws;

	// One-shot headless benchmark: build throwaway worlds with a sweep of bare-rotator counts, time
	// RotatorSystem serial (ecs.parallel off) vs parallel (on), log a speedup table, then exit. Isolates
	// the ECS loop from the renderer/vsync/GPU (the #85 thesis measurement). Off (default) = normal boot.
	extern CVar<bool> EcsBenchmark;

	// Headless frame-stats logging. When true, log a once-per-second breakdown of the frame: total CPU
	// frame time, the GPU present-wait (fence stall in BeginFrame), real GPU execution time, and the
	// derived CPU-submit time (frame - wait). Lets the CPU-vs-GPU-bound split be measured without the
	// editor's Performance panel (which is the interactive equivalent). Off by default.
	extern CVar<bool> FrameStats;

	// Frame-time watchdog (milliseconds). When > 0, any single frame whose CPU time exceeds this logs an
	// [error] naming the duration. The smoke harness treats [error] as a failure, so a per-frame stall
	// (a hitch/freeze that N-frames-then-exit smoke otherwise passes right over) becomes a hard, headless-
	// reproducible failure. 0 (default) disables it. First frame is exempt (one-time init/pipeline warmup).
	extern CVar<int> MaxFrameMs;

	// Skip loading the on-disk config files (SnowstormConfig.cfg + SnowstormStartup.cfg) at startup, so the
	// app runs pure code-defaults + env/CLI only. Resolved specially, before config load (CVarRegistry::
	// Initialize). perf-bench sets it for a config-isolated, machine-independent baseline; otherwise a
	// persisted user setting (e.g. render.shadow.resolution) leaks in and skews the current-vs-baseline diff.
	extern CVar<bool> ConfigIgnore;

	// Log every Vulkan validation error and keep running instead of asserting on the first one.
	extern CVar<bool> ValidationNonFatal;

	// Enable deeper Vulkan validation (synchronization + best-practices) at instance creation.
	extern CVar<bool> ValidationExtra;

	// Enable GPU-assisted validation (GPU-AV) at instance creation. Instruments shaders/AS builds on the
	// device to catch out-of-bounds descriptor/buffer-device-address access that CPU-side validation can't
	// see (e.g. a ray-query hit reading a stale geometry-table record, a bad BLAS reference). MUCH heavier
	// than validation.extra (per-draw shader instrumentation + a reserved descriptor slot), so it's a
	// separate opt-in tier: turn it on only when hunting an on-device fault (a DEVICE_LOST with no CPU-side
	// validation message above it). Independent of validation.extra.
	extern CVar<bool> ValidationGpu;

	// Names the resources behind the two recurring best-practices notes (#81). Diagnostic only.
	extern CVar<bool> DiagAlloc;

	// Shader optimization escape hatch (Unreal r.Shaders.Optimize model). Off (default, ship behavior) =
	// dxc-optimized SPIR-V in EVERY C++ config; on = unoptimized (-Od) + debug info (-Zi/-fspv-debug) so a
	// dev can source-step a shader in RenderDoc/PIX. Read at compile time (VulkanShader), keys the .spv cache
	// so opt/debug variants never collide. STARTUP-ONLY (CVarFlags::ReadOnly), like UE's r.Shaders.Optimize:
	// resolved once at launch from SnowstormStartup.cfg / CLI, NOT live-toggled, since flipping it re-keys
	// the cache and recompiling every shader is a multi-second synchronous stall (the old live checkbox
	// froze the editor). Not Persist: it's a dev flag, not a saved user setting. RT permutations still drop
	// -fspv-debug even here (dxc 1.9 crash on -fspv-debug + inline ray query).
	extern CVar<bool> ShadersDebug;
	extern CVar<int> ShadersOpt;
	extern CVar<bool> ShadersCookedStrict;
	extern CVar<bool> Fp16;
	// Compute workgroup side (square tile) per pass family; see Render/WorkgroupSize.hpp. Startup-only.
	extern CVar<int> WgAo;
	extern CVar<int> WgGi;
	extern CVar<int> WgReflection;
	extern CVar<int> WgShadow;
	extern CVar<bool> AsPreferFastBuild;
	extern CVar<bool> AsCompaction;
	extern CVar<bool> AsRebuildEveryFrame;

	// One-shot bake tool: populate a fresh scene, serialize it to a .world under Assets/Scenes/, then
	// exit. Afterwards the scene is opened from the Content Browser like any other .world. Empty
	// (default) = no bake. The value selects what to bake:
	//   "stress"                       -> the procedural stress-test scene (-> Stress.world)
	//   <path to a model: .gltf/.glb/.obj/.fbx> -> import that model (-> <ModelStem>.world)
	// "stress" is the one keyword because the procedural scene has no source file; everything with a
	// file is just a path, so any model can be baked, not only the hardcoded Sponza.
	extern CVar<std::string> BakeScene;

	// One-shot mesh-tangent diagnostic (#74). Value = path to a model (.gltf/.glb/.obj/.fbx). At startup,
	// imports it with the engine's exact assimp flags, analyzes each submesh for mirrored-UV charts and
	// tangent-handedness structure across UV seams, writes a report to the log, then exits. Empty = off.
	extern CVar<std::string> DumpMeshTangents;

	// Startup VSync state. On (default) = FIFO (locked to refresh, no tearing); off = uncapped present
	// (MAILBOX/IMMEDIATE). Runtime-toggleable from the editor's Settings panel.
	extern CVar<bool> VSync;

	// Borderless fullscreen: create the window undecorated at the primary monitor's current video mode
	// instead of a decorated 1280x720. Startup-only (the window is created once).
	extern CVar<bool> Fullscreen;

	// Headless GPU mode (SS_HEADLESS=1 / --headless): the window is created hidden, no VkSurface or
	// swapchain exists, and presentation is skipped. The frame graph renders into offscreen images that
	// stand in for the swapchain, so smoke and perf runs work on a locked or absent desktop.
	extern CVar<bool> Headless;

	// Editor CRT overlay: faint horizontal scanlines and a corner vignette drawn over the main viewport
	// with an ImGui foreground draw list (no shader). Off by default.
	extern CVar<bool> EditorCrt;
	extern CVar<float> EditorCrtIntensity;

	// Open an audio output device at startup. Off = the engine runs silently and every AudioService call
	// is a no-op; nothing else changes.
	extern CVar<bool> AudioEnabled;
	// Master volume applied to the whole mix. Read every frame, so an edit is audible immediately.
	extern CVar<float> AudioMasterVolume;

	// The .ssproj loaded at startup (default Projects/Sandbox/Sandbox.ssproj): the engine boots this real
	// project instead of synthesizing an implicit one at the CWD. Falls back to a CWD-rooted implicit
	// project if the file is missing, so the engine still runs. Editor + Runtime both honor it.
	extern CVar<std::string> StartupProject;

	// Force the editor start screen even when a recent project exists.
	extern CVar<bool> EditorPicker;

	// Override the scene loaded at startup (path to a .world). Empty (default) uses the active project's
	// StartScene. Lets the smoke harness boot any scene headlessly (e.g. load Sponza to exercise
	// the PBR sampling path that Startup.world doesn't, without a manual Content Browser open).
	extern CVar<std::string> StartupScene;

	// GPU override for multi-GPU boxes: pick the physical device by case-insensitive name substring
	// (e.g. "9070", "NVIDIA") or by candidate index ("0","1"); empty = auto (prefer a discrete GPU). Resolved
	// once at device creation (VulkanContext), which logs every candidate so the indices are discoverable.
	extern CVar<std::string> GpuSelect;
	extern CVar<bool> ShaderStats;
	extern CVar<std::string> ShaderStatsPath;
	extern CVar<bool> VulkanCaps;
	extern CVar<std::string> VulkanCapsPath;
	extern CVar<int> SubgroupSize;
	extern CVar<std::string> SubgroupOverrides;

	// Use opacity micromaps for RT cutout geometry when the device supports them (VK_EXT_opacity_micromap):
	// the hardware resolves coverage per-microtriangle so the any-hit alpha test runs only on UNKNOWN edges.
	// Off = the inline any-hit test alone (FORCE_NO_OPAQUE). Read at TLAS build; an A/B knob + a safety switch.
	extern CVar<bool> OmmEnabled;

	// Linear exposure multiplier applied before tonemapping in DefaultLit. 1.0 = neutral; raise to
	// brighten, lower to darken. Runtime-tweakable from the editor's Settings panel.
	extern CVar<float> Exposure;

	// Histogram eye adaptation (Unreal's Auto Exposure Histogram, AutoExposureMath.hpp): meters the HDR scene colour
	// before tonemap and maps the mean log luminance between the low and high percentiles to middle grey, clamped to
	// [min_ev, max_ev] stops of exposure, approached at the brighten/darken rates (per second, in stops). Exposure
	// then multiplies the result as compensation.
	extern CVar<bool> ExposureAuto;
	extern CVar<float> ExposureAutoLowPercent;
	extern CVar<float> ExposureAutoHighPercent;
	extern CVar<float> ExposureAutoMinEv;
	extern CVar<float> ExposureAutoMaxEv;
	extern CVar<float> ExposureAutoSpeedBrighten;
	extern CVar<float> ExposureAutoSpeedDarken;

	// render.exposure.auto, except that a quality capture, a perf benchmark or a dataset export runs at fixed
	// exposure unless the run set render.exposure.auto itself: each image adapting to itself would put an exposure
	// difference into every metric against the baselines and the path-traced reference, and into the training targets.
	[[nodiscard]] bool AutoExposureActive();

	// Anti-aliasing mode: 0 = None, 1 = FXAA (spatial post-process AA), 2 = TAA (classical temporal resolve),
	// 3 = DLAA (the #98 neural temporal network run at NATIVE res as the temporal resolve, replacing TAA).
	// A thesis baseline set for the AA comparison. Runtime-tweakable; read per-frame by RenderSystem.
	extern CVar<int> AAMode;

	// True when DLAA is the active AA mode (render.aa == 3): run the neural temporal resolve at native res
	// instead of classical TAA. Single source of the "3" constant (RenderSystem, CameraJitterSystem, editor).
	[[nodiscard]] bool DlaaActive();

	// Forward-pass MSAA sample count: 1 = off, 2/4/8 = multisample the forward color+depth (geometric edge
	// AA), resolved to single-sample before post. Does NOT touch the RT effects (they read a single-sample
	// G-buffer) or shader/specular aliasing. APPLIES ON RESTART: the render path reads the cached
	// MsaaSampleCount(), not this live, because the sample count is baked into targets + pipelines at startup.
	// Persisted so the editor dropdown survives a relaunch. Orthogonal to render.aa (MSAA + TAA compose).
	extern CVar<int> Msaa;

	// render.msaa resolved ONCE (first call, after device init) and clamped to the device's max color+depth
	// sample count and to {1,2,4,8}. Read this everywhere the forward MSAA sample count is consumed (target
	// allocation + forward/sky/depth-prepass pipelines) so targets and pipelines always agree. Cached: a live
	// edit to render.msaa takes effect on the next launch, not mid-run (would desync targets from pipelines).
	[[nodiscard]] uint32_t MsaaSampleCount();

	// Upscale method when render.scale < 1 (#47): 0 = bilinear (the baseline), 1 = neural (compute CNN). The
	// neural path runs the loaded .ssnn; default identity weights reproduce bilinear. Read per-frame.
	extern CVar<int> Upscaler;

	// Path to a trained .ssnn for the neural upscaler (#99). Empty = built-in identity refiner. Read per-frame
	// and pushed to the pass (SetWeightsPath); the pass reloads lazily on change.
	extern CVar<std::string> NeuralWeightsPath;

	// Fuse the neural upscaler's last conv layer with the residual add into one dispatch (#101). Read per-frame.
	extern CVar<bool> NeuralFuseTail;

	// One-shot: write the built-in identity refiner .ssnn to this path then exit (#99). The reference the
	// Python writer's byte-parity test checks against. Empty = off.
	extern CVar<std::string> NeuralDumpIdentity;

	// Viewport debug overlay (#44): 0 = Normal, 1 = Motion Vectors. When 1, a dedicated velocity pass emits
	// per-pixel screen-space motion into the velocity target and the tonemap step visualizes it as color
	// instead of the tonemapped scene. Gates the (otherwise skipped) velocity pass; read per-frame.
	extern CVar<int> DebugView;

	// TAA history-blend weights (#44), live-tunable. TaaBlend = base weight used while the pixel is moving;
	// TaaMaxBlend = weight when it's ~static (velocity-ramped in the resolve shader). Higher static weight
	// accumulates more frames to average out specular shimmer that jitter causes on shiny surfaces.
	extern CVar<float> TaaBlend;
	extern CVar<float> TaaMaxBlend;
	// TAA depth-disocclusion rejection (#127): relative view-space depth threshold above which reprojected
	// history is treated as a different surface and rejected (removes ghost trails on disoccluded edges).
	// 0 = off (pre-#127 behaviour), for a clean A/B.
	extern CVar<float> TaaDepthReject;
	extern CVar<bool> TaaDepthRejectSlope;

	// RT denoiser disocclusion threshold, decoupled from the TAA knob so revealed surfaces reset (not ramp from
	// stale dark history) under motion even when render.taa.depth_reject is 0. Used by the shared Denoiser temporal.
	extern CVar<float> RtDepthReject;

	// Post-tonemap contrast-adaptive sharpen (AMD CAS) strength, 0..1 (#44). Display-space (runs after
	// tonemap, like FXAA), so it's hue-safe: a sharpen in linear HDR before ACES turns overshoot into a hue
	// shift. 0 = off (default; sharpen is a taste/compensation knob, not silently-on). Guidance: ~0.3 native
	// + TAA, ~0.5 when upscaling; >0.7 over-sharpens and re-introduces aliasing. Read per-frame by SharpenPass.
	extern CVar<float> Sharpen;

	// Internal render scale (#43): the scene renders into a target sized at this fraction of the viewport,
	// then an upscale pass brings it back to full res. 1.0 = native (upscale skipped); 0.5 = quarter the
	// pixels. The seam the neural super-resolution upscaler plugs into. Clamp with ClampedRenderScale().
	extern CVar<float> RenderScale;

	// render.scale clamped to the supported range [0.25, 1.0]. Use this everywhere the value is consumed
	// so a hand-edited config / CLI can't request a degenerate (<=0) or >native scale.
	[[nodiscard]] float ClampedRenderScale();

	// Force the render resolution instead of following the window (Runtime) or the viewport panel
	// (Editor). 0 on either axis means follow, which is the default.
	//
	// This exists because a benchmark result is only comparable against another one taken at the same
	// resolution, and neither host pins it: the Editor renders at whatever size the local ImGui dock
	// layout gives its viewport panel, so a committed perf baseline silently stops matching when someone
	// rearranges their editor. The render target is offscreen, so forcing a size does not require a
	// window that big; the panel just displays the result scaled.
	extern CVar<int> ResolutionWidth;
	extern CVar<int> ResolutionHeight;

	// Apply the override in place. Leaves w/h untouched unless BOTH axes are set, since half an override
	// would silently change the aspect ratio.
	void ApplyForcedResolution(uint32_t& w, uint32_t& h);

	// Split-screen upscaler-vs-ground-truth comparison (#43). When on, the scene is rendered twice (low-res
	// upscaled + full-res native) and shown split at compare.split; FXAA is forced off both sides so the
	// only variable is the upscaler. Read per-frame; both persist.
	extern CVar<bool> Compare;
	extern CVar<float> CompareSplit;

	// compare.split clamped to [0, 1] (viewport fraction of the divider).
	[[nodiscard]] float ClampedCompareSplit();

	// Scripted benchmark camera orbit (#45): drive the camera along a deterministic path so metric runs are
	// repeatable. Read per-frame by CameraPathSystem. Persist.
	extern CVar<bool> CameraPath;

	// Step the path by a fixed 60 Hz dt (vs wall-clock) whenever it's on, so a dataset capture and a metric
	// A/B produce identical per-frame poses AND motion-vector magnitudes: a temporal upscaler needs both to
	// train and infer on the same motion (#98). Dataset export always forces fixed step. Default on. Persist.
	extern CVar<bool> CameraPathFixedStep;

	// PSNR/SSIM metrics of upscaled vs ground-truth (#45), computed on the GPU. Metrics needs render.compare
	// (both images must exist); MetricsLog windows + logs them for headless benchmark runs (not persisted:
	// a run-time diagnostic like debug.frame_stats).
	extern CVar<bool> Metrics;
	extern CVar<bool> MetricsLog;

	// Dataset export (#46): dump per-frame (low-res color, motion vectors, full-res ground truth) tuples to
	// disk as .npy + manifest.json (training data for the neural upscaler). Requires render.compare; forces
	// the velocity pass on and the camera path onto a fixed timestep (regenerable dataset). DatasetExportPath
	// is the output dir; DatasetExportFrames > 0 stops the app after that many tuples are written.
	extern CVar<bool> DatasetExport;
	extern CVar<std::string> DatasetExportPath;
	extern CVar<int> DatasetExportFrames;
	// Frames to skip before the first captured tuple (streaming + resolution settle). See the .cpp description.
	extern CVar<int> DatasetExportWarmup;

	// Apply camera jitter during dataset.export (#102). Off (default) = unjittered LR for the spatial
	// upscaler; on = jittered LR for the temporal upscaler (#98).
	extern CVar<bool> DatasetJitter;

	// Ground-truth supersampling factor (DLAA #98): 1 = off, 2 = render the compare/dataset GT at 2x then
	// box-downsample = an ANTI-ALIASED native reference. A single native GT frame is aliased and thus not a
	// valid AA training target; SSAA is. Capture-only (the GT is a 2nd render). Clamp with ClampedGtSsaa().
	extern CVar<int> GtSsaa;
	// render.gt.ssaa clamped to {1,2}. Use everywhere the factor is consumed.
	[[nodiscard]] uint32_t ClampedGtSsaa();

	// Temporal sub-pixel camera jitter (#44): Halton(2,3) offset applied to the color projection each
	// frame (the substrate a temporal upscaler/TAA accumulates). Motion vectors + frustum culling keep the
	// unjittered matrices. Read per-frame by CameraJitterSystem; forced off in compare mode. Persist.
	extern CVar<bool> Jitter;

	// --- Shadows (quality settings; runtime-tweakable from the editor's Settings panel) ---
	// Shadow technique (scalability layer, like Unity Quality Settings / UE sg.ShadowQuality): 0 = Off,
	// 1 = Shadow Map (raster depth maps + PCF), 2 = Ray Traced (hardware ray query, all light types).
	// Mode 2 skips the raster shadow passes; on a non-RT GPU it degrades to Off. Prefer the ShadowsRaster
	// Active()/ShadowsRTActive() helpers below over reading this directly. Replaces the old render.shadows +
	// render.shadows.rt bools (#118). The per-light CastShadows flag is the authored on/off above this.
	extern CVar<int> ShadowsMode;

	// True when the RASTER shadow path is active (ShadowsMode == Shadow Map). Gates the raster shadow passes
	// (sun/spot/point depth maps) AND the LightingSystem atlas-tile assignment, so mode Off and mode Ray
	// Traced both skip them.
	[[nodiscard]] bool ShadowsRasterActive();

	// True when RAY-TRACED shadows should run (ShadowsMode == Ray Traced AND the device supports RT). Drives
	// FrameCB.RTShadowEnabled / the shader's ray-query branch. False on a non-RT GPU (the RT shader path is
	// compiled out there), so mode Ray Traced gracefully degrades to no shadows rather than crashing.
	[[nodiscard]] bool ShadowsRTActive();

	// Shadow-map resolution (square). Changing it rebuilds the shadow target. Higher = sharper, costlier.
	extern CVar<int> ShadowResolution;

	// How many directional lights get a raster shadow map (the primary uses the dedicated sun map, the rest a
	// tile of one shared atlas). 1 = primary only (default). Clamped to [1, MAX_DIRECTIONAL_LIGHTS]. Ray-traced
	// shadows are unaffected: every casting directional traces.
	extern CVar<int> ShadowDirectionals;
	extern CVar<bool> LightClusterAssign;
	extern CVar<bool> LightClusterShade;
	extern CVar<int> LightClusterMaxPerCluster;
	extern CVar<float> Lights2DScale;
	extern CVar<int> Lights2DMax;
	extern CVar<bool> Lights2DGI;
	extern CVar<int> Lights2DGIRays;
	extern CVar<float> Lights2DGIIntensity;

	// Per-frame sun cascade fit (#58 PR 2). Computes matrices only; no pass or shader reads them yet.
	extern CVar<bool> ShadowCascadeFit;
	extern CVar<bool> TransparentPass;
	extern CVar<bool> ShadowCascadeRender;
	extern CVar<bool> ShadowCascadeShade;
	extern CVar<int> ShadowCascadeCount;
	extern CVar<float> ShadowCascadeLambda;
	extern CVar<float> ShadowCascadeBlend;
	extern CVar<float> ShadowCascadeDistance;
	extern CVar<float> ShadowCascadeFade;

	// Soft shadows: 3x3 PCF for the raster shadow map; cone-sampled penumbra for RT shadows. Off = hard.
	extern CVar<bool> ShadowSoft;

	// How dark shadows get: 1 = full occlusion, 0 = none. Lerps the sun's visibility toward 1.
	extern CVar<float> ShadowStrength;

	// RT sun-shadow half-res internal resolution (fraction of viewport res). The sun-visibility trace runs at
	// this scale, then a bilateral upsample restores full res. Clamp with ClampedShadowScale(). Mirrors
	// render.ao.scale / render.gi.scale; independent of both (its own half-res grid).
	extern CVar<float> ShadowScale;
	[[nodiscard]] float ClampedShadowScale();

	// RT sun-shadow ray-origin normal offset (world units): acne vs peter-panning tuning. Read per-frame by
	// RTShadowEffect into the pass CB (edits take effect immediately).
	extern CVar<float> ShadowNormalBias;

	// Stochastic RT shadow rays per pixel: more = less per-frame variance (the 1-ray estimate is a noisy binary
	// sample), so the temporal + denoiser converge cleaner. Clamp with ClampedShadowRayCount(). Mirrors AO rays.
	extern CVar<int> ShadowRayCount;
	[[nodiscard]] int ClampedShadowRayCount();

	// Stochastic RT shadow temporal accumulation + spatial denoise (REQUIRED for a usable 1-ray/pixel result).
	// Mirror the AO temporal/denoise family. Accessors gate on ShadowsRTActive().
	extern CVar<bool> ShadowTemporal;
	extern CVar<float> ShadowTemporalBlend;
	extern CVar<float> ShadowTemporalMaxBlend;
	extern CVar<bool> ShadowDenoise;
	extern CVar<int> ShadowDenoiseIterations;
	extern CVar<float> ShadowDenoiseVariance;
	// RT shadow technique within mode 2: OFF (default) = per-light inline RT shadows (#118, sharp, higher
	// quality at low light count); ON = the half-res stochastic aggregate-ratio pass (MegaLights-lite, scales
	// to many lights but noisier at ~10). Prefer ShadowStochasticActive().
	extern CVar<bool> ShadowStochastic;
	[[nodiscard]] bool ShadowStochasticActive();
	// NRD SIGMA-style penumbra-aware à-trous kernel sizing (shadows only): scale the tap stride by the
	// receiver's occluder distance so contact shadows stay sharp and soft penumbrae blur wide. 0 = off.
	extern CVar<float> ShadowDenoisePenumbra;

	// Log(1+luma) perceptual light-importance weighting for the stochastic shadow reservoir (else linear luma):
	// stops a strong occluded light from dominating selection and darkening a pixel a weaker visible light lights.
	extern CVar<bool> ShadowImportanceLog;

	// Combined diffuse+specular reservoir target (capped specular boost) vs diffuse-only importance: samples the
	// specular-dominant light too, cutting specular-visibility noise on glossy/rough surfaces. Unbiased either way.
	extern CVar<bool> ShadowImportanceSpecular;

	// Demodulated per-light specular shadowing (separate denoised specular signal + full-res F0 re-apply) vs the
	// cheaper diffuse-weighted grey-visibility specular. On = MegaLights/NRD endpoint; off = the grey fallback.
	extern CVar<bool> ShadowSpecularDemodulated;

	// Temporal neighborhood clamp for the stochastic shadow signal: off by default (the clamp clips the HDR RIS
	// estimate's rare bright samples, darkening multi-light overlaps). GI/AO/reflections keep it on regardless.
	extern CVar<bool> ShadowDenoiseClamp;
	[[nodiscard]] bool ShadowTemporalActive();
	[[nodiscard]] bool ShadowDenoiseActive();
	[[nodiscard]] int ClampedShadowDenoiseIterations();

	// RT soft-shadow light sizes (#118): the sun's angular diameter (degrees; real sun ~0.53) and a local
	// light's physical source radius (world units). Larger => wider penumbra. Only used by the RT soft path.
	extern CVar<float> ShadowSunAngleDeg;
	extern CVar<float> ShadowSourceRadius;

	// Image-based lighting: bake irradiance/prefiltered cubes from the sky on compute and use them for
	// ambient (#52). On by default; turn off to fall back to the analytic hemisphere ambient.
	extern CVar<bool> IBL;

	// Multiplier on the IBL ambient contribution. Separate from SkyIntensity because the irradiance cube
	// is already cosine-convolved (different scale than the analytic hemisphere lerp); tune to taste.
	extern CVar<float> IBLIntensity;

	// Bake the IBL cubes without the sun disk and glow (#164). The path tracer leaves both out of its sky,
	// since it lights with the sun directly.
	extern CVar<bool> IBLExcludeSun;

	extern CVar<float> IBLSunQuantumDeg;
	extern CVar<int> IBLCacheMaxMB;

	// #163: fade the env-cube SPECULAR ambient by roughness when RT GI is active (0 = off, 1 = full), on top
	// of the occlusion by the traced GI that is always applied.
	extern CVar<float> GISpecAmbientFade;

	// #623: with RT GI, leave the AO factor off the env-cube specular, which the traced GI already occludes.
	extern CVar<bool> GISpecSkipAO;

	// #39: scale on the un-occluded IBL ambient injected at each RT-GI secondary hit (0..1). Full ambient
	// per bounce double-counts the sky and over-fills shadows vs the path-traced reference; lower = closer.
	extern CVar<float> GIBounceAmbient;

	// Local (point/spot) lights at RT GI secondary hits, one importance-picked light + one shadow ray per hit
	// (MegaLights estimator). Without it the bounce sees only the sun, while the PT reference sees every light.
	// GI only: the reflection pass compiles the block out (RTHIT_LOCAL_LIGHTS in GI.comp.hlsl alone), since the
	// same estimator there measured no quality gain on Sponza at twice the GI side's cost.
	extern CVar<bool> RTHitLights;

	// Ambient-occlusion technique (#151), a mode CVar (mirrors render.shadows.mode) for a clean thesis A/B:
	// 0 = Off, 1 = SSAO (screen-space, any GPU), 2 = RT (hardware ray query, RT GPU only). Both techniques
	// write the SAME half-res AOTarget the forward pass samples, so the forward shader is agnostic to which
	// produced it. Prefer the AoActive()/AoSSAOActive()/AoRTActive() helpers over reading the int directly.
	// Replaces the old render.ao.rt bool (#118). AORadius = occlusion distance (world units); AOIntensity =
	// strength; AOScale = internal resolution; all three shared by both techniques.
	extern CVar<int> AoMode;
	extern CVar<float> AORadius;
	extern CVar<float> AOIntensity;
	// RTAO rays per pixel per frame (was the compile-time AO_RAY_COUNT). More rays = less per-frame noise
	// (less reliance on temporal accumulation, so less noise under motion) at a ~linear trace cost. Clamp with
	// ClampedAORayCount(). Temporal + the denoiser (#130) still average across frames on top.
	extern CVar<int> AORayCount;
	[[nodiscard]] int ClampedAORayCount();
	// RT AO internal resolution fraction (#126): the RTAO occlusion trace runs at this fraction of viewport
	// res, then a depth-aware bilateral upsample restores full res. 0.5 = quarter the pixels. Clamp with
	// ClampedAOScale(). Independent of render.gi.scale, since AO and GI are separate passes.
	extern CVar<float> AOScale;
	// render.ao.scale clamped to [0.25, 1.0]. Use everywhere the value is consumed.
	[[nodiscard]] float ClampedAOScale();

	// True when SSAO should run (render.ao.mode == 1). Screen-space, no RT device needed. Drives the SSAO
	// compute+blur passes; NOT the RT temporal/denoise/TLAS gates (SSAO has its own bilateral blur, #151).
	[[nodiscard]] bool AoSSAOActive();

	// True when RTAO should run (render.ao.mode == 2 AND the device supports RT). Drives the RT AO compute
	// pass + its SVGF temporal/denoise + the TLAS build gate. False on a non-RT GPU (mode 2 degrades to Off).
	// (Post-#126 AO no longer traces in the forward shader.)
	[[nodiscard]] bool AoRTActive();

	// True when EITHER AO technique is live (SSAO or RT). The gate the shared tail (bilateral upsample +
	// forward AO consumption + the G-buffer prepass) uses, so both techniques reach the same forward slot (#151).
	[[nodiscard]] bool AoActive();

	// RTAO temporal accumulation (#130): reproject the previous accumulated AO factor by the motion vectors
	// and blend with this frame's few-ray trace (depth-disocclusion reject); it reuses the shared SVGF temporal
	// pass. AO is the last RT signal to get a denoiser (#132 extracted the shared machinery for exactly this).
	// Kills the at-rest AO shimmer that previously only TAA hid. Off => the raw few-ray trace. Forces the
	// velocity pass on. Blend/MaxBlend mirror GI (occlusion is view-independent, like GI, unlike reflections).
	extern CVar<bool> AOTemporal;
	extern CVar<float> AOTemporalBlend;
	extern CVar<float> AOTemporalMaxBlend;
	[[nodiscard]] bool AOTemporalActive();

	// RTAO spatial denoiser (#130): the shared edge-avoiding à-trous over the AO factor, guided by the main
	// G-buffer (normal + depth), run after the AO temporal accumulation. Hit-distance guidance (#130 Inc B,
	// render.ao.denoise.hitdist) additionally keeps near contact-shadow gradients from over-blurring like
	// distant AO. Iterations = à-trous pass count (stride doubles); clamp with ClampedAODenoiseIterations().
	extern CVar<bool> AODenoise;
	extern CVar<int> AODenoiseIterations;
	[[nodiscard]] int ClampedAODenoiseIterations();
	[[nodiscard]] bool AODenoiseActive();
	// SVGF variance-guided luminance-phi for the AO denoiser (#130). 0 = off.
	extern CVar<float> AODenoiseVariance;
	// Hit-distance edge-stop phi for the AO à-trous (#130 Inc B, NRD REBLUR-style): weights taps by |Δ hit
	// distance| so a near occlusion gradient isn't blurred into distant AO. 0 = off. AO-only (GI/reflections
	// pass 0 => the term is a no-op, keeping the shared à-trous bit-identical for them).
	extern CVar<float> AODenoiseHitDist;

	// Reflection technique (#151), a mode CVar (mirrors render.ao.mode / render.shadows.mode) for a clean
	// thesis A/B: 0 = Off, 1 = SSR (screen-space depth-buffer march, any GPU), 2 = RT (hardware ray query, RT
	// GPU only). Both write the SAME forward reflection slot (ReflectionTarget), so DefaultLit is agnostic to
	// which produced it. Prefer the ReflectionsActive()/ReflectionsSSRActive()/ReflectionsRTActive() helpers
	// over reading the int. Replaces the old render.reflections.rt bool (#118). ReflectionIntensity scales the
	// contribution; ReflectionMaxRoughness is the roughness cutoff (smoother = traced, rougher = the cube);
	// both shared by SSR and RT.
	extern CVar<int> ReflectionsMode;
	extern CVar<float> ReflectionIntensity;
	extern CVar<float> ReflectionMaxRoughness;
	extern CVar<float> ReflectionConeScale;
	extern CVar<float> ReflectionRange;
	// RT reflection rays per pixel per frame (was a single hard-coded ray + glossy jitter). On GLOSSY surfaces
	// more rays average the roughness cone per-frame (less shimmer under motion, less temporal reliance); a
	// perfect mirror (roughness 0) is one deterministic ray regardless. ~linear cost. Clamp with
	// ClampedReflectionRayCount().
	extern CVar<int> ReflectionRayCount;
	[[nodiscard]] int ClampedReflectionRayCount();

	// RT reflection temporal accumulation (#129): reproject the previous reflection by the motion vectors and
	// blend with this frame's trace (depth-disocclusion reject), reusing the GI temporal pass to kill the
	// static reflection shimmer. Reflections are VIEW-DEPENDENT, so the default blend is lower than GI's (a
	// moving camera changes a mirror's content even on a static surface; too much history ghosts). Off =>
	// the raw few-ray trace (shimmery). ReflectionTemporalActive() forces the velocity pass on.
	extern CVar<bool> ReflectionTemporal;
	extern CVar<float> ReflectionTemporalBlend;
	extern CVar<float> ReflectionTemporalMaxBlend;
	[[nodiscard]] bool ReflectionTemporalActive();

	// RT reflection spatial denoiser (#129 Inc 3a): an edge-avoiding à-trous wavelet over the reflection
	// buffer (reuses the GI denoiser pass), guided by the main G-buffer (receiver geometric normal + depth),
	// run after the reflection temporal accumulation: fills the edge/disocclusion noise temporal can't reach
	// (reflections had no spatial filter before). Iterations = à-trous pass count (stride doubles 1,2,4,…);
	// clamp with ClampedReflectionDenoiseIterations(). Off => temporal-only (noisy at edges).
	extern CVar<bool> ReflectionDenoise;
	extern CVar<int> ReflectionDenoiseIterations;
	[[nodiscard]] int ClampedReflectionDenoiseIterations();
	[[nodiscard]] bool ReflectionDenoiseActive();
	// SVGF variance-guided luminance-phi for the reflection denoiser (#129 Inc 3b). 0 = off.
	extern CVar<float> ReflectionDenoiseHitDist;
	extern CVar<float> ReflectionDenoiseVariance;

	// Diffuse global-illumination technique (#151), a mode CVar (mirrors render.ao.mode) for a clean thesis
	// A/B: 0 = Off, 1 = SSGI (screen-space prev-frame color bounce, any GPU), 2 = RT (hemisphere ray-query
	// gather, RT GPU only). Both techniques write the SAME half-res GITarget the shared denoise tail consumes,
	// so the forward shader is agnostic to which produced it. Prefer the GiActive()/GiSSGIActive()/GIRTActive()
	// helpers over reading the int directly. GIIntensity scales the contribution; GIRange is the gather ray
	// max distance (world units). Both are shared by the two techniques.
	extern CVar<int> GiMode;
	extern CVar<float> GIIntensity;
	extern CVar<float> GIRange;
	// RT GI hemisphere-gather rays per pixel per frame (was the compile-time GI_RAY_COUNT). More rays = less
	// per-frame noise (less reliance on temporal accumulation -> less noise under motion) at ~linear cost.
	// Clamp with ClampedGIRayCount(). Temporal (#125) + the à-trous still average on top.
	extern CVar<int> GIRayCount;
	[[nodiscard]] int ClampedGIRayCount();
	// RT GI internal resolution fraction (#124): the GI gather runs at this fraction of viewport res, then a
	// depth-aware bilateral upsample restores full res. 0.5 = quarter the pixels. Clamp with ClampedGIScale().
	extern CVar<float> GIScale;
	// render.gi.scale clamped to [0.25, 1.0]. Use everywhere the value is consumed.
	[[nodiscard]] float ClampedGIScale();

	// RELATIVE view-depth edge-stop sigma for the depth-aware GI/AO passes (upsample + à-trous). The bilateral
	// weight is exp(-(|Δlinear_view_depth| / center_depth) * sigma): higher = tighter (cuts at smaller depth
	// steps = sharper silhouettes but more tap rejection); lower = looser (more neighbours pass = smoother but
	// risks bleeding across edges). Replaces the old raw-NDC * fixed-2000 formulation, which over-rejected
	// near/grazing surfaces (every tap dropped -> nearest-neighbour blocking + à-trous no-op). Shared by GI +
	// AO so their upsample and denoise agree on what a depth edge is; exposed for the visual A/B.
	extern CVar<float> DepthEdgeSigma;

	// Spatial denoiser for the half-res RT GI (#125): an edge-aware à-trous wavelet blur run on the half-res
	// GITarget (between the GI trace and the bilateral upsample), so each ray "looks like" several, for cleaner
	// GI at the same GI_RAY_COUNT. Depth+normal edge-stopping (reuses the G-buffer guide), no variance term
	// (the temporal half of SVGF stays with TAA). Off => bit-identical to the pre-#125 look. Iterations is the
	// à-trous pass count (stride doubles each pass: 1,2,4,…); clamp with ClampedGIDenoiseIterations().
	// GI temporal accumulation (#125): the temporal half of SVGF. Reprojects the previous accumulated GI by
	// the motion vectors and blends it with this frame's few-ray trace BEFORE the à-trous spatial filter, so
	// each pixel integrates many frames' samples: the actual fix for the static/slow-motion shimmer a
	// spatial-only filter leaves (few rays => a fresh noise realization every frame). Depth-disocclusion
	// rejection (reused from the TAA resolve, #127) keeps it from ghosting across silhouettes. Blend =
	// history weight while moving; MaxBlend = deeper weight when ~static (kills the at-rest shimmer). Off =>
	// the à-trous filters the raw trace directly (the spatial-only #125 Inc 2 behaviour).
	extern CVar<bool> GITemporal;
	extern CVar<float> GITemporalBlend;
	extern CVar<float> GITemporalMaxBlend;
	// True when GI temporal accumulation should run: the toggle is on. Forces the velocity pass on (the
	// reproject needs motion vectors). Does NOT fold the GI-active gate; callers already require GI running.
	[[nodiscard]] bool GITemporalActive();

	extern CVar<bool> GIDenoise;
	extern CVar<int> GIDenoiseIterations;
	// render.gi.denoise.iterations clamped to [0, 5]. Use everywhere the value is consumed.
	[[nodiscard]] int ClampedGIDenoiseIterations();
	// SVGF variance-guided à-trous luminance-phi (#129 Inc 3b): scales the luminance edge-stop by the local
	// noise level so the filter widens in noisy/disoccluded regions and stays tight where converged. 0 = off
	// (the fixed depth+normal kernel). Shared by GI + reflection denoisers (each has its own CVar below).
	extern CVar<float> GIDenoiseVariance;
	// True when the GI denoiser should run: the toggle is on AND the clamped iteration count is > 0. The one
	// condition the denoise effect + its consumers (the upsample's source selection, debug view 7) share, so
	// they agree on whether the denoised buffer (GIDenoiseScratch[0]) or the raw GITarget is the live GI.
	// Does NOT fold the GI-active/table gate, because the callers already require GI to be running.
	[[nodiscard]] bool GIDenoiseActive();

	// True when SSR should run (render.reflections.mode == 1). Screen-space, no RT device needed. Drives the
	// SSR compute pass + the previous-frame color snapshot; NOT the TLAS / geometry-table / RTReflEnabled gates
	// (SSR marches the depth buffer, #151).
	[[nodiscard]] bool ReflectionsSSRActive();

	// True when RT reflections should run (render.reflections.mode == 2 AND the device supports RT). Drives
	// FrameCB.RTReflEnabled + the shader branch + the TLAS build gate + the geometry-table build. False on a
	// non-RT GPU (mode 2 degrades to Off; reflection shader compiled out).
	[[nodiscard]] bool ReflectionsRTActive();

	// True when EITHER reflection technique is live (SSR or RT). The gate the shared tail (reflection temporal
	// + denoise + forward consumption + the G-buffer prepass) uses, so both converge on the same forward slot (#151).
	[[nodiscard]] bool ReflectionsActive();

	// True when SSGI should run (render.gi.mode == 1). Screen-space, no RT device needed. Drives the SSGI
	// compute pass + the previous-frame color snapshot; NOT the TLAS / geometry-table / RTGIEnabled gates
	// (SSGI marches the depth buffer and bounces the previous frame's color, #151).
	[[nodiscard]] bool GiSSGIActive();

	// True when RT GI should run (render.gi.mode == 2 AND the device supports RT). Drives FrameCB.RTGIEnabled +
	// the shader branch + the TLAS build gate + the geometry-table build. False on a non-RT GPU.
	[[nodiscard]] bool GIRTActive();

	// DDGI probe volume (Majercik et al. 2019, RTXGI): a scene-wide grid of probes, each holding irradiance and
	// hit-distance moments in octahedral atlas tiles, traced and blended every frame. `spacing` is the probe
	// distance in metres (grown until the grid fits `max_probes`), `rays` per probe per frame, `hysteresis` the
	// weight kept from the previous frame.
	extern CVar<bool> DDGI;
	extern CVar<float> DDGISpacing;
	extern CVar<int> DDGIMaxProbes;
	extern CVar<int> DDGIRays;
	extern CVar<float> DDGIHysteresis;

	// render.ddgi on an RT-capable device.
	[[nodiscard]] bool DDGIActive();

	// RT GI shades each hit's indirect light from the DDGI volume instead of render.gi.bounce_ambient times the
	// un-occluded sky cube. Needs render.ddgi.
	extern CVar<bool> GIUseDDGI;

	// True when EITHER GI technique is live (SSGI or RT). The gate the shared tail (GI temporal + à-trous +
	// bilateral upsample + forward consumption + the G-buffer prepass) uses, so both converge on the same
	// forward slot (#151).
	[[nodiscard]] bool GiActive();

	// Reference path tracer (#153): a brute-force ground-truth render mode (GGX+Lambert BSDF, sun NEE, sky
	// environment, multi-bounce, Russian roulette) that progressively accumulates while the camera is static.
	// NOT real-time: the correctness anchor the thesis measures the real-time techniques against. When on, it
	// replaces the raster/RT scene path entirely. Requires an RT GPU (RayQuery); prefer PathTraceActive().
	extern CVar<bool> PathTrace;
	// Paths per pixel PER FRAME (progressive: total = this x frames-since-reset). Higher = faster convergence,
	// lower interactivity. Clamp with ClampedPathTraceSpp().
	extern CVar<int> PathTraceSpp;
	// Max path length (bounces) before termination. Russian roulette kicks in after bounce 3 regardless.
	extern CVar<int> PathTraceBounces;
	[[nodiscard]] int ClampedPathTraceSpp();
	[[nodiscard]] int ClampedPathTraceBounces();
	// Per-sample radiance firefly clamp (world radiance units): caps each path sample so a rare very-bright
	// path (specular NEE / caustic-ish indirect spike) can't leave a slow-to-average dot. Trades a little bias
	// in genuine bright highlights for far cleaner convergence. 0 = unbounded (unbiased but noisy). ~8-32 typical.
	extern CVar<float> PathTraceClamp;
	// Path regularization: max per-bounce BSDF sample weight (throughput multiplier). A near-mirror indirect
	// bounce at a grazing/low-pdf direction makes BSDF/pdf blow up, concentrating path weight into a fixed hot
	// pixel that never converges; clamping the weight bounds that WITHOUT blurring reflections (unlike roughness
	// regularization). Small bias on rare high-weight paths. 0 = off (unbiased ground truth); ~4-16 for a clean
	// interactive preview. Set 0 for final reference captures.
	extern CVar<float> PathTraceWeightClamp;
	// Environment (sky) next-event estimation with MIS. On: each hit also samples the analytic sky directly (a
	// shadow ray) and MIS-combines it with the BSDF-continuation sky hit, cutting sky-lit variance (esp. glossy).
	// Off: sky arrives only via continuation rays (the pre-NEE integrator, bit-identical). Unbiased either way;
	// the converged image is the same, only convergence speed differs. Mostly a dev/A-B knob.
	extern CVar<bool> PathTraceEnvNee;
	extern CVar<bool> PathTraceEmissiveNee; // #154: emissive-surface NEE + MIS in the path tracer
	extern CVar<int> PathTraceSampler;
	extern CVar<bool> PathTraceValidReflection;
	// True when the reference path tracer should run (render.pathtrace on AND an RT-capable device). Gates the
	// PT pass AND the skip of the normal scene path (forward/G-buffer/upscale/temporal) so PT owns the frame.
	[[nodiscard]] bool PathTraceActive();

	// True when an effect still ray-traces INLINE inside DefaultLit (shadows, reflections). Drives that
	// shader's permutation swap (#118 perf): when false, DefaultLit compiles the cheap non-RT variant so a
	// scene with RT off doesn't pay the RT permutation's occupancy tax. Folds device support via the two
	// helpers, so it's always false on a non-RT GPU. GI and AO are excluded because they moved to compute
	// passes; this is therefore NOT the TLAS gate, which ORs those plus path tracing (see TlasBuildSystem).
	[[nodiscard]] bool AnyRTEffectActive();

	// True when DefaultLit must compile its INLINE ray-query shadow path (SampleSunShadow and friends).
	// Stochastic shadows produce a denoised full-res visibility texture that the forward pass samples
	// instead, so the inline traversal is dead code there: still register-allocated, never executed.
	// Dropping it takes DefaultLit.frag from 11/16 to 16/16 waves on gfx1100 (132 -> 89 VGPRs, ISA 31524 ->
	// 10232), which matters because that shader is the single largest pass in the frame.
	[[nodiscard]] bool LitInlineRTShadowsActive();
}
