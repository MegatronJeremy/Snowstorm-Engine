#include "VulkanTlas.hpp"

#include "VulkanBindlessManager.hpp"

#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Render/AccelerationStructureBuild.hpp"

#include <cstring>

namespace Snowstorm
{
	namespace
	{
		uint64_t RawBufferAddress(VkBuffer buffer)
		{
			VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
			info.buffer = buffer;
			return vkGetBufferDeviceAddress(GetVulkanDevice(), &info);
		}

		VkAccelerationStructureGeometryKHR InstanceGeometry(const VkDeviceAddress instances)
		{
			VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
			geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
			geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
			geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
			geometry.geometry.instances.arrayOfPointers = VK_FALSE;
			geometry.geometry.instances.data.deviceAddress = instances;
			return geometry;
		}

		VkAccelerationStructureBuildGeometryInfoKHR TlasBuildInfo(const VkAccelerationStructureGeometryKHR& geometry,
		                                                          const VkBuildAccelerationStructureFlagsKHR flags)
		{
			VkAccelerationStructureBuildGeometryInfoKHR buildInfo{
			    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
			buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
			buildInfo.flags = flags;
			buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			buildInfo.geometryCount = 1;
			buildInfo.pGeometries = &geometry;
			return buildInfo;
		}
	}

	// Grows only, so the allocation is stable while the instance count is. hostVisible => persistently mapped
	// for the instance array; device-local for AS storage/scratch.
	void VulkanTlas::EnsureBuffer(GpuBuffer& buffer, const VkDeviceSize needed, const VkBufferUsageFlags usage,
	                              const bool hostVisible, const VkDeviceSize alignment, const char* debugName)
	{
		if (needed <= buffer.Capacity && buffer.Buffer != VK_NULL_HANDLE)
		{
			return;
		}
		RetireBuffer(buffer);

		VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
		bufferInfo.size = needed;
		bufferInfo.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

		VmaAllocationCreateInfo allocInfo{};
		allocInfo.usage = hostVisible ? VMA_MEMORY_USAGE_AUTO : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		if (hostVisible)
		{
			allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		}
		if (debugName)
		{
			allocInfo.flags |= VMA_ALLOCATION_CREATE_USER_DATA_COPY_STRING_BIT;
			allocInfo.pUserData = const_cast<char*>(debugName);
		}

		VkResult result;
		if (alignment > 0)
		{
			result = vmaCreateBufferWithAlignment(GetAllocator(), &bufferInfo, &allocInfo, alignment, &buffer.Buffer,
			                                      &buffer.Allocation, nullptr);
		}
		else
		{
			result = vmaCreateBuffer(GetAllocator(), &bufferInfo, &allocInfo, &buffer.Buffer, &buffer.Allocation, nullptr);
		}
		SS_CORE_ASSERT(result == VK_SUCCESS, "Failed to create TLAS buffer");
		buffer.Capacity = needed;
	}

	void VulkanTlas::RetireBuffer(GpuBuffer& buffer)
	{
		if (buffer.Buffer == VK_NULL_HANDLE)
		{
			return;
		}
		RetireVulkanObject([allocator = GetAllocator(), handle = buffer.Buffer, allocation = buffer.Allocation]
		                   { vmaDestroyBuffer(allocator, handle, allocation); });
		buffer = {};
	}

	VulkanTlas::VulkanTlas(const std::string& debugName)
	    : m_DebugName(debugName)
	{
	}

	VulkanTlas::~VulkanTlas()
	{
		CancelFrameHeadWork(this);
		RetireAccelStruct();
		for (SlotBuffers& slot : m_Slots)
		{
			RetireBuffer(slot.Instances);
			RetireBuffer(slot.Scratch);
		}
	}

	void VulkanTlas::RetireAccelStruct()
	{
		if (m_AccelStruct == VK_NULL_HANDLE)
		{
			return;
		}
		VulkanBindlessManager::Get().ForgetAccelerationStructure(m_AccelStruct);
		RetireVulkanObject(
		    [device = GetVulkanDevice(), allocator = GetAllocator(), as = m_AccelStruct, asBuffer = m_AsBuffer,
		     asAllocation = m_AsAllocation]
		    {
			    vkDestroyAccelerationStructureKHR(device, as, nullptr);
			    vmaDestroyBuffer(allocator, asBuffer, asAllocation);
		    });
		m_AccelStruct = VK_NULL_HANDLE;
		m_AsBuffer = VK_NULL_HANDLE;
		m_AsAllocation = nullptr;
	}

	void VulkanTlas::Build(const std::vector<TLASInstance>& instances)
	{
		const VkDevice device = GetVulkanDevice();
		const uint32_t count = static_cast<uint32_t>(instances.size());
		m_InstanceCount = count;

		// Frames in flight may still trace the previous AS, so it is retired.
		RetireAccelStruct();

		// Vulkan wants a row-major 3x4 (transform[row][col]); glm is column-major, so transpose the upper 3x4 of
		// each world matrix.
		m_Instances.clear();
		m_Instances.reserve(count);
		for (uint32_t i = 0; i < count; ++i)
		{
			const glm::mat4 t = glm::transpose(instances[i].Transform);
			VkAccelerationStructureInstanceKHR inst{};
			std::memcpy(&inst.transform, &t, sizeof(VkTransformMatrixKHR)); // first 3 rows = 12 floats
			inst.instanceCustomIndex = i;
			inst.mask = 0xFF;
			inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
			// Masked (glTF MASK) instances must be non-opaque so RayQuery surfaces their triangles as
			// candidates for the any-hit alpha test; this instance bit overrides the geometry's OPAQUE bit
			// below. Without it cutout foliage renders solid in every RT pass (#151).
			if (instances[i].ForceNonOpaque)
			{
				inst.flags |= VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
			}
			inst.accelerationStructureReference = instances[i].BlasAddress;
			m_Instances.push_back(inst);
		}

		// Sizes, then AS storage + AS handle. The instance address does not affect the sizes.
		AsBuildOptions asOptions;
		asOptions.preference = CVars::AsPreferFastBuild.Get() ? AsBuildPreference::FastBuild : AsBuildPreference::FastTrace;
		m_BuildFlags = static_cast<VkBuildAccelerationStructureFlagsKHR>(AsBuildFlagBits(asOptions));
		const VkAccelerationStructureGeometryKHR geometry = InstanceGeometry(0);
		const VkAccelerationStructureBuildGeometryInfoKHR buildInfo = TlasBuildInfo(geometry, m_BuildFlags);
		VkAccelerationStructureBuildSizesInfoKHR sizeInfo{
		    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
		vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
		                                        &buildInfo, &count, &sizeInfo);
		m_ScratchSize = sizeInfo.buildScratchSize;

		GpuBuffer storage;
		EnsureBuffer(storage, sizeInfo.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
		             false, 0, m_DebugName.empty() ? "TLAS" : m_DebugName.c_str());
		m_AsBuffer = storage.Buffer;
		m_AsAllocation = storage.Allocation;

		VkAccelerationStructureCreateInfoKHR createInfo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
		createInfo.buffer = m_AsBuffer;
		createInfo.size = sizeInfo.accelerationStructureSize;
		createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		SS_CORE_VERIFY(vkCreateAccelerationStructureKHR(device, &createInfo, nullptr, &m_AccelStruct) == VK_SUCCESS,
		               "Failed to create TLAS");

		if (m_ScratchAlignment == 0)
		{
			VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{
			    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
			VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
			props2.pNext = &asProps;
			vkGetPhysicalDeviceProperties2(GetVulkanPhysicalDevice(), &props2);
			m_ScratchAlignment = asProps.minAccelerationStructureScratchOffsetAlignment;
		}

		if (!m_DebugName.empty())
		{
			SetVulkanObjectName(device, reinterpret_cast<uint64_t>(m_AccelStruct),
			                    VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, m_DebugName.c_str());
		}

		QueueFrameHeadWork(this, [this](const VkCommandBuffer cmd, const uint32_t frameSlot)
		                   { RecordBuild(cmd, frameSlot); });
	}

	void VulkanTlas::RecordBuild(const VkCommandBuffer cmd, const uint32_t frameSlot)
	{
		if (frameSlot >= m_Slots.size())
		{
			m_Slots.resize(frameSlot + 1);
		}
		SlotBuffers& slot = m_Slots[frameSlot];

		// The slot's fence has been waited on, so its previous build no longer reads or writes these.
		const uint32_t count = static_cast<uint32_t>(m_Instances.size());
		const VkDeviceSize instancesBytes = std::max<VkDeviceSize>(1, count) * sizeof(VkAccelerationStructureInstanceKHR);
		EnsureBuffer(slot.Instances, instancesBytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
		             true, 0, "TLAS_Instances");
		EnsureBuffer(slot.Scratch, m_ScratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, m_ScratchAlignment,
		             "TLAS_Scratch");

		// Host writes made before the submit are visible to it without a barrier.
		if (count > 0)
		{
			VmaAllocationInfo allocInfo{};
			vmaGetAllocationInfo(GetAllocator(), slot.Instances.Allocation, &allocInfo);
			const VkDeviceSize bytes = count * sizeof(VkAccelerationStructureInstanceKHR);
			std::memcpy(allocInfo.pMappedData, m_Instances.data(), bytes);
			vmaFlushAllocation(GetAllocator(), slot.Instances.Allocation, 0, bytes);
		}

		const VkAccelerationStructureGeometryKHR geometry = InstanceGeometry(RawBufferAddress(slot.Instances.Buffer));
		VkAccelerationStructureBuildGeometryInfoKHR buildInfo = TlasBuildInfo(geometry, m_BuildFlags);
		buildInfo.dstAccelerationStructure = m_AccelStruct;
		buildInfo.scratchData.deviceAddress = RawBufferAddress(slot.Scratch.Buffer);

		VkAccelerationStructureBuildRangeInfoKHR rangeInfo{};
		rangeInfo.primitiveCount = count;
		const VkAccelerationStructureBuildRangeInfoKHR* pRange = &rangeInfo;
		vkCmdBuildAccelerationStructuresKHR(cmd, 1, &buildInfo, &pRange);
	}
}
