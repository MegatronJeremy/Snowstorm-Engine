#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "DeferredDeletionQueue.hpp"
#include "VulkanContext.hpp"

#include "Snowstorm/Render/FrameSlotRing.hpp"
#include "Snowstorm/Render/Pipeline.hpp"
#include "Snowstorm/Render/Sampler.hpp"
#include "Snowstorm/Render/Texture.hpp"

namespace Snowstorm
{
	// Access to Vulkan handles
	VulkanContext& GetVulkanContext();
	VkInstance GetVulkanInstance();
	VkDevice GetVulkanDevice();
	VkPhysicalDevice GetVulkanPhysicalDevice();
	VkQueue GetGraphicsQueue();
	uint32_t GetGraphicsQueueFamilyIndex();
	VmaAllocator GetAllocator();

	// Engine-level helpers

	// Runs `destroy` once every in-flight frame that could reference the resource has completed (immediately
	// when the renderer is not running). Use in destructors of GPU objects instead of vkDeviceWaitIdle.
	// Textures and their views retire through it too. Drains that remain on purpose: renderer/bindless shutdown and swapchain
	// recreate (old images are re-wrapped as textures). ImmediateSubmit's fence also waits for all earlier work on the
	// graphics queue, so work that recurs while frames are in flight goes through QueueFrameHeadWork instead. BLAS
	// and micromap builds, texture uploads and SetData on a device-local buffer are one-off and stay immediate.
	void RetireVulkanObject(std::function<void()> destroy);
	void AdvanceVulkanRetireQueue();
	void FlushVulkanRetireQueue();
	void EnableVulkanRetireQueue(uint32_t framesInFlight);

	// Transfer and acceleration-structure build commands recorded at the head of the next frame's graphics command
	// buffer, ahead of every pass. `record` runs after that frame slot's fence wait, so per-slot memory is free to
	// rewrite inside it. One entry per `key` (see KeyedWorkQueue). The owner of `key` cancels in its destructor.
	using FrameHeadRecord = std::function<void(VkCommandBuffer cmd, uint32_t frameSlot)>;
	void QueueFrameHeadWork(const void* key, FrameHeadRecord record);
	void CancelFrameHeadWork(const void* key);
	[[nodiscard]] bool HasFrameHeadWork();
	// Records the queued work, then one barrier that makes it visible to compute and fragment shaders.
	void RecordFrameHeadWork(VkCommandBuffer cmd, uint32_t frameSlot);

	// Shared graphics command pool
	// Used for transient command buffers (uploads, short GPU jobs)
	VkCommandPool GetGraphicsCommandPool();

	// For setup / infrequent uploads
	// For per-frame streaming, prefer a frame-level upload context instead
	void ImmediateSubmit(const std::function<void(VkCommandBuffer)>& record);

	// Like ImmediateSubmit, but records + submits on the dedicated TRANSFER queue (fence-scoped wait). Used
	// for async asset uploads so the staging->image/buffer DMA doesn't occupy the graphics queue. When the
	// GPU has no dedicated transfer family this aliases the graphics queue (still correct, just not async).
	// Records only transfer-capable commands (copies) — NOT blits (those need a graphics queue).
	void TransferSubmit(const std::function<void(VkCommandBuffer)>& record);

	struct StageAccess
	{
		VkPipelineStageFlags2 Stage;
		VkAccessFlags2 Access;
	};

	// Map an image layout to the pipeline stage + access that naturally touches the image in that layout.
	// Used for BOTH sides of a transition barrier: the src scope comes from the old layout, the dst from the
	// new one. Replaces the old catch-all srcStage=ALL_COMMANDS / access=MEMORY_READ|MEMORY_WRITE, which
	// over-synchronized every transition and tripped best-practices validation (#29). UNDEFINED (the usual
	// first-use old layout) -> NONE/0: nothing to wait on, contents discarded. Any unlisted layout falls to
	// NONE/0, matching the prior behavior where an unmatched layout left the barrier scope at 0.
	StageAccess LayoutStageAccess(VkImageLayout layout);

	void CmdTransitionImage(
	    VkCommandBuffer cmd,
	    VkImage image,
	    VkImageAspectFlags aspect,
	    VkImageLayout oldLayout,
	    VkImageLayout newLayout,
	    uint32_t mipLevels,
	    uint32_t layers);

	void SetVulkanObjectName(VkDevice device, uint64_t objectHandle, VkObjectType objectType, const char* name);

	inline bool IsDepthFormat(const PixelFormat fmt)
	{
		return fmt == PixelFormat::D32_Float || fmt == PixelFormat::D24_UNorm_S8_UInt;
	}

	inline PixelFormat FromVkFormat(const VkFormat format)
	{
		switch (format)
		{
		case VK_FORMAT_R8G8B8A8_UNORM:
			return PixelFormat::RGBA8_UNorm;
		case VK_FORMAT_R8G8B8A8_SRGB:
			return PixelFormat::RGBA8_sRGB;
		case VK_FORMAT_B8G8R8A8_UNORM:
			return PixelFormat::BGRA8_UNorm;
		case VK_FORMAT_B8G8R8A8_SRGB:
			return PixelFormat::BGRA8_sRGB;
		case VK_FORMAT_R16G16B16A16_SFLOAT:
			return PixelFormat::RGBA16_SFloat;
		case VK_FORMAT_R32G32B32A32_SFLOAT:
			return PixelFormat::RGBA32_SFloat;
		case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
			return PixelFormat::R11G11B10_UFloat;
		case VK_FORMAT_D32_SFLOAT:
			return PixelFormat::D32_Float;
		case VK_FORMAT_D24_UNORM_S8_UINT:
			return PixelFormat::D24_UNorm_S8_UInt;
		default:
			return PixelFormat::Unknown;
		}
	}

	inline VkFormat ToVkFormat(const PixelFormat fmt)
	{
		switch (fmt)
		{
		case PixelFormat::RGBA8_UNorm:
			return VK_FORMAT_R8G8B8A8_UNORM;
		case PixelFormat::RGBA8_sRGB:
			return VK_FORMAT_R8G8B8A8_SRGB;
		case PixelFormat::BGRA8_UNorm:
			return VK_FORMAT_B8G8R8A8_UNORM;
		case PixelFormat::BGRA8_sRGB:
			return VK_FORMAT_B8G8R8A8_SRGB;
		case PixelFormat::BC1_RGB_UNorm:
			return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
		case PixelFormat::BC1_RGB_sRGB:
			return VK_FORMAT_BC1_RGB_SRGB_BLOCK;
		case PixelFormat::BC3_RGBA_UNorm:
			return VK_FORMAT_BC3_UNORM_BLOCK;
		case PixelFormat::BC3_RGBA_sRGB:
			return VK_FORMAT_BC3_SRGB_BLOCK;
		case PixelFormat::BC5_RG_UNorm:
			return VK_FORMAT_BC5_UNORM_BLOCK;
		case PixelFormat::BC7_RGBA_UNorm:
			return VK_FORMAT_BC7_UNORM_BLOCK;
		case PixelFormat::BC7_RGBA_sRGB:
			return VK_FORMAT_BC7_SRGB_BLOCK;
		case PixelFormat::BC6H_RGB_UFloat:
			return VK_FORMAT_BC6H_UFLOAT_BLOCK;
		case PixelFormat::RGBA16_SFloat:
			return VK_FORMAT_R16G16B16A16_SFLOAT;
		case PixelFormat::RGBA32_SFloat:
			return VK_FORMAT_R32G32B32A32_SFLOAT;
		case PixelFormat::R11G11B10_UFloat:
			return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
		case PixelFormat::D32_Float:
			return VK_FORMAT_D32_SFLOAT;
		case PixelFormat::D24_UNorm_S8_UInt:
			return VK_FORMAT_D24_UNORM_S8_UINT;
		case PixelFormat::Unknown:
			break;
		}
		return VK_FORMAT_UNDEFINED;
	}

	// Bytes per texel for the (uncompressed) color formats the engine uses. Used to size a tightly-packed
	// image->buffer readback. Depth formats are not readback targets here, so they map to their raw size too.
	// Block-compressed formats have no bytes-PER-PIXEL: 16 texels share one block. Callers of this are
	// linear-layout paths (buffer<->image copies of uncompressed images), so a block format reaching here
	// is a bug rather than a case to handle, and returning 4 would silently compute a wrong size.
	inline bool IsBlockCompressed(const PixelFormat fmt)
	{
		switch (fmt)
		{
		case PixelFormat::BC1_RGB_UNorm:
		case PixelFormat::BC1_RGB_sRGB:
		case PixelFormat::BC3_RGBA_UNorm:
		case PixelFormat::BC3_RGBA_sRGB:
		case PixelFormat::BC5_RG_UNorm:
		case PixelFormat::BC7_RGBA_UNorm:
		case PixelFormat::BC7_RGBA_sRGB:
		case PixelFormat::BC6H_RGB_UFloat:
			return true;
		default:
			return false;
		}
	}

	inline uint32_t BytesPerPixel(const PixelFormat fmt)
	{
		switch (fmt)
		{
		case PixelFormat::RGBA8_UNorm:
		case PixelFormat::RGBA8_sRGB:
		case PixelFormat::BGRA8_UNorm:
		case PixelFormat::BGRA8_sRGB:
		case PixelFormat::R11G11B10_UFloat:
		case PixelFormat::D32_Float:
		case PixelFormat::D24_UNorm_S8_UInt:
			return 4;
		case PixelFormat::RGBA16_SFloat:
			return 8;
		case PixelFormat::RGBA32_SFloat:
			return 16;
		case PixelFormat::Unknown:
			break;
		}
		return 0;
	}

	inline VkImageUsageFlags ToVkUsage(const TextureUsage usage, const PixelFormat fmt)
	{
		VkImageUsageFlags flags = 0;

		if (HasUsage(usage, TextureUsage::Sampled))
			flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
		if (HasUsage(usage, TextureUsage::Storage))
			flags |= VK_IMAGE_USAGE_STORAGE_BIT;
		if (HasUsage(usage, TextureUsage::TransferSrc))
			flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if (HasUsage(usage, TextureUsage::TransferDst))
			flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		if (HasUsage(usage, TextureUsage::ColorAttachment))
			flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		if (HasUsage(usage, TextureUsage::DepthStencil))
			flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

		// Sensible default: if you're going to upload data, you almost always want TransferDst
		// (won't override explicit None; it just helps avoid "why can't I copy?" pain).
		if (flags == 0 && !IsDepthFormat(fmt))
		{
			flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
		}

		return flags;
	}

	inline VkImageAspectFlags ToVkAspect(const TextureAspect aspect, const PixelFormat fmt)
	{
		if (aspect == TextureAspect::Auto)
		{
			if (fmt == PixelFormat::D24_UNorm_S8_UInt)
				return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
			if (IsDepthFormat(fmt))
				return VK_IMAGE_ASPECT_DEPTH_BIT;
			return VK_IMAGE_ASPECT_COLOR_BIT;
		}

		switch (aspect)
		{
		case TextureAspect::Color:
			return VK_IMAGE_ASPECT_COLOR_BIT;
		case TextureAspect::Depth:
			return VK_IMAGE_ASPECT_DEPTH_BIT;
		case TextureAspect::Stencil:
			return VK_IMAGE_ASPECT_STENCIL_BIT;
		case TextureAspect::DepthStencil:
			return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		case TextureAspect::Auto:
			break;
		}

		return VK_IMAGE_ASPECT_COLOR_BIT;
	}

	inline VkDescriptorType ToVkDescriptorType(const DescriptorType type)
	{
		switch (type)
		{
		case DescriptorType::UniformBuffer:
			return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		case DescriptorType::UniformBufferDynamic:
			return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		case DescriptorType::StorageBuffer:
			return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		case DescriptorType::SampledImage:
			return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		case DescriptorType::StorageImage:
			return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		case DescriptorType::Sampler:
			return VK_DESCRIPTOR_TYPE_SAMPLER;
		case DescriptorType::CombinedImageSampler:
			return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		}
		return VK_DESCRIPTOR_TYPE_MAX_ENUM;
	}

	inline VkShaderStageFlags ToVkShaderStages(const ShaderStage stages)
	{
		VkShaderStageFlags flags = 0;

		if (HasStage(stages, ShaderStage::Vertex))
			flags |= VK_SHADER_STAGE_VERTEX_BIT;
		if (HasStage(stages, ShaderStage::Fragment))
			flags |= VK_SHADER_STAGE_FRAGMENT_BIT;
		if (HasStage(stages, ShaderStage::Compute))
			flags |= VK_SHADER_STAGE_COMPUTE_BIT;

		return flags;
	}

	inline VkPrimitiveTopology ToVkTopology(const PrimitiveTopology topo)
	{
		switch (topo)
		{
		case PrimitiveTopology::TriangleList:
			return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		case PrimitiveTopology::TriangleStrip:
			return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
		case PrimitiveTopology::LineList:
			return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
		case PrimitiveTopology::LineStrip:
			return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
		}
		return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	}

	inline VkCullModeFlags ToVkCullMode(const CullMode cull)
	{
		switch (cull)
		{
		case CullMode::None:
			return VK_CULL_MODE_NONE;
		case CullMode::Front:
			return VK_CULL_MODE_FRONT_BIT;
		case CullMode::Back:
			return VK_CULL_MODE_BACK_BIT;
		}
		return VK_CULL_MODE_BACK_BIT;
	}

	inline VkFrontFace ToVkFrontFace(const FrontFace face)
	{
		switch (face)
		{
		case FrontFace::CounterClockwise:
			return VK_FRONT_FACE_COUNTER_CLOCKWISE;
		case FrontFace::Clockwise:
			return VK_FRONT_FACE_CLOCKWISE;
		}
		return VK_FRONT_FACE_COUNTER_CLOCKWISE;
	}

	inline VkCompareOp ToVkCompareOp(const CompareOp op)
	{
		switch (op)
		{
		case CompareOp::Never:
			return VK_COMPARE_OP_NEVER;
		case CompareOp::Less:
			return VK_COMPARE_OP_LESS;
		case CompareOp::Equal:
			return VK_COMPARE_OP_EQUAL;
		case CompareOp::LessOrEqual:
			return VK_COMPARE_OP_LESS_OR_EQUAL;
		case CompareOp::Greater:
			return VK_COMPARE_OP_GREATER;
		case CompareOp::NotEqual:
			return VK_COMPARE_OP_NOT_EQUAL;
		case CompareOp::GreaterOrEqual:
			return VK_COMPARE_OP_GREATER_OR_EQUAL;
		case CompareOp::Always:
			return VK_COMPARE_OP_ALWAYS;
		}
		return VK_COMPARE_OP_LESS_OR_EQUAL;
	}

	inline VkFormat ToVkVertexFormat(const VertexFormat fmt)
	{
		switch (fmt)
		{
		case VertexFormat::Float:
			return VK_FORMAT_R32_SFLOAT;
		case VertexFormat::Float2:
			return VK_FORMAT_R32G32_SFLOAT;
		case VertexFormat::Float3:
			return VK_FORMAT_R32G32B32_SFLOAT;
		case VertexFormat::Float4:
			return VK_FORMAT_R32G32B32A32_SFLOAT;

		case VertexFormat::UInt:
			return VK_FORMAT_R32_UINT;
		case VertexFormat::UInt2:
			return VK_FORMAT_R32G32_UINT;
		case VertexFormat::UInt3:
			return VK_FORMAT_R32G32B32_UINT;
		case VertexFormat::UInt4:
			return VK_FORMAT_R32G32B32A32_UINT;

		case VertexFormat::UByte4_Norm:
			return VK_FORMAT_R8G8B8A8_UNORM;

		case VertexFormat::Unknown:
			break;
		}
		return VK_FORMAT_UNDEFINED;
	}

	inline VkVertexInputRate ToVkInputRate(const VertexInputRate rate)
	{
		switch (rate)
		{
		case VertexInputRate::PerVertex:
			return VK_VERTEX_INPUT_RATE_VERTEX;
		case VertexInputRate::PerInstance:
			return VK_VERTEX_INPUT_RATE_INSTANCE;
		}
		return VK_VERTEX_INPUT_RATE_VERTEX;
	}

	inline VkFilter ToVkFilter(const Filter f)
	{
		return (f == Filter::Nearest) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	}

	inline VkSamplerMipmapMode ToVkMipmapMode(const SamplerMipmapMode m)
	{
		return (m == SamplerMipmapMode::Nearest) ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
	}

	inline VkSamplerAddressMode ToVkAddressMode(const SamplerAddressMode a)
	{
		switch (a)
		{
		case SamplerAddressMode::Repeat:
			return VK_SAMPLER_ADDRESS_MODE_REPEAT;
		case SamplerAddressMode::MirroredRepeat:
			return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
		case SamplerAddressMode::ClampToEdge:
			return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		case SamplerAddressMode::ClampToBorder:
			return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
		}
		return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}

}
