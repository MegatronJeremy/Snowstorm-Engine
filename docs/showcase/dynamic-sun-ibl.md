# Dynamic-sun IBL re-bake

*Adapted from [Vuk Đorđević's master's thesis (ETF Belgrade, 2026)](https://github.com/MegatronJeremy/RG2/tree/master/master-rad/teza), updated to the engine as it is now.*

The IBL maps (irradiance, prefiltered specular, BRDF LUT) are convolved from the procedural sky plus the sun, so a moving sun leaves ambient lit from where the sun used to be. `RenderSystem` therefore compares the sun against the one the maps were baked with and re-bakes when it has moved enough (#149). **No image or timing below is a measurement:** the rule is covered by unit tests, the testbed scene has not been rendered on a GPU, and the cost of a re-bake is not measured (each re-bake logs its CPU setup time, and GPU time shows in the per-pass scopes).

## The rule

`SunNeedsRebake` (`Render/IBLInvalidation.hpp`, GPU-free) compares the current sun against the **last baked** sun, never the previous frame's, so a slow drift accumulates until it crosses the threshold instead of being lost in per-frame steps. The key is `Lights[0]` only, the same source `IBLBakePass` bakes: direction (normalised, surface to sun) and radiance (`Color * Intensity`).

| Change since the baked sun | Re-bake |
| --- | --- |
| Sun appears or disappears (no lights, or a zero direction, is "no sun") | yes |
| Direction moved more than `render.ibl.sun_quantum_deg` (default 2) | yes |
| `Color * Intensity` changed by more than 5% of the baked magnitude | yes |
| Anything smaller | no |

`render.ibl.sun_quantum_deg = 0` re-bakes on any direction change. The 5% radiance tolerance is a constant at the call site, not a CVar. A changed environment block (sky colours, intensity) invalidates the maps through the existing environment comparison, independent of the sun.

## What a re-bake costs

A re-bake is the full monolithic bake recorded into one frame, not an incremental update. It does not drain the GPU: there are two sets of irradiance and prefiltered cubes, the re-bake writes the unpublished one and then publishes it (`IBLOutputRing`), and a change seen while that set may still be in flight waits `GetFramesInFlight()` frames after the previous bake. The first bake does not drain either, because the output textures it creates are unknown to any frame in flight. The disk cache (`Engine/cache/ibl/<hash>.ssibl`) is looked up on every re-bake, and a hit is uploaded instead of computed (the upload waits on its fence). Only the first bake writes a cache file, so a sun sweep adds none (`PlanIBLBake`).

Every re-bake after the first logs one `[info]` line from `RenderSystem`: `IBL re-bake #N (sun|environment, sun moved X deg): CPU Y ms (mean, max, sun-triggered count)`. The time covers recording the passes on the CPU, not the dispatches, which run later in the graph. Their GPU cost shows as the `IBLCapture`, `IBLIrradiance` and `IBLPrefilter` scopes. `IBLRebakeStats` and `SunAngleDeg` hold the arithmetic and are unit tested. The line and its values have not been observed on a GPU.

The quantum is the whole budget control. At 2 degrees, a sun turning at 6 degrees per second re-bakes about three times a second (arithmetic, not a measured rate). Raising the quantum trades ambient accuracy for fewer re-bakes. The right value for a given scene is not measured.

## Testbed: SunSweep.world

`Projects/Sandbox/assets/scenes/SunSweep.world` (#310): a small room of crates under the procedural sky with one shadow-casting directional light, 8.0 intensity, warm white, starting at direction (-1, -0.35, 0). A `RotatorComponent` turns the light about +Z at 6 degrees per second (#310 teaches `RotatorSystem` to turn a directional light). `camera-paths/sun-sweep.json` is a five-waypoint route past the crates.

```
Snowstorm-Runtime --startup.scene=Projects/Sandbox/assets/scenes/SunSweep.world \
  --camera.path --camera.path.file=Projects/Sandbox/assets/camera-paths/sun-sweep.json
```

Add `--render.ibl.sun_quantum_deg=30` for a visibly stale ambient (re-bake every 5 s at this speed, arithmetic), or `--render.ibl.sun_quantum_deg=0` for the per-change extreme. Expected, not observed: with a small quantum the shadowed side's ambient follows the sun. With a large one it lags in steps. The scene has no baselines and is not wired into any gate.

| CVar | Default | Effect |
| --- | --- | --- |
| `render.ibl` | on | Bake and use IBL from the sky. Off falls back to analytic hemisphere ambient |
| `render.ibl.sun_quantum_deg` | 2 | Degrees of sun movement from the baked sun before a re-bake |
| `render.ibl.intensity` | 0.75 | Multiplier on the IBL ambient |

`--list-cvars` is the authority if this table drifts.

## Checks

`IBLInvalidationTests` (Catch2, no GPU) cover the key reading `Lights[0]` with the direction negated, no lights and a zero direction both meaning no sun, movement under and over the quantum, drift accumulating against the baked key, the colour and intensity tolerance, the sun appearing and disappearing, quantum 0, and the output ring (slot alternation and the frames a re-bake waits).

Not checked: that the sweep re-bakes at the expected rate in a running engine, the frame time of a re-bake, the effect of the quantum on frame time, image difference between quantum values, and a validation-layer run of a sweep. A measured sweep from a named GPU is pending a GPU run and will be added with its GPU, commit and date.

## Limits

- **Spike per re-bake.** All 42 dispatches land in one frame. Time slicing is not built.
- **One sun.** Only `Lights[0]` is keyed. Moving a secondary directional re-bakes nothing.
- **Sky is not time-of-day driven.** The procedural sky colours are authored values that nothing ties to the sun (read from the scene and environment component, not tested), so a sweeping sun re-lights an unchanged sky.
- **Cache holds the first bake only.** A later sun or sky is never written, so returning to it computes it again.

Related issues: #149, #310, #315.
