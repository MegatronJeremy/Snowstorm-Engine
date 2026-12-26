// Pipeline.hpp
#pragma once

#include "Shader.hpp"
#include "Snowstorm/Core/Base.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "DescriptorSetLayout.hpp"
#include "RenderEnums.hpp"

namespace Snowstorm
{
	enum class PipelineType : uint8_t
	{
		Graphics = 0,
		Compute = 1
	};

	enum class PrimitiveTopology : uint8_t
	{
		TriangleList = 0,
		TriangleStrip,
		LineList,
		LineStrip,
	};

	enum class CullMode : uint8_t
	{
		None = 0,
		Front,
		Back,
	};

	enum class FrontFace : uint8_t
	{
		CounterClockwise = 0,
		Clockwise
	};

	struct PushConstantRangeDesc
	{
		// Byte offset in push constant block
		uint32_t Offset = 0;

		// Byte size of the range
		uint32_t Size = 0;

		// Shader stages that can access this range
		ShaderStage Stages = ShaderStage::AllGraphics;
	};

	// --- Vertex layout (for mesh rendering) ---
	enum class VertexInputRate : uint8_t
	{
		PerVertex = 0,
		PerInstance = 1
	};

	enum class VertexFormat : uint8_t
	{
		Unknown = 0,

		Float,  // 1x32-bit
		Float2, // 2x32-bit
		Float3, // 3x32-bit
		Float4, // 4x32-bit

		UInt, // 1x32-bit
		UInt2,
		UInt3,
		UInt4,

		UByte4_Norm, // e.g. RGBA color packed
	};

	struct VertexAttributeDesc
	{
		// Matches shader `layout(location = X)`
		uint32_t Location = 0;

		VertexFormat Format = VertexFormat::Unknown;

		// Byte offset from the start of the vertex struct
		uint32_t Offset = 0;
	};

	struct VertexBufferLayoutDesc
	{
		// Which binding slot this vertex buffer is bound to (vkCmdBindVertexBuffers(binding, ...))
		uint32_t Binding = 0;

		VertexInputRate InputRate = VertexInputRate::PerVertex;

		// Byte stride of one vertex (sizeof(Vertex))
		uint32_t Stride = 0;

		// Attributes sourced from this binding
		std::vector<VertexAttributeDesc> Attributes;
	};

	struct VertexLayoutDesc
	{
		// Multiple bindings allow interleaved or separate streams (positions in binding0, uvs in binding1, etc.)
		std::vector<VertexBufferLayoutDesc> Buffers;

		[[nodiscard]] bool IsEmpty() const { return Buffers.empty(); }
	};

	struct PipelineDepthStencilState
	{
		bool EnableDepthTest = false;
		bool EnableDepthWrite = false;
		CompareOp DepthCompare = CompareOp::LessOrEqual;

		bool EnableStencil = false;
	};

	struct PipelineRasterState
	{
		PrimitiveTopology Topology = PrimitiveTopology::TriangleList;
		CullMode Cull = CullMode::Back;
		FrontFace Front = FrontFace::Clockwise;

		bool Wireframe = false;
	};

	struct PipelineBlendAttachment
	{
		bool EnableBlend = false;
		// Colour blends as src-alpha / one-minus-src-alpha; with this set the destination alpha is kept instead of
		// being replaced by the source alpha, so a translucent surface leaves the target's alpha untouched.
		bool KeepDestinationAlpha = false;
		// Colour adds source to destination (one / one), for light accumulation. Needs EnableBlend.
		bool Additive = false;
	};

	struct PipelineBlendState
	{
		std::vector<PipelineBlendAttachment> Attachments;
	};

	struct PipelineDesc
	{
		PipelineType Type = PipelineType::Graphics;

		Ref<Shader> Shader;

		// Mesh input
		VertexLayoutDesc VertexLayout;

		// Dynamic rendering / render target compatibility
		std::vector<PixelFormat> ColorFormats;
		PixelFormat DepthFormat = PixelFormat::Unknown;
		bool HasStencil = false;

		// MSAA: rasterization sample count (1 = no MSAA). Must equal the sample count of every
		// attachment in the render pass this pipeline draws into (Vulkan requirement). Only the
		// forward/sky/depth-prepass pipelines that render into the multisampled scene target set >1.
		uint32_t SampleCount = 1;

		PipelineRasterState Raster{};
		PipelineDepthStencilState DepthStencil{};
		PipelineBlendState Blend{};

		// Push constants (optional)
		std::vector<PushConstantRangeDesc> PushConstants;

		std::string DebugName;
	};

	class Pipeline
	{
	public:
		virtual ~Pipeline() = default;

		[[nodiscard]] virtual const PipelineDesc& GetDesc() const = 0;

		// Modern: pipelines own descriptor set layouts (set 0=material, set 1=frame, etc.)
		[[nodiscard]] virtual const std::vector<Ref<DescriptorSetLayout>>& GetSetLayouts() const = 0;

		// Shader hot-reload: rebuild the backend pipeline object (GPU state + shader modules) in place from
		// GetDesc(), which still references the same Shader — whose SPIR-V has been recompiled on disk. The
		// backend swaps its internal handle, so every holder of this Ref<Pipeline> transparently binds the
		// new pipeline next frame (no re-wiring). Safe only when the shader's descriptor/vertex layout is
		// unchanged; a binding-layout change bumps GetLayoutGeneration() so caches of descriptor sets
		// allocated from the old set layouts can evict them. See ShaderReloadSystem.
		virtual void Reload() {}

		// Increments whenever a rebuild changed the reflected descriptor/push-constant layout.
		[[nodiscard]] virtual uint64_t GetLayoutGeneration() const { return 0; }

		// Live MSAA: rebuild the backend pipeline in place at a new rasterization sample count (updates the
		// desc + swaps the internal handle, like Reload). No-op if unchanged or on pipeline types without
		// multisample state (compute). Only the scene-target graphics pipelines (material + sky) are switched,
		// coordinated with the scene target reallocation, when render.msaa changes. Caller ensures GPU idle.
		virtual void SetSampleCount(uint32_t /*samples*/) {}

		static Ref<Pipeline> Create(const PipelineDesc& desc);

		// Invoke `fn` for every live pipeline (the registry holds weak refs populated by Create). Used by the
		// shader-reload sweep to find pipelines whose shader recompiled. Dead entries are pruned as it walks.
		// Thread-safe against concurrent Create; `fn` runs outside the registry lock on a snapshot, so it may
		// create pipelines. Reload() itself still needs the render thread at a frame boundary.
		static void ForEachLive(const std::function<void(const Ref<Pipeline>&)>& fn);

	protected:
		Pipeline() = default;

		// Called by Create() after construction to enrol the pipeline in the live registry.
		static void Register(const Ref<Pipeline>& pipeline);
	};
}
