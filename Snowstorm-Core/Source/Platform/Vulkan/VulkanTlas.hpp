#pragma once

#include "VulkanCommon.hpp"

#include "Snowstorm/Render/AccelerationStructure.hpp"

namespace Snowstorm
{
	// Vulkan top-level acceleration structure (#118). Owns a VkAccelerationStructureKHR plus the buffers that
	// back it: the AS storage, and per frame slot the VkAccelerationStructureInstanceKHR array (host-visible)
	// and a scratch buffer. Rebuilds fully on each Build() — cheap at this scene scale. The AS handle is written
	// into the bindless set (binding 2) so ray-query shaders trace it.
	class VulkanTlas final : public TLAS
	{
	public:
		explicit VulkanTlas(const std::string& debugName);
		~VulkanTlas() override;

		void Build(const std::vector<TLASInstance>& instances) override;

		[[nodiscard]] uint32_t GetInstanceCount() const override { return m_InstanceCount; }

		[[nodiscard]] VkAccelerationStructureKHR GetHandle() const { return m_AccelStruct; }

	private:
		struct GpuBuffer
		{
			VkBuffer Buffer = VK_NULL_HANDLE;
			VmaAllocation Allocation = nullptr;
			VkDeviceSize Capacity = 0;
		};

		// What one frame slot's recorded build reads and writes.
		struct SlotBuffers
		{
			GpuBuffer Instances;
			GpuBuffer Scratch;
		};

		void RetireAccelStruct();
		void RecordBuild(VkCommandBuffer cmd, uint32_t frameSlot);
		static void EnsureBuffer(GpuBuffer& buffer, VkDeviceSize needed, VkBufferUsageFlags usage, bool hostVisible,
		                         VkDeviceSize alignment, const char* debugName);
		static void RetireBuffer(GpuBuffer& buffer);

		std::string m_DebugName;

		VkAccelerationStructureKHR m_AccelStruct = VK_NULL_HANDLE;

		VkBuffer m_AsBuffer = VK_NULL_HANDLE; // AS storage
		VmaAllocation m_AsAllocation = nullptr;

		std::vector<SlotBuffers> m_Slots; // indexed by frame slot, grown on first use

		// The queued build, filled by Build and consumed by RecordBuild.
		std::vector<VkAccelerationStructureInstanceKHR> m_Instances;
		VkBuildAccelerationStructureFlagsKHR m_BuildFlags = 0;
		VkDeviceSize m_ScratchSize = 0;
		VkDeviceSize m_ScratchAlignment = 0;

		uint32_t m_InstanceCount = 0;
	};
}
