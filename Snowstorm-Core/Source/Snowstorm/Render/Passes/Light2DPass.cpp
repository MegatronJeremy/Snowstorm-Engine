#include "Light2DPass.hpp"

#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Render/CommandContext.hpp"
#include "Snowstorm/Render/RenderGraph.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Service/ServiceManager.hpp"

#include <algorithm>
#include <bit>

namespace Snowstorm
{
	namespace
	{
		// Bindings in Light2D.vert.hlsl, set 1.
		constexpr uint32_t kSetIndex = 1;
		constexpr uint32_t kInstanceBinding = 0;

		// Ambient sums and overlapping lights pass 1, so the buffer is float.
		constexpr PixelFormat kBufferFormat = PixelFormat::RGBA16_SFloat;

		// Mirrors Light2DPush in Light2D.vert.hlsl.
		struct Light2DPush
		{
			glm::mat4 ViewProjection;
			uint32_t BaseInstance;
		};

		Ref<TextureView> CreateLightBuffer(const uint32_t width, const uint32_t height)
		{
			TextureDesc desc{};
			desc.Dimension = TextureDimension::Texture2D;
			desc.Format = kBufferFormat;
			desc.Usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
			desc.Width = width;
			desc.Height = height;
			desc.DebugName = "Lights2D_Color";
			const Ref<Texture> texture = Texture::Create(desc);
			return TextureView::Create(texture, MakeFullViewDesc(desc));
		}
	}

	Ref<Texture> Light2DPass::AddToGraph(RenderGraph& graph, const std::string& viewport, const uint32_t frameIndex,
	                                     const uint64_t frameCounter, const glm::mat4& viewProjection,
	                                     const Light2DFrame& lights, const uint32_t width, const uint32_t height)
	{
		Ref<TextureView>& view = m_Buffers[viewport];
		if (!view || view->GetTexture()->GetWidth() != width || view->GetTexture()->GetHeight() != height)
		{
			view = CreateLightBuffer(width, height);
		}

		if (m_StagedFrame != frameCounter)
		{
			m_Staged.clear();
			m_StagedFrame = frameCounter;
		}
		const auto first = static_cast<uint32_t>(m_Staged.size());
		const std::vector<Light2DInstance> instances = BuildLight2DInstances(lights.Points);
		const auto count = static_cast<uint32_t>(instances.size());
		m_Staged.insert(m_Staged.end(), instances.begin(), instances.end());

		// The clear is the ambient term, so a new target object each frame, as the Sprites pass does.
		RenderTargetAttachment color{};
		color.View = view;
		color.ClearColor = glm::vec4(lights.Ambient, 1.0f);
		color.LoadOp = RenderTargetLoadOp::Clear;
		RenderTargetDesc desc{};
		desc.Width = width;
		desc.Height = height;
		desc.ColorAttachments = {color};

		graph.AddPass({.Name = "Lights2D" + viewport,
		               .Target = RenderTarget::Create(desc),
		               .Execute = [this, frameIndex, frameCounter, viewProjection, first, count](CommandContext& c)
		               {
			               if (count == 0)
			               {
				               return; // ambient only: the clear is the whole pass
			               }
			               EnsurePipeline();
			               if (!m_Pipeline)
			               {
				               return;
			               }
			               if (m_UploadedFrame != frameCounter)
			               {
				               Upload(frameIndex);
				               m_UploadedFrame = frameCounter;
			               }
			               Draw(c, frameIndex, viewProjection, first, count);
		               }});
		return view->GetTexture();
	}

	uint32_t Light2DPass::GetBindlessIndex(const std::string& viewport) const
	{
		return m_Buffers.at(viewport)->GetGlobalBindlessIndex();
	}

	void Light2DPass::EnsurePipeline()
	{
		if (m_Pipeline)
		{
			return;
		}

		Ref<Shader> shader = Application::Get().GetServiceManager().GetService<ShaderLibrary>().Load(
		    "Engine/Shaders/Light2D.vert.hlsl", "Engine/Shaders/Light2D.frag.hlsl");
		SS_CORE_ASSERT(shader, "Failed to load Light2D shader");
		if (!shader->IsReady())
		{
			return; // async compile; the next frame retries
		}

		PipelineDesc p{};
		p.Type = PipelineType::Graphics;
		p.Shader = shader;
		p.ColorFormats = {kBufferFormat};
		p.DepthFormat = PixelFormat::Unknown;
		p.Raster.Cull = CullMode::None;
		p.DepthStencil.EnableDepthTest = false;
		p.DepthStencil.EnableDepthWrite = false;
		p.Blend.Attachments = {{.EnableBlend = true, .KeepDestinationAlpha = true, .Additive = true}};
		p.PushConstants = {{.Offset = 0, .Size = sizeof(Light2DPush), .Stages = ShaderStage::Vertex}};
		p.DebugName = "Light2DPipeline";

		m_Pipeline = Pipeline::Create(p);
		SS_CORE_ASSERT(m_Pipeline, "Failed to create Light2D pipeline");
	}

	void Light2DPass::Upload(const uint32_t frameIndex)
	{
		const uint32_t frames = Renderer::GetFramesInFlight();
		m_InstanceBuffers.resize(std::max<size_t>(m_InstanceBuffers.size(), frames));
		m_Sets.resize(std::max<size_t>(m_Sets.size(), frames));

		const size_t bytes = m_Staged.size() * sizeof(Light2DInstance);
		Ref<Buffer>& buffer = m_InstanceBuffers[frameIndex];
		if (!buffer || buffer->GetSize() < bytes)
		{
			const size_t capacity = std::bit_ceil(std::max<size_t>(bytes, 64 * sizeof(Light2DInstance)));
			buffer = Buffer::Create(capacity, BufferUsage::Storage, nullptr, true, "Light2DInstances");
			m_Sets[frameIndex].reset();
		}
		buffer->SetData(m_Staged.data(), bytes);

		if (!m_Sets[frameIndex])
		{
			const auto& layouts = m_Pipeline->GetSetLayouts();
			SS_CORE_ASSERT(layouts.size() > kSetIndex && layouts[kSetIndex], "Light2D pipeline missing set 1 layout");
			DescriptorSetDesc desc{};
			desc.DebugName = "Light2D_Set1";
			m_Sets[frameIndex] = DescriptorSet::Create(layouts[kSetIndex], desc);
			m_Sets[frameIndex]->SetBuffer(kInstanceBinding, {.Buffer = buffer});
			m_Sets[frameIndex]->Commit();
		}
	}

	void Light2DPass::Draw(CommandContext& ctx, const uint32_t frameIndex, const glm::mat4& viewProjection,
	                       const uint32_t first, const uint32_t count)
	{
		const Light2DPush push{viewProjection, first};
		ctx.BindPipeline(m_Pipeline);
		ctx.BindDescriptorSet(m_Sets[frameIndex], kSetIndex);
		ctx.PushConstants(&push, sizeof(push));
		ctx.Draw(6, count, 0);
	}
}
