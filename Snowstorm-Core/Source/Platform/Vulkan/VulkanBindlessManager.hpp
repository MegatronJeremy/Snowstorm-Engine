#pragma once

#include "VulkanCommon.hpp"

#include "Snowstorm/Render/BindlessSlotAllocator.hpp"
#include "Snowstorm/Render/FrameSlotRing.hpp"

#include <array>
#include <mutex>

namespace Snowstorm
{
	class VulkanBindlessManager
	{
	public:
		void Init();
		void Shutdown();

		static VulkanBindlessManager& Get();

		//-- Assigns a global index and updates the descriptor set immediately.
		// RegisterTexture -> binding 0 (Texture2D[]); RegisterCube -> binding 1 (TextureCube[]). Cube views
		// can't live in the 2D array because HLSL types differ (Texture2D vs TextureCube), so they get a
		// parallel binding in the same set. Both are VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE (view-type agnostic
		// at the Vulkan layer); the cube-ness comes from the image view's VK_IMAGE_VIEW_TYPE_CUBE.
		uint32_t RegisterTexture(VkImageView imageView);
		uint32_t RegisterCube(VkImageView imageView);

		// Repoint an already-allocated 2D texture slot at a different image view (UPDATE_AFTER_BIND makes
		// this legal while the set is bound). Used by async texture loading: a slot is first registered with
		// a placeholder view, then rewritten to the real texture when its decode+upload finishes — the slot
		// index (baked into material constants) never changes, so no material needs patching. Main thread.
		void WriteTexture(uint32_t index, VkImageView imageView);

		// Return a slot to the free-list. It is quarantined for kRetireFrames AdvanceFrame() calls before it
		// can be handed out again (frames in flight may still sample it). Slot 0 (2D) and the cube sentinel
		// are ignored. Thread-safe.
		void UnregisterTexture(uint32_t index);
		void UnregisterCube(uint32_t index);

		// Once per frame, after the in-flight fence wait of `frameSlot` and before any command buffer of the
		// frame binds the set. Makes that slot's set current and writes a pending TLAS into it.
		void AdvanceFrame(uint32_t frameSlot);

		// Max frames in flight (2) + 1.
		static constexpr uint32_t kRetireFrames = 3;

		// The scene's acceleration structure for binding 2 (#118), read by ray-query shaders. Takes effect at the
		// next AdvanceFrame, so call it before the frame begins. Only present when the device supports RT (the
		// binding is created conditionally in Init). Main thread.
		void SetAccelerationStructure(VkAccelerationStructureKHR tlas);

		// The TLAS is being destroyed: a set not yet refreshed must not be written with it.
		void ForgetAccelerationStructure(VkAccelerationStructureKHR tlas);

		[[nodiscard]] VkDescriptorSet GetDescriptorSet() const { return m_DescriptorSets[m_FrameSlot]; }
		[[nodiscard]] VkDescriptorSetLayout GetLayout() const { return m_Layout; }

		// One set per frame in flight: binding 2 cannot be UPDATE_AFTER_BIND (the spec forbids it for
		// acceleration structures), so it is written only into a set that no pending command buffer uses.
		static constexpr uint32_t kFrameSets = 2;

		static constexpr uint32_t MAX_BINDLESS_TEXTURES = 10000;
		static constexpr uint32_t MAX_BINDLESS_CUBES = 256;

		static constexpr uint32_t BINDING_TEXTURE2D = 0;
		static constexpr uint32_t BINDING_TEXTURECUBE = 1;
		static constexpr uint32_t BINDING_TLAS = 2; // single-slot acceleration structure (#118; RT only)

	private:
		// Bindings 0 and 1 are identical in every set.
		void WriteImage(uint32_t binding, uint32_t index, VkImageView imageView);
		void WriteAccelerationStructure(VkDescriptorSet set, VkAccelerationStructureKHR tlas) const;

		VkDevice m_Device = VK_NULL_HANDLE;
		VkDescriptorPool m_DescriptorPool = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_Layout = VK_NULL_HANDLE;
		std::array<VkDescriptorSet, kFrameSets> m_DescriptorSets{};
		uint32_t m_FrameSlot = 0;
		PerFrameSlotValue<VkAccelerationStructureKHR, kFrameSets> m_Tlas;

		bool m_RayTracing = false; // binding 2 (TLAS) present only when the device supports RT

		// Cube slot 0 is RESERVED as the "no cube" sentinel: FrameCB cube indices (IrradianceCube,
		// PrefilteredCube) use `== 0` to mean "unset -> fall back" (analytic ambient), and DefaultLit's
		// reflection miss-path does the same. Handing slot 0 to a real cube makes that cube read as "off" —
		// which is exactly the bug where the first-registered cube (the irradiance map on a procedural-sky
		// scene with no skybox cube) landed at 0 and silently disabled IBL. The 2D array gets this guarantee
		// for free (an async placeholder texture consumes 2D slot 0 at startup); cubes have no placeholder,
		// so reserve it explicitly by starting handout at 1.
		BindlessSlotAllocator m_Textures{MAX_BINDLESS_TEXTURES, 0, kRetireFrames};
		BindlessSlotAllocator m_Cubes{MAX_BINDLESS_CUBES, 1, kRetireFrames};
		std::mutex m_IndexMutex;
	};
}
