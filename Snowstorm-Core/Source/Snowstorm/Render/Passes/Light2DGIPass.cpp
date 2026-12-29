#include "Light2DGIPass.hpp"

#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Render/CommandContext.hpp"
#include "Snowstorm/Render/Light2DRadiance.hpp"
#include "Snowstorm/Render/RenderGraph.hpp"
#include "Snowstorm/Render/RenderTarget.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Service/ServiceManager.hpp"

namespace Snowstorm
{
	namespace
	{
		constexpr PixelFormat kRadianceFormat = PixelFormat::RGBA16_SFloat;
		// Seed positions are pixel coordinates, which fp16 holds exactly only to 2048.
		constexpr PixelFormat kFieldFormat = PixelFormat::RGBA32_SFloat;
		constexpr PixelFormat kLightFormat = PixelFormat::RGBA16_SFloat; // Light2DPass's buffer

		// Mirrors FloodPush in Radiance2DFlood.frag.hlsl.
		struct FloodPush
		{
			uint32_t Source;
			uint32_t Step;
			glm::uvec2 Size;
		};

		// Mirrors TracePush in Radiance2DTrace.frag.hlsl.
		struct TracePush
		{
			uint32_t Radiance;
			uint32_t Field;
			uint32_t Rays;
			float Intensity;
			glm::uvec2 Size;
		};

		Ref<TextureView> CreateBuffer(const PixelFormat format, const uint32_t width, const uint32_t height,
		                              const char* name)
		{
			TextureDesc desc{};
			desc.Dimension = TextureDimension::Texture2D;
			desc.Format = format;
			desc.Usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
			desc.Width = width;
			desc.Height = height;
			desc.DebugName = name;
			const Ref<Texture> texture = Texture::Create(desc);
			return TextureView::Create(texture, MakeFullViewDesc(desc));
		}

		Ref<RenderTarget> TargetOver(const Ref<TextureView>& view, const RenderTargetLoadOp load)
		{
			RenderTargetAttachment color{};
			color.View = view;
			color.ClearColor = glm::vec4(0.0f);
			color.LoadOp = load;
			RenderTargetDesc desc{};
			desc.Width = view->GetTexture()->GetWidth();
			desc.Height = view->GetTexture()->GetHeight();
			desc.ColorAttachments = {color};
			return RenderTarget::Create(desc);
		}

		Ref<Pipeline> CreateFullscreenPipeline(const char* fragment, const PixelFormat format, const uint32_t pushSize,
		                                       const bool additive, const char* name)
		{
			Ref<Shader> shader = Application::Get().GetServiceManager().GetService<ShaderLibrary>().Load(
			    "Engine/Shaders/Radiance2D.vert.hlsl", fragment);
			SS_CORE_ASSERT(shader, "Failed to load a Radiance2D shader");
			if (!shader->IsReady())
			{
				return nullptr; // async compile; the next frame retries
			}

			PipelineDesc p{};
			p.Type = PipelineType::Graphics;
			p.Shader = shader;
			p.ColorFormats = {format};
			p.DepthFormat = PixelFormat::Unknown;
			p.Raster.Cull = CullMode::None;
			p.DepthStencil.EnableDepthTest = false;
			p.DepthStencil.EnableDepthWrite = false;
			p.Blend.Attachments = {{.EnableBlend = additive, .KeepDestinationAlpha = additive, .Additive = additive}};
			p.PushConstants = {{.Offset = 0, .Size = pushSize, .Stages = ShaderStage::Fragment}};
			p.DebugName = name;
			return Pipeline::Create(p);
		}

		template <typename Push>
		void DrawFullscreen(CommandContext& ctx, const Ref<Pipeline>& pipeline, const Push& push)
		{
			ctx.BindPipeline(pipeline);
			ctx.BindGlobalResources();
			ctx.PushConstants(&push, sizeof(push));
			ctx.Draw(3, 1, 0);
		}
	}

	bool Light2DGIPass::EnsurePipelines()
	{
		if (!m_Flood)
		{
			m_Flood = CreateFullscreenPipeline("Engine/Shaders/Radiance2DFlood.frag.hlsl", kFieldFormat,
			                                   sizeof(FloodPush), false, "Radiance2DFloodPipeline");
		}
		if (!m_Trace)
		{
			m_Trace = CreateFullscreenPipeline("Engine/Shaders/Radiance2DTrace.frag.hlsl", kLightFormat,
			                                   sizeof(TracePush), true, "Radiance2DTracePipeline");
		}
		return m_Flood && m_Trace;
	}

	void Light2DGIPass::AddToGraph(RenderGraph& graph, const std::string& viewport, SpritePass& sprites,
	                               const SpritePass::Batch batch, const uint32_t frameIndex,
	                               const uint64_t frameCounter, const glm::mat4& viewProjection,
	                               const Ref<TextureView>& lightBuffer, const Settings settings)
	{
		if (batch.Count == 0 || !EnsurePipelines())
		{
			return; // nothing emits or blocks, so there is no light to add
		}

		const uint32_t width = lightBuffer->GetTexture()->GetWidth();
		const uint32_t height = lightBuffer->GetTexture()->GetHeight();
		Buffers& buffers = m_Buffers[viewport];
		if (!buffers.Radiance || buffers.Radiance->GetTexture()->GetWidth() != width ||
		    buffers.Radiance->GetTexture()->GetHeight() != height)
		{
			buffers.Radiance = CreateBuffer(kRadianceFormat, width, height, "Radiance2D_Color");
			buffers.Field[0] = CreateBuffer(kFieldFormat, width, height, "Radiance2D_Field0");
			buffers.Field[1] = CreateBuffer(kFieldFormat, width, height, "Radiance2D_Field1");
		}

		graph.AddPass({.Name = "Radiance2D" + viewport,
		               .Target = TargetOver(buffers.Radiance, RenderTargetLoadOp::Clear),
		               .Execute = [&sprites, frameIndex, frameCounter, viewProjection, batch](CommandContext& c)
		               {
			               sprites.DrawRadiance(c, frameIndex, frameCounter, viewProjection, batch, kRadianceFormat);
		               }});

		// The seed pass, then one pass per jump, each reading what the one before wrote.
		std::vector<uint32_t> steps = JumpFloodSteps(width, height);
		steps.insert(steps.begin(), 0u);
		Ref<TextureView> source = buffers.Radiance;
		for (size_t i = 0; i < steps.size(); ++i)
		{
			const Ref<TextureView>& destination = buffers.Field[i % 2];
			const FloodPush push{source->GetGlobalBindlessIndex(), steps[i], {width, height}};
			graph.AddPass({.Name = "Radiance2DFlood" + std::to_string(i) + viewport,
			               .Target = TargetOver(destination, RenderTargetLoadOp::Clear),
			               .Reads = {{source->GetTexture(), RenderGraph::AccessState::Sampled}},
			               .Execute = [this, push](CommandContext& c)
			               { DrawFullscreen(c, m_Flood, push); }});
			source = destination;
		}

		const TracePush push{buffers.Radiance->GetGlobalBindlessIndex(), source->GetGlobalBindlessIndex(), settings.Rays, settings.Intensity, {width, height}};
		graph.AddPass({.Name = "Radiance2DTrace" + viewport,
		               .Target = TargetOver(lightBuffer, RenderTargetLoadOp::Load),
		               .Reads = {{buffers.Radiance->GetTexture(), RenderGraph::AccessState::Sampled},
		                         {source->GetTexture(), RenderGraph::AccessState::Sampled}},
		               .Execute = [this, push](CommandContext& c)
		               { DrawFullscreen(c, m_Trace, push); }});
	}
}
