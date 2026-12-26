#include "NeuralUpscalePass.hpp"

#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Render/Buffer.hpp"
#include "Snowstorm/Render/CommandContext.hpp"
#include "Snowstorm/Render/DescriptorSet.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/RendererUtils.hpp"
#include "Snowstorm/Render/Sampler.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Service/ServiceManager.hpp"

#include <algorithm>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp> // packHalf1x16 for fp16 weight packing

namespace Snowstorm
{
	namespace
	{
		// Params UBOs. Layout must match the cbuffers in the three shaders.
		struct ConvCB
		{
			glm::uvec2 Size{0, 0};
			uint32_t InChannels = 0;
			uint32_t OutChannels = 0;
			uint32_t KernelSize = 3;
			uint32_t Activation = 0;
			uint32_t WeightOffset = 0; // global float index where THIS layer's weights begin
			uint32_t BiasOffset = 0;   // global float index where this layer's bias begins
		};
		// Layout must match PairCB in NeuralConvPair.comp.hlsl.
		struct PairCB
		{
			glm::uvec2 Size{0, 0};
			uint32_t InChannels = 0;
			uint32_t MidChannels = 0;
			uint32_t OutChannels = 0;
			uint32_t FirstKernel = 3;
			uint32_t FirstActivation = 0;
			uint32_t FirstWeightOffset = 0;
			uint32_t FirstBiasOffset = 0;
			uint32_t SecondKernel = 3;
			uint32_t SecondActivation = 0;
			uint32_t SecondWeightOffset = 0;
			uint32_t SecondBiasOffset = 0;
			uint32_t _Pad[3] = {0, 0, 0};
		};
		struct SizeCB
		{
			glm::uvec2 OutSize{0, 0};
			glm::uvec2 _Pad{0, 0};
		};
		struct WarpCB
		{
			glm::uvec2 OutSize{0, 0};
			uint32_t HistoryValid = 0;
			uint32_t _Pad = 0;
		};

		constexpr uint32_t kGroup = 8;

		// Feature-channel counts the pass populates before the conv stack. Spatial writes only the bilinear
		// base (0..2); temporal adds the MV-warped history (3..5) + motion vector (6..7). The identity model's
		// first-layer input width MUST equal the active one (a wider model reads uninitialized feature memory).
		constexpr uint32_t kSpatialInChannels = 3;
		constexpr uint32_t kTemporalInChannels = 8;
	}

	void NeuralUpscalePass::SetWeightsPath(const std::string& path)
	{
		if (path != m_WeightsPath)
		{
			m_WeightsPath = path;
			m_ModelDirty = true;
		}
	}

	void NeuralUpscalePass::SetTemporal(const bool temporal)
	{
		if (temporal != m_Temporal)
		{
			m_Temporal = temporal;
			m_ModelDirty = true; // rebuild the identity model at the new input width + resize feature buffers
		}
	}

	void NeuralUpscalePass::SetFuseTail(const bool fuse)
	{
		m_FuseTail = fuse;
	}

	void NeuralUpscalePass::SetFusePair(const bool fuse)
	{
		m_FusePair = fuse;
	}

	std::optional<size_t> NeuralUpscalePass::EligiblePair()
	{
		if (!m_FusePair || !m_ConvPairPipeline)
		{
			return std::nullopt;
		}
		const std::optional<size_t> pair = Neural::SelectFusedPair(m_Model.Layers);
		if (!pair && !m_PairWarned)
		{
			m_PairWarned = true;
			SS_CORE_WARN("[Neural] neural.fuse.pair is on but the model has no eligible layer pair (at most {} channels, "
			             "1x1 or 3x3 kernels, last layer excluded); running unfused",
			             Neural::kMaxFusedPairChannels);
		}
		return pair;
	}

	void NeuralUpscalePass::EnsurePipelines()
	{
		if (m_ConvPipeline)
		{
			return;
		}

		auto& shaderLib = Application::Get().GetServiceManager().GetService<ShaderLibrary>();
		const Ref<Shader> upCs = shaderLib.Load("Engine/Shaders/NeuralUpsampleIn.comp.hlsl");
		const Ref<Shader> warpCs = shaderLib.Load("Engine/Shaders/NeuralWarpHistory.comp.hlsl");
		const Ref<Shader> convCs = shaderLib.Load("Engine/Shaders/NeuralConv.comp.hlsl");
		const Ref<Shader> convAddCs = shaderLib.Load("Engine/Shaders/NeuralConvAdd.comp.hlsl");
		const Ref<Shader> convPairCs = shaderLib.Load("Engine/Shaders/NeuralConvPair.comp.hlsl");
		const Ref<Shader> addCs = shaderLib.Load("Engine/Shaders/NeuralResidualAdd.comp.hlsl");
		if (!upCs || !warpCs || !convCs || !addCs || !convAddCs || !convPairCs)
		{
			SS_CORE_ERROR("[Neural] failed to load upscaler compute shaders");
			return;
		}
		if (!upCs->IsReady() || !warpCs->IsReady() || !convCs->IsReady() || !addCs->IsReady() || !convAddCs->IsReady() ||
		    !convPairCs->IsReady())
		{
			return; // async compile; retry next frame
		}

		const auto makePipe = [](const Ref<Shader>& cs, const char* name)
		{
			PipelineDesc p{};
			p.Type = PipelineType::Compute;
			p.Shader = cs;
			p.DebugName = name;
			return Pipeline::Create(p);
		};
		m_UpsamplePipeline = makePipe(upCs, "NeuralUpsamplePipeline");
		m_WarpPipeline = makePipe(warpCs, "NeuralWarpHistoryPipeline");
		m_ConvPipeline = makePipe(convCs, "NeuralConvPipeline");
		m_AddPipeline = makePipe(addCs, "NeuralResidualAddPipeline");
		m_ConvAddPipeline = makePipe(convAddCs, "NeuralConvAddPipeline");
		m_ConvPairPipeline = makePipe(convPairCs, "NeuralConvPairPipeline");

		SamplerDesc sd{};
		sd.MinFilter = Filter::Linear;
		sd.MagFilter = Filter::Linear;
		sd.AddressU = SamplerAddressMode::ClampToEdge;
		sd.AddressV = SamplerAddressMode::ClampToEdge;
		sd.AddressW = SamplerAddressMode::ClampToEdge;
		sd.EnableAnisotropy = false;
		sd.DebugName = "NeuralLinearClamp";
		m_LinearClamp = Sampler::Create(sd);
	}

	void NeuralUpscalePass::EnsureModel()
	{
		if (!m_ModelDirty)
		{
			return;
		}
		m_ModelDirty = false;
		m_PairWarned = false;

		// The active feature-input width: temporal (8) runs the warp stage and feeds an 8-ch first layer; spatial
		// (3) is the #47 path. The identity fallback is built at this width; a trained model must match it.
		const uint32_t inChannels = m_Temporal ? kTemporalInChannels : kSpatialInChannels;

		if (m_WeightsPath.empty() || !Neural::LoadModel(m_WeightsPath, m_Model))
		{
			if (!m_WeightsPath.empty())
			{
				SS_CORE_WARN("[Neural] could not load '{}'; using identity refiner", m_WeightsPath);
			}
			m_Model = Neural::MakeIdentityRefiner(inChannels);
		}
		else if (!m_Model.Layers.empty() && m_Model.Layers.front().InChannels != inChannels)
		{
			// A trained model whose first-layer width disagrees with the active path would read uninitialized
			// feature channels (temporal model on the spatial path, or vice versa). Fail loud and fall back to
			// the matching identity so the frame is still valid (== bilinear) instead of silently garbage.
			SS_CORE_ERROR("[Neural] model '{}' expects {}-ch input but the {} path feeds {} ch; using identity",
			              m_WeightsPath, m_Model.Layers.front().InChannels, m_Temporal ? "temporal" : "spatial", inChannels);
			m_Model = Neural::MakeIdentityRefiner(inChannels);
		}

		const std::vector<float> packed = m_Model.PackWeights();
		m_LayerOffsets = m_Model.LayerFloatOffsets();
		// fp16 weights (# fp16 inference): when the device supports it, pack the weight buffer to half precision
		// so the conv's element type (StructuredBuffer<float16_t> under SS_FP16) matches AND the dominant global
		// load (weights, read OutC*InC*K*K times/pixel) is halved. Offsets are ELEMENT indices, unchanged. Accum
		// stays fp32 in-shader, so accuracy holds. Non-fp16 devices keep the fp32 buffer + fp32 shader path.
		m_Fp16Weights = Renderer::IsFloat16Supported();
		if (m_Fp16Weights)
		{
			std::vector<uint16_t> half(packed.size());
			for (size_t i = 0; i < packed.size(); ++i)
			{
				half[i] = glm::packHalf1x16(packed[i]);
			}
			m_Weights = Buffer::Create(half.size() * sizeof(uint16_t), BufferUsage::Storage, half.data(), false, "NeuralWeights");
		}
		else
		{
			m_Weights = Buffer::Create(packed.size() * sizeof(float), BufferUsage::Storage, packed.data(), false, "NeuralWeights");
		}

		// Widest layer's channel count sizes the feature buffers (both ping-pong halves must hold any layer's
		// output). Include the input feature width (3 or 8) too.
		m_MaxChannels = inChannels;
		for (const Neural::ConvLayer& l : m_Model.Layers)
		{
			m_MaxChannels = std::max(m_MaxChannels, std::max(l.InChannels, l.OutChannels));
		}

		m_Width = 0; // force feature-buffer reallocation (channel count may have changed)
	}

	void NeuralUpscalePass::EnsureSizedResources(const uint32_t w, const uint32_t h)
	{
		const uint32_t frames = Renderer::GetFramesInFlight();
		if (m_Width == w && m_Height == h && m_Output.size() == frames)
		{
			return;
		}
		// Prior frames may still reference the old buffers, output texture and cached sets; they retire through
		// the deferred queues when the references below drop, so no drain is needed. The cached sets are dropped
		// first because they bind the old output view.
		for (auto& slot : m_DispatchSlots)
		{
			slot.clear();
		}
		m_Width = w;
		m_Height = h;

		// One set of feature buffers + output per frame-in-flight: two frames overlap on the GPU, and the
		// intra-command-buffer barriers don't order writes across frames, so sharing a single set lets frame
		// N+1's upsample clobber frame N's data while frame N is still reading — a nondeterministic corruption.
		const size_t featureBytes = static_cast<size_t>(m_MaxChannels) * w * h * sizeof(float);
		m_FeatureBase.resize(frames);
		m_FeatureA.resize(frames);
		m_FeatureB.resize(frames);
		m_Output.resize(frames);
		m_OutputView.resize(frames);
		for (uint32_t i = 0; i < frames; ++i)
		{
			m_FeatureBase[i] = Buffer::Create(featureBytes, BufferUsage::Storage, nullptr, false, "NeuralFeatureBase");
			m_FeatureA[i] = Buffer::Create(featureBytes, BufferUsage::Storage, nullptr, false, "NeuralFeatureA");
			m_FeatureB[i] = Buffer::Create(featureBytes, BufferUsage::Storage, nullptr, false, "NeuralFeatureB");

			TextureDesc od{};
			od.Dimension = TextureDimension::Texture2D;
			od.Format = PixelFormat::RGBA16_SFloat; // matches the scene color format tonemap expects
			od.Usage = TextureUsage::Sampled | TextureUsage::Storage;
			od.Width = w;
			od.Height = h;
			od.DebugName = "NeuralUpscaleOut";
			m_Output[i] = Texture::Create(od);
			m_OutputView[i] = m_Output[i]->GetDefaultView();
		}
	}

	bool NeuralUpscalePass::PrepareResources(const uint32_t outWidth, const uint32_t outHeight)
	{
		if (outWidth == 0 || outHeight == 0)
		{
			return false;
		}
		EnsurePipelines();
		if (!m_ConvPipeline)
		{
			return false; // shaders still compiling (async)
		}
		EnsureModel();
		EnsureSizedResources(outWidth, outHeight); // build-time only
		return !m_Output.empty();
	}

	void NeuralUpscalePass::Infer(const Ref<CommandContext>& ctx, const uint32_t frameIndex, const Ref<TextureView>& lowResColor,
	                              const uint32_t outWidth, const uint32_t outHeight, const Ref<TextureView>& prevHistory,
	                              const Ref<TextureView>& velocity, const bool historyValid)
	{
		if (!ctx || !lowResColor || outWidth == 0 || outHeight == 0 || frameIndex >= m_Output.size())
		{
			return; // PrepareResources not yet successful; caller falls back to bilinear
		}

		// Temporal path: the warp stage is the ONLY writer of feature channels 3..7, so on m_Temporal it MUST run
		// or the conv reads uninitialized memory. RenderSystem always supplies both views (the history + velocity
		// targets are allocated up front); historyValid=false on the first frame makes the warp write zeros
		// instead of sampling garbage. If a view is somehow missing on the temporal path, fail loud — better than
		// silent NaN from 0*uninitialized in the identity model.
		const bool runWarp = m_Temporal && m_WarpPipeline && prevHistory && velocity;
		if (m_Temporal && !runWarp)
		{
			SS_CORE_ERROR("[Neural] temporal Infer missing warp inputs (prevHistory/velocity); output undefined");
		}

		// This frame's own resource slot (feature buffers + output) — never shared with the other in-flight
		// frame, so the two submissions can't race on the same memory. RenderSystem repoints tonemap at the same
		// slot via OutputView(frameIndex) at build time, so the output written here is exactly what's sampled.
		const Ref<Buffer>& featBase = m_FeatureBase[frameIndex];
		const Ref<Buffer>& featA = m_FeatureA[frameIndex];
		const Ref<Buffer>& featB = m_FeatureB[frameIndex];
		const Ref<Texture>& output = m_Output[frameIndex];
		const Ref<TextureView>& outputView = m_OutputView[frameIndex];

		// This slot's previous submission retired `framesInFlight` frames ago, so its sets and UBOs are
		// rewritten in place (SetData + descriptor update) instead of being recreated. Rewriting an
		// in-flight slot would race the GPU.
		const uint32_t frames = Renderer::GetFramesInFlight();
		if (m_DispatchSlots.size() != frames)
		{
			m_DispatchSlots.assign(frames, {});
		}
		std::vector<DispatchResources>& slot = m_DispatchSlots[frameIndex];
		size_t dispatchCursor = 0;

		const auto acquire = [&](const Ref<Pipeline>& pipe, const void* cbData, const size_t cbSize, const char* name) -> DispatchResources&
		{
			if (dispatchCursor == slot.size())
			{
				slot.emplace_back();
			}
			DispatchResources& d = slot[dispatchCursor++];
			if (d.Owner != pipe.get())
			{
				const auto& layouts = pipe->GetSetLayouts();
				SS_CORE_ASSERT(!layouts.empty() && layouts[0], "[Neural] pipeline missing set 0 layout");
				d.Owner = pipe.get();
				d.Ubo = Buffer::Create(cbSize, BufferUsage::Uniform, cbData, true, name);
				d.Set = DescriptorSet::Create(layouts[0], {});
			}
			else
			{
				d.Ubo->SetData(cbData, cbSize);
			}
			return d;
		};

		const glm::uvec2 outSize{outWidth, outHeight};
		const uint32_t gx = (outWidth + kGroup - 1) / kGroup;
		const uint32_t gy = (outHeight + kGroup - 1) / kGroup;
		const size_t featureBytes = static_cast<size_t>(m_MaxChannels) * outWidth * outHeight * sizeof(float);

		// ---- Stage 1: bilinear-upsample LR into FeatureBase (the residual skip connection, channels 0..2) ----
		{
			SizeCB cb{};
			cb.OutSize = outSize;
			DispatchResources& res = acquire(m_UpsamplePipeline, &cb, sizeof(SizeCB), "NeuralUpsampleCB");
			const Ref<Buffer>& ubo = res.Ubo;
			const Ref<DescriptorSet>& set = res.Set;
			set->SetTexture(0, lowResColor);
			set->SetSampler(1, m_LinearClamp);
			set->SetBuffer(2, {.Buffer = featBase, .Offset = 0, .Range = featureBytes});
			set->SetBuffer(3, {.Buffer = ubo, .Offset = 0, .Range = sizeof(SizeCB)});
			set->Commit();

			ctx->BindPipeline(m_UpsamplePipeline);
			ctx->BindDescriptorSet(set, 0);
			ctx->Dispatch(gx, gy, 1);
		}

		// ---- Stage 1b (temporal only): warp previous output by motion vectors into feature channels 3..5, and
		// write the motion vector into 6..7. Same OutMap buffer as the upsample stage (writes disjoint channels),
		// so no barrier is needed between them — both are pure writes to different regions, read together by the
		// first conv (the barrier before conv layer 0 orders both against it).
		if (runWarp)
		{
			WarpCB cb{};
			cb.OutSize = outSize;
			cb.HistoryValid = historyValid ? 1u : 0u;
			DispatchResources& res = acquire(m_WarpPipeline, &cb, sizeof(WarpCB), "NeuralWarpCB");
			const Ref<Buffer>& ubo = res.Ubo;
			const Ref<DescriptorSet>& set = res.Set;
			set->SetTexture(0, prevHistory);
			set->SetTexture(1, velocity);
			set->SetSampler(2, m_LinearClamp);
			set->SetBuffer(3, {.Buffer = featBase, .Offset = 0, .Range = featureBytes});
			set->SetBuffer(4, {.Buffer = ubo, .Offset = 0, .Range = sizeof(WarpCB)});
			set->Commit();

			ctx->BindPipeline(m_WarpPipeline);
			ctx->BindDescriptorSet(set, 0);
			ctx->Dispatch(gx, gy, 1);
		}

		// ---- Stage 2: conv stack. Layer 0 reads the base; later layers ping-pong A<->B. The base buffer stays
		// untouched for the residual add. `cur` is the input to the next layer, `next` its output.
		Ref<Buffer> cur = featBase;
		Ref<Buffer> next = featA;
		Ref<Buffer> other = featB; // the free scratch not currently cur/next
		// The fused tail replaces the last conv and the residual add; it needs the 3-channel residual.
		const bool fuseTail = m_FuseTail && m_ConvAddPipeline && !m_Model.Layers.empty() && m_Model.Layers.back().OutChannels == 3;
		const size_t convCount = fuseTail ? m_Model.Layers.size() - 1 : m_Model.Layers.size();
		const std::optional<size_t> pair = EligiblePair();
		for (size_t i = 0; i < convCount; ++i)
		{
			const Neural::ConvLayer& l = m_Model.Layers[i];

			// The previous stage (upsample, or the prior conv) wrote `cur`; gate this layer's reads behind it.
			ctx->BarrierComputeStorage();

			if (pair == i)
			{
				const Neural::ConvLayer& second = m_Model.Layers[i + 1];
				const size_t firstWeights = static_cast<size_t>(l.OutChannels) * l.InChannels * l.KernelSize * l.KernelSize;
				const size_t secondWeights = static_cast<size_t>(second.OutChannels) * second.InChannels * second.KernelSize * second.KernelSize;
				PairCB cb{};
				cb.Size = outSize;
				cb.InChannels = l.InChannels;
				cb.MidChannels = l.OutChannels;
				cb.OutChannels = second.OutChannels;
				cb.FirstKernel = l.KernelSize;
				cb.FirstActivation = static_cast<uint32_t>(l.Act);
				cb.FirstWeightOffset = static_cast<uint32_t>(m_LayerOffsets[i]);
				cb.FirstBiasOffset = static_cast<uint32_t>(m_LayerOffsets[i] + firstWeights);
				cb.SecondKernel = second.KernelSize;
				cb.SecondActivation = static_cast<uint32_t>(second.Act);
				cb.SecondWeightOffset = static_cast<uint32_t>(m_LayerOffsets[i + 1]);
				cb.SecondBiasOffset = static_cast<uint32_t>(m_LayerOffsets[i + 1] + secondWeights);
				DispatchResources& res = acquire(m_ConvPairPipeline, &cb, sizeof(PairCB), "NeuralConvPairCB");
				const Ref<Buffer>& ubo = res.Ubo;
				const Ref<DescriptorSet>& set = res.Set;
				set->SetBuffer(0, {.Buffer = cur, .Offset = 0, .Range = featureBytes});
				set->SetBuffer(1, {.Buffer = m_Weights, .Offset = 0, .Range = m_Weights->GetSize()});
				set->SetBuffer(2, {.Buffer = next, .Offset = 0, .Range = featureBytes});
				set->SetBuffer(3, {.Buffer = ubo, .Offset = 0, .Range = sizeof(PairCB)});
				set->Commit();

				ctx->BindPipeline(m_ConvPairPipeline);
				ctx->BindDescriptorSet(set, 0);
				ctx->Dispatch(gx, gy, 1);
				++i; // the second layer ran here
			}
			else
			{
				ConvCB cb{};
				cb.Size = outSize;
				cb.InChannels = l.InChannels;
				cb.OutChannels = l.OutChannels;
				cb.KernelSize = l.KernelSize;
				cb.Activation = static_cast<uint32_t>(l.Act);
				// Global float offsets into the shared weights buffer: this layer's weights begin at LayerOffsets[i];
				// its bias block follows immediately after (weightCount floats later). The shader adds WeightOffset
				// to its layer-local weight index.
				const size_t weightCount = static_cast<size_t>(l.OutChannels) * l.InChannels * l.KernelSize * l.KernelSize;
				cb.WeightOffset = static_cast<uint32_t>(m_LayerOffsets[i]);
				cb.BiasOffset = static_cast<uint32_t>(m_LayerOffsets[i] + weightCount);
				DispatchResources& res = acquire(m_ConvPipeline, &cb, sizeof(ConvCB), "NeuralConvCB");
				const Ref<Buffer>& ubo = res.Ubo;
				const Ref<DescriptorSet>& set = res.Set;
				set->SetBuffer(0, {.Buffer = cur, .Offset = 0, .Range = featureBytes});
				set->SetBuffer(1, {.Buffer = m_Weights, .Offset = 0, .Range = m_Weights->GetSize()});
				set->SetBuffer(2, {.Buffer = next, .Offset = 0, .Range = featureBytes});
				set->SetBuffer(3, {.Buffer = ubo, .Offset = 0, .Range = sizeof(ConvCB)});
				set->Commit();

				ctx->BindPipeline(m_ConvPipeline);
				ctx->BindDescriptorSet(set, 0);
				ctx->Dispatch(gx, gy, 1);
			}

			// Ping-pong: this layer's output becomes the next layer's input; the buffer just consumed (unless it
			// was the base) frees up as the next output. After layer 0, cur=Base must NOT be reused, so the pair
			// settles onto {A,B}.
			const Ref<Buffer> producedInto = next;
			next = (cur == featBase) ? other : cur; // free scratch to write next
			cur = producedInto;
		}

		// ---- Stage 3: output = base + residual (cur holds the last conv output, or the fused tail's input). ----
		ctx->BarrierComputeStorage();
		// The output texture is bound as a storage image (RWTexture2D); move it to GENERAL first. The descriptor
		// records the expected GENERAL layout but does not itself transition the image, so do it explicitly
		// (first frame it's UNDEFINED; later frames it's SHADER_READ from the prior frame's end-of-Infer).
		ctx->TransitionToStorage(output);
		if (fuseTail)
		{
			const Neural::ConvLayer& l = m_Model.Layers.back();
			ConvCB cb{};
			cb.Size = outSize;
			cb.InChannels = l.InChannels;
			cb.OutChannels = l.OutChannels;
			cb.KernelSize = l.KernelSize;
			cb.Activation = static_cast<uint32_t>(l.Act);
			const size_t weightCount = static_cast<size_t>(l.OutChannels) * l.InChannels * l.KernelSize * l.KernelSize;
			cb.WeightOffset = static_cast<uint32_t>(m_LayerOffsets.back());
			cb.BiasOffset = static_cast<uint32_t>(m_LayerOffsets.back() + weightCount);
			DispatchResources& res = acquire(m_ConvAddPipeline, &cb, sizeof(ConvCB), "NeuralConvAddCB");
			const Ref<Buffer>& ubo = res.Ubo;
			const Ref<DescriptorSet>& set = res.Set;
			set->SetBuffer(0, {.Buffer = cur, .Offset = 0, .Range = featureBytes});
			set->SetBuffer(1, {.Buffer = m_Weights, .Offset = 0, .Range = m_Weights->GetSize()});
			set->SetTexture(2, outputView);
			set->SetBuffer(3, {.Buffer = ubo, .Offset = 0, .Range = sizeof(ConvCB)});
			set->SetBuffer(4, {.Buffer = featBase, .Offset = 0, .Range = featureBytes});
			set->Commit();

			ctx->BindPipeline(m_ConvAddPipeline);
			ctx->BindDescriptorSet(set, 0);
			ctx->Dispatch(gx, gy, 1);
		}
		else
		{
			SizeCB cb{};
			cb.OutSize = outSize;
			DispatchResources& res = acquire(m_AddPipeline, &cb, sizeof(SizeCB), "NeuralAddCB");
			const Ref<Buffer>& ubo = res.Ubo;
			const Ref<DescriptorSet>& set = res.Set;
			set->SetBuffer(0, {.Buffer = featBase, .Offset = 0, .Range = featureBytes});
			set->SetBuffer(1, {.Buffer = cur, .Offset = 0, .Range = featureBytes});
			set->SetTexture(2, outputView);
			set->SetBuffer(3, {.Buffer = ubo, .Offset = 0, .Range = sizeof(SizeCB)});
			set->Commit();

			ctx->BindPipeline(m_AddPipeline);
			ctx->BindDescriptorSet(set, 0);
			ctx->Dispatch(gx, gy, 1);
		}

		// The residual-add wrote the output as a storage image (GENERAL). Tonemap SAMPLES it next, so leave it
		// in SHADER_READ — and this updates the tracked layout so the graph's later Sampled read is a correct
		// no-op (the write-before-read visibility is covered by the storage-write access in the transition's
		// src scope). Without this the output stays GENERAL and the sampling draw hits a layout-mismatch error.
		ctx->TransitionToSampled(output);
	}
}
