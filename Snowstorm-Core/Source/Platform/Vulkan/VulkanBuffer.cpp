#include "VulkanBuffer.hpp"

#include "VulkanCommon.hpp"
#include "VulkanContext.hpp"
#include "Snowstorm/Render/SmallBufferPool.hpp"
#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"

namespace Snowstorm
{
	VulkanBuffer::VulkanBuffer(const size_t size, const BufferUsage usage, const void* initialData, const bool hostVisible, const std::string& debugName)
	    : m_Usage(usage), m_Size(size), m_HostVisible(hostVisible || usage == BufferUsage::Readback)
	{
		VkBufferUsageFlags usageFlags = 0;
		switch (usage)
		{
		case BufferUsage::Vertex:
			usageFlags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
			break;
		case BufferUsage::Index:
			usageFlags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
			break;
		case BufferUsage::Uniform:
			usageFlags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
			break;
		case BufferUsage::Storage:
			usageFlags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
			break;
		case BufferUsage::Readback:
			break; // no shader binding; just a TRANSFER_DST copy target (added below)
		case BufferUsage::None:
			break;
		}

		const bool isReadback = (usage == BufferUsage::Readback);

		// For device-local buffers - TRANSFER_DST for staging uploads.
		// A Readback buffer is host-visible but is the DESTINATION of vkCmdCopyImageToBuffer, so it needs
		// TRANSFER_DST too (a plain host-visible buffer does not get it).
		if (!hostVisible || isReadback)
		{
			usageFlags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		}

		// Support buffer-to-buffer copies by default
		usageFlags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

		// Enable device address usage by default - buffers can be used with GPU pointers
		usageFlags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

		// Ray tracing (#118): a BLAS reads a mesh's vertex/index buffers as triangle geometry, which requires
		// them to carry ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY. OR it in for Vertex/Index buffers only
		// when the device supports RT — a no-op on non-RT GPUs (and on non-geometry buffers), so nothing else
		// pays for it. The AS's own backing/scratch/instance buffers are created directly in the Vulkan RHI
		// (VulkanBlas/VulkanTlas), not through this backend-agnostic Buffer, so no new BufferUsage value is
		// needed here.
		if ((usage == BufferUsage::Vertex || usage == BufferUsage::Index) && GetVulkanContext().SupportsRayTracing())
		{
			usageFlags |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
		}

		m_UsageFlags = usageFlags;

		VmaAllocationCreateInfo allocInfo{};
		if (isReadback)
		{
			// GPU->CPU readback: RANDOM host access so the mapped memory is cached/readable (SEQUENTIAL_WRITE
			// may land in write-combined memory, which is very slow to read back). Stay mapped for zero-copy Map().
			allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
			allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
			                  VMA_ALLOCATION_CREATE_MAPPED_BIT;
		}
		else if (hostVisible)
		{
			// Frequently updated buffers (e.g., uniform) can safely stay mapped
			allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
			allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
			                  VMA_ALLOCATION_CREATE_MAPPED_BIT;
		}
		else
		{
			allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		}

		if (!debugName.empty())
		{
			allocInfo.flags |= VMA_ALLOCATION_CREATE_USER_DATA_COPY_STRING_BIT;
			allocInfo.pUserData = (void*)debugName.c_str();
		}

		VkBufferCreateInfo bufferInfo{};
		bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bufferInfo.size = size;
		bufferInfo.usage = usageFlags;

		VkResult result = VK_ERROR_FEATURE_NOT_PRESENT;
		const VmaPool smallPool = GetVulkanContext().GetSmallHostBufferPool();
		if (smallPool && UsesSmallHostBufferPool(size, hostVisible, isReadback))
		{
			VmaAllocationCreateInfo poolAlloc = allocInfo;
			poolAlloc.pool = smallPool;
			result = vmaCreateBuffer(GetAllocator(), &bufferInfo, &poolAlloc, &m_Buffer, &m_Allocation, &m_AllocInfo);
		}
		if (result != VK_SUCCESS)
		{
			// Not pooled, or the pool's memory type does not fit this buffer: default allocator.
			result = vmaCreateBuffer(GetAllocator(), &bufferInfo, &allocInfo, &m_Buffer, &m_Allocation, &m_AllocInfo);
		}
		SS_CORE_ASSERT(result == VK_SUCCESS, "Failed to create Vulkan buffer");

		if (CVars::DiagAlloc.Get())
		{
			VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
			VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated};
			VkBufferMemoryRequirementsInfo2 info{VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2};
			info.buffer = m_Buffer;
			vkGetBufferMemoryRequirements2(GetVulkanDevice(), &info, &requirements);
			if (dedicated.requiresDedicatedAllocation || dedicated.prefersDedicatedAllocation)
			{
				SS_CORE_WARN("vulkan.diag.alloc: buffer '{}' ({} B, hostVisible {}, pooled {}) {} a dedicated allocation",
				             debugName, size, hostVisible, smallPool != nullptr && UsesSmallHostBufferPool(size, hostVisible, isReadback),
				             dedicated.requiresDedicatedAllocation ? "requires" : "prefers");
			}
		}

		// Query memory properties so we can decide whether flushing is needed
		vmaGetAllocationMemoryProperties(
		    GetAllocator(),
		    m_Allocation,
		    &m_MemoryProperties);

		if (initialData)
		{
			SetDataInternal(initialData, size);
		}
	}

	VulkanBuffer::~VulkanBuffer()
	{
		if (m_QueuedFrameCopy)
		{
			CancelFrameHeadWork(this);
		}
		RetireVulkanObject([allocator = GetAllocator(), buffer = m_Buffer, allocation = m_Allocation]
		                   { vmaDestroyBuffer(allocator, buffer, allocation); });
	}

	void* VulkanBuffer::Map()
	{
		if (m_HostVisible && m_AllocInfo.pMappedData != nullptr)
		{
			return m_AllocInfo.pMappedData;
		}

		void* data;
		VkResult result = vmaMapMemory(GetAllocator(), m_Allocation, &data);
		SS_CORE_ASSERT(result == VK_SUCCESS, "Failed to map Vulkan buffer memory");

		return data;
	}

	void VulkanBuffer::Unmap()
	{
		if (m_HostVisible && m_AllocInfo.pMappedData != nullptr)
		{
			// persistently mapped; only flush if memory is not HOST_COHERENT
			if ((m_MemoryProperties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
			{
				vmaFlushAllocation(GetAllocator(), m_Allocation, 0, VK_WHOLE_SIZE);
			}
			return;
		}

		vmaUnmapMemory(GetAllocator(), m_Allocation);
	}

	void VulkanBuffer::SetData(const void* data, const size_t size, const size_t offset)
	{
		SetDataInternal(data, size, offset);
	}

	void VulkanBuffer::SetDataAtFrameStart(const void* data, const size_t size)
	{
		SS_CORE_ASSERT(!m_HostVisible && size <= m_Size, "SetDataAtFrameStart needs a device-local buffer that fits");
		// The queued copy owns the staging buffer, so it is retired once the copy is recorded (or replaced) and
		// freed when that frame's fence has passed. Keeping one per ring copy would hold up to 64 MB of host
		// memory each for an emissive list that may not change again.
		const Ref<VulkanBuffer> staging =
		    CreateRef<VulkanBuffer>(size, BufferUsage::None, data, true, "FrameStartStaging");
		QueueFrameHeadWork(this, [staging, dst = m_Buffer, size](const VkCommandBuffer cmd, uint32_t)
		                   {
			                   const VkBufferCopy region{0, 0, size};
			                   vkCmdCopyBuffer(cmd, staging->GetHandle(), dst, 1, &region); });
		m_QueuedFrameCopy = true;
	}

	uint64_t VulkanBuffer::GetGPUAddress() const
	{
		if ((m_UsageFlags & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) == 0)
		{
			SS_CORE_WARN("Buffer GPU address not enabled for this buffer");
			return 0;
		}

		VkBufferDeviceAddressInfo info{};
		info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
		info.buffer = m_Buffer;

		return vkGetBufferDeviceAddress(GetVulkanDevice(), &info);
	}

	void VulkanBuffer::SetDataInternal(const void* data, const size_t size, const size_t offset) const
	{
		SS_CORE_ASSERT(data != nullptr, "Data pointer cannot be null");
		SS_CORE_ASSERT(size > 0, "Size must be greater than 0");
		SS_CORE_ASSERT(offset + size <= m_Size, "Buffer overflow: offset + size exceeds buffer size");

		if (m_HostVisible)
		{
			// persistent mapping - memory is already mapped in m_AllocInfo.pMappedData (by creation flags)
			void* dst = m_AllocInfo.pMappedData;
			SS_CORE_ASSERT(dst != nullptr, "Buffer is not mapped");

			memcpy(static_cast<uint8_t*>(dst) + offset, data, size);

			// Only flush if the memory is not HOST_COHERENT
			if ((m_MemoryProperties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
			{
				vmaFlushAllocation(GetAllocator(), m_Allocation, offset, size);
			}
		}
		else
		{
			// Device-local memory: upload via a staging buffer and a one-time command buffer

			// Create a staging buffer
			VkBufferCreateInfo stagingInfo{};
			stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
			stagingInfo.size = size;
			stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

			VmaAllocationCreateInfo stagingAllocInfo{};
			stagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
			stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
			                         VMA_ALLOCATION_CREATE_MAPPED_BIT |
			                         VMA_ALLOCATION_CREATE_USER_DATA_COPY_STRING_BIT;

			VkBuffer stagingBuffer = VK_NULL_HANDLE;
			VmaAllocation stagingAllocation = nullptr;
			VmaAllocationInfo stagingAllocInfoResult{};

			static uint32_t debugCounter = 0;
			auto name = std::string("VulkanBufferStaging ") + std::to_string(debugCounter++);
			stagingAllocInfo.pUserData = (void*)name.c_str();

			VkResult result = vmaCreateBuffer(
			    GetAllocator(),
			    &stagingInfo,
			    &stagingAllocInfo,
			    &stagingBuffer,
			    &stagingAllocation,
			    &stagingAllocInfoResult);
			SS_CORE_ASSERT(result == VK_SUCCESS, "Failed to create staging buffer");

			// Copy data to staging
			memcpy(stagingAllocInfoResult.pMappedData, data, size);

			// Flush staging if needed
			VkMemoryPropertyFlags stagingProperties = 0;
			vmaGetAllocationMemoryProperties(
			    GetAllocator(),
			    stagingAllocation,
			    &stagingProperties);

			if ((stagingProperties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
			{
				vmaFlushAllocation(GetAllocator(), stagingAllocation, 0, size);
			}

			// Record and submit copy
			ImmediateSubmit([&](const VkCommandBuffer cmd)
			                {
				VkBufferCopy copyRegion{};
				copyRegion.srcOffset = 0;
				copyRegion.dstOffset = offset;
				copyRegion.size = size;

				vkCmdCopyBuffer(cmd, stagingBuffer, m_Buffer, 1, &copyRegion);

				// Ensure the transfer is finished and visible to the vertex input stage
				VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
				barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
				barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
				barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
				barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;

				VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
				dep.memoryBarrierCount = 1;
				dep.pMemoryBarriers = &barrier;

				vkCmdPipelineBarrier2(cmd, &dep); });

			vmaDestroyBuffer(GetAllocator(), stagingBuffer, stagingAllocation);
		}
	}
}
