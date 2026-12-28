#include "VulkanBindlessManager.hpp"

#include "Snowstorm/Core/Log.hpp"

#include <vector>

namespace Snowstorm
{
	VulkanBindlessManager& VulkanBindlessManager::Get()
	{
		static VulkanBindlessManager instance;
		return instance;
	}

	void VulkanBindlessManager::Init()
	{
		m_Device = GetVulkanDevice();
		m_RayTracing = GetVulkanContext().SupportsRayTracing();

		// 1. Create Descriptor Pool with the UpdateAfterBind flag. Two SAMPLED_IMAGE bindings live in one
		// set: binding 0 = Texture2D[], binding 1 = TextureCube[] (both SAMPLED_IMAGE; the cube-ness is in
		// the image view type). Pool must hold the sum of both arrays, plus (when RT is on) one TLAS slot.
		std::vector<VkDescriptorPoolSize> poolSizes = {
		    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kFrameSets * (MAX_BINDLESS_TEXTURES + MAX_BINDLESS_CUBES)}};
		if (m_RayTracing)
		{
			poolSizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, kFrameSets});
		}
		VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
		poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
		poolInfo.maxSets = kFrameSets;
		poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
		poolInfo.pPoolSizes = poolSizes.data();
		vkCreateDescriptorPool(m_Device, &poolInfo, nullptr, &m_DescriptorPool);

		// 2. Create Layout with Bindless Flags. COMPUTE | ALL_GRAPHICS so the bindless texture/cube arrays are
		// sampleable in compute too — the half-res GI compute pass (#124) samples bindless albedo + IBL
		// cubemaps to shade its ray hits, the same arrays the fragment lit path reads. (Was ALL_GRAPHICS only;
		// widening it is free — a stage flag, no extra descriptors.) Binding 2 = the scene TLAS (a single
		// acceleration structure), added only when the device supports RT (#118). It's PARTIALLY_BOUND, so
		// shaders that don't declare it are unaffected; ray-query shaders (COMPUTE) read it. Kept in the same
		// set so every pipeline that binds set 3 gets the TLAS for free.
		constexpr VkShaderStageFlags kBindlessStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_ALL_GRAPHICS;
		std::vector<VkDescriptorSetLayoutBinding> bindings = {
		    {BINDING_TEXTURE2D, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_BINDLESS_TEXTURES, kBindlessStages, nullptr},
		    {BINDING_TEXTURECUBE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_BINDLESS_CUBES, kBindlessStages, nullptr}};

		constexpr VkDescriptorBindingFlags bindingFlag = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
		                                                 VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
		std::vector<VkDescriptorBindingFlags> flags = {bindingFlag, bindingFlag};

		if (m_RayTracing)
		{
			bindings.push_back({BINDING_TLAS, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1,
			                    VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
			// An AS binding cannot be UPDATE_AFTER_BIND (not allowed by the spec); PARTIALLY_BOUND only.
			flags.push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
		}

		VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
		flagsInfo.bindingCount = static_cast<uint32_t>(flags.size());
		flagsInfo.pBindingFlags = flags.data();

		VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		layoutInfo.pNext = &flagsInfo;
		layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
		layoutInfo.pBindings = bindings.data();
		vkCreateDescriptorSetLayout(m_Device, &layoutInfo, nullptr, &m_Layout);

		// 3. Allocate the global sets, one per frame in flight
		std::array<VkDescriptorSetLayout, kFrameSets> layouts;
		layouts.fill(m_Layout);
		VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		allocInfo.descriptorPool = m_DescriptorPool;
		allocInfo.descriptorSetCount = kFrameSets;
		allocInfo.pSetLayouts = layouts.data();
		vkAllocateDescriptorSets(m_Device, &allocInfo, m_DescriptorSets.data());
	}

	uint32_t VulkanBindlessManager::RegisterTexture(const VkImageView imageView)
	{
		std::scoped_lock lock(m_IndexMutex);

		// Without the bound check an overflow would write past the descriptor array.
		const uint32_t index = m_Textures.Allocate();
		SS_CORE_ASSERT(index != BindlessSlotAllocator::Invalid, "Bindless texture array is full");
		if (index == BindlessSlotAllocator::Invalid)
		{
			SS_CORE_ERROR("VulkanBindlessManager: out of bindless slots (max {0}); reusing slot 0", MAX_BINDLESS_TEXTURES);
			return 0;
		}

		WriteImage(BINDING_TEXTURE2D, index, imageView);
		return index;
	}

	void VulkanBindlessManager::WriteTexture(const uint32_t index, const VkImageView imageView)
	{
		std::scoped_lock lock(m_IndexMutex);

		// Repoint an EXISTING slot (must have been handed out by RegisterTexture); allocates nothing.
		SS_CORE_ASSERT(m_Textures.WasAllocated(index), "WriteTexture: slot {} was never registered", index);

		WriteImage(BINDING_TEXTURE2D, index, imageView);
	}

	void VulkanBindlessManager::WriteImage(const uint32_t binding, const uint32_t index, const VkImageView imageView)
	{
		VkDescriptorImageInfo imageInfo{};
		imageInfo.imageView = imageView;
		imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		std::array<VkWriteDescriptorSet, kFrameSets> writes{};
		for (uint32_t i = 0; i < kFrameSets; ++i)
		{
			writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
			writes[i].dstSet = m_DescriptorSets[i];
			writes[i].dstBinding = binding;
			writes[i].dstArrayElement = index;
			writes[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
			writes[i].descriptorCount = 1;
			writes[i].pImageInfo = &imageInfo;
		}
		vkUpdateDescriptorSets(m_Device, kFrameSets, writes.data(), 0, nullptr);
	}

	void VulkanBindlessManager::SetAccelerationStructure(const VkAccelerationStructureKHR tlas)
	{
		std::scoped_lock lock(m_IndexMutex);
		m_Tlas.Publish(tlas);
	}

	void VulkanBindlessManager::ForgetAccelerationStructure(const VkAccelerationStructureKHR tlas)
	{
		std::scoped_lock lock(m_IndexMutex);
		m_Tlas.Forget(tlas);
	}

	void VulkanBindlessManager::WriteAccelerationStructure(const VkDescriptorSet set,
	                                                       const VkAccelerationStructureKHR tlas) const
	{
		VkWriteDescriptorSetAccelerationStructureKHR asWrite{
		    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
		asWrite.accelerationStructureCount = 1;
		asWrite.pAccelerationStructures = &tlas;

		VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		write.pNext = &asWrite;
		write.dstSet = set;
		write.dstBinding = BINDING_TLAS;
		write.dstArrayElement = 0;
		write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		write.descriptorCount = 1;

		vkUpdateDescriptorSets(m_Device, 1, &write, 0, nullptr);
	}

	uint32_t VulkanBindlessManager::RegisterCube(const VkImageView imageView)
	{
		std::scoped_lock lock(m_IndexMutex);

		const uint32_t index = m_Cubes.Allocate();
		SS_CORE_ASSERT(index != BindlessSlotAllocator::Invalid, "Bindless cube array is full");
		if (index == BindlessSlotAllocator::Invalid)
		{
			SS_CORE_ERROR("VulkanBindlessManager: out of bindless cube slots (max {0}); reusing slot 0", MAX_BINDLESS_CUBES);
			return 0;
		}

		WriteImage(BINDING_TEXTURECUBE, index, imageView);
		return index;
	}

	void VulkanBindlessManager::UnregisterTexture(const uint32_t index)
	{
		std::scoped_lock lock(m_IndexMutex);
		m_Textures.Release(index);
	}

	void VulkanBindlessManager::UnregisterCube(const uint32_t index)
	{
		std::scoped_lock lock(m_IndexMutex);
		m_Cubes.Release(index);
	}

	void VulkanBindlessManager::AdvanceFrame(const uint32_t frameSlot)
	{
		std::scoped_lock lock(m_IndexMutex);
		m_Textures.Advance();
		m_Cubes.Advance();

		m_FrameSlot = frameSlot;
		// Never a value on a non-RT device, where binding 2 does not exist: nothing builds a TLAS there.
		if (const auto tlas = m_Tlas.Refresh(frameSlot))
		{
			WriteAccelerationStructure(m_DescriptorSets[frameSlot], *tlas);
		}
	}

	void VulkanBindlessManager::Shutdown()
	{
		if (m_Device == VK_NULL_HANDLE)
			return;

		vkDeviceWaitIdle(m_Device);

		if (m_Layout != VK_NULL_HANDLE)
		{
			vkDestroyDescriptorSetLayout(m_Device, m_Layout, nullptr);
			m_Layout = VK_NULL_HANDLE;
		}

		if (m_DescriptorPool != VK_NULL_HANDLE)
		{
			vkDestroyDescriptorPool(m_Device, m_DescriptorPool, nullptr);
			m_DescriptorPool = VK_NULL_HANDLE;
		}

		// Mark device as null so we don't try to use it again
		m_Device = VK_NULL_HANDLE;
	}
}
