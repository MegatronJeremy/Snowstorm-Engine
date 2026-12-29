# Sorted transparency

*Adapted from [Vuk Đorđević's master's thesis (ETF Belgrade, 2026)](https://github.com/MegatronJeremy/RG2/tree/master/master-rad/teza), updated to the engine as it is now.*

**On by default.** `render.transparent` defaults to true (#82). Off, `Blend` materials render as opaque. RT shadows, reflections, GI and the path tracer see glass as opaque either way ([Limits](#limits)). It renders on a GPU ([images below](#testbed-alphablendworld)). Its frame cost is not measured.

## Alpha modes

`MaterialAsset::Alpha` is `Opaque`, `Mask` or `Blend`, persisted as `"AlphaMode"` in `.ssmat`. The legacy boolean `"AlphaMask"` is read and never written. The GPU material layouts carry only the mask flag, set when the mode is `Mask`. `Blend` is therefore opaque in the RT acceleration structure and the path tracer, and is told apart only on the CPU: by pipeline, and in raster shadow maps by how the caster is drawn.

| Mode | Depth write | Sorted | Seen by raster shadow maps, RT, path tracer |
| --- | --- | --- | --- |
| `Opaque` | yes | no (batched) | as a solid |
| `Mask` | yes, alpha-tested | no (batched) | alpha-tested |
| `Blend` | no | yes, with `render.transparent` | RT and path tracer: solid. Shadow maps: cutout with `render.transparent`, else solid |

## The pass

With `render.transparent` on, an instance whose material is `Blend` and has a built blend pipeline (`MaterialInstance::IsSortedTransparent`) goes to `RendererService::DrawMeshTransparent` instead of a batch.

- **Blend variant.** `AssetManagerSingleton` builds one per surface shader (`GetOrCreatePipeline(frag, Blend)`): blend on, depth write off, destination alpha kept. It is cached beside the opaque pipeline and stored on the `Material`.
- **Excluded from depth prepasses.** The camera depth prepass, DepthNormal and velocity passes skip these instances. The prepass skip is required for correctness: glass depth there would make the forward `LessOrEqual` test reject everything behind it.
- **Placement.** `AddForwardPass` ends with the transparent flush: after the opaque `Flush` and the sky (the sky fills only uncovered pixels), in the same render pass, depth test on.
- **Order.** `FlushTransparent` sorts far-first with `SortTransparentDraws`: view-axis depth of the world-space bounds centre, ties broken by submission order (`TransparentSortTests`). Adjacent runs of one (mesh, material) merge into one instanced draw. The cost shows as a `Transparent` GPU scope only when something is drawn.
- **Lighting inputs.** The GI, AO, reflection, sun-shadow and demodulated-specular indices are zeroed first, because those screen-space buffers describe the opaque surface behind the glass. A pane falls back to the analytic terms.

| CVar | Default | Effect |
| --- | --- | --- |
| `render.transparent` | on | Sorted Blend pass. Off draws Blend as opaque |

`--list-cvars` is the authority if this table drifts.

## Testbed: `AlphaBlend.world`

`Projects/Sandbox/assets/scenes/AlphaBlend.world` holds three overlapping half-alpha panes at distinct depths (red near, green mid, blue far) in front of an opaque cube, a low-alpha blend cube, and a `Mask` pane (`Sponza_mat0`) with a blend pane in front and one behind it. Alpha mode is an asset property, so the scene adds one material, `materials/AlphaBlend.ssmat` (`"AlphaMode": "Blend"`), and varies colour and alpha per entity through `BaseColor` overrides.

```
Snowstorm-Runtime --startup.scene=Projects/Sandbox/assets/scenes/AlphaBlend.world
```

| `render.transparent` off | on |
| --- | --- |
| ![Blend materials drawn solid: each pane hides what is behind it](images/transparency_off.png) | ![Panes and cube are translucent and tint what is behind them, near over far](images/transparency_on.png) |

RX 9060 XT, commit 57a5357d, 2026-12-29, headless Debug, 1024x576. Off, every `Blend` material is solid. On, the panes and the cube show what is behind them, the red, green and blue overlap follows near-to-far order, and the `Mask` pane keeps its cutout between its two blend panes. On differs from off by FLIP 0.106, PSNR 23.59 dB and 20.8% of pixels, which measures how much the flag changes and not quality. A soft tinted patch at the base of the yellow backdrop, inside the red and green overlap, is unexplained. The off image hides that spot.

The shadows show the cutout rule. The cube (alpha 0.25) casts a solid shadow with the flag off and none with it on. The panes (alpha 0.5, not below the cutoff) cast solid shadows in both.

## Limits

- **Per-instance sort only.** Faces within one mesh are not ordered, and intersecting meshes cannot be ordered correctly by a single depth per instance.
- **No velocity.** Blend writes none, so TAA and the neural upscaler smear glass over a moving background.
- **No translucent shadows.** With `render.transparent` on, raster shadow maps cast `Blend` as a binary cutout: texels with `albedo.a * BaseColor.a` below `AlphaCutoff` (default 0.5) cast nothing and the rest cast solid, with no partial or tinted shadow. With it off, the shadow is solid.
- **Glass is a solid to RT.** The RT acceleration structure and the path tracer treat it as opaque, so RT shadows are solid and glass is invisible to traced reflections and GI as glass.
- **No quality baselines.** `quality-bench` compares against a path tracer that renders `Blend` as opaque, so keep `Blend` out of scenes with committed quality baselines.
- **Not order-independent.** Weighted blended OIT and per-pixel linked lists are not built. Sorted alpha is the smaller subset of that design.

Related issues: #82, #305.
