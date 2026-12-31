# Render: subsystem notes

Design decisions, measured numbers and known limits for the renderer and the texture cook. Read the section for the area you change, and update it in the same PR.

## Best-practices notes (#81)

`--validation.extra` enables best-practices validation. `vulkan.diag.alloc` names the VMA buffers whose driver requires or prefers a dedicated allocation, and the Sampled targets behind the layout note.

**"Memory block fully consumed" is fixed at its source, not filtered.** Small host-mapped buffers share `SmallBufferPool.hpp`. Attachments and storage images take a dedicated block only from `kMinDedicatedAllocationSize` (1 MiB, the validator's threshold) up (`ImageAllocation.hpp`), since the IBL cubes and BRDF LUT are smaller. The ImGui backend allocates one `VkDeviceMemory` per buffer outside VMA, so `MinAllocationSize` pads those to the same size. A note that still appears comes from a resource outside these three paths or from a driver that prefers a dedicated allocation.

**`UNDEFINED -> SHADER_READ_ONLY_OPTIMAL` is accepted.** `VulkanTextureView::CreateImageView` transitions every owned image that is still `UNDEFINED`, so Sampled render targets, storage images, the IBL cubes and the BRDF LUT all report it. The transition is load-bearing: the view's bindless descriptor declares `SHADER_READ_ONLY_OPTIMAL`, and temporal history is bound for reading before any pass has written it. Skipping it trades the note for a layout error. The discarded contents are undefined either way. Removing the note properly means clearing each target at creation, which needs `TRANSFER_DST` usage on targets that lack it (or a clear pass per attachment), for no visible gain as long as history readers reject an invalid first frame, as the temporal resolve and the reservoir pass do. The message is not suppressed, since a filter on its ID would also hide real discards.

## Descriptor sets

Non-bindless `DescriptorSet`s allocate from `VulkanDescriptorAllocator`: pools shared by layout shape
(descriptor-type counts, not layout identity), 64 sets doubling to 1024 per pool, `FREE_DESCRIPTOR_SET_BIT`,
one retry on a fresh pool after OUT_OF_POOL_MEMORY/FRAGMENTED_POOL. Sets are freed `kRetireFrames` (3) frames
after destruction by `BeginFrame` (same call site as `VulkanBindlessManager::AdvanceFrame`), so destroying a
set no longer stalls the device. Pools live until `Shutdown`. The policy arithmetic is backend-free in
`DescriptorPoolPolicy.hpp` (Catch2-tested). Bindless keeps its own pool.

The bindless set exists once per frame in flight (`VulkanBindlessManager::kFrameSets`), so a TLAS rebuild needs no
device drain to protect the descriptor or the tables it overwrites (#11). A rebuild does not submit either:
`ImmediateSubmit`'s fence also waits for all earlier graphics-queue submissions, so `VulkanTlas::Build` and the table
uploads (`VulkanBuffer::SetDataAtFrameStart`) queue their commands with `QueueFrameHeadWork`, and `BeginFrame` records
them at the head of the next frame's graphics command buffer with one barrier to compute and fragment reads (GPU scope
`SceneRTUpdate`). The queue keeps one entry per owner, so a skipped frame neither loses nor accumulates builds. The
TLAS instance and scratch buffers exist per frame slot, and a table upload's staging buffer lives only until its frame
completes. BLAS and micromap builds stay immediate (once per mesh). Their submits end without a barrier, so the
recorded head work opens with an AS write to AS read one for the TLAS build. `render.as.rebuild_every_frame` rebuilds
on every frame, which makes the cost of a mesh drag measurable headless.

Binding 2 cannot be `UPDATE_AFTER_BIND`, hence `SetAccelerationStructure` only
records the handle and `AdvanceFrame` writes it into the current slot's set after that slot's fence wait. Textures and
cubes are written to every set at once. Data that a rebuild rewrites and shaders read by device address (the RT
geometry table, the emissive triangle list) lives in a `FrameSlotRing`, since validation cannot see a hazard on such a
read. Both rules are `Render/FrameSlotRing.hpp`, tested in `FrameSlotRingTests`.

## Shader and acceleration-structure tuning CVars

All of these are `ReadOnly` (startup-only) and default to today's behaviour. `Scripts/speed-tune.py` searches them through `SS_*` env. None has run on a GPU.

- `render.shaders.opt` (default -1): dxc `-O0..-O3`, and -1 passes no flag (dxc's own -O3). Keyed into the `.spv` cache only when set, so default cache entries stay valid. `Scripts/cook-shaders.py --opt N` mirrors it so an RGA run can see the same SPIR-V. Ignored under `render.shaders.debug`.
- Cooked shader store: `py Scripts/cook-shaders.py --store` writes `Engine/cooked/shaders` (content-named blobs plus `shaders.manifest.json`). A stage resolves from the store, then `Engine/cache/shaders`, then dxc. With the HLSL present an entry answers only if its key matches the current text, headers, defines and opt level (and the store's dxc matches `Tools/dxc`), so an edited shader is recompiled. A store whose manifest does not read, or (with the HLSL present) that another dxc cooked, is ignored with one log line. The dxc line is an `[error]` under `render.shaders.cooked.strict` and replaces the per-stage ones. Without the HLSL the entry is trusted by source, stage and defines, and dxc is not needed. A define a call site adds needs a line in `Scripts/shader-permutations.txt` for every stage it reaches: `render.shaders.cooked.strict` logs an `[error]` for each request the store should answer and misses, and the exit log counts stages per origin. Debug (`-Od`), non-default workgroup sizes and project shaders are not cooked, so `strict` does not report them. The `stage` target copies the store when there is one.
- Staged shaders: `stage` does not use the store to cook. For each staged project it runs `AssetCook --out <stage>/Engine/cache` with the stage as `--engine-root`, so the package starts with every engine shader, and the material shaders, meshes and textures of the project's `StartScene`, in the runtime's own cache. `--from <source tree>/Engine/cache` copies each planned artifact that cache already holds (same content key) instead of cooking it, and copies nothing else, so a warm machine stages by copying. IBL is not staged: its bake is four compute shaders and a readback with no CPU implementation, and its cache key is the environment of the loaded scene, so a package bakes it on first launch and logs `[IBL] baked all maps`. AssetCook is used over `cook-shaders.py --store` because it is built with the engine and covers project shaders, which the store does not. The package still holds the HLSL, which keys the cache, and dxc, for what is not cooked: debug builds, `render.shaders.opt`, non-default `render.wg.*` and material shaders only other scenes reach. `--target stage-verify` (a CTest on CI) fails when a second cook over the stage, without `--from`, needs dxc or cooks a mesh or texture.
- `render.fp16` (default on): off forces the fp32 path (no `SS_FP16`, fp32 neural weights) on fp16-capable devices. Gated in `VulkanRendererAPI::IsFloat16Supported`, so the permutation and the weight packing cannot disagree. `cook-shaders.py --no-fp16` mirrors it.
- `render.as.prefer_fast_build` (default off): BLAS and TLAS build with `PREFER_FAST_BUILD` instead of `PREFER_FAST_TRACE`.
- `render.as.compaction` (default off): BLAS builds add `ALLOW_COMPACTION`, read the compacted size back and copy into a smaller allocation when it is strictly smaller (`ShouldCompactAs`). One extra synchronous submit per BLAS. The TLAS is not compacted. The flag and decision rules are `Render/AccelerationStructureBuild.hpp`, tested in `AccelerationStructureBuildTests`.

- `render.wg.ao`, `render.wg.gi`, `render.wg.reflection`, `render.wg.shadow` (default 8): square compute tile side, 4, 8 or 16 (anything else is 8). The GI family is GI, GITemporal, GISpatialReuse and GIDenoise. The shaders say `[numthreads(SS_WG_X, SS_WG_Y, 1)]` with the default in `Include/Workgroup.hlsli`. `Render/WorkgroupSize.hpp` (`ClampWorkgroupSide`, `WorkgroupCount`, `AppendWorkgroupDefines`) feeds both the define and the C++ dispatch math, so they cannot drift. The default emits no define, so its `.spv` key, its cooked variant and the RGA baselines are unchanged (adding `Workgroup.hlsli` re-keys the include-header hash once). A non-default side is a new permutation that compiles at runtime. It is not in `shader-permutations.txt`. None of the shaders has `groupshared` memory or reads `SV_GroupThreadID`, which is what makes the size free to change. Check that before extending the knob to another shader. The other `numthreads` shaders (SSAO, SSR, SSGI, Neural*, IBL*, PathTrace, Metrics, Pick, OmmBake) are not a knob yet. Unverified on a GPU: nothing here has run, and a larger tile can cost occupancy on the RT passes.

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
| albedo, alpha | BC3, 8 bpp (BC7 at `cook.textures.quality>=1`) | BC1's 1-bit alpha decodes transparent black and bleeds halos. BC3 encodes in seconds where exhaustive BC7 takes minutes per 2K texture |
| tangent normal | **BC5**, 8 bpp | two independent 8-bit planes, z reconstructed in the shader |
| metallic-roughness, AO | BC1, 4 bpp | measured adequate, see below |
| sprite | RGBA8, one level, whatever `cook.textures.compress` and `.quality` say | exact texels. See the 2D render path |

**Mips are filtered in the colour space of the role** (`MipSpaceFor`, `Render/TextureCook.cpp`): albedo in
linear light (sRGB EOTF LUT, exact OETF on write), normals and masks as plain byte averages, alpha always
linear. A role-Unknown texture follows the caller's `srgb` flag. The cache blob header carries role, mip
space, compress flag with quality tier, and an encoder revision. A mismatch re-cooks.

**BC7 is an opt-in quality tier, not the default.** It is 8 bpp, the same as BC3 and double BC1, so
`cook.textures.quality=1` promotes opaque albedo to BC7 (51 MB -> 102 MB on Sponza, half the saving
given back) and colour with alpha from BC3 to BC7. The default tier encodes alpha as BC3 (squish
`kDxt5`): DirectXTex's default BC7 search is exhaustive and took minutes per 2K alpha texture, which
stalled Sponza's load at 91/94. BC7 therefore runs with `TEX_COMPRESS_BC7_QUICK` unless
`quality>=2`. The encoder is DirectXTex (MIT, vcpkg `directxtex`), CPU, called without
`TEX_COMPRESS_PARALLEL` because cook workers are already the parallelism. libsquish keeps BC1/BC3/BC5.
The quality tier is global. A per-texture override waits for `.meta` sidecars. The tier is part of
`TextureCookKey`, so flipping it re-cooks. The FLIP delta of `quality=1` is not measured yet.

**Normals are what the role split is for.** BC1 pushes a unit vector through one shared RGB565 line:
3.47 degrees of mean angular error against BC5's 1.13, over the 22 maps measured. The slot alone
cannot be trusted, so `IsTangentSpaceNormalMap` checks content (mean vector length <= 1.1, <= 5% of texels
with z<0) and falls back to colour encoding with a warning when it fails. Sponza's lion-head and shield
decals (mat23, mat3) are genuine normal maps whose padding is the (0,255,0) fill, which decodes to
(-1,+1,-1). The check skips that corner, so they encode as BC5. Before that skip they measured length 1.2-1.3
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
scale, `all-rt` sits 0.103 from the path tracer, so this is not free. It was 0.045 before the role split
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
in `VulkanContext`. Without that the cooked textures are invalid usage that desktop drivers happen to
accept and validation does not flag.

## Directional shadows

`render.shadow.directionals` (default 1) is how many directionals get a raster shadow map. The primary (first
enabled) keeps the dedicated sun map. Up to 3 more get scene-fit tiles of one `DirAtlas` (2x2, each
`render.shadow.resolution`), selected by `SelectShadowDirectionals` in registry order and over-budget lights
render unshadowed with a one-shot warning. `GPUDirectionalLight::ShadowSlot` carries the choice to the shader
(-1 none, 0 sun map, s >= 1 `DirShadows[s - 1]`). Ray-traced shadows ignore the budget: every casting
directional traces. Secondary directionals still light the scene but are invisible to GI, reflections, the
path tracer, the sky disc and IBL, which read `Lights[0]` only. Each secondary costs one full scene depth pass.

`Render/ShadowAtlasMath.hpp` holds the pure tile math `ShadowRenderer` renders through for the directional, spot and point atlases (row-major `ShadowAtlasTileRect`: a directional with `ShadowSlot` s uses tile s-1, point face f of slot s uses tile s*6+f). `ShadowAtlasMathTests` pin it GPU-free, beside the slot rules in `PrimaryDirectionalTests`.

`Render/CascadeMath.hpp` holds the pure cascade math for a future sun CSM (#58): practical split scheme, slice corners, sphere fit and texel-snapped ortho matrix. `CascadeMathTests` cover it. `LightingSystem` runs `CascadeMath::ComputeFit` per frame for the primary directional behind `render.shadow.cascades.fit` (default off. `.count`, `.lambda`), using the primary perspective camera's unjittered view-projection. The splits end at `.distance` (default 100 world units, capped at the camera far plane), and each map's depth range reaches one scene diameter toward the sun. The system hands the result to `RendererService::GetSunCascadeFit`. `render.shadow.cascades.render` (default off, needs `.fit`) adds a `CascadeShadows` pass that draws every caster into a 2x2 `CascadeAtlas` (`render.shadow.resolution` per tile, tile i = cascade i, `CascadeMath::AtlasTile`/`AtlasUvRect`), one depth pass per cascade, and publishes the atlas bindless index through `RendererService::GetCascadeAtlasIndex`. Each cascade draws only the casters `CascadeMath::CastsIntoCascade` keeps: those whose world AABB touches its light-space volume (the single sun map and the other shadow passes do not cull). `render.shadow.cascades.shade` (default off, needs `.render`) appends a cascade block to FrameCB (`CascadeViewProj[4]`, `CascadeAtlasRect[4]`, `CascadeSplits`, `CascadeBiasScale`, `CascadeDepthBiasScale`, `CascadeViewDepthRow`, `CascadeCount`, `CascadeAtlasIndex`. `MakeShading` packs it, offsets static_asserted) and `SampleSunShadow` then picks the first cascade whose split exceeds the fit camera's view depth (`SelectCascade` is the tested mirror), scales the normal offset by `CascadeBiasScale` (radius ratio) and the depth bias by `CascadeDepthBiasScale` (cascade width over depth range, so the world bias stays proportional to the texel), and shades from the atlas through `SampleShadowFactor`. `render.shadow.cascades.blend` (default 0) cross-fades the last part of each cascade's depth range into the next one with a second lookup, and `ComputeFit` starts the next slice at the band so its map covers it. `render.shadow.cascades.fade` (default 0) fades the shadows to unshadowed over the last part of the shadowed range. `ComputeSampleWeights` is the tested mirror of both weights. At 0 selection is hard and the last split is a hard edge. Fragments past the last split (`.distance`) are unshadowed. With `.shade` off the single sun map is used and the block is zero. Only the primary directional's `ShadowSlot == 0` path changes. RT shadows ignore it. `render.debugview` 11 tints the lit frame by the cascade `SelectSunCascade` picks (red, green, blue, yellow), mixed across the blend band and returning to untinted with the fade, so seams can be located. It tints only while the atlas shades the sun. Seam placement, bias and cost are unmeasured on a GPU.

## Material shader parameters

A custom surface shader names the floats it packs into `PerInstanceCustomData` with `// @param` lines:
`// @param Zoom float slot=2 default=3 min=0.5 max=4` (types `float float2 float3 float4 int color3 color4`.
`slot` is the first vec4 component, default first free). HLSL packing cannot be named by SPIR-V reflection,
so the declaration is the contract. `ParseShaderParams`/`PackShaderParams` (`Render/ShaderParams.hpp`) are
the pure core. The material inspector draws one row per parameter (right-click resets), edits land in the
sparse `ShaderParams` map of the `.ssmat`, and `AssetManagerSingleton` packs them into the instance at
build time. A controller system that writes `SetPerInstanceCustomData` per frame still overrides them.

## Alpha mode

`MaterialAsset::Alpha` is `Opaque`, `Mask` or `Blend`, persisted as `"AlphaMode"` in `.ssmat` (the legacy boolean
`"AlphaMask"` is read, never written). The GPU layouts carry only the mask flag, set when the mode is `Mask`, so
`Blend` is opaque in the material's shader layouts (RT acceleration structure, path tracer) and is told apart
only on the CPU, by pipeline.

`render.transparent` (default on, #82) draws `Blend` materials in a sorted pass. Off, `Blend` renders as opaque. Either way
RT shadows, reflections, GI and the path tracer see glass as opaque.
On, `MaterialInstance::IsSortedTransparent` (CVar on, Blend, blend pipeline built) routes an instance through
`RendererService::DrawMeshTransparent` instead of a batch, and the camera depth prepass, DepthNormal and velocity passes skip it.
The prepass skip is required for correctness: glass depth there would reject everything behind it in the forward
`LessOrEqual` test. `AssetManagerSingleton` builds the per-shader blend variant (`GetOrCreatePipeline(frag, Blend)`: blend on, depth write off,
destination alpha kept. Cached beside the opaque one) and stores it on the `Material` (`GetBlendPipeline`).

`AddForwardPass` ends with the transparent flush: after the opaque `Flush` and the sky (the sky only fills uncovered
pixels), in the same render pass. Before it the GI, AO, reflection, sun-shadow and demodulated-specular indices are
zeroed, since those screen-space buffers describe the opaque surface behind the glass. The pane falls back to the
analytic terms. `FlushTransparent` sorts far-first with `SortTransparentDraws` (view-axis depth of the world-space bounds centre, ties by
submission order, `TransparentSortTests`) and merges adjacent runs of one (mesh, material) into a single instanced draw,
under a `Transparent` GPU scope that appears only when something is drawn. Sorting is per instance: it cannot order faces within one
mesh or between intersecting meshes. Blend writes no velocity, so TAA and the neural upscaler smear glass over a moving background.

In raster shadow maps a sorted `Blend` material casts a cutout (`RouteShadowCaster`, `AlphaModeRulesTests`): texels with
`albedo.a * BaseColor.a` below `AlphaCutoff` (default 0.5) cast nothing, the rest cast solid. When `BaseColor.a` alone is
below the cutoff the draw is skipped. With `render.transparent` off, `Blend` casts solid, matching how it is drawn. RT
shadows, reflections, GI and the path tracer still treat glass as a solid occluder. `quality-bench` compares against the path tracer, which renders `Blend` as
opaque, so keep `Blend` out of scenes with committed quality baselines.

**`AlphaBlend.world` is the testbed for the transparent pass.** Three overlapping half-alpha panes at distinct depths
(red near, green mid, blue far) in front of an opaque cube, a low-alpha blend cube, and a `Mask` pane (`Sponza_mat0`) with a
blend pane in front and one behind it. Every pane tints the ones behind it in depth order.
With `SS_RENDER_TRANSPARENT=0` the panes are solid and occlude. Alpha mode is an asset property, not an override, so the scene adds one
material, `materials/AlphaBlend.ssmat` (`"AlphaMode": "Blend"`), and varies colour and alpha per entity through
`BaseColor` overrides. It has no baselines. It renders correctly ordered on an RX 9060 XT ([images](../../../../docs/showcase/sorted-transparency.md#testbed-alphablendworld)). Its frame cost is not measured.

`Render/EmissiveLightMath.hpp` holds the pure math for emissive-surface next-event estimation in the path tracer (#154): uniform triangle sampling, area-to-solid-angle pdf, the balance weight and a power CDF. `EmissiveLightMathTests` cover it. `render.pathtrace.emissivenee` (default off, #154) wires it into `PathTrace.comp`: `TlasBuildSystem` builds an `EmissiveLightList` (world-space triangles of every instance with a non-black emissive factor, CDF over area times factor luminance, 64-byte `GpuTriangle` records read by device address. `Mesh` keeps a CPU copy of positions and indices on RT devices for it) and stamps each `GeometryRecord.EmissiveFirstTriangle`. Each hit samples one triangle uniformly and balance-weights it against the BSDF-continuation emissive hit (whose light pdf is found from `EmissiveFirstTriangle - 1 + prim`), so camera rays keep full weight and the converged image is unchanged. Emission is two-sided, visibility is a hard occlusion test, textured emitters are picked by their factor only, and over `kMaxTriangles` (2^20) the list is dropped (warning, BSDF-only emission). Toggling it restarts accumulation and rebuilds the TLAS. Adds `PT_SLOT_EMISSIVE_*` Sobol slots, so sampler-1 streams for bounces after the first differ from earlier builds. `EmissiveLightListTests` pin the record layout and CDF packing. The NEE shadow ray is measured from the offset origin it is traced from (`ShadowSegmentTo`), because a direction and length taken from the surface point make a grazing ray hit its own emitter (#629). On an RX 9060 XT NEE on and off agree in the mean on `Emitters.world`. The [showcase numbers](../../../../docs/showcase/path-traced-reference.md#emissive-nee) predate that rule. `PathTrace.comp` worst case moved 107 to 108 VGPRs (gfx1100, same occupancy) and 95 to 100 (gfx1200/1201, 16 to 12 waves/SIMD), ISA +21%. The baselines carry the new figures. `Projects/Sandbox/assets/scenes/Emitters.world` and the on/off capture pair that must converge are in `Scripts/README.md`.

**`render.pathtrace.validreflection` (#155) keeps the specular reflection above the geometric surface.** `ResolvePbrHit` bends `Ns` into the view hemisphere (`dot(Ns, V) > 0`, the black-rim fix), although that does not stop `R = 2 (Ns.V) Ns - V` from dipping below `Ng` at grazing glossy edges. On (default off), `SpecularNormal` returns Cycles' `ensure_valid_reflection(Ng, V, Ns)` (`intern/cycles/kernel/closure/bsdf_util.h`, Schussler 2017): when `dot(Ng, R)` is under `min(0.9 dot(Ng, V), 0.01)`, it solves the quadratic in `N'.z^2` for the smallest rotation of `Ns` towards `Ng` that meets the threshold, picks the valid root closest to `Ns`, and returns `Ng` if none is valid. One deviation from Cycles: squaring admits a root with the wrong sign of `Ix`, so a root is accepted only when the reflection it produces clears the threshold. `EvalBsdf`, `BsdfPdf` and the GGX half-vector sampling use `Nr` for the specular lobe, while the diffuse lobe, env-NEE and the `NoL` rejection test keep `Ns`, because Cycles applies the fix per glossy closure only. The specular term therefore takes its cosine from `Nr` too: weighting a lobe built on `Nr` by `dot(Ns, L)` gains `dot(Ns, L) / dot(Nr, L)` in energy, up to twice the sky's radiance on `GrazingGlossy.world`. `Nr` is recomputed at each call site, since a `Hit` field stays live across the bounce loop and costs `PathTrace.comp` a wave step (108 to 111 VGPRs, 14 to 12 waves/SIMD on gfx1100). The price is ISA size (+14% on gfx1100/1200/1201, in the RGA baselines). Off, `Nr == N` and every term is the same up to float rounding, so the converged reference and the committed quality baselines are unchanged. Where `dot(Nr, L) <= 0` the specular term is 0 while the pdf stays that of the sampler, so the estimator is unbiased for the BSDF as defined. `ValidReflection.hpp` is the CPU mirror, and `ValidReflectionTests` check unit length, coplanarity with `Ns` and `Ng`, and the threshold over 20000 random grazing cases. With a warm shader cache the on and off means agree to 1.0000. `GrazingGlossy.world` is the scene that shows the difference (capture and frame-cost commands in `Scripts/README.md`). The size of the artifact with that cosine and the frame cost are not measured on a GPU.

## 2D render path

`CameraComponent::RenderPath` is `Scene3D` (default) or `Canvas2D` (#338), the Bevy `Camera2d` / Unity URP 2D Renderer
model: one ECS and one `TransformComponent` for both, separate render paths. A `Canvas2D` viewport runs `RenderCanvas2D`
and none of the Scene3D chain (no prepass, lighting, tonemap or TAA): one `Sprites` pass (after `Lights2D` when a sprite is lit) draws every
`SpriteComponent` into the present target, cleared to the camera's `BackgroundColor` through a second `RenderTarget`
object over the same image. It uses the unjittered `ViewProjection`. The frame-global IBL bake and shadow maps are skipped when no rendering viewport uses `Scene3D` (`NeedsSceneGlobalPasses`, `FrameGlobalPassGateTests`, #344). One Scene3D viewport next to a Canvas2D one keeps them. Frame-time effect on a 2D-only scene is unmeasured, and the gate has not run on a GPU.

Sprites outside the camera's x/y clip planes are dropped before the sort (`SpriteIntersectsView`, conservative: all four corners outside one plane, a corner behind the eye keeps the sprite, and depth is not tested). The gather stays a serial loop, not `ParallelGather`: it reads components through the registry and the per-sprite test is a few mat4 ops, unmeasured on a GPU or stress scene.

Draw order is `Layer`, then `Order`, then entity id, never z (`SortSpriteDraws`, `SpriteBatchTests`). `Size` is in world
units times the transform's scale. A flip mirrors about `Pivot`. Sprites are unlit and straight-alpha blended with the
destination alpha kept, since ImGui blends the viewport image by it. `Filter` picks a per-sprite point or linear sampler.
`OrthographicSize` is the full view height, not the half height.

`Rect` is a texel sub-rectangle (x, y, width, height, origin top-left, the order rows are stored): sprite sheets and tilesets
(Unity Sprite Editor slices, Bevy `TextureAtlas`). A zero width or height draws the whole texture. `SpriteUvRect`
(`SpriteBatch.hpp`, `SpriteBatchTests`) clamps it to the texture and maps it to the offset and scale carried in
`SpriteInstance::UvRect`, which `Sprite.vert` applies to the quad's UV. A rect outside the texture falls back to the whole texture.
`Size` is not derived from `Rect`, and packing and slicing UI are out of scope. A flip mirrors the quad, so it flips the cell.
The `Linear` filter samples across the cell edge with no padding, so bleed from neighbouring cells is possible. `Nearest` is exact.

`SpriteResolveSystem` resolves `Texture` to the runtime `View` and `Emissive` to `EmissiveView` by the same rule. With `Texture` at 0 the system leaves `View` alone, which is
how a game binds a texture it writes. `ResolvedFrom` records which views the system set, so clearing `Texture` drops only
those. The sprite shaders include no `Engine.hlsli` and keep their resources in set 1, so they never touch the shared sets
0 and 2. All viewports' instances for a frame share one buffer per frame in flight, uploaded by the first sprite pass to
execute, with a push-constant base instance per viewport.

**Sprite textures cook as `TextureRole::Sprite`** (#339, Unity's Sprite texture type, Unreal's Paper2D texture
settings): `GetSpriteTextureViewAsync` requests the role rather than deriving it, and `PlanTextureCook` gives it one exact
sRGB level, never block-compressed, so the compress setting never re-cooks a sprite. The role is part of the blob's
content key and the view sits in its own cache, so a texture used by a sprite and a material keeps both cooks and both GPU images.
With one level, a sprite drawn much smaller than its texture aliases. Mips and compression per asset wait for `.meta`.
`cook.assets` walks the registry, which cannot know scene usage, so sprite variants cook on first use.

A texture whose material slots disagree is `TextureRole::Unknown`, so its sRGB and linear views cook different mip chains.
`MipSpace` is part of the cook key, so they get separate blobs, and `WriteFileAtomic` gives each write its own temp file since
both cooks can run at once.

The editor's Scene view takes the scene's Primary camera's render path and background on open (#341). A Canvas2D scene also
opens the **2D Scene view** (Unity's Scene-view 2D toggle, Godot's 2D editor): `CameraControllerRuntimeComponent::View2D` on the
editor camera, flipped by the viewport's "2D" button or the `2` key. `CameraControllerSystem` applies the transition (saving
the 3D pose and restoring it on the way out), then runs `Execute2D`: orthographic, rotation locked at zero, middle or right drag
pans, the wheel zooms about the cursor (`ViewportInteractionComponent::CursorUv`), right-held WASD pans, and F / Shift+F frame
the selected sprite / every sprite (`FrameEditorCamera2D`, `SpriteLocalAABB`). The maths is `Math/Scene2DView.hpp`
(`Scene2DViewTests`). Opening a non-2D scene leaves the mode and discards the saved pose. Sprites are not pickable by click yet
and the translate gizmo's behaviour under the ortho camera has not run on a GPU.
`quality.capture` also captures a Canvas2D viewport: `RenderCanvas2D` runs the same capture effect after the `Sprites` pass, with the same settle rule, writing `<path>_ldr.npy` from the present target. A route-frame capture takes its frame number and pose from the camera it draws (`StampCameraView`), not from `GetFrameViewInfo()`, which holds the previous frame while passes are being added. `_hdr.npy` is skipped (no linear scene colour, and the log says so). Not run on a GPU: that `Sprites.world` captures headlessly and matches a window capture is unconfirmed.

**Pixel-perfect camera (#340).** `CameraComponent::PixelsPerUnit` > 0 on an orthographic `Canvas2D` camera (0, the default, is off) makes one texel (`1/PixelsPerUnit` world units) span a whole number of screen pixels. With a `ReferenceResolution`, `ComputePixelPerfectFrame` sizes a sprite image at the reference (an unset axis takes the whole texels the viewport holds, rounded down to even), takes the largest integer scale at which it fits (never below 1) and centres it. The camera's projection covers that image, not the viewport, so `CameraComponent`'s aspect ratio is ignored. `Sprites` draws into the image and `PixelUpscalePass` copies it into the present target with `Load` (nearest by construction), black outside. A viewport smaller than the reference crops it centred. Without a reference the sprites draw straight into the present target, one texel per pixel. In both cases `CameraRuntimeUpdateSystem` snaps the camera so the view edges lie on the texel grid (`SnapToTexel`). The editor maps gizmos, picking, light gizmos and the cursor through that image (`ImageRectOf`), not the whole viewport. Camera rotation is not handled. This is Unity's Pixel Perfect Camera with "Upscale Render Texture" and crop frame on both axes, and Godot's `viewport` stretch mode with integer scaling, minus their stretch-to-fill options. `PixelPerfectTests` cover the math. `Scripts/pixel-pan-check.py` checks the shimmer-free pan on a GPU (`PixelPan.world`, see `Scripts/README.md`). The passes have not been checked by eye.

**2D lights (#345).** `Light2DComponent` is `Point` or `Global` (ambient), with `Color`, `Intensity`, `Radius` and `Falloff`, the subset of Unity's `Light2D` and Godot's `PointLight2D` that needs no authored shape. A sprite with `Lit` set (default off) is multiplied by the lights where it draws, so a HUD or a flame stays as authored and a lit sprite with no light in reach and no global light is black. `GatherLights2D` sums the global lights into one ambient colour, drops point lights with no intensity, radius or reach into the view (the sprite cull on the light's bounding square), then keeps the first `render.lights2d.max` (64) by entity id and warns once about the rest. Attenuation is `(1 - (d/r)^2)^Falloff` (`Light2DMathTests`). There is no per-light layer filter, because one screen-space light buffer cannot tell layers apart.

`Light2DPass` adds a `Lights2D` pass ahead of `Sprites`, only in a frame with a visible lit sprite: an RGBA16F buffer per viewport, at the sprite target's size times `render.lights2d.scale` (0.25 to 1), cleared to the ambient colour, with one additive quad per point light (Unity URP's light texture). `Sprite.frag` samples it linearly at the fragment's screen position, so lit and unlit sprites stay in one instanced draw. The multiply is in linear space and the present target is 8-bit, so light above 1 clips. The pass shows as `Lights2D` in the GPU pass times. Its cost is not measured, and it has not run on a GPU. `Sprites-Lit.world` is the testbed, booted by smoke as `SpritesLit`: a lit wall and crates under a warm torch, a blue light and a dim global, with an unlit flame and HUD logo.

**Emissive sprites (#345).** `SpriteComponent::Emissive` is a second texture, sampled at the sprite's UVs (so `Rect` and flips apply, and it shares the texture's layout) with the sprite's `Filter`. `Sprite.frag` adds its RGB times its alpha times `EmissiveIntensity` after the light multiply, so those texels glow at their authored colour however dark the lights are, lit or not. `Tint` does not colour the glow, but the sprite's alpha still blends it, so a faded or transparent texel does not glow. By itself it is self-glow: light spills onto neighbours only with `render.lights2d.gi`, and the 8-bit present target clips above 1. It cooks as `TextureRole::Sprite` like `Texture`, and the reference closure lists it. While it loads, it glows magenta (the placeholder). The testbed is `Sprites-Lit.world`: the same lava rock with and without its map (bottom right). Not run on a GPU.

**Content-driven 2D light (#345, `render.lights2d.gi`, default off, experimental).** Emissive sprites light lit sprites around them, and `SpriteComponent::Occluder` sprites block that light (texel alpha times `Tint` alpha at least 0.5). It is Godot's 2D SDF idea with the march done for emitters instead of per-light shadows. `Light2DGIPass` runs after `Lights2D`, in light-buffer pixels: `Radiance2D` draws only the emissive and occluder sprites (rgb emission, a solid) without blending, `Radiance2DFlood0..n` jump-floods the nearest occupied texel into an RGBA32F field (fp16 holds pixel coordinates only to 2048), and `Radiance2DTrace` marches `render.lights2d.gi.rays` (32) rays per pixel and adds their mean times `render.lights2d.gi.intensity` (4) onto the light buffer. `Light2DRadiance.hpp` mirrors the math on the CPU (`Light2DRadianceTests`). Limits: emitters and occluders outside the view do not exist, point lights ignore occluders, a solid receives light up to 8 texels deep, a ray gives up after 64 steps, a diagonal wall one texel wide can leak, and the few rays leave static grain that moves against the scene when the camera does. The CPU mirror on `Lava-Wall.world` at 320x180 has a mean absolute error against a 512-ray reference of 13% of the mean light at 16 rays, 8% at 32, 5% at 64 and 3% at 128. It needs a lit sprite in view. It has not run on a GPU and its cost is not measured. Radiance cascades are the alternative if the grain or the cost is unacceptable. `Lava-Wall.world` is the testbed, booted by smoke as `LavaWall`: lava left of a wall that the light goes over but not through. Its camera renders at a 320x180 reference, so the light buffer and GI do too. `Lava-Wall-Native.world` (smoke `LavaWallNative`) is the same view with no reference resolution and `PixelsPerUnit` 0, so both run at the viewport size times `render.lights2d.scale`: the case for measuring GI cost at 1920x1080. The 8-texel depth into solids is in light-buffer pixels, so it covers less of each sprite there.

**`Sprites.world` is the testbed**, booted by smoke as `Sprites` (its camera is pixel-perfect at 16 PPU, 320x180 reference): a 64x64 checkerboard magnified with `Nearest` and with
`Linear`, a layer -1 logo 2 units nearer the camera that still draws under them, two layer 1 logos over them (one `FlipX`,
tinted at 0.7 alpha), and a rotated layer 1, order 1 checker over the logo it overlaps, and `Checker Rect`, the top-left 32x32 texels of the checker at 2x2 units. The `Rect` path (shader UV offset and scale, instance layout) has not run on a GPU.

**`SpriteAtlas.world` is the testbed for atlas `Rect`**, booted by smoke as `SpriteAtlas`: nine pairwise distinct 128x128-texel regions of `RPGpack_sheet_2X.png` (2560x1664) drawn as a 3x3 grid, row by row: (0,0), (1280,0), (896,768), (256,768), (0,1280), (768,1280), (1024,1280), (2432,1408), (2432,1536), the last touching the right and bottom edges. Beside it are a `Rect` of zero width (whole texture), region (1280,0) `FlipX` and `FlipY`, and a tinted part-transparent copy of region (0,1280). Region (1280,0) is asymmetric on both axes, so each flip differs from the grid copy and from the other. Flips mirror the region, not the texture. Every region is `Nearest`. Not run on a GPU: the scene loading and the regions drawing as intended are unconfirmed. `Scripts/test_smoke_test_exe.py` pins that the target is listed, that its scene file exists and parses, and that the scene has at least nine distinct non-empty regions, a zero-width `Rect`, both flips, only the sheet's texture handle and a region on the sheet's right and bottom edges.

## Auto exposure

`render.exposure.auto` (default on) is Unreal's Auto Exposure Histogram: `AutoExposureHistogram.comp` bins the HDR scene colour the tonemap receives (after TAA and the upscaler) into 64 log2-luminance bins over [-12, 8], and `AutoExposureAdapt.comp` maps the mean log luminance between the `.low` and `.high` percentiles to middle grey 0.18, clamps it to [`.min_ev`, `.max_ev`] stops, and approaches it at `.speed_brighten` / `.speed_darken` (per second, each closing all but 2^-speed of the gap). The result lives in a per-viewport 1x1 RGBA32F texture the tonemap reads by bindless index (`TonemapPush::ExposureIndex`), so there is no CPU readback in the loop. `render.exposure` multiplies it as compensation. A scene cut and every frame while assets stream or shaders compile snap to the target. Canvas2D cameras are not affected, since `RenderSystem` returns after `RenderCanvas2D`, before the effect chain. `Render/AutoExposureMath.hpp` mirrors the shader maths and `AutoExposureMathTests` pin it and the shared constants. The pass costs 0.030 ms (9070 XT, 1920x1080, `rt-off` rung, median of 3 runs).

**The default window is 50 to 98 percent, chosen by measurement.** Applied to HDR captures of Sponza, the 80/98.3 highlight window left raster at 0.25 mean sRGB luma and all-RT and PT 59-63% below 0.1 (fixed exposure: 81% and 79%). A centred 10/90 window clipped 7% of the RT and PT frame. 50/98 gave 0.37 raster, 0.34 all-RT, 0.32 PT and 0.48 on `Reflections.world` (0.77 fixed), clipping at most 0.4%. The engine's own captures matched the offline model to 0.004.

**Quality captures, perf benchmarks and dataset export run at fixed exposure.** `CVars::AutoExposureActive()` is false whenever `quality.capture.frames`, `perf.bench.frames` or `dataset.export` is set, unless the run set `render.exposure.auto` through the startup file, environment or CLI (`CVarRegistry::WasOverridden`). It logs once when it locks. Each image adapting to itself would put an exposure difference into every FLIP against the path tracer and every baseline. With the lock, captures are bit-identical to the engine before auto exposure across raster, all-RT, PT, Reflections, AlphaBlend, clustered shading, a debug view and Sprites. The training targets `dataset.export` writes are tonemapped, so they are locked too. `Scripts/editor-screenshot.py` pins `SS_RENDER_EXPOSURE_AUTO=0`. A showcase capture that should look like the interactive engine passes `--render.exposure.auto`.

## Subgroup size

`render.subgroup.size` (32 or 64, default 0 = driver's choice) and `render.subgroup.overrides` (`GIDenoise=32,Reflection=64`, substring of the shader path, first match wins, beats the global) set `requiredSubgroupSize` on every compute pipeline stage through Vulkan 1.3 `subgroupSizeControl`. Both are read at pipeline creation, so they apply at launch. A size outside the device's `[minSubgroupSize, maxSubgroupSize]`, or on a device without compute `requiredSubgroupSizeStages`, is dropped silently per pipeline (`ResolveRequiredSubgroupSize`, `SubgroupSizePolicyTests`). No shader uses wave intrinsics, so the size changes scheduling and occupancy only. A/B with `perf-bench.py --compare-exe`, passing the CVar through the environment of one arm. No result exists yet, and the build and run were not done on a GPU.

## Neural upscaler tail fusion

`neural.fuse` (default off) replaces the last conv layer and the residual add with one `NeuralConvAdd.comp.hlsl` dispatch when the last layer has 3 output channels (else the unfused chain runs): one dispatch, one barrier and one descriptor set fewer, and the residual map is never written to memory. It is a naive per-pixel loop at both precisions. `Conv2DResidualReference` is the CPU reference for the fused math (`NeuralMathTests` pins it to hand-computed values). It does not exercise the shader. Not run on a GPU: no unfused-vs-fused ms or output comparison exists yet. `NeuralConvAdd.comp` is RGA-baselined at 13 VGPRs, no spills, on every ASIC (#101). `Conv2DPairReference` is the oracle for the next fusion, two consecutive convs with the intermediate recomputed over the second layer's footprint and zero (not first(padding)) outside the image. No shader uses it yet. For the shipped 3/8 -> 16 -> 16 -> 3 model the candidate is the 16 -> 16 hidden layer into the 16 -> 3 tail: 9x recompute of the first layer's MACs per pixel against a 16-channel map no longer written or read, so it only pays if the pass is bandwidth-bound, which needs a GPU measurement.

## Shader hot-reload

`ShaderReloadSystem` (AssetSync phase) never compiles on the main thread. A source edit found by `ShaderLibrary::ReloadAll` and a DefaultLit permutation flip (`RequestRecompile`) both queue `Shader::Recompile()` on a JobSystem worker. The shader keeps its previous SPIR-V until the new result is published as one `CompiledShader` snapshot, and a failed compile publishes nothing, so the old pipeline keeps rendering. `CompileGate` coalesces overlapping requests into at most one live chain whose last run reads the latest inputs. `Shader::IsCompiling()` is true from queueing until `Recompile()` returns.

A permutation swap is tracked by `LitSwapState` (`Systems/ShaderReloadRule.hpp`, `ShaderReloadRuleTests`): `BeginLitSwap` records the version at the first request (a superseding request keeps it), `PollLitSwap` reports `Pending` while compiling, then `Succeeded` (version advanced: the pipeline sweep runs) or `Failed` (no version change: logged at `[error]`, old pipeline kept), once. `Pipeline::Reload` retires the old handle without a drain, so the remaining hitch is the synchronous pipeline build. Not run on a GPU: the worker swap and the failure path are unverified outside the unit tests.

## Device drains

No steady-state frame calls `vkDeviceWaitIdle`. GPU objects retire instead: images, views, buffers, samplers, layouts,
pipelines and acceleration structures through `RetireVulkanObject`, descriptor sets and bindless slots through their own
frame-delayed queues. The swapchain, its image views and the render-finished semaphores are the exception, destroyed in place under
the swapchain drain, so an `oldSwapchain` hand-over has to retire all three. A new drain needs a reason listed here.

| Drain | When | Why it stays |
|---|---|---|
| `VulkanContext::RecreateSwapchain` | resize, VSync toggle, OUT_OF_DATE or SUBOPTIMAL | Frame fences do not cover presentation. An `oldSwapchain` hand-over with retirement needs `VK_EXT_swapchain_maintenance1` present fences or acquire tracking ([Khronos sample](https://docs.vulkan.org/samples/latest/samples/api/swapchain_recreation/README.html)) to know when the old swapchain and its semaphores are free. Dear ImGui's Vulkan window helper also drains before it rebuilds a swapchain. `vkDeviceWaitIdle` does not formally cover presentation either. |
| `EditorLayer::CloseProject` | project switch | Safety net at a load boundary. Object lifetime does not depend on it. |
| `Application::~Application`, `ShutdownImGuiBackend`, `VulkanRendererAPI::Shutdown`, `VulkanBindlessManager::Shutdown` | exit | Layers, services and the device are torn down, partly in place, so the GPU must be idle. |
| `vkQueueWaitIdle` in the vendored `imgui_impl_vulkan.cpp` | editor font atlas upload, first ImGui frame | Third-party code. |
| `vkDeviceWaitIdle` in the same file (`ImGui_ImplVulkanH_CreateWindowSwapChain`, `ImGui_ImplVulkanH_DestroyWindow`) | editor panel window outside the main window (`ViewportsEnable`): detach, each size change, swapchain rebuild, close | Third-party code. |

## Loading status

`Systems/LoadingStatus.hpp` (`MakeLoadingStatus`, `LoadingStatusTests`) turns the shader and asset pending counts and their high-water totals into the bars an overlay draws, shaders first. The editor's `LoadingOverlaySystem` draws it. `SceneReadiness::BecameReady()` is true on the one `Update` that turned the scene ready, and `GameLayer` logs `Scene ready` on it, so a Runtime smoke log shows it once per settle. Ready means nothing is pending, so a failed load or compile also counts as settled. `AssetManagerSingleton::UnsettledReason` is the check for textures still on the placeholder. The Runtime has no ImGui backend, so it draws the same rows as textless bars along the bottom of the window: `LayoutLoadingBars` (`Systems/LoadingBarLayout.hpp`, `LoadingBarLayoutTests`) places them, and `DrawLoadingBars` clears the rectangles into the swapchain after the present blit. Clearing needs no pipeline, so the bars show while every shader is still compiling. They also reappear for a compile or a load that starts mid-game. They need the present pass, so a frame with no viewport holding a render target shows none. Not run on a GPU.

## IBL invalidation

The IBL bake is keyed on the environment block and on the sun (`Lights[0]`, the source `IBLBakePass` bakes).
`Render/IBLInvalidation.hpp` holds the pure rule: `SunNeedsRebake` compares against the last BAKED sun, re-baking
when its direction moves past `render.ibl.sun_quantum_deg` (default 2) or its colour*intensity changes by more
than 5%, or when the sun appears or disappears. A re-bake is still the full monolithic bake, recorded into one frame.
`IBLInvalidationTests` cover the rule (#149). Only the first bake computes the environment-independent BRDF LUT and reads back for the `.ssibl` cache (`PlanIBLBake`). Re-bakes skip both, so a sun sweep writes no further cache file. Per-dispatch UBOs, sets and face views go into a `RetireQueue` freed `GetFramesInFlight()+1` frames later (`IBLBakePass::AdvanceFrame`), where they used to accumulate for the session. They are still allocated per bake. Each re-bake after the first logs its CPU time, trigger and sun angle (`IBLRebakeStats`). Unobserved on a GPU.

`render.ibl.exclude_sun` (default off, #164) bakes both cubes without the sun disk and glow (`IBLCaptureLights`), as `PathTrace.comp` does for sky misses. With it on, everything that samples the cubes loses the glow: forward diffuse and specular ambient, reflection and GI misses, hit ambient and DDGI. The visible sky (`Sky.frag`) is analytic and keeps the sun. The cache is keyed as a sunless environment. From the lobe integral and `Sponza.world`'s values, the disk and glow add about 19% to the unoccluded sky irradiance on an upward surface (computed, not measured). Not run on a GPU.

`render.gi.spec_skip_ao` (default off, #623) applies under RT GI only. `ComputeIBL` occludes the env-cube specular by the ratio of traced GI to sky irradiance and then multiplies it by `ao` (material AO times RTAO or SSAO) as well. With the switch on, the env-cube specular skips that second factor, while the diffuse and the RT reflection keep it. Not run on a GPU. The A/B commands are in [`Scripts/README.md`](../../../../Scripts/README.md#rt-shadow-over-brightness-abs-623).

Neither the first bake nor a re-bake drains the GPU. The first creates the output textures, which no frame in flight can reference. There are two irradiance and prefiltered sets (about 1.1 MB extra) and a re-bake writes the unpublished one, then publishes its bindless indices (`IBLOutputRing`), so frames in flight keep sampling an untouched set. That set and the shared env cube are free `GetFramesInFlight()` frames after the previous bake, and a change seen earlier is left for a later frame. Until the new set is published, including while the bake shaders compile after a cache-hit first bake, shading keeps the old maps. A scene with the sky disabled gets none. The `IBLPublish` graph pass declares reads of the published maps so the compute effects, which sample them bindlessly without declaring it, see them in a sampled layout. A re-bake that hits the disk cache still waits on its upload fence.

`Lighting/LightPacking.hpp` is the pure encoding of light components into the GPU rows (`PackDirectionalLight`, `PackPointLight`, `PackSpotLight`: normalized direction, cone cosines with outer clamped to inner, the per-array caps). `LightPackingTests` pin it GPU-free.

A directional light that also has a `RotatorComponent` and a `TransformComponent` is turned by that transform (`LightingSystem`: authored `Direction` rotated by the entity's rotation), so `RotatorSystem` can sweep a sun. Every consumer (raster and RT shadows, sky disc, IBL bake via `Lights[0]`) sees the rotated direction. Without a Rotator, `Direction` is used as authored.

**`SunSweep.world` plus `camera-paths/sun-sweep.json` is the repro for #149's re-bake.** An open ground plane with six columns and three crates under the Sponza procedural sky, and one shadow-casting sun (`Direction` -x, slightly down) rotating about Z at 6 deg/s: dusk to noon in 15 s, setting after 30 s. At the default 2 degree quantum that is about three re-bakes a second, each a full monolithic bake, so frame-time spikes at that cadence are the symptom. The route is a 15 s lateral pass 4 m in front of the props at 1 m/s. Run with `--startup.scene=Projects/Sandbox/assets/scenes/SunSweep.world --camera.path --camera.path.file=Projects/Sandbox/assets/camera-paths/sun-sweep.json`, and compare `--render.ibl.sun_quantum_deg=10`. No baselines, and it has not been rendered or run on a GPU, and neither has the Rotator-driven sun path.

`Engine/cache/ibl` is capped by `render.ibl.cache.max_mb` (default 256, 0 = unbounded): after each save `IBLCacheIO::EvictToCap` deletes the least recently used `.ssibl` files (mtime, refreshed on every hit) until the total fits, by the pure `PlanIBLCacheEviction` (`IBLCacheTests`, #550). `IBLCacheIO::Load` deletes a file it rejects (bad header, dimension mismatch, truncated, all zero). Not run on a GPU.

## DDGI probe volume

`render.ddgi` (default off, RT devices only) maintains a scene-wide DDGI volume (Majercik et al. 2019, NVIDIA RTXGI) in `Render/Passes/DDGIPass`: a probe grid fitted to `ComputeWorldRenderableAABB` at `render.ddgi.spacing` (2 m, grown to fit `.max_probes`, 4096), refitted while the scene streams and on a scene cut, which also restarts the history. Each frame four graph compute passes run after the IBL bake and shadows: `DDGITrace` (`.rays` per probe, 128, a Fibonacci set under a random per-frame rotation, into a ray buffer), `DDGIBlendIrradiance` and `DDGIBlendDistance` (6x6 and 14x14 octahedral tiles, blended with `.hysteresis` 0.97), and `DDGIBorder`. A trace hit is shaded by `ShadeResolvedHit` with the volume's own previous irradiance as its indirect light, so bounces accumulate over frames. A backface hit stores no light and a negative distance. Irradiance texels are cosine-weighted mean radiance, E/PI, the irradiance cube's units. `DDGIIrradiance` in `Include/DDGI.hlsli` samples the eight surrounding probes with the paper's trilinear, backface and Chebyshev weights and surface bias. `Render/DDGIMath.hpp` mirrors the layout, octahedral and border rules, and `DDGIMathTests` pin them and the tile sizes against the shader.

With `render.gi.ddgi` (default on, so it applies whenever `render.ddgi` is) RT GI lights each hit's indirect term from the volume instead of `render.gi.bounce_ambient` times the un-occluded sky cube, through the `GI.comp[ddgi]` permutation (`SS_GI_DDGI`, selected per frame once the volume is ready, and not combined with `render.gi.restir`). Compiled into the default path it cost about 20 VGPRs and up to four waves, hence the permutation. Debug view 10 shows the irradiance atlas. Probes inside geometry see only backfaces and stay black. There is no probe relocation or classification.

**Why `render.ddgi` stays off.** Shade luminance against an unbiased path trace, Sponza side colonnade with the torches off: 19.1x without the volume, 9.4x with it, 1.12x together with the env-specular occlusion of `DefaultLit` (the torch-lit colonnade 0.83x alone, 0.61x together, and the atrium 1.37x to 1.03x alone, 0.68x together). On the quality gate (RX 9070 XT, FLIP atrium/floor/gallery, against the volume off) `rtgi` goes .152/.143/.176 to .155/.136/.149, but `all-rt` goes .099/.101/.052 to .107/.102/.072 with gallery SSIM .92 to .80, which fails the gate. The 19.1x figure and the `rtgi` and `all-rt` volume-off figures predate that occlusion, which now always applies with GI: with it the colonnade is 11.5x without the volume. These captures were also taken while the capture reset still kept the volume's history, so the DDGI arm also depended on how long streaming took. Used directly at the receivers instead of at the hits, the volume reads 0.84 to 0.89x the path trace, so the deficit appears when it lights hit points. Its cause is not established. The GI pass costs +0.27 ms with the volume's sampling (1.04 to 1.31 ms). On Sponza it fits 16x8x11 = 1408 probes and costs 0.26 ms on the RX 9070 XT and 0.28 ms on the RTX 5070 (`+gi` rung, 1920x1080, median of 3), of which the distance blend is 0.106 and 0.157 ms.

## Device capability dump

`vulkan.caps` (+ `vulkan.caps.path`) logs and writes what the driver advertises for `VK_KHR_cooperative_matrix` (every M/N/K, type and scope shape), shader float16/int8 and subgroup size control (`VulkanDeviceCaps`). It queries the physical device without enabling any extension, so it describes the adapter, not the engine's choices. `py Scripts/vulkan-caps.py --gpu <name>` runs it per adapter and prints the table. `Scripts/test_vulkan_caps.py` covers the formatting. Unrun on a GPU as of its PR, and no engine path uses cooperative matrix.
