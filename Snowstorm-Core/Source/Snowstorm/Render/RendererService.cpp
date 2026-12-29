#include "RendererService.hpp"

#include "Snowstorm/Render/AlphaModeRules.hpp"
#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Render/Buffer.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Render/Texture.hpp"
#include "Snowstorm/Render/TransparentSort.hpp"
#include "Snowstorm/Service/ServiceManager.hpp"

#include <cmath>
#include <cstddef>
#include <cstring>

namespace Snowstorm
{
	namespace
	{
		struct FrameCB
		{
			glm::mat4 ViewProj;
			glm::mat4 InvViewProj;  // for reconstructing world-space rays (sky pass); mirrors Engine.hlsli FrameCB
			glm::mat4 PrevViewProj; // last frame's VP — for motion vectors (#44); mirrors Engine.hlsli FrameCB
			glm::vec3 CameraPosition;
			float Exposure = 1.0f; // linear pre-tonemap multiplier (mirrors Engine.hlsli FrameCB)

			LightDataBlock Lights;

			// Environment (sky/ambient), shared by Sky.hlsl and DefaultLit's ambient term. Each vec3 is
			// register-packed with the trailing float (SkyIntensity, then padding) — same trick as
			// CameraPosition+Exposure. MUST match the FrameCB tail in Engine.hlsli field-for-field.
			glm::vec3 SkyZenithColor;
			float SkyIntensity = 1.0f;
			glm::vec3 SkyHorizonColor;
			float _EnvPad0 = 0.0f;
			glm::vec3 GroundColor;
			float _EnvPad1 = 0.0f;

			// Directional shadow (sun = DirectionalLights[0]). LightViewProj reprojects world -> light clip
			// for the depth compare; ShadowMapIndex is the bindless index of the shadow depth texture
			// (0 = no shadows, fully lit). The trailing row carries bias + texel size + strength. MUST match
			// the FrameCB tail in Engine.hlsli field-for-field.
			glm::mat4 LightViewProj{1.0f};
			uint32_t ShadowMapIndex = 0;
			float ShadowBias = 0.0015f;
			float ShadowTexelSize = 1.0f / 2048.0f;
			float ShadowStrength = 1.0f;
			uint32_t ShadowSoft = 1;            // 1 = 3x3 PCF, 0 = hard single tap
			uint32_t SpotShadowAtlasIndex = 0;  // bindless index of the spot shadow atlas (0 = spots unshadowed)
			uint32_t PointShadowAtlasIndex = 0; // bindless index of the point shadow atlas (0 = points unshadowed)
			// Normal-offset shadow bias (#59, cf. UE r.Shadow.NormalBias): push the sample position along the
			// geometric normal (in WORLD units, grazing-angle scaled) before the light-space projection. Attacks
			// self-shadow acne along the surface plane, where a pure depth bias can't help without peter-panning,
			// so it complements the depth ShadowBias above. Small world distance tuned for the Sponza scale.
			float ShadowNormalOffset = 0.03f;

			// IBL (Phase 6). Bindless indices of the baked maps: irradiance + prefiltered into the cube
			// array (Cubemaps[]), BRDF LUT into the 2D array (Textures[]). 0 = IBL disabled (use the
			// analytic hemisphere ambient). PrefilteredMipCount drives the roughness->lod mapping. MUST
			// match the FrameCB tail in Engine.hlsli field-for-field.
			uint32_t IrradianceCubeIndex = 0;
			uint32_t PrefilteredCubeIndex = 0;
			uint32_t BRDFLutIndex = 0;
			uint32_t PrefilteredMipCount = 0;
			float IBLIntensity = 1.0f; // separate ambient dial for IBL (irradiance is already convolved)
			// #163: when RT GI is active, fade the env-cube SPECULAR ambient by roughness, on top of the
			// GI-ratio occlusion in DefaultLit, so rough surfaces' wide lobe defers further to the traced GI.
			// 0 = no fade, 1 = full linear roughness fade. Reuses a former pad slot (layout unchanged).
			float GISpecAmbientFade = 0.0f;
			uint32_t EnvSpecSkipAO = 0; // #623: 1 = no AO on the env-cube specular under RT GI
			float _IBLPad2 = 0.0f;

			// Texture mip-LOD bias (#44 TAA): negative when the color pass is jittered so sampling fetches a
			// sharper mip for the temporal resolve to accumulate; 0 otherwise. Reuses a former reserved pad
			// slot (layout unchanged). MUST match Engine.hlsli FrameCB field-for-field.
			float MipBias = 0.0f;
			// Ray-traced sun shadow (#118): 1 = DefaultLit traces the sun's shadow via ray query instead of
			// sampling the raster shadow map; 0 = raster path. Only set when the device supports RT (the
			// shader's RT branch is compiled out otherwise). Reuses a reserved pad slot (layout unchanged).
			uint32_t RTShadowEnabled = 0;
			// Ray-traced ambient occlusion (#118): RTAOEnabled gates the RTAO trace; AORadius is the occlusion
			// sample distance (world units). Both reuse former reserved pad slots. MUST match Engine.hlsli.
			uint32_t RTAOEnabled = 0;
			float AORadius = 0.5f;
			// AOIntensity scales the darkening; FrameCounter is the monotonic frame index (low 32 bits) RTAO
			// rotates its sample set by so TAA averages it smooth. New 16-byte row; matches Engine.hlsli.
			float AOIntensity = 1.0f;
			uint32_t FrameCounter = 0;
			// Debug: 1 = DefaultLit outputs the isolated grayscale AO term (for tuning). Reuses a pad slot.
			uint32_t DebugAO = 0;
			// Soft RT shadows (#118): SunCosThetaMax = cos(sun angular radius); LightSourceRadius = local
			// light physical radius (world units). Drive the shadow-ray cone jitter. Match Engine.hlsli.
			float SunCosThetaMax = 1.0f;
			float LightSourceRadius = 0.1f;
			// Ray-traced reflections (#118): RTReflEnabled gates the reflection trace; ReflIntensity scales the
			// contribution; ReflMaxRoughness is the roughness cutoff. Reuse the former shadow-soft pad slots.
			uint32_t RTReflEnabled = 0;
			float ReflIntensity = 1.0f;
			float ReflMaxRoughness = 0.6f;
			// GPU device address of the per-instance GeometryRecord table (RT reflections resolve a hit's
			// surface via vk::RawBufferLoad on this). Split lo/hi so the cbuffer stays 4-byte-scalar (dx layout
			// packs uints tightly; a uint64 would force 8-byte alignment). 0 = no table -> reflection falls back
			// to the sky cube. New 16-byte row; MUST match Engine.hlsli field-for-field.
			uint32_t ReflGeoTableAddrLo = 0;
			uint32_t ReflGeoTableAddrHi = 0;
			// Debug: 1 = output the raw reflected albedo (RT reflection hit resolution) instead of the shaded
			// scene, to verify the trace independent of lighting. Reuses a pad slot. Match Engine.hlsli.
			uint32_t DebugReflections = 0;
			// Glossy reflection cone scale (#118 Inc 4): roughness * this = the jitter cone radius that blurs
			// the reflection on rough surfaces. Reuses the last reflection pad slot. Match Engine.hlsli.
			float ReflConeScale = 1.0f;
			// 1-bounce RT diffuse GI (#118): RTGIEnabled gates the hemisphere gather; GIIntensity scales the
			// indirect contribution; GIRange is the gather ray max distance (world units). New 16-byte row;
			// MUST match Engine.hlsli field-for-field.
			uint32_t RTGIEnabled = 0;
			float GIIntensity = 1.0f;
			float GIRange = 8.0f;
			// Debug: 1 = output the raw GI indirect term (DebugView == 4). Reuses the GI row's pad slot.
			uint32_t DebugGI = 0;
			// RT reflection ray max distance (#118 perf): the reflection trace's TMax. Bounding it lets a
			// sky-bound ray early-out instead of traversing the whole scene. New 16-byte row (ReflRange + 3
			// pad); MUST match Engine.hlsli field-for-field.
			float ReflRange = 40.0f;
			float _ReflRangePad0 = 0.0f;
			float _ReflRangePad1 = 0.0f;
			float _ReflRangePad2 = 0.0f;
			// Half-res GI consumption (#124): the full-res upsampled GI target's bindless index (0 = no GI ->
			// keep baked/analytic diffuse) + the current scene target's pixel size, so the forward pass samples
			// the full-res GI by screen UV regardless of render.scale. New 16-byte row; match Engine.hlsli.
			uint32_t GITextureIndex = 0;
			uint32_t AOTextureIndex = 0; // #126: full-res upsampled AO factor bindless index (0 = no AO)
			glm::vec2 RenderTargetSize{0.0f, 0.0f};

			// #129: full-res RT reflection target bindless index (0 = no RT reflection). New 16-byte row;
			// matches Engine.hlsli FrameCB tail field-for-field.
			uint32_t ReflectionTextureIndex = 0;
			// Half-res RT sun-shadow target bindless index (0 = no half-res shadow). Takes the former
			// _ReflTexPad0 slot (zero layout change); matches Engine.hlsli FrameCB field-for-field.
			uint32_t SunShadowTextureIndex = 0;
			// TAA sub-pixel jitter in UV units (JitterNdc * 0.5), 0 on unjittered passes. The forward pass
			// subtracts it from the GI/AO/reflection screen-UV samples so they're fetched at the jittered
			// geometry's sub-pixel spot -> TAA can average their half-res edges. Matches Engine.hlsli FrameCB.
			glm::vec2 JitterUv{0.0f, 0.0f};

			// Demodulated specular twin index (0 = grey-vis specular fallback). New 16-byte row; matches Engine.hlsli.
			uint32_t ShadowSpecTextureIndex = 0;
			uint32_t DirShadowAtlasIndex = 0; // secondary-directional shadow atlas (0 = none); mirrors Engine.hlsli
			uint32_t _FramePad1 = 0;
			uint32_t _FramePad2 = 0;

			// Clustered light lists (#66), appended after the last row so no offset moves. ClusterStride == 0
			// means "loop over all lights". Mirrors Engine.hlsli field-for-field.
			glm::vec4 ClusterViewDepthRow{0.0f};
			uint32_t ClusterListAddrLo = 0;
			uint32_t ClusterListAddrHi = 0;
			uint32_t ClusterStride = 0;
			uint32_t ClusterTilePx = 0;
			uint32_t ClusterTilesX = 0;
			uint32_t ClusterTilesY = 0;
			uint32_t ClusterCount = 0;
			uint32_t ClusterSlices = 0;
			float ClusterNear = 0.0f;
			float ClusterSliceScale = 0.0f; // Slices / log(Far / Near)
			float _ClusterPad0 = 0.0f;
			float _ClusterPad1 = 0.0f;

			// Sun cascades (#58). CascadeCount == 0 keeps the single sun map. Mirrors Engine.hlsli.
			glm::mat4 CascadeViewProj[CascadeMath::kMaxCascades]{};
			glm::vec4 CascadeAtlasRect[CascadeMath::kMaxCascades]{};
			glm::vec4 CascadeSplits{0.0f};    // view-space far distance of cascade i
			glm::vec4 CascadeBiasScale{1.0f}; // normal offset: texel size of cascade i over cascade 0
			glm::vec4 CascadeViewDepthRow{0.0f};
			uint32_t CascadeCount = 0;
			uint32_t CascadeAtlasIndex = 0;
			float CascadeFadeStart = 0.0f;
			uint32_t DebugCascades = 0;
			glm::vec4 CascadeBlendStart{0.0f};
			glm::vec4 CascadeDepthBiasScale{1.0f}; // depth bias: cascade width over its depth range
		};
		static_assert(offsetof(FrameCB, CascadeViewProj) % 16 == 0 && offsetof(FrameCB, CascadeCount) % 16 == 0 &&
		              offsetof(FrameCB, CascadeBlendStart) % 16 == 0 &&
		              offsetof(FrameCB, CascadeDepthBiasScale) % 16 == 0 &&
		              sizeof(FrameCB) % 16 == 0);
	}

	void RendererService::NewFrame()
	{
		// Reset the shared instance-buffer cursor once per frame. Each pass (shadow, camera, ...) then
		// appends its instances and records draws with firstInstance at the running cursor, so passes
		// don't overwrite each other's data within the frame.
		m_InstanceWriteCursor = 0;

		// Monotonic frame counter (never wraps in practice: 64-bit). Drives the temporal jitter Halton
		// index (#44) and is the reusable "which frame is this" primitive (cf. Unreal GFrameCounter) for
		// any future frame-phased effect. Incremented once per frame here, before any pass runs.
		++m_FrameCounter;
	}

	void RendererService::BeginScene(const CameraRuntimeComponent& cameraRt,
	                                 const glm::vec3& cameraWorldPosition,
	                                 const Ref<CommandContext>& commandContext,
	                                 const uint32_t frameIndex,
	                                 const bool useJitteredProjection,
	                                 const bool forceRasterShadow)
	{
		SS_CORE_ASSERT(commandContext, "Renderer requires a valid CommandContext");

		m_CommandContext = commandContext;
		m_FrameIndex = frameIndex;
		m_ForceRasterShadow = forceRasterShadow; // #118: GT pass forces raster for the RT-vs-raster A/B

		// The forward COLOR pass passes useJitteredProjection=true so FrameCB.ViewProj (and the sky's
		// derived InvViewProj) carry the temporal sub-pixel offset (#44). Every other caller — shadow,
		// velocity, ground-truth — leaves it false and gets the unjittered VP, so motion vectors and depth
		// stay geometrically true. JitteredViewProjection == ViewProjection when render.jitter is off.
		m_FrameData.ViewProjection = useJitteredProjection ? cameraRt.JitteredViewProjection : cameraRt.ViewProjection;
		m_FrameData.PrevViewProjection = cameraRt.PrevViewProjection; // motion vectors (#44)
		m_FrameData.CameraPosition = cameraWorldPosition;

		// A jittered color pass means TAA/jitter is active -> bias texture sampling to a sharper mip so the
		// temporal resolve reconstructs detail instead of thin surfaces flickering between mips. -0.5 is the
		// safer end of the standard TAA mip bias (DLSS/FSR guidance: log2(renderRes/displayRes) - 0.5, ~-0.5
		// at native) — less motion noise than -1.0. Non-jittered passes (shadow/velocity/GT) sample normally.
		m_MipBias = useJitteredProjection ? -0.5f : 0.0f;

		// Vestigial: no shader reads FrameCB.JitterUv. The DepthNormal G-buffer is rasterized with the same
		// JitteredViewProjection as the forward pass, so GI/AO/reflection/shadow buffers are sampled at plain
		// screen UV. Sign, if it is ever needed: with glm RH (clip.w = -z_view) adding J to P[2][0] shifts
		// projected points by -J in NDC at every depth, so the old uv - JitterUv had the wrong sign; the y
		// mapping depends on the projection's Y flip, which was not checked against a GPU frame.
		m_JitterUv = useJitteredProjection ? cameraRt.JitterNdc * 0.5f : glm::vec2(0.0f);

		m_Batches.clear();
		m_BatchIndex.clear();
		m_Transparent.clear();
		m_Stats = RenderStats{};
	}

	void RendererService::EndScene()
	{
		Flush();

		m_CommandContext.reset();
		m_FrameIndex = 0;
	}

	void RendererService::DrawMesh(const glm::mat4& transform,
	                               const Ref<Mesh>& mesh,
	                               const Ref<MaterialInstance>& materialInstance,
	                               const uint32_t albedoTextureIndex,
	                               const glm::vec4& perInstanceCustomData,
	                               const glm::mat4& prevTransform)
	{
		SS_CORE_ASSERT(m_CommandContext, "DrawMesh called outside of BeginScene/EndScene");
		SS_CORE_ASSERT(mesh, "Mesh must be valid");
		SS_CORE_ASSERT(materialInstance, "MaterialInstance must be valid");

		// O(1) batch lookup by (mesh, material-instance). Linear scan here was O(N^2) across N unique-
		// material draws (see m_BatchIndex). try_emplace inserts the index only when the pair is new.
		const BatchKey key{mesh.get(), materialInstance.get()};
		const auto [it, inserted] = m_BatchIndex.try_emplace(key, m_Batches.size());
		if (inserted)
		{
			BatchData newBatch;
			newBatch.Mesh = mesh;
			newBatch.MaterialInstance = materialInstance;
			m_Batches.push_back(std::move(newBatch));
		}
		BatchData* batch = &m_Batches[it->second];

		InstanceData instance{};
		instance.Model = transform;
		instance.PrevModel = prevTransform;
		instance.AlbedoTextureIndex = albedoTextureIndex;
		instance.PerInstanceCustomData = perInstanceCustomData;
		batch->Instances.push_back(instance);
	}

	void RendererService::DrawMeshTransparent(const glm::mat4& transform,
	                                          const Ref<Mesh>& mesh,
	                                          const Ref<MaterialInstance>& materialInstance,
	                                          const glm::vec3& worldBoundsCenter,
	                                          const uint32_t albedoTextureIndex,
	                                          const glm::vec4& perInstanceCustomData)
	{
		SS_CORE_ASSERT(m_CommandContext, "DrawMeshTransparent called outside of BeginScene/EndScene");
		SS_CORE_ASSERT(mesh && materialInstance, "Mesh and MaterialInstance must be valid");

		TransparentEntry entry;
		entry.Mesh = mesh;
		entry.MaterialInstance = materialInstance;
		entry.Instance.Model = transform;
		entry.Instance.PrevModel = transform;
		entry.Instance.AlbedoTextureIndex = albedoTextureIndex;
		entry.Instance.PerInstanceCustomData = perInstanceCustomData;
		entry.BoundsCenter = worldBoundsCenter;
		m_Transparent.push_back(std::move(entry));
	}

	void RendererService::FlushTransparent(const glm::vec3& cameraForward)
	{
		if (!m_CommandContext || m_Transparent.empty())
		{
			return;
		}

		m_CommandContext->BeginGpuScope("Transparent");
		std::vector<TransparentDraw> order(m_Transparent.size());
		for (uint32_t i = 0; i < order.size(); ++i)
		{
			order[i].BoundsCenter = m_Transparent[i].BoundsCenter;
			order[i].Sequence = i;
		}
		SortTransparentDraws(order, m_FrameData.CameraPosition, cameraForward);

		BatchData run;
		const auto flushRun = [&]()
		{
			if (!run.Instances.empty())
			{
				FlushBatch(run, m_CommandContext, m_FrameIndex, run.MaterialInstance->GetBaseMaterial()->GetBlendPipeline());
			}
			run = BatchData{};
		};
		for (const TransparentDraw& d : order)
		{
			TransparentEntry& e = m_Transparent[d.Sequence];
			if (run.Mesh != e.Mesh || run.MaterialInstance != e.MaterialInstance)
			{
				flushRun();
				run.Mesh = e.Mesh;
				run.MaterialInstance = e.MaterialInstance;
			}
			run.Instances.push_back(e.Instance);
		}
		flushRun();
		m_Transparent.clear();
		m_CommandContext->EndGpuScope();
	}

	void RendererService::UploadLights(const LightDataBlock& lightData)
	{
		m_FrameData.Lights = lightData;
	}

	void RendererService::UploadEnvironment(const EnvironmentDataBlock& environment)
	{
		m_FrameData.Environment = environment;
	}

	void RendererService::Flush()
	{
		if (!m_CommandContext)
		{
			return;
		}

		for (auto& batch : m_Batches)
		{
			FlushBatch(batch, m_CommandContext, m_FrameIndex);
		}
	}

	Ref<DescriptorSet> RendererService::AcquireFrameSet(const Ref<Pipeline>& pipeline, const uint32_t frameIndex)
	{
		const auto& setLayouts = pipeline->GetSetLayouts();
		SS_CORE_ASSERT(!setLayouts.empty() && setLayouts[0], "Pipeline missing set=0 (Frame) layout");

		// One (set, UBO) per (pipeline, frameIndex). The UBO is kept alive in m_FrameUniformBuffers,
		// keyed by the DescriptorSet* (avoids storing it on DescriptorSet itself).
		auto& perFrameFrameSets = m_FrameSets.Acquire(pipeline.get(),
		                                              pipeline->GetLayoutGeneration(),
		                                              [this](std::vector<Ref<DescriptorSet>>& stale)
		                                              {
			                                              for (const Ref<DescriptorSet>& set : stale)
			                                              {
				                                              if (set)
					                                              m_FrameUniformBuffers.erase(set.get());
			                                              }
		                                              });
		if (perFrameFrameSets.empty())
			perFrameFrameSets.resize(Renderer::GetFramesInFlight());

		if (!perFrameFrameSets[frameIndex])
		{
			DescriptorSetDesc setDesc{};
			setDesc.DebugName = "Set0_Frame";
			perFrameFrameSets[frameIndex] = DescriptorSet::Create(setLayouts[0], setDesc);
			SS_CORE_ASSERT(perFrameFrameSets[frameIndex], "Failed to create set=0 Frame DescriptorSet");

			Ref<Buffer> frameCB = Buffer::Create(sizeof(FrameCB), BufferUsage::Uniform, nullptr, true, "FrameCB");
			SS_CORE_ASSERT(frameCB, "Failed to create FrameCB uniform buffer");

			m_FrameUniformBuffers[perFrameFrameSets[frameIndex].get()] = frameCB;

			BufferBinding bb{};
			bb.Buffer = frameCB;
			bb.Offset = 0;
			bb.Range = sizeof(FrameCB);
			perFrameFrameSets[frameIndex]->SetBuffer(0, bb);
			perFrameFrameSets[frameIndex]->Commit();
		}

		// Refresh the UBO contents every call (safe + simple; optimize later). Single source of truth for
		// FrameCB assembly, including InvViewProj used by the sky pass.
		const FrameData& fd = m_FrameData;
		FrameCB frame{};
		frame.ViewProj = fd.ViewProjection;
		frame.InvViewProj = glm::inverse(fd.ViewProjection);
		frame.PrevViewProj = fd.PrevViewProjection; // motion vectors (#44)
		frame.MipBias = m_MipBias;                  // TAA mip-LOD bias (#44); 0 unless the pass is jittered
		frame.JitterUv = m_JitterUv;                // TAA jitter (UV) for GI/AO/refl screen-UV samples; 0 unless jittered
		frame.CameraPosition = fd.CameraPosition;
		frame.Exposure = CVars::Exposure.Get();
		frame.Lights = fd.Lights;
		frame.SkyZenithColor = fd.Environment.SkyZenithColor;
		frame.SkyHorizonColor = fd.Environment.SkyHorizonColor;
		frame.GroundColor = fd.Environment.GroundColor;
		frame.SkyIntensity = fd.Environment.SkyIntensity;
		frame.LightViewProj = fd.Shadow.LightViewProj;
		frame.ShadowMapIndex = fd.Shadow.ShadowMapIndex;
		frame.ShadowStrength = CVars::ShadowStrength.Get();
		frame.ShadowSoft = CVars::ShadowSoft.Get() ? 1u : 0u;
		frame.ShadowTexelSize = 1.0f / static_cast<float>(fd.Shadow.ShadowResolution != 0 ? fd.Shadow.ShadowResolution : 2048u);
		// Soft RT shadow sizes (#118): the sun's cone cosine, from its angular RADIUS = ½ its angular diameter
		// (deg -> rad); a local light's physical source radius. Drive the shadow-ray cone jitter in the RT
		// soft path.
		frame.SunCosThetaMax = glm::cos(glm::radians(0.5f * CVars::ShadowSunAngleDeg.Get()));
		frame.LightSourceRadius = CVars::ShadowSourceRadius.Get();
		// RT shadow (#118): active only in shadow mode Ray Traced AND on an RT device (ShadowsRTActive folds
		// both checks). The shader's ray-query branch is compiled out on non-RT devices, so this stays 0
		// there. A pass may force raster (the compare GT render) so the RT-vs-raster metric has a reference.
		frame.RTShadowEnabled = (!m_ForceRasterShadow && CVars::ShadowsRTActive()) ? 1u : 0u;
		frame.SpotShadowAtlasIndex = fd.Shadow.SpotShadowAtlasIndex;
		frame.PointShadowAtlasIndex = fd.Shadow.PointShadowAtlasIndex;
		frame.DirShadowAtlasIndex = fd.Shadow.DirShadowAtlasIndex;

		// RT ambient occlusion (#118): active only when render.ao.mode is RT AND the device supports RT
		// (AoRTActive folds both). The shader's RTAO branch is compiled out on non-RT devices, so this stays
		// 0 there. FrameCounter drives the per-frame sample rotation that TAA averages into smooth AO.
		frame.RTAOEnabled = CVars::AoRTActive() ? 1u : 0u;
		frame.AORadius = CVars::AORadius.Get();
		frame.AOIntensity = CVars::AOIntensity.Get();
		frame.FrameCounter = static_cast<uint32_t>(m_FrameCounter);
		// Debug view 2 = Ambient Occlusion: DefaultLit outputs the isolated AO term for tuning (#118).
		frame.DebugAO = (CVars::DebugView.Get() == 2) ? 1u : 0u;

		// IBL indices: the bake pass pushes them via SetIBLData only while IBL is enabled (it writes zeros
		// when off), so a non-zero irradiance index means "baked AND on" — turning IBL off leaves the maps
		// baked but the stored indices go to 0 and the shader falls back to the analytic ambient. 0 = off.
		if (fd.IBL.IrradianceCubeIndex != 0)
		{
			frame.IrradianceCubeIndex = fd.IBL.IrradianceCubeIndex;
			frame.PrefilteredCubeIndex = fd.IBL.PrefilteredCubeIndex;
			frame.BRDFLutIndex = fd.IBL.BRDFLutIndex;
			frame.PrefilteredMipCount = fd.IBL.PrefilteredMipCount;
			frame.IBLIntensity = CVars::IBLIntensity.Get();
			frame.GISpecAmbientFade = CVars::GISpecAmbientFade.Get();
			frame.EnvSpecSkipAO = CVars::GISpecSkipAO.Get() ? 1u : 0u;
		}

		// RT reflections (#118): active only when render.reflections.mode is RT AND the device supports RT
		// (ReflectionsRTActive folds both) AND a geometry table exists this frame. The shader branch is
		// compiled out on non-RT devices, so this stays 0 there. The table address is pushed by RenderSystem
		// (SetReflectionGeometryAddress) from the ReflectionGeometrySingleton that TlasBuildSystem fills; 0
		// (no table) makes the shader fall back to the sky cube. Intensity/max-roughness ride off the CVars.
		frame.RTReflEnabled = (CVars::ReflectionsRTActive() && m_ReflectionTableAddress != 0) ? 1u : 0u;
		frame.ReflIntensity = CVars::ReflectionIntensity.Get();
		frame.ReflMaxRoughness = CVars::ReflectionMaxRoughness.Get();
		frame.ReflConeScale = CVars::ReflectionConeScale.Get();
		frame.ReflRange = CVars::ReflectionRange.Get(); // TMax bound (perf): sky-bound rays early-out past this
		frame.ReflGeoTableAddrLo = static_cast<uint32_t>(m_ReflectionTableAddress & 0xFFFFFFFFull);
		frame.ReflGeoTableAddrHi = static_cast<uint32_t>(m_ReflectionTableAddress >> 32);
		// Debug view 3 = Reflections: DefaultLit outputs the raw reflected albedo for verifying hit resolution.
		frame.DebugReflections = (CVars::DebugView.Get() == 3) ? 1u : 0u;

		// 1-bounce RT diffuse GI (#118): active only when render.gi.mode is RT AND the device supports RT
		// (GIRTActive folds both) AND the geometry table exists (GI shades hits through it, same as
		// reflections). 0 disables the shader's GI gather. DebugView 4 = GI (raw indirect term).
		frame.RTGIEnabled = (CVars::GIRTActive() && m_ReflectionTableAddress != 0) ? 1u : 0u;
		frame.GIIntensity = CVars::GIIntensity.Get();
		frame.GIRange = CVars::GIRange.Get();
		// Debug view 4 = GI: DefaultLit outputs the raw indirect term. Gate on RT active too (needs the table).
		frame.DebugGI = (CVars::DebugView.Get() == 4 && CVars::GIRTActive() && m_ReflectionTableAddress != 0) ? 1u : 0u;

		// Half-res GI consumption (#124): the full-res upsampled GI target's bindless index (0 = no GI ->
		// DefaultLit keeps the baked/analytic diffuse) + the scene target's pixel size for the screen-UV
		// sample. Pushed per-viewport by ForwardEffect via SetGITexture just before the forward pass.
		frame.GITextureIndex = m_GITextureIndex;
		frame.RenderTargetSize = m_GIRenderTargetSize;

		// Half-res AO consumption (#126): the full-res upsampled AO target's bindless index (0 = no AO ->
		// DefaultLit keeps its analytic AO). Shares RenderTargetSize with GI for the screen-UV sample.
		frame.AOTextureIndex = m_AOTextureIndex;

		// RT reflection consumption (#129): the full-res reflection target's bindless index (0 = no RT
		// reflection -> DefaultLit keeps the prefiltered env-cube specular). Pushed per-viewport by
		// ForwardEffect via SetReflTexture just before the forward pass.
		frame.ReflectionTextureIndex = m_ReflectionTextureIndex;

		// Half-res RT sun-shadow consumption: the full-res upsampled sun-visibility target's bindless index
		// (0 = no half-res shadow -> DefaultLit falls back to the inline SampleSunShadow). Pushed per-viewport
		// by ForwardEffect via SetShadowTexture just before the forward pass.
		frame.SunShadowTextureIndex = m_ShadowTextureIndex;
		frame.ShadowSpecTextureIndex = m_ShadowSpecTextureIndex;

		// Clustered lights (#66): only for the camera and scene-target size the lists were built for.
		if (m_ClusterShadingValid && m_ClusterShadingFrame == frameIndex && frameIndex < m_ClusterBuffers.size() && m_ClusterBuffers[frameIndex] &&
		    m_GIRenderTargetSize == glm::vec2(static_cast<float>(m_ClusterShading.Width), static_cast<float>(m_ClusterShading.Height)) &&
		    fd.CameraPosition == m_ClusterShading.CameraPosition)
		{
			const ClusterShading& c = m_ClusterShading;
			const uint64_t addr = m_ClusterBuffers[frameIndex]->GetGPUAddress();
			frame.ClusterViewDepthRow = c.ViewDepthRow;
			frame.ClusterListAddrLo = static_cast<uint32_t>(addr & 0xFFFFFFFFull);
			frame.ClusterListAddrHi = static_cast<uint32_t>(addr >> 32);
			frame.ClusterStride = c.Stride;
			frame.ClusterTilePx = c.TilePx;
			frame.ClusterTilesX = c.TilesX;
			frame.ClusterTilesY = c.TilesY;
			frame.ClusterCount = c.ClusterCount;
			frame.ClusterSlices = c.Slices;
			frame.ClusterNear = c.Near;
			frame.ClusterSliceScale = static_cast<float>(c.Slices) / std::log(c.Far / c.Near);
		}

		// Sun cascades (#58): only when the atlas was rendered this frame and shading from it is asked for.
		if (CVars::ShadowCascadeShade.Get() && m_CascadeAtlasIndex != 0 && m_SunCascadeFit.Valid)
		{
			const CascadeMath::ShadingBlock b = CascadeMath::MakeShading(m_SunCascadeFit.Fit,
			                                                             CVars::ShadowCascadeFade.Get());
			for (uint32_t i = 0; i < CascadeMath::kMaxCascades; ++i)
			{
				frame.CascadeViewProj[i] = b.ViewProj[i];
				frame.CascadeAtlasRect[i] = b.AtlasRect[i];
			}
			frame.CascadeSplits = b.Splits;
			frame.CascadeBiasScale = b.BiasScale;
			frame.CascadeDepthBiasScale = b.DepthBiasScale;
			frame.CascadeViewDepthRow = m_SunCascadeFit.ViewDepthRow;
			frame.CascadeCount = b.Count;
			frame.CascadeAtlasIndex = m_CascadeAtlasIndex;
			frame.CascadeBlendStart = b.BlendStart;
			frame.CascadeFadeStart = b.FadeStart;
			// Only while the raster atlas actually shades the sun, so RT shadows are never tinted.
			frame.DebugCascades = (CVars::DebugView.Get() == 11 && frame.RTShadowEnabled == 0) ? 1u : 0u;
		}

		const Ref<Buffer>& frameUBO = m_FrameUniformBuffers[perFrameFrameSets[frameIndex].get()];
		SS_CORE_ASSERT(frameUBO, "Frame UBO missing for frame descriptor set");
		frameUBO->SetData(&frame, sizeof(FrameCB), 0);

		return perFrameFrameSets[frameIndex];
	}

	void RendererService::SetClusterShading(const uint32_t frameIndex, const ClusterShading& info, const std::vector<uint32_t>& words)
	{
		if (words.empty() || info.Stride == 0)
		{
			m_ClusterShadingValid = false;
			return;
		}
		if (m_ClusterBuffers.size() <= frameIndex)
			m_ClusterBuffers.resize(frameIndex + 1);

		// This frame index's previous submission has finished (its fence was waited before the frame began), so a
		// larger buffer can replace the old one here. Grow-only, with headroom so a resize does not reallocate.
		const size_t bytes = words.size() * sizeof(uint32_t);
		if (!m_ClusterBuffers[frameIndex] || m_ClusterBuffers[frameIndex]->GetSize() < bytes)
			m_ClusterBuffers[frameIndex] = Buffer::Create(bytes + bytes / 2, BufferUsage::Storage, nullptr, true, "ClusterLightLists");
		if (!m_ClusterBuffers[frameIndex])
		{
			m_ClusterShadingValid = false;
			return;
		}
		m_ClusterBuffers[frameIndex]->SetData(words.data(), bytes, 0);
		m_ClusterShading = info;
		m_ClusterShadingFrame = frameIndex;
		m_ClusterShadingValid = true;
	}

	void RendererService::SetIBLData(const uint32_t irradianceIndex,
	                                 const uint32_t prefilteredIndex,
	                                 const uint32_t brdfLutIndex,
	                                 const uint32_t prefilteredMipCount)
	{
		m_FrameData.IBL.IrradianceCubeIndex = irradianceIndex;
		m_FrameData.IBL.PrefilteredCubeIndex = prefilteredIndex;
		m_FrameData.IBL.BRDFLutIndex = brdfLutIndex;
		m_FrameData.IBL.PrefilteredMipCount = prefilteredMipCount;
	}

	void RendererService::DrawFullscreenTriangle(const Ref<Pipeline>& pipeline)
	{
		if (!m_CommandContext || !pipeline)
		{
			return;
		}

		m_CommandContext->BindPipeline(pipeline);
		m_CommandContext->BindDescriptorSet(AcquireFrameSet(pipeline, m_FrameIndex), 0);
		m_CommandContext->Draw(3, 1, 0); // fullscreen triangle, no vertex/index buffer
	}

	void RendererService::DrawPostProcess(const Ref<Pipeline>& pipeline,
	                                      const Ref<CommandContext>& commandContext,
	                                      const uint32_t frameIndex,
	                                      const TonemapParams& params)
	{
		if (!commandContext || !pipeline)
		{
			return;
		}

		// Runs as its own graph pass (outside BeginScene/EndScene), so set the command context + frame index
		// locally for AcquireFrameSet (FrameCB carries exposure etc.). The params (scene-color index + debug
		// fields) are a PER-DRAW PUSH CONSTANT, not FrameCB fields: compare mode records this pass twice per
		// frame (upscaled + ground truth), and a shared FrameCB UBO would leave both draws with the last-
		// written values.
		m_CommandContext = commandContext;
		m_FrameIndex = frameIndex;

		commandContext->BindPipeline(pipeline);
		commandContext->BindDescriptorSet(AcquireFrameSet(pipeline, frameIndex), 0);
		commandContext->BindGlobalResources(); // set=3 bindless table (scene color / velocity live here)
		commandContext->PushConstants(&params, sizeof(TonemapParams), 0);
		commandContext->Draw(3, 1, 0);

		m_CommandContext.reset();
		m_FrameIndex = 0;
	}

	void RendererService::SetShadowData(const glm::mat4& lightViewProj, const uint32_t shadowMapIndex, const uint32_t shadowResolution)
	{
		m_FrameData.Shadow.LightViewProj = lightViewProj;
		m_FrameData.Shadow.ShadowMapIndex = shadowMapIndex;
		if (shadowResolution != 0)
		{
			m_FrameData.Shadow.ShadowResolution = shadowResolution;
		}
	}

	const Ref<DescriptorSet>& RendererService::AcquireObjectSet(const Ref<Pipeline>& pipeline,
	                                                            const uint32_t frameIndex,
	                                                            const char* debugName)
	{
		// One frame-wide storage buffer holds every instance; the set binds the whole buffer once (fixed
		// capacity → committed once, never re-bound mid-frame). Cached per (pipeline, frame-in-flight).
		EnsureInstanceBuffer(frameIndex, 0);

		auto& perFrameObjectSets = m_ObjectSets.Acquire(pipeline.get(), pipeline->GetLayoutGeneration());
		if (perFrameObjectSets.empty())
			perFrameObjectSets.resize(Renderer::GetFramesInFlight());

		if (!perFrameObjectSets[frameIndex])
		{
			const auto& setLayouts = pipeline->GetSetLayouts();
			SS_CORE_ASSERT(setLayouts.size() > 2 && setLayouts[2], "Pipeline missing set=2 (Object) layout");

			DescriptorSetDesc setDesc{};
			setDesc.DebugName = debugName;
			perFrameObjectSets[frameIndex] = DescriptorSet::Create(setLayouts[2], setDesc);
			SS_CORE_ASSERT(perFrameObjectSets[frameIndex], "Failed to create set=2 Object DescriptorSet");

			BufferBinding bb{};
			bb.Buffer = m_InstanceBuffers[frameIndex];
			bb.Offset = 0;
			bb.Range = 0; // whole buffer
			perFrameObjectSets[frameIndex]->SetBuffer(0, bb);
			perFrameObjectSets[frameIndex]->Commit();
		}

		return perFrameObjectSets[frameIndex];
	}

	bool RendererService::WriteBatchInstancedDraw(BatchData& batch,
	                                              const char* overflowContext)
	{
		// Write this batch's instances into the frame buffer at the running cursor, then one instanced draw.
		const auto instanceCount = static_cast<uint32_t>(batch.Instances.size());
		const uint32_t firstInstance = m_InstanceWriteCursor;
		if (firstInstance + instanceCount > m_InstanceBufferCapacity)
		{
			SS_CORE_ERROR("Instance buffer overflow{0} ({1}+{2} > {3}); dropping batch.",
			              overflowContext, firstInstance, instanceCount, m_InstanceBufferCapacity);
			return false;
		}

		m_InstanceBuffers[m_FrameIndex]->SetData(batch.Instances.data(),
		                                         instanceCount * sizeof(InstanceData),
		                                         static_cast<size_t>(firstInstance) * sizeof(InstanceData));
		m_InstanceWriteCursor += instanceCount;

		// Descriptor sets (incl. set 2 = objectSet) are bound by the caller before this helper runs, so a
		// pass can bind its full contiguous set range in one call. Here we only stream geometry + draw.
		m_CommandContext->BindVertexBuffer(batch.Mesh->GetVertexBuffer(), 0, 0);
		m_CommandContext->DrawIndexed(batch.Mesh->GetIndexBuffer(),
		                              batch.Mesh->GetIndexType(),
		                              batch.Mesh->GetIndexCount(),
		                              instanceCount,
		                              0,
		                              0,
		                              firstInstance);
		return true;
	}

	namespace
	{
		ShadowCasterRoute RouteShadowBatch(const MaterialInstance* material)
		{
			if (!material)
			{
				return ShadowCasterRoute::Solid;
			}
			const Material::Constants& c = material->GetConstants();
			return RouteShadowCaster(c.AlphaMaskEnabled != 0, material->IsSortedTransparent(), c.AlbedoTextureIndex != 0,
			                         c.BaseColor.a, c.AlphaCutoff);
		}
	}

	void RendererService::DrawBatchesDepthOnly(const Ref<Pipeline>& depthPipeline, const glm::mat4& lightViewProj,
	                                           const Ref<Pipeline>& maskedPipeline,
	                                           const Ref<DescriptorSet>& maskedSamplerSet)
	{
		if (!m_CommandContext || m_Batches.empty() || !depthPipeline)
		{
			return;
		}

		const auto& setLayouts = depthPipeline->GetSetLayouts();
		SS_CORE_ASSERT(setLayouts.size() > 2 && setLayouts[2], "Depth pipeline missing set 2 (instances)");

		m_CommandContext->BindPipeline(depthPipeline);

		// The light's world->clip matrix travels as a per-draw push constant (see Shadow.vert.hlsl); no
		// set=0/FrameCB binding here, so one caller can re-invoke this with different matrices in one pass.
		m_CommandContext->PushConstants(&lightViewProj, sizeof(glm::mat4), 0);

		const Ref<DescriptorSet>& objectSet = AcquireObjectSet(depthPipeline, m_FrameIndex, "Set2_Instances_Shadow");

		// One instanced depth draw per batch, appending into the shared instance buffer at the running
		// cursor (NewFrame reset it; the camera pass appends after us). Same instance write + draw as the
		// lit FlushBatch, minus materials/bindless. The shadow pass has its own BeginScene accumulation (all
		// casters); the camera pass's BeginScene clears these batches and re-accumulates visible ones — so
		// the batches are NOT cleared here (the camera pass owns clearing).
		// Depth pass uses only set 2 (instances); the light matrix rides a push constant. Bind it once —
		// objectSet is the same for every batch this pass.
		m_CommandContext->BindDescriptorSet(objectSet, 2);

		const bool splitMasked = maskedPipeline && maskedSamplerSet;
		bool anyMasked = false;
		for (auto& batch : m_Batches)
		{
			if (batch.Instances.empty() || !batch.Mesh)
				continue;
			const ShadowCasterRoute route = RouteShadowBatch(batch.MaterialInstance.get());
			if (route == ShadowCasterRoute::Skip)
				continue;
			if (splitMasked && route == ShadowCasterRoute::AlphaTested)
			{
				anyMasked = true;
				continue;
			}

			WriteBatchInstancedDraw(batch, " in shadow pass");
		}

		if (!anyMasked)
		{
			return;
		}

		// Masked batches: a different push-constant range makes the layouts incompatible, so re-bind
		// everything after switching pipeline (sets 1 sampler + 2 instances, set 3 bindless).
		const auto& maskedLayouts = maskedPipeline->GetSetLayouts();
		SS_CORE_ASSERT(maskedLayouts.size() > 2 && maskedLayouts[2], "ShadowMasked pipeline missing set 2 (instances)");
		m_CommandContext->BindPipeline(maskedPipeline);
		const Ref<DescriptorSet>& maskedObjectSet =
		    AcquireObjectSet(maskedPipeline, m_FrameIndex, "Set2_Instances_ShadowMasked");
		m_CommandContext->BindDescriptorSets(1, {maskedSamplerSet, maskedObjectSet});
		m_CommandContext->BindGlobalResources();

		// Mirrors ShadowMaskedPush in ShadowMasked.vert/frag.
		struct ShadowMaskedPush
		{
			glm::mat4 LightViewProj;
			uint32_t AlbedoTextureIndex;
			uint32_t AlphaMaskEnabled;
			float AlphaCutoff;
			float BaseAlpha;
		};

		for (auto& batch : m_Batches)
		{
			if (batch.Instances.empty() || !batch.Mesh ||
			    RouteShadowBatch(batch.MaterialInstance.get()) != ShadowCasterRoute::AlphaTested)
				continue;

			const Material::Constants& c = batch.MaterialInstance->GetConstants();
			// The shader's clip flag is on for every batch routed here: Blend carries no mask flag of its own.
			const ShadowMaskedPush push{lightViewProj, c.AlbedoTextureIndex, 1u, c.AlphaCutoff, c.BaseColor.a};
			m_CommandContext->PushConstants(&push, sizeof(push), 0);

			WriteBatchInstancedDraw(batch, " in masked shadow pass");
		}
	}

	void RendererService::DrawBatchesVelocity(const Ref<Pipeline>& velocityPipeline,
	                                          const glm::mat4& viewProj,
	                                          const glm::mat4& prevViewProj)
	{
		if (!m_CommandContext || m_Batches.empty() || !velocityPipeline)
		{
			return;
		}

		const auto& setLayouts = velocityPipeline->GetSetLayouts();
		SS_CORE_ASSERT(setLayouts.size() > 2 && setLayouts[2], "Velocity pipeline missing set 2 (instances)");

		m_CommandContext->BindPipeline(velocityPipeline);

		// Both camera matrices ride a single 128-byte vertex push constant (see Velocity.vert.hlsl); no
		// set=0/FrameCB binding, mirroring the depth-only pass. Per-object Model + PrevModel come from set 2.
		struct VelocityPush
		{
			glm::mat4 ViewProj;
			glm::mat4 PrevViewProj;
		} push{viewProj, prevViewProj};
		m_CommandContext->PushConstants(&push, sizeof(push), 0);

		const Ref<DescriptorSet>& objectSet = AcquireObjectSet(velocityPipeline, m_FrameIndex, "Set2_Instances_Velocity");
		m_CommandContext->BindDescriptorSet(objectSet, 2);

		// One instanced draw per batch, appending into the shared instance buffer at the running cursor.
		// The batches are NOT cleared here — the caller's BeginScene accumulation owns clearing (same
		// contract as DrawBatchesDepthOnly).
		for (auto& batch : m_Batches)
		{
			if (batch.Instances.empty() || !batch.Mesh)
				continue;

			WriteBatchInstancedDraw(batch, " in velocity pass");
		}
	}

	void RendererService::DrawBatchesDepthNormal(const Ref<Pipeline>& depthNormalPipeline, const glm::mat4& viewProj,
	                                             const Ref<DescriptorSet>& samplerSet)
	{
		if (!m_CommandContext || m_Batches.empty() || !depthNormalPipeline)
		{
			return;
		}

		const auto& setLayouts = depthNormalPipeline->GetSetLayouts();
		SS_CORE_ASSERT(setLayouts.size() > 2 && setLayouts[2], "DepthNormal pipeline missing set 2 (instances)");

		m_CommandContext->BindPipeline(depthNormalPipeline);

		// Per-batch push constant: VP (VS) + alpha-mask + material fields (FS). Mirrors DepthNormalPush in
		// DepthNormal.vert.hlsl field-for-field; the VP is constant across batches but rides the same range.
		// #129 Inc 1b added NormalTextureIndex + Roughness + MetallicRoughnessTextureIndex so the prepass
		// outputs the normal-mapped normal + per-pixel roughness (the G-buffer now feeds RT reflections).
		struct DepthNormalPush
		{
			glm::mat4 ViewProj;
			uint32_t AlbedoTextureIndex;
			uint32_t AlphaMaskEnabled;
			float AlphaCutoff;
			float BaseAlpha;

			uint32_t NormalTextureIndex;
			float Roughness;
			uint32_t MetallicRoughnessTextureIndex;
			uint32_t _Pad0;
		};

		const Ref<DescriptorSet>& objectSet = AcquireObjectSet(depthNormalPipeline, m_FrameIndex, "Set2_Instances_DepthNormal");

		// Sets 1 (pass sampler) + 2 (instances) are the same for every batch — bind once. Set 3 (bindless
		// textures) likewise. Set 0 (FrameCB) is an unbound gap. Only the per-batch push constant changes.
		m_CommandContext->BindDescriptorSets(1, {samplerSet, objectSet});
		m_CommandContext->BindGlobalResources(); // set 3 = bindless textures for the albedo alpha sample

		for (auto& batch : m_Batches)
		{
			if (batch.Instances.empty() || !batch.Mesh)
				continue;

			DepthNormalPush push{};
			push.ViewProj = viewProj;
			if (batch.MaterialInstance)
			{
				const Material::Constants& c = batch.MaterialInstance->GetConstants();
				push.AlbedoTextureIndex = c.AlbedoTextureIndex;
				push.AlphaMaskEnabled = c.AlphaMaskEnabled;
				push.AlphaCutoff = c.AlphaCutoff;
				push.BaseAlpha = c.BaseColor.a;
				push.NormalTextureIndex = c.NormalTextureIndex;
				push.Roughness = c.Roughness;
				push.MetallicRoughnessTextureIndex = c.MetallicRoughnessTextureIndex;
			}
			m_CommandContext->PushConstants(&push, sizeof(push), 0);

			WriteBatchInstancedDraw(batch, " in depth+normal pass");
		}
	}

	void RendererService::FlushBatch(BatchData& batch,
	                                 const Ref<CommandContext>& commandContext,
	                                 const uint32_t frameIndex,
	                                 const Ref<Pipeline>& pipelineOverride)
	{
		if (batch.Instances.empty())
			return;

		SS_CORE_ASSERT(batch.Mesh && batch.MaterialInstance, "Invalid batch");

		// Stats: one batch == one instanced DrawIndexed covering all its instances.
		const auto batchInstanceCount = static_cast<uint32_t>(batch.Instances.size());
		m_Stats.Batches += 1;
		m_Stats.Instances += batchInstanceCount;
		m_Stats.DrawCalls += 1;
		m_Stats.Triangles += batchInstanceCount * (batch.Mesh->GetIndexCount() / 3u);

		// Bind the pipeline (set 1 is bound below in the batched call, not by Apply).
		batch.MaterialInstance->Apply(*commandContext, frameIndex, pipelineOverride);

		const Ref<Pipeline>& pipeline = pipelineOverride ? pipelineOverride : batch.MaterialInstance->GetPipeline();
		SS_CORE_ASSERT(pipeline, "MaterialInstance has no pipeline");

		const auto& setLayouts = pipeline->GetSetLayouts();
		SS_CORE_ASSERT(setLayouts.size() > 2, "Pipeline must provide set layouts 0..2");
		SS_CORE_ASSERT(setLayouts[0] && setLayouts[2], "Pipeline missing set=0 and/or set=2 layouts");

		// Set 0 (Frame, shared with the sky pass), set 1 (this material's data), set 2 (per-instance
		// object buffer; each batch writes its slice and draws with firstInstance = sliceStart). These
		// three are contiguous, so bind them in ONE vkCmdBindDescriptorSets right after the pipeline
		// instead of three separate calls that left graphics debuggers reporting earlier sets as stale.
		const Ref<DescriptorSet> frameSet = AcquireFrameSet(pipeline, frameIndex);
		const Ref<DescriptorSet>& materialSet = batch.MaterialInstance->GetDescriptorSet(frameIndex);
		const Ref<DescriptorSet>& objectSet = AcquireObjectSet(pipeline, frameIndex, "Set2_Instances");
		commandContext->BindDescriptorSets(0, {frameSet, materialSet, objectSet});

		// Set 3 (bindless table) is owned by the bindless manager (a raw VkDescriptorSet, not a pooled
		// DescriptorSet), so it binds separately — still after the pipeline, before the draw.
		commandContext->BindGlobalResources();

		// Write this batch's slice + record the instanced draw (shared with the depth-only pass). On
		// overflow the lit path clears the batch so a later pass doesn't retry the dropped instances.
		WriteBatchInstancedDraw(batch, "");

		batch.Instances.clear();
	}

	void RendererService::EnsureInstanceBuffer(const uint32_t frameIndex, uint32_t /*additionalNeeded*/)
	{
		if (m_InstanceBuffers.size() <= frameIndex)
		{
			m_InstanceBuffers.resize(frameIndex + 1);
		}

		// Fixed generous capacity, allocated once. Growing mid-frame is unsafe: earlier batches this
		// frame have already recorded draws + descriptor binds against the current buffer, so swapping
		// it would leave them dangling. A per-batch bounds check (in FlushBatch) drops + logs anything
		// past capacity instead. Bump this constant if a scene legitimately needs more.
		constexpr uint32_t kCapacity = 65536; // ~6 MB/frame at sizeof(InstanceData)
		if (!m_InstanceBuffers[frameIndex])
		{
			m_InstanceBufferCapacity = kCapacity;
			m_InstanceBuffers[frameIndex] = Buffer::Create(static_cast<size_t>(kCapacity) * sizeof(InstanceData),
			                                               BufferUsage::Storage, nullptr, true, "InstanceBuffer");
		}
	}

	// ===== RT editor picking (#118 follow-up) ==========================================================

	// Ray uniform the pick shader reads — mirrors PickCB in Pick.comp.hlsl field-for-field (dx layout: each
	// float3 register-packs with the trailing float).
	namespace
	{
		struct PickCB
		{
			glm::vec3 RayOrigin;
			float RayTMax;
			glm::vec3 RayDir;
			float _Pad = 0.0f;
		};
	}

	void RendererService::RequestPick(const glm::vec3& worldOrigin, const glm::vec3& worldDir, const float tMax)
	{
		if (!Renderer::IsRayTracingSupported())
		{
			return; // no TLAS to trace; the editor uses the CPU AABB path in this case and won't call us
		}
		m_PickRequest.Pending = true;
		m_PickRequest.Origin = worldOrigin;
		m_PickRequest.Dir = worldDir;
		m_PickRequest.TMax = tMax;
	}

	bool RendererService::EnsurePickResources()
	{
		if (m_PickPipeline)
		{
			return true;
		}

		Ref<Shader> cs = Application::Get().GetServiceManager().GetService<ShaderLibrary>().Load("Engine/Shaders/Pick.comp.hlsl");
		if (!cs || !cs->IsReady())
		{
			return false; // async compile in flight; retry next frame
		}

		PipelineDesc p{};
		p.Type = PipelineType::Compute;
		p.Shader = cs;
		p.DebugName = "PickPipeline";
		m_PickPipeline = Pipeline::Create(p);

		const uint32_t frames = Renderer::GetFramesInFlight();
		m_PickResultBuffers.resize(frames);
		m_PickParamBuffers.resize(frames);
		m_PickSets.resize(frames);
		m_PickDispatched.assign(frames, false);
		for (uint32_t i = 0; i < frames; ++i)
		{
			// Host-visible so the CPU can map the traced index directly (no staging copy — it's one uint).
			m_PickResultBuffers[i] = Buffer::Create(sizeof(uint32_t), BufferUsage::Storage, nullptr, true, "PickResult");
			m_PickParamBuffers[i] = Buffer::Create(sizeof(PickCB), BufferUsage::Uniform, nullptr, true, "PickParams");
		}
		return true;
	}

	void RendererService::PumpPickReadback(const uint32_t frameIndex)
	{
		// Only meaningful once resources exist AND this slot carries a retired dispatch. No EnsurePickResources
		// here — if the pipeline was never built (no pick ever requested) there's nothing to read.
		if (frameIndex >= m_PickDispatched.size() || !m_PickDispatched[frameIndex])
		{
			return;
		}

		// The dispatch that wrote this slot was recorded framesInFlight frames ago; BeginFrame already waited
		// on this slot's fence, so the host-visible write has completed and mapping it can't race the shader.
		const auto* idx = static_cast<const uint32_t*>(m_PickResultBuffers[frameIndex]->Map());
		m_PickResult = idx[0];
		m_PickResultBuffers[frameIndex]->Unmap();
		m_PickDispatched[frameIndex] = false;
	}

	void RendererService::RecordPick(CommandContext& commandContext, const uint32_t frameIndex)
	{
		if (!m_PickRequest.Pending || !EnsurePickResources() || frameIndex >= m_PickResultBuffers.size())
		{
			return;
		}

		PickCB cb{};
		cb.RayOrigin = m_PickRequest.Origin;
		cb.RayTMax = m_PickRequest.TMax;
		cb.RayDir = glm::normalize(m_PickRequest.Dir);
		m_PickParamBuffers[frameIndex]->SetData(&cb, sizeof(PickCB), 0);

		const auto& layouts = m_PickPipeline->GetSetLayouts();
		SS_CORE_ASSERT(!layouts.empty() && layouts[0], "Pick pipeline missing set=0 layout");
		if (!m_PickSets[frameIndex])
		{
			DescriptorSetDesc dsd{};
			dsd.DebugName = "PickSet";
			m_PickSets[frameIndex] = DescriptorSet::Create(layouts[0], dsd);
		}
		const BufferBinding resultBB{.Buffer = m_PickResultBuffers[frameIndex], .Offset = 0, .Range = sizeof(uint32_t)};
		m_PickSets[frameIndex]->SetBuffer(0, resultBB);
		const BufferBinding paramBB{.Buffer = m_PickParamBuffers[frameIndex], .Offset = 0, .Range = sizeof(PickCB)};
		m_PickSets[frameIndex]->SetBuffer(1, paramBB);
		m_PickSets[frameIndex]->Commit();

		commandContext.BindPipeline(m_PickPipeline);
		commandContext.BindDescriptorSet(m_PickSets[frameIndex], 0);
		commandContext.BindGlobalResources(); // set 3 = the bindless SceneTLAS (written by TlasBuildSystem)
		commandContext.Dispatch(1, 1, 1);

		m_PickDispatched[frameIndex] = true;
		m_PickRequest.Pending = false;
	}

	std::optional<uint32_t> RendererService::TryConsumePickResult()
	{
		if (!m_PickResult)
		{
			return std::nullopt;
		}
		const uint32_t r = *m_PickResult;
		m_PickResult.reset();
		return r;
	}

	void RendererService::EnqueueTextureUpload(const void* data, const size_t bytes, const Ref<Texture>& dst)
	{
		if (!data || bytes == 0 || !dst)
		{
			SS_CORE_WARN("EnqueueTextureUpload: null data, zero size, or null texture, ignoring");
			return;
		}
		m_PendingTextureUploads.push_back({data, bytes, dst});
	}

	void RendererService::RecordTextureUploads(CommandContext& commandContext, const uint32_t frameIndex)
	{
		if (m_PendingTextureUploads.empty())
		{
			return;
		}

		// vkCmdCopyBufferToImage requires bufferOffset to be a multiple of 4 and of the texel block size;
		// 16 covers every format the engine uploads this way, so pad each blob's start rather than
		// tracking per-format alignment here.
		constexpr size_t kOffsetAlign = 16;
		const auto alignUp = [](const size_t v)
		{ return (v + kOffsetAlign - 1) & ~(kOffsetAlign - 1); };

		size_t total = 0;
		for (const auto& up : m_PendingTextureUploads)
		{
			total = alignUp(total) + up.Bytes;
		}

		if (m_UploadStaging.size() < Renderer::GetFramesInFlight())
		{
			m_UploadStaging.resize(Renderer::GetFramesInFlight());
		}

		Ref<Buffer>& staging = m_UploadStaging[frameIndex];

		// Grown, never shrunk: a scratch buffer sized to the high-water mark of one frame's uploads.
		// Shrinking would destroy a Buffer, and ~VulkanBuffer waits on the whole device.
		if (!staging || staging->GetSize() < total)
		{
			staging = Buffer::Create(total, BufferUsage::None, nullptr, true,
			                         "TextureUploadStaging" + std::to_string(frameIndex));
		}

		size_t offset = 0;
		for (const auto& [data, bytes, dst] : m_PendingTextureUploads)
		{
			offset = alignUp(offset);
			staging->SetData(data, bytes, offset);
			commandContext.CopyBufferToTexture(staging, dst, 0, 0, offset);
			offset += bytes;
		}

		m_PendingTextureUploads.clear();
	}
}
