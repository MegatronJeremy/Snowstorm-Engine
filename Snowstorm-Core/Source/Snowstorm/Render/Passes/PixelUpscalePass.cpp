#include "PixelUpscalePass.hpp"

#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Render/CommandContext.hpp"
#include "Snowstorm/Render/RenderGraph.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/RendererUtils.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Service/ServiceManager.hpp"

#include <glm/glm.hpp>

#include <algorithm>

namespace Snowstorm
{
	namespace
	{
		// Set 1, bound high to dodge the material bindings Fullscreen.vert.hlsl drags in via Engine.hlsli.
		constexpr uint32_t kSetIndex = 1;
		constexpr uint32_t kTexBinding = 4;

		// Mirrors PixelUpscalePush in PixelUpscale.frag.hlsl.
		struct PixelUpscalePush
		{
			glm::ivec2 Offset;
			glm::ivec2 Size;
			int32_t Scale;
		};
	}

	Ref<RenderTarget> PixelUpscalePass::EnsureTarget(const std::string& viewport, const uint32_t width,
	                                                 const uint32_t height)
	{
		View& view = m_Views[viewport];
		if (!view.Source || view.Source->GetWidth() != width || view.Source->GetHeight() != height)
		{
			// The present format, so a texel survives the copy bit for bit.
			view.Source = CreatePresentTarget(width, height, "PixelPerfect");
			view.Sets.clear(); // they bind the old image
		}
		return view.Source;
	}

	void PixelUpscalePass::EnsurePipeline(const PixelFormat colorFormat)
	{
		if (m_Pipeline && m_ColorFormat == colorFormat)
		{
			return;
		}

		Ref<Shader> shader = Application::Get().GetServiceManager().GetService<ShaderLibrary>().Load(
		    "Engine/Shaders/Fullscreen.vert.hlsl", "Engine/Shaders/PixelUpscale.frag.hlsl");
		SS_CORE_ASSERT(shader, "Failed to load PixelUpscale shader");
		if (!shader->IsReady())
		{
			return; // async compile; Draw retries next frame
		}

		PipelineDesc p{};
		p.Type = PipelineType::Graphics;
		p.Shader = shader;
		p.ColorFormats = {colorFormat};
		p.DepthFormat = PixelFormat::Unknown;
		p.Raster.Cull = CullMode::None;
		p.DepthStencil.EnableDepthTest = false;
		p.DepthStencil.EnableDepthWrite = false;
		p.PushConstants = {{.Offset = 0, .Size = sizeof(PixelUpscalePush), .Stages = ShaderStage::Fragment}};
		p.DebugName = "PixelUpscalePipeline";

		m_Pipeline = Pipeline::Create(p);
		SS_CORE_ASSERT(m_Pipeline, "Failed to create PixelUpscale pipeline");
		m_ColorFormat = colorFormat;
		for (auto& [name, view] : m_Views)
		{
			view.Sets.clear(); // built from the old pipeline's layouts
		}
	}

	void PixelUpscalePass::AddToGraph(RenderGraph& graph, const std::string& viewport, const uint32_t frameIndex,
	                                  const PixelPerfectFrame& frame, const Ref<RenderTarget>& present)
	{
		View* view = &m_Views.at(viewport);
		const PixelFormat format = present->GetDesc().ColorAttachments[0].View->GetDesc().Format;
		const PixelFormat colorFormat =
		    format != PixelFormat::Unknown ? format : present->GetDesc().ColorAttachments[0].View->GetTexture()->GetDesc().Format;

		graph.AddPass({.Name = "PixelUpscale" + viewport,
		               .Target = present,
		               .Reads = {{view->Source->GetDesc().ColorAttachments[0].View->GetTexture(), RenderGraph::AccessState::Sampled}},
		               .Execute = [this, view, frameIndex, frame, colorFormat](CommandContext& c)
		               { Draw(c, *view, frameIndex, frame, colorFormat); }});
	}

	void PixelUpscalePass::Draw(CommandContext& ctx, View& view, const uint32_t frameIndex,
	                            const PixelPerfectFrame& frame, const PixelFormat colorFormat)
	{
		EnsurePipeline(colorFormat);
		if (!m_Pipeline)
		{
			return;
		}

		view.Sets.resize(std::max<size_t>(view.Sets.size(), Renderer::GetFramesInFlight()));
		Ref<DescriptorSet>& set = view.Sets[frameIndex];
		if (!set)
		{
			const auto& layouts = m_Pipeline->GetSetLayouts();
			SS_CORE_ASSERT(layouts.size() > kSetIndex && layouts[kSetIndex], "PixelUpscale pipeline missing set 1 layout");
			DescriptorSetDesc desc{};
			desc.DebugName = "PixelUpscale_Set1";
			set = DescriptorSet::Create(layouts[kSetIndex], desc);
			set->SetTexture(kTexBinding, view.Source->GetDesc().ColorAttachments[0].View);
			set->Commit();
		}

		const PixelUpscalePush push{{frame.OffsetX, frame.OffsetY},
		                            {static_cast<int>(view.Source->GetWidth()), static_cast<int>(view.Source->GetHeight())},
		                            frame.Scale};
		ctx.BindPipeline(m_Pipeline);
		ctx.BindDescriptorSet(set, kSetIndex);
		ctx.PushConstants(&push, sizeof(push));
		ctx.Draw(3, 1, 0);
	}
}
