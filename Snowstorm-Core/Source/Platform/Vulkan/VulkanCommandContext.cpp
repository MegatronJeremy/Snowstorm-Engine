#include "VulkanCommandContext.hpp"

#include "VulkanBindlessManager.hpp"
#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Core/Log.hpp"

#include "Platform/Vulkan/VulkanContext.hpp"
#include "Platform/Vulkan/VulkanBuffer.hpp"
#include "Platform/Vulkan/VulkanRenderTarget.hpp"
#include "Platform/Vulkan/VulkanComputePipeline.hpp"
#include "Platform/Vulkan/VulkanGraphicsPipeline.hpp"
#include "Platform/Vulkan/VulkanDescriptorSet.hpp"

namespace Snowstorm
{
	namespace
	{
		// Max GPU scopes (passes) timed per frame. A heavy frame runs the depth prepass + G-buffer + velocity,
		// four half-res RT sub-chains each 5-6 passes (GI/AO/reflection/shadow: trace + temporal + a-trous xN +
		// upsample), forward + sky + resolve + upscale + tonemap + LDR chain + editor + the IBL bakes — well past
		// 32. 64 covers all effects on at once with headroom; scopes past this are dropped with a warning rather
		// than overflowing the pool. Pool cost is trivial (2 timestamps + 1 pipeline-stats query per scope).
		constexpr uint32_t kMaxGpuScopes = 64;

		// A layout in which the image is WRITTEN (its LayoutStageAccess carries a write access bit), so a
		// transition INTO it leaves a pending write a later cross-stage read must barrier against. Pure read
		// layouts (SHADER_READ_ONLY, TRANSFER_SRC, PRESENT) return false — they don't produce a new write.
		bool IsWriteLayout(const VkImageLayout layout)
		{
			switch (layout)
			{
			case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL:
			case VK_IMAGE_LAYOUT_GENERAL:              // compute storage read/write (UAV)
			case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: // transfer write
				return true;
			default:
				return false;
			}
		}

		// The command pool a context of this queue kind allocates from (and frees back to). Both pools alias
		// m_GraphicsCommandPool when the device has no dedicated async-compute family, so this is always valid.
		VkCommandPool PoolForQueue(const GpuQueue queue)
		{
			return queue == GpuQueue::AsyncCompute
			           ? VulkanContext::Get().GetComputeCommandPool()
			           : VulkanContext::Get().GetGraphicsCommandPool();
		}
	}

	VulkanCommandContext::VulkanCommandContext(const GpuQueue queue)
	    : m_Queue(queue)
	{
		const VkDevice device = GetVulkanDevice();
		const VkCommandPool pool = PoolForQueue(m_Queue);

		VkCommandBufferAllocateInfo allocInfo{};
		allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocInfo.commandPool = pool;
		allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocInfo.commandBufferCount = 1;

		VkResult result = vkAllocateCommandBuffers(device, &allocInfo, &m_CommandBuffer);
		SS_CORE_ASSERT(result == VK_SUCCESS, "Failed to allocate Vulkan command buffer");

		// Per-pass GPU timing pool. Capacity = kMaxGpuScopes pairs (2 timestamps each). Disabled if the
		// device doesn't support timestamps (timestampPeriod == 0) -- scopes then no-op and report nothing.
		VkPhysicalDeviceProperties props{};
		vkGetPhysicalDeviceProperties(VulkanContext::Get().GetPhysicalDevice(), &props);
		m_TimestampPeriodNs = props.limits.timestampPeriod;
		m_TimestampsSupported = m_TimestampPeriodNs > 0.0f;

		// timestampPeriod is device-wide, but timestamp WRITES are per queue family: a family reporting
		// timestampValidBits == 0 cannot record them at all (vkCmdWriteTimestamp there is a validation error).
		// The graphics family always supports them in practice; a compute-only family is the case that can not,
		// so check the family this context actually targets rather than assuming the device-wide limit applies.
		if (m_TimestampsSupported)
		{
			const auto& ctx = VulkanContext::Get();
			const uint32_t family = m_Queue == GpuQueue::AsyncCompute
			                            ? ctx.GetComputeQueueFamilyIndex()
			                            : ctx.GetGraphicsQueueFamilyIndex();
			uint32_t familyCount = 0;
			vkGetPhysicalDeviceQueueFamilyProperties(ctx.GetPhysicalDevice(), &familyCount, nullptr);
			std::vector<VkQueueFamilyProperties> familyProps(familyCount);
			vkGetPhysicalDeviceQueueFamilyProperties(ctx.GetPhysicalDevice(), &familyCount, familyProps.data());
			if (family >= familyCount || familyProps[family].timestampValidBits == 0)
			{
				SS_CORE_WARN("Queue family {} reports no valid timestamp bits; per-pass GPU timing disabled "
				             "for this context.",
				             family);
				m_TimestampsSupported = false;
			}
		}

		if (m_TimestampsSupported)
		{
			VkQueryPoolCreateInfo qpInfo{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
			qpInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
			qpInfo.queryCount = kMaxGpuScopes * 2;
			if (vkCreateQueryPool(device, &qpInfo, nullptr, &m_TimestampPool) != VK_SUCCESS)
			{
				SS_CORE_WARN("Failed to create per-pass timestamp pool; per-pass GPU timing disabled.");
				m_TimestampsSupported = false;
			}
		}

		// Second pool: fragment-shader-invocation counts (per-pass overdraw metric). Requires the
		// pipelineStatisticsQuery feature (enabled in VulkanContext when supported) and rides the same
		// per-frame reuse as the timestamp pool, so gate it on timestamp support too. Fail-soft: on absence
		// FragInvocations stays 0 and timing is unaffected.
		//
		// Skipped entirely on an async-compute context: there are no fragment shaders on that queue, and a
		// compute-only family is not required to support pipeline-statistics queries at all (querying one
		// there is a validation error), so the pool would be both useless and invalid.
		VkPhysicalDeviceFeatures feats{};
		vkGetPhysicalDeviceFeatures(VulkanContext::Get().GetPhysicalDevice(), &feats);
		if (m_Queue == GpuQueue::Graphics && m_TimestampsSupported && feats.pipelineStatisticsQuery)
		{
			VkQueryPoolCreateInfo psInfo{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
			psInfo.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
			psInfo.queryCount = kMaxGpuScopes;
			psInfo.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
			if (vkCreateQueryPool(device, &psInfo, nullptr, &m_PipelineStatsPool) == VK_SUCCESS)
			{
				m_PipelineStatsSupported = true;
			}
			else
			{
				SS_CORE_WARN("Failed to create pipeline-statistics pool; per-pass overdraw metric disabled.");
			}
		}
	}

	VulkanCommandContext::~VulkanCommandContext()
	{
		const VkDevice device = GetVulkanDevice();
		const VkCommandPool pool = PoolForQueue(m_Queue);

		if (m_TimestampPool != VK_NULL_HANDLE)
		{
			vkDestroyQueryPool(device, m_TimestampPool, nullptr);
			m_TimestampPool = VK_NULL_HANDLE;
		}

		if (m_PipelineStatsPool != VK_NULL_HANDLE)
		{
			vkDestroyQueryPool(device, m_PipelineStatsPool, nullptr);
			m_PipelineStatsPool = VK_NULL_HANDLE;
		}

		if (m_CommandBuffer != VK_NULL_HANDLE)
		{
			vkFreeCommandBuffers(device, pool, 1, &m_CommandBuffer);
			m_CommandBuffer = VK_NULL_HANDLE;
		}
	}

	void VulkanCommandContext::Begin()
	{
		m_IsRendering = false;

		SS_CORE_ASSERT(m_CommandBuffer != VK_NULL_HANDLE, "Command buffer not initialized");

		vkResetCommandBuffer(m_CommandBuffer, 0);

		VkCommandBufferBeginInfo beginInfo{};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

		const VkResult result = vkBeginCommandBuffer(m_CommandBuffer, &beginInfo);
		SS_CORE_ASSERT(result == VK_SUCCESS, "Failed to begin Vulkan command buffer");
	}

	void VulkanCommandContext::End()
	{
		if (m_IsRendering)
		{
			SS_CORE_WARN("VulkanCommandContext::End called while still rendering; ending rendering automatically.");
			EndRenderPass();
		}

		const VkResult res = vkEndCommandBuffer(m_CommandBuffer);
		SS_CORE_ASSERT(res == VK_SUCCESS, "Failed to end Vulkan command buffer");
	}

	void VulkanCommandContext::TransitionLayout(const Ref<Texture>& texture, VkImageLayout newLayout) const
	{
		auto vkTex = std::static_pointer_cast<VulkanTexture>(texture);
		VkImageLayout oldLayout = vkTex->GetCurrentLayout();

		// Redirect layout if this is a depth/stencil aspect
		const VkImageAspectFlags aspect = vkTex->GetAspectMask();
		const bool isDepth = (aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;

		if (isDepth && newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
		{
			newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
		}

		if (oldLayout == newLayout)
			return;

		VkImageMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};

		// Derive tight src/dst scopes from the layouts (see LayoutStageAccess). The src side waits only on
		// the work that used the image in its old layout instead of ALL_COMMANDS/MEMORY_WRITE. For an
		// UNDEFINED old layout the src is NONE/0 -- no prior work to wait on and old contents are discarded.
		const StageAccess src = LayoutStageAccess(oldLayout);
		const StageAccess dst = LayoutStageAccess(newLayout);

		barrier.srcStageMask = (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_PIPELINE_STAGE_2_NONE : src.Stage;
		barrier.srcAccessMask = (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) ? 0 : src.Access;
		barrier.dstStageMask = dst.Stage;
		barrier.dstAccessMask = dst.Access;
		ClampScopeToQueue(barrier.srcStageMask, barrier.srcAccessMask);
		ClampScopeToQueue(barrier.dstStageMask, barrier.dstAccessMask);

		barrier.oldLayout = oldLayout;
		barrier.newLayout = newLayout;
		barrier.image = vkTex->GetImage();
		barrier.subresourceRange = {vkTex->GetAspectMask(), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};

		VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
		dep.imageMemoryBarrierCount = 1;
		dep.pImageMemoryBarriers = &barrier;

		vkCmdPipelineBarrier2(m_CommandBuffer, &dep);
		vkTex->SetCurrentLayout(newLayout);

		// Record the write scope so a later read in a DIFFERENT stage can barrier against it even if the layout
		// looks unchanged. A write layout (color/depth attachment, GENERAL storage, transfer-dst) leaves a
		// pending write; a pure read layout (SHADER_READ_ONLY / TRANSFER_SRC / PRESENT) does NOT — so moving a
		// color target COLOR_ATTACHMENT -> SHADER_READ_ONLY at EndRenderPass keeps the recorded COLOR_WRITE
		// scope (this barrier's src), NOT the read scope. That preserved scope is what the color-write ->
		// compute-read barrier consumes. Barriers themselves make the pending write visible to `dst`, but only
		// to dst's stage; a read in a stage outside dst still needs the recorded scope, so keep it.
		if (IsWriteLayout(newLayout))
		{
			vkTex->SetWriteScope(dst.Stage, dst.Access);
		}
	}

	void VulkanCommandContext::BarrierDepthWriteToRead(const Ref<Texture>& depth)
	{
		// Depth prepass (LATE_FRAGMENT_TESTS write) -> forward pass (EARLY/LATE_FRAGMENT_TESTS test+write) on
		// the same D32 texture. Layout is unchanged (DEPTH_ATTACHMENT_OPTIMAL both sides) so this is a pure
		// execution+memory dependency, not a transition. Emitted between the two passes, outside any rendering.
		auto vkTex = std::static_pointer_cast<VulkanTexture>(depth);
		const VkImageLayout layout = vkTex->GetCurrentLayout();

		VkImageMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
		barrier.srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		barrier.oldLayout = layout;
		barrier.newLayout = layout;
		barrier.image = vkTex->GetImage();
		barrier.subresourceRange = {vkTex->GetAspectMask(), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};

		VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
		dep.imageMemoryBarrierCount = 1;
		dep.pImageMemoryBarriers = &barrier;
		vkCmdPipelineBarrier2(m_CommandBuffer, &dep);
	}

	void VulkanCommandContext::BeginRenderPass(const RenderTarget& target)
	{
		SS_CORE_ASSERT(!m_IsRendering, "BeginRenderPass called while already rendering");

		// Dynamic rendering path
		const auto& vkTarget = dynamic_cast<const VulkanRenderTarget&>(target);

		// Transition every attachment into the layout the VkRenderingAttachmentInfo declares.
		// vkCmdBeginRendering does NOT transition images; without this the attachment's tracked
		// layout (e.g. SHADER_READ_ONLY after being sampled, or UNDEFINED/PRESENT_SRC for the
		// swapchain) won't match the COLOR/DEPTH_ATTACHMENT_OPTIMAL the render pass expects.
		const RenderTargetDesc& desc = vkTarget.GetDesc();
		m_CurrentColorTargets.clear();
		m_CurrentSampledDepthTarget.reset();
		m_CurrentTargetIsSwapchain = desc.IsSwapchainTarget;
		for (const RenderTargetAttachment& a : desc.ColorAttachments)
		{
			const Ref<Texture>& tex = a.View->GetTexture();
			TransitionLayout(tex, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

			if (a.ResolveView)
			{
				// MSAA: `tex` is the multisampled attachment (not sampled, left in COLOR_ATTACHMENT_OPTIMAL);
				// the resolve image is what downstream samples, so it takes the end-of-pass SHADER_READ
				// transition. Both must be COLOR_ATTACHMENT_OPTIMAL for the resolve write during store.
				const Ref<Texture>& resolveTex = a.ResolveView->GetTexture();
				TransitionLayout(resolveTex, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
				m_CurrentColorTargets.push_back(resolveTex);
			}
			else
			{
				m_CurrentColorTargets.push_back(tex);
			}
		}
		if (desc.DepthAttachment.has_value())
		{
			const Ref<Texture>& depthTex = desc.DepthAttachment->View->GetTexture();
			TransitionLayout(depthTex, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
			// A sampleable depth target (shadow map) must become shader-readable after the pass; remember
			// it so EndRenderPass transitions it (a transition can't happen inside the rendering instance).
			if (HasUsage(depthTex->GetDesc().Usage, TextureUsage::Sampled))
			{
				m_CurrentSampledDepthTarget = depthTex;
			}
		}

		// 1. Begin rendering
		VkRenderingInfo renderingInfo{};
		renderingInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		renderingInfo.renderArea.offset = {.x = 0, .y = 0};
		renderingInfo.renderArea.extent = {.width = vkTarget.GetWidth(), .height = vkTarget.GetHeight()};
		renderingInfo.layerCount = 1;

		const auto& colors = vkTarget.GetColorAttachmentInfos();
		renderingInfo.colorAttachmentCount = static_cast<uint32_t>(colors.size());
		renderingInfo.pColorAttachments = colors.empty() ? nullptr : colors.data();

		renderingInfo.pDepthAttachment = vkTarget.GetDepthAttachmentInfo();
		renderingInfo.pStencilAttachment = vkTarget.GetStencilAttachmentInfo();

		vkCmdBeginRendering(m_CommandBuffer, &renderingInfo);
		m_IsRendering = true;

		// Overdraw metric: open an FS-invocation query for THIS graphics pass, tied to the currently-open GPU
		// scope (the RenderGraph opens one BeginGpuScope per pass just before this). Begun inside the rendering
		// instance and ended in EndRenderPass before vkCmdEndRendering (a query must end in the instance it
		// began). One per pass: the m_ActiveStatsQuery guard prevents a second begin if a pass nests renders.
		if (m_PipelineStatsSupported && !m_OpenScopes.empty() && m_ActiveStatsQuery == UINT32_MAX &&
		    m_StatsQueryCursor < kMaxGpuScopes)
		{
			m_ActiveStatsQuery = m_StatsQueryCursor++;
			m_Scopes[m_OpenScopes.back()].StatsQuery = m_ActiveStatsQuery;
			vkCmdBeginQuery(m_CommandBuffer, m_PipelineStatsPool, m_ActiveStatsQuery, 0);
		}

		// Common default: viewport + scissor match target size
		SetViewport(0.0f, 0.0f,
		            static_cast<float>(vkTarget.GetWidth()),
		            static_cast<float>(vkTarget.GetHeight()),
		            0.0f, 1.0f);

		SetScissor(0, 0, vkTarget.GetWidth(), vkTarget.GetHeight());
	}

	void VulkanCommandContext::EndRenderPass()
	{
		SS_CORE_ASSERT(m_IsRendering, "EndRenderPass called but no render pass is active");

		// Close this pass's overdraw query while still inside the rendering instance it was begun in.
		if (m_ActiveStatsQuery != UINT32_MAX)
		{
			vkCmdEndQuery(m_CommandBuffer, m_PipelineStatsPool, m_ActiveStatsQuery);
			m_ActiveStatsQuery = UINT32_MAX;
		}

		vkCmdEndRendering(m_CommandBuffer);
		m_IsRendering = false;

		// Offscreen color targets are rendered to be sampled afterwards (e.g. the editor viewport
		// texture is drawn with ImGui as a combined-image-sampler expecting SHADER_READ_ONLY).
		// Transition them now so the tracked layout matches the descriptor at sample time. The
		// swapchain target is excluded — EndFrame transitions it to PRESENT_SRC.
		if (!m_CurrentTargetIsSwapchain)
		{
			for (const Ref<Texture>& tex : m_CurrentColorTargets)
			{
				TransitionLayout(tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			}
		}
		m_CurrentColorTargets.clear();

		// Sampleable depth target (shadow map): make it shader-readable for the consuming pass. Done here,
		// after vkCmdEndRendering, so the barrier is outside the dynamic-rendering instance.
		if (m_CurrentSampledDepthTarget)
		{
			TransitionLayout(m_CurrentSampledDepthTarget, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			m_CurrentSampledDepthTarget.reset();
		}
	}

	void VulkanCommandContext::SetViewport(const float x, const float y,
	                                       const float width, const float height,
	                                       const float minDepth, const float maxDepth)
	{
		// NOTE: this does NOT apply the Vulkan negative-height Y-flip (.y = y + height, .height = -height).
		// The engine works in un-flipped clip space and is internally consistent that way -- the camera
		// projection, sky ray reconstruction, and shadow-map UVs all assume no flip. Adding the flip here
		// would require compensating in all of those at once. (Earlier this comment claimed a flip the code
		// never did, which sent the #56 shadow work down a multi-hour red herring -- hence this warning.)
		const VkViewport viewport{
		    .x = x,
		    .y = y,
		    .width = width,
		    .height = height,
		    .minDepth = minDepth,
		    .maxDepth = maxDepth};

		vkCmdSetViewport(m_CommandBuffer, 0, 1, &viewport);
	}

	void VulkanCommandContext::SetScissor(const uint32_t x, const uint32_t y,
	                                      const uint32_t width, const uint32_t height)
	{
		const VkRect2D scissor{
		    .offset = {static_cast<int32_t>(x), static_cast<int32_t>(y)},
		    .extent = {width, height}};

		vkCmdSetScissor(m_CommandBuffer, 0, 1, &scissor);
	}

	void VulkanCommandContext::ClearColorRect(const glm::vec4& color, const uint32_t x, const uint32_t y,
	                                          const uint32_t width, const uint32_t height)
	{
		SS_CORE_ASSERT(m_IsRendering, "ClearColorRect called outside a render pass");

		VkClearAttachment attachment{};
		attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		attachment.colorAttachment = 0;
		attachment.clearValue.color = {{color.r, color.g, color.b, color.a}};

		const VkClearRect rect{
		    .rect = {.offset = {static_cast<int32_t>(x), static_cast<int32_t>(y)}, .extent = {width, height}},
		    .baseArrayLayer = 0,
		    .layerCount = 1};

		vkCmdClearAttachments(m_CommandBuffer, 1, &attachment, 1, &rect);
	}

	void VulkanCommandContext::BindPipeline(const Ref<Pipeline>& pipeline)
	{
		SS_CORE_ASSERT(pipeline, "BindPipeline called with null pipeline");

		// Bind graphics or compute based on the pipeline's type; only one "current" pointer is live at a
		// time (the other is reset) so PushConstants knows which layout/stages to use.
		if (pipeline->GetDesc().Type == PipelineType::Compute)
		{
			m_CurrentComputePipeline = std::static_pointer_cast<VulkanComputePipeline>(pipeline);
			m_CurrentGraphicsPipeline.reset();
			vkCmdBindPipeline(m_CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_CurrentComputePipeline->GetHandle());
			m_CurrentPipelineLayout = m_CurrentComputePipeline->GetPipelineLayout();
			m_CurrentBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
		}
		else
		{
			m_CurrentGraphicsPipeline = std::static_pointer_cast<VulkanGraphicsPipeline>(pipeline);
			m_CurrentComputePipeline.reset();
			vkCmdBindPipeline(m_CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_CurrentGraphicsPipeline->GetHandle());
			m_CurrentPipelineLayout = m_CurrentGraphicsPipeline->GetPipelineLayout();
			m_CurrentBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		}
	}

	void VulkanCommandContext::BindDescriptorSet(const Ref<DescriptorSet>& descriptorSet, const uint32_t setIndex)
	{
		SS_CORE_ASSERT(descriptorSet, "BindDescriptorSet called with null descriptor set");
		SS_CORE_ASSERT(m_CurrentPipelineLayout != VK_NULL_HANDLE,
		               "BindDescriptorSet called before BindPipeline (need pipeline layout)");

		const auto vkSet = std::static_pointer_cast<VulkanDescriptorSet>(descriptorSet);
		const VkDescriptorSet setHandle = vkSet->GetHandle();

		vkCmdBindDescriptorSets(
		    m_CommandBuffer,
		    m_CurrentBindPoint,
		    m_CurrentPipelineLayout,
		    setIndex,
		    1,
		    &setHandle,
		    0,
		    nullptr);
	}

	void VulkanCommandContext::BindDescriptorSets(const uint32_t firstSet, const std::vector<Ref<DescriptorSet>>& sets)
	{
		SS_CORE_ASSERT(m_CurrentPipelineLayout != VK_NULL_HANDLE,
		               "BindDescriptorSets called before BindPipeline (need pipeline layout)");
		if (sets.empty())
		{
			return;
		}

		// Unpack to raw handles for one contiguous vkCmdBindDescriptorSets. Sets must be non-null; the
		// caller guarantees they map to ascending, gap-free set indices starting at firstSet.
		std::vector<VkDescriptorSet> handles;
		handles.reserve(sets.size());
		for (const auto& set : sets)
		{
			SS_CORE_ASSERT(set, "BindDescriptorSets: null descriptor set in range");
			handles.push_back(std::static_pointer_cast<VulkanDescriptorSet>(set)->GetHandle());
		}

		vkCmdBindDescriptorSets(
		    m_CommandBuffer,
		    m_CurrentBindPoint,
		    m_CurrentPipelineLayout,
		    firstSet,
		    static_cast<uint32_t>(handles.size()),
		    handles.data(),
		    0,
		    nullptr);
	}

	void VulkanCommandContext::BindDescriptorSet(const Ref<DescriptorSet>& descriptorSet,
	                                             const uint32_t setIndex,
	                                             const uint32_t* dynamicOffsets,
	                                             const uint32_t dynamicOffsetCount)
	{
		SS_CORE_ASSERT(descriptorSet, "BindDescriptorSet(dynamic) called with null descriptor set");
		SS_CORE_ASSERT(m_CurrentPipelineLayout != VK_NULL_HANDLE,
		               "BindDescriptorSet(dynamic) called before BindPipeline (need pipeline layout)");
		SS_CORE_ASSERT((dynamicOffsetCount == 0) || (dynamicOffsets != nullptr),
		               "BindDescriptorSet(dynamic): dynamicOffsets must be non-null when count > 0");

		const auto vkSet = std::static_pointer_cast<VulkanDescriptorSet>(descriptorSet);
		const VkDescriptorSet setHandle = vkSet->GetHandle();

		vkCmdBindDescriptorSets(
		    m_CommandBuffer,
		    m_CurrentBindPoint,
		    m_CurrentPipelineLayout,
		    setIndex,
		    1,
		    &setHandle,
		    dynamicOffsetCount,
		    dynamicOffsets);
	}

	void VulkanCommandContext::PushConstants(const void* data, const uint32_t size, const uint32_t offset)
	{
		SS_CORE_ASSERT(data, "PushConstants called with null data");
		SS_CORE_ASSERT(size > 0, "PushConstants size must be > 0");
		SS_CORE_ASSERT(m_CurrentPipelineLayout != VK_NULL_HANDLE,
		               "PushConstants called before BindPipeline (need pipeline layout)");
		SS_CORE_ASSERT(m_CurrentGraphicsPipeline || m_CurrentComputePipeline,
		               "PushConstants requires a bound graphics or compute pipeline");

		const VkShaderStageFlags stages = m_CurrentGraphicsPipeline
		                                      ? m_CurrentGraphicsPipeline->GetVkPushConstantStagesFor(offset, size)
		                                      : m_CurrentComputePipeline->GetVkPushConstantStagesFor(offset, size);
		SS_CORE_ASSERT(stages != 0,
		               "PushConstants range not declared in PipelineDesc::PushConstants (offset/size mismatch)");

		vkCmdPushConstants(m_CommandBuffer, m_CurrentPipelineLayout, stages, offset, size, data);
	}

	void VulkanCommandContext::TransitionToStorage(const Ref<Texture>& texture)
	{
		TransitionLayout(texture, VK_IMAGE_LAYOUT_GENERAL);
	}

	void VulkanCommandContext::TransitionToSampled(const Ref<Texture>& texture)
	{
		// Auto-redirects to DEPTH_STENCIL_READ_ONLY_OPTIMAL for depth textures inside TransitionLayout.
		TransitionLayout(texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}

	void VulkanCommandContext::BarrierColorWriteToComputeRead(const Ref<Texture>& texture)
	{
		// On the async-compute queue this dependency is already carried: the producing graphics work is
		// ordered by the timeline semaphore, and the image arrived through a queue-family ownership
		// acquire. Recording it here would also be invalid, since the source scope names graphics stages
		// a compute-only family cannot express.
		if (m_Queue == GpuQueue::AsyncCompute)
		{
			return;
		}

		// Execution+memory barrier for a graphics-write -> compute-sampled-read hazard, WITHOUT a layout
		// change. TransitionLayout early-outs when old==new layout, so a color target already left in
		// SHADER_READ_ONLY by its render pass's EndRenderPass gets NO barrier from a Sampled re-declaration —
		// a compute pass could then sample it before the writes are visible (reads stale/black; the metrics
		// pass hit exactly this). Here old==new==SHADER_READ_ONLY, so nothing transitions, but the src/dst
		// scopes form the real write-before-read dependency the layout no-op skipped.
		//
		// The src scope comes from the image's RECORDED write scope (set by TransitionLayout when the image
		// was last in a write layout), not a hardcoded COLOR_WRITE. For the current callers that's exactly
		// COLOR_ATTACHMENT_OUTPUT/COLOR_ATTACHMENT_WRITE (a color target sampled by compute), so behavior is
		// identical; but a depth- or storage-written source now also barriers correctly. Falls back to
		// COLOR_WRITE if nothing was recorded (defensive; shouldn't happen for a written target).
		auto vkTex = std::static_pointer_cast<VulkanTexture>(texture);

		VkPipelineStageFlags2 srcStage = vkTex->GetWriteStage();
		VkAccessFlags2 srcAccess = vkTex->GetWriteAccess();
		if (srcStage == VK_PIPELINE_STAGE_2_NONE)
		{
			srcStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
			srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
		}

		// A GLOBAL memory barrier (VkMemoryBarrier2), NOT an image barrier: the layout is already correct
		// (TransitionToSampled moved it to SHADER_READ_ONLY, or it was already there), so we need only the
		// execution+memory dependency write -> compute-read. An image barrier here would have to name a layout,
		// and pairing oldLayout=SHADER_READ_ONLY with srcAccess=COLOR_ATTACHMENT_WRITE is a malformed
		// layout/access combo sync-validation rejects (a write access on a read-only layout). A global memory
		// barrier carries the same src/dst scopes without a layout, so the dependency is created cleanly — the
		// same shape BarrierComputeStorage uses for compute->compute. Applies to every caller (the G-buffer ->
		// GI compute read that surfaced this, plus the existing scene-color -> metrics/neural/dataset reads).
		VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
		barrier.srcStageMask = srcStage;
		barrier.srcAccessMask = srcAccess;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;

		VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
		dep.memoryBarrierCount = 1;
		dep.pMemoryBarriers = &barrier;
		vkCmdPipelineBarrier2(m_CommandBuffer, &dep);

		// The pending write is now visible to compute-sampled-read; clear the recorded scope so a redundant
		// second barrier isn't emitted if this image is re-declared before being written again.
		vkTex->SetWriteScope(VK_PIPELINE_STAGE_2_NONE, 0);
	}

	void VulkanCommandContext::BarrierComputeStorage()
	{
		// Global compute-write -> compute-read/write barrier for chained dispatches that share storage buffers
		// (neural conv stack: layer N writes a feature buffer layer N+1 reads; auto exposure: atomics into a
		// histogram the previous dispatch cleared). A single VkMemoryBarrier2 over the compute stage covers every
		// storage resource.
		VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;

		VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
		dep.memoryBarrierCount = 1;
		dep.pMemoryBarriers = &barrier;
		vkCmdPipelineBarrier2(m_CommandBuffer, &dep);
	}

	namespace
	{
		uint32_t QueueFamilyFor(const GpuQueue queue)
		{
			const auto& ctx = VulkanContext::Get();
			return queue == GpuQueue::AsyncCompute ? ctx.GetComputeQueueFamilyIndex()
			                                       : ctx.GetGraphicsQueueFamilyIndex();
		}

		// One half of a queue-family ownership transfer. Release and acquire must agree on both family
		// indices, the layout and the subresource range, so they share this builder and differ only in which
		// side of the dependency carries stage/access: the releasing queue names what it finished, the
		// acquiring queue what it is about to do, and the other side must be NONE.
		void RecordOwnershipBarrier(const VkCommandBuffer cmd, const Ref<Texture>& texture,
		                            const uint32_t srcFamily, const uint32_t dstFamily, const bool release)
		{
			const auto vkTex = std::static_pointer_cast<VulkanTexture>(texture);
			const VkImageLayout layout = vkTex->GetCurrentLayout();

			VkImageMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
			// Access masks stay NONE on both halves. The timeline semaphore between the two submissions is
			// itself a full memory dependency, so the transfer needs only the execution scope, and naming a
			// write access here is invalid whenever the image sits in a read-only layout.
			barrier.srcStageMask = release ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_NONE;
			barrier.srcAccessMask = VK_ACCESS_2_NONE;
			barrier.dstStageMask = release ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
			barrier.dstAccessMask = VK_ACCESS_2_NONE;
			barrier.oldLayout = layout;
			barrier.newLayout = layout;
			barrier.srcQueueFamilyIndex = srcFamily;
			barrier.dstQueueFamilyIndex = dstFamily;
			barrier.image = vkTex->GetImage();
			barrier.subresourceRange = {vkTex->GetAspectMask(), 0, VK_REMAINING_MIP_LEVELS, 0,
			                            VK_REMAINING_ARRAY_LAYERS};

			VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
			dep.imageMemoryBarrierCount = 1;
			dep.pImageMemoryBarriers = &barrier;
			vkCmdPipelineBarrier2(cmd, &dep);
		}
	}

	void VulkanCommandContext::ClampScopeToQueue(VkPipelineStageFlags2& stage, VkAccessFlags2& access) const
	{
		if (m_Queue != GpuQueue::AsyncCompute)
		{
			return;
		}

		constexpr VkPipelineStageFlags2 kComputeStages =
		    VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT |
		    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT |
		    VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
		constexpr VkAccessFlags2 kAttachmentAccess =
		    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
		    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
		    VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;

		if ((stage & ~kComputeStages) != 0)
		{
			stage = (stage & kComputeStages) | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		}
		if ((access & kAttachmentAccess) != 0)
		{
			// Only a read replacement: a compute-queue image sits in a storage or read-only layout, and
			// naming a write access on a read-only layout is itself invalid.
			access = (access & ~kAttachmentAccess) | VK_ACCESS_2_SHADER_READ_BIT;
		}
	}

	void VulkanCommandContext::ReleaseTextureToQueue(const Ref<Texture>& texture, const GpuQueue from,
	                                                 const GpuQueue to)
	{
		const uint32_t srcFamily = QueueFamilyFor(from);
		if (const uint32_t dstFamily = QueueFamilyFor(to); srcFamily != dstFamily && texture)
		{
			RecordOwnershipBarrier(m_CommandBuffer, texture, srcFamily, dstFamily, true);
		}
	}

	void VulkanCommandContext::AcquireTextureFromQueue(const Ref<Texture>& texture, const GpuQueue from,
	                                                   const GpuQueue to)
	{
		const uint32_t srcFamily = QueueFamilyFor(from);
		if (const uint32_t dstFamily = QueueFamilyFor(to); srcFamily != dstFamily && texture)
		{
			RecordOwnershipBarrier(m_CommandBuffer, texture, srcFamily, dstFamily, false);
		}
	}

	void VulkanCommandContext::CopyTextureToBuffer(const Ref<Texture>& texture, const Ref<Buffer>& dst,
	                                               const uint32_t mipLevel, const uint32_t arrayLayer)
	{
		SS_CORE_ASSERT(texture && dst, "CopyTextureToBuffer: null texture or buffer");
		auto vkTex = std::static_pointer_cast<VulkanTexture>(texture);
		const auto vkBuf = std::static_pointer_cast<VulkanBuffer>(dst);

		const TextureDesc& d = texture->GetDesc();
		const uint32_t bpp = BytesPerPixel(d.Format);
		SS_CORE_ASSERT(bpp > 0, "CopyTextureToBuffer: unsupported format for readback");
		SS_CORE_ASSERT(mipLevel < d.MipLevels, "CopyTextureToBuffer: mipLevel out of range");
		SS_CORE_ASSERT(arrayLayer < d.ArrayLayers, "CopyTextureToBuffer: arrayLayer out of range");

		// Dimensions of the requested mip (halved per level, min 1). The copy is tightly packed at this mip.
		const uint32_t mipW = std::max(1u, d.Width >> mipLevel);
		const uint32_t mipH = std::max(1u, d.Height >> mipLevel);
		const VkDeviceSize needed = static_cast<VkDeviceSize>(mipW) * mipH * bpp;
		SS_CORE_ASSERT(dst->GetSize() >= needed, "CopyTextureToBuffer: destination buffer too small");

		// The source targets are left in SHADER_READ_ONLY by their render pass. Move to TRANSFER_SRC for the
		// copy, then back so later sampling (editor viewport, tonemap, next frame) still works. TransitionLayout
		// tracks m_CurrentLayout, so both transitions get correct src/dst scopes.
		const VkImageLayout prev = vkTex->GetCurrentLayout();
		TransitionLayout(texture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

		VkBufferImageCopy region{};
		region.bufferOffset = 0;
		region.bufferRowLength = 0;   // tightly packed, no row padding
		region.bufferImageHeight = 0; // tightly packed
		region.imageSubresource.aspectMask = vkTex->GetAspectMask();
		region.imageSubresource.mipLevel = mipLevel;
		region.imageSubresource.baseArrayLayer = arrayLayer;
		region.imageSubresource.layerCount = 1;
		region.imageOffset = {0, 0, 0};
		region.imageExtent = {mipW, mipH, 1};

		vkCmdCopyImageToBuffer(m_CommandBuffer, vkTex->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                       vkBuf->GetHandle(), 1, &region);

		// Make the transfer write visible to a host read (the CPU Map()s this buffer a frame later). The
		// per-frame fence provides the execution wait; this barrier provides the memory-visibility half.
		VkBufferMemoryBarrier2 bufBarrier{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
		bufBarrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
		bufBarrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
		bufBarrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
		bufBarrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
		bufBarrier.buffer = vkBuf->GetHandle();
		bufBarrier.offset = 0;
		bufBarrier.size = VK_WHOLE_SIZE;

		VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
		dep.bufferMemoryBarrierCount = 1;
		dep.pBufferMemoryBarriers = &bufBarrier;
		vkCmdPipelineBarrier2(m_CommandBuffer, &dep);

		// Restore the image to where the render pass left it (SHADER_READ_ONLY), so downstream sampling is valid.
		TransitionLayout(texture, prev);
	}

	void VulkanCommandContext::CopyBufferToTexture(const Ref<Buffer>& src, const Ref<Texture>& texture,
	                                               const uint32_t mipLevel, const uint32_t arrayLayer,
	                                               const uint64_t srcOffset)
	{
		SS_CORE_ASSERT(src && texture, "CopyBufferToTexture: null buffer or texture");
		auto vkTex = std::static_pointer_cast<VulkanTexture>(texture);
		const auto vkBuf = std::static_pointer_cast<VulkanBuffer>(src);

		const TextureDesc& d = texture->GetDesc();
		const uint32_t bpp = BytesPerPixel(d.Format);
		SS_CORE_ASSERT(bpp > 0, "CopyBufferToTexture: unsupported format for upload");
		SS_CORE_ASSERT(mipLevel < d.MipLevels, "CopyBufferToTexture: mipLevel out of range");
		SS_CORE_ASSERT(arrayLayer < d.ArrayLayers, "CopyBufferToTexture: arrayLayer out of range");
		SS_CORE_ASSERT(HasUsage(d.Usage, TextureUsage::TransferDst),
		               "CopyBufferToTexture: texture must include TextureUsage::TransferDst");

		const uint32_t mipW = std::max(1u, d.Width >> mipLevel);
		const uint32_t mipH = std::max(1u, d.Height >> mipLevel);
		const VkDeviceSize needed = static_cast<VkDeviceSize>(mipW) * mipH * bpp;
		SS_CORE_ASSERT(src->GetSize() >= srcOffset + needed, "CopyBufferToTexture: source buffer too small");

		// A texture that has never been transitioned is UNDEFINED, which is not a legal destination layout,
		// so there is nothing to restore on the first upload — leave it sampled instead. (The readback path
		// above never hits this: its source is always a render target a pass has already written.)
		const VkImageLayout current = vkTex->GetCurrentLayout();
		const VkImageLayout restore = (current == VK_IMAGE_LAYOUT_UNDEFINED) ? vkTex->GetReadyLayout() : current;

		TransitionLayout(texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		VkBufferImageCopy region{};
		region.bufferOffset = srcOffset;
		region.bufferRowLength = 0;   // tightly packed, no row padding
		region.bufferImageHeight = 0; // tightly packed
		region.imageSubresource.aspectMask = vkTex->GetAspectMask();
		region.imageSubresource.mipLevel = mipLevel;
		region.imageSubresource.baseArrayLayer = arrayLayer;
		region.imageSubresource.layerCount = 1;
		region.imageOffset = {0, 0, 0};
		region.imageExtent = {mipW, mipH, 1};

		vkCmdCopyBufferToImage(m_CommandBuffer, vkBuf->GetHandle(), vkTex->GetImage(),
		                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

		// Restore the layout AND make the transfer write visible, in one barrier. TransitionLayout is not
		// used here because it derives its dst scope from the layout, and SHADER_READ_ONLY maps to
		// FRAGMENT_SHADER alone (VulkanCommon.cpp LayoutStageAccess). A texture uploaded this way is also
		// read from COMPUTE in the same command buffer (the path tracer and the RT passes sample material
		// albedo through the bindless table), and nothing downstream would repair that: the layout ends up
		// unchanged, so a later TransitionLayout early-outs, and a graph barrier is only derived for
		// textures a pass declares in Reads. So name both consumer stages explicitly.
		//
		// No host barrier on the source, unlike the readback path: the host access here is a WRITE that
		// happened before submit, ordered by the frame fence.
		VkImageMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
		barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
		ClampScopeToQueue(barrier.srcStageMask, barrier.srcAccessMask);
		ClampScopeToQueue(barrier.dstStageMask, barrier.dstAccessMask);
		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.newLayout = restore;
		barrier.image = vkTex->GetImage();
		barrier.subresourceRange = {vkTex->GetAspectMask(), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};

		VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
		dep.imageMemoryBarrierCount = 1;
		dep.pImageMemoryBarriers = &barrier;
		vkCmdPipelineBarrier2(m_CommandBuffer, &dep);

		vkTex->SetCurrentLayout(restore);
	}

	void VulkanCommandContext::ResetState()
	{
		m_IsRendering = false;
		m_CurrentPipelineLayout = VK_NULL_HANDLE;
		m_CurrentBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		m_CurrentGraphicsPipeline.reset();
		m_CurrentComputePipeline.reset();
	}

	void VulkanCommandContext::BeginGpuScope(const std::string& name)
	{
		// Emit the RenderDoc/PIX region label FIRST, unconditionally: it is independent of timestamp support
		// and of the scope-overflow drop below. The RenderGraph always calls Begin/EndGpuScope in balanced
		// pairs, so labels stay balanced even when a scope is dropped for timing or timestamps are absent.
		// Grey by default; the timer path doesn't affect it.
		BeginDebugLabel(name, 0.55f, 0.65f, 0.85f);

		if (!m_TimestampsSupported)
		{
			return;
		}
		if (m_ScopeQueryCursor + 2 > kMaxGpuScopes * 2)
		{
			SS_CORE_WARN("GPU scope '{}' dropped: exceeded kMaxGpuScopes ({}) this frame.", name, kMaxGpuScopes);
			return;
		}
		// Record the scope (its depth is the current open-scope nesting) and push it onto the open stack, so a
		// nested EndGpuScope closes the right one.
		const auto index = static_cast<uint32_t>(m_Scopes.size());
		m_Scopes.push_back({.Name = name, .StartQuery = m_ScopeQueryCursor, .Depth = static_cast<uint32_t>(m_OpenScopes.size())});
		m_OpenScopes.push_back(index);

		// BOTH start and end stamps at BOTTOM_OF_PIPE (not TOP at the start). A start stamp at TOP_OF_PIPE
		// fires when prior commands merely *reach* the command processor, before they finish executing -- so
		// a scope's measured time would absorb the still-draining tail of the previous pass (the classic
		// "Sky ate the mesh's time" symptom). Anchoring the start at BOTTOM_OF_PIPE means "all prior work has
		// completed", so the delta to this scope's BOTTOM_OF_PIPE end is its own work. This is Tracy's fix
		// (wolfpld/tracy#38); the TOP->BOTTOM idiom in the Vulkan samples is only correct for a single
		// whole-frame timer, not adjacent/nested per-pass scopes.
		vkCmdWriteTimestamp(m_CommandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_TimestampPool, m_ScopeQueryCursor);
		m_ScopeQueryCursor += 2;
		m_ScopesRecorded = true;
	}

	void VulkanCommandContext::EndGpuScope()
	{
		// Close the debug-label region FIRST and unconditionally, mirroring BeginGpuScope: it must balance
		// every BeginDebugLabel regardless of timestamp support or whether the timer scope was dropped.
		EndDebugLabel();

		if (!m_TimestampsSupported || m_OpenScopes.empty())
		{
			return;
		}
		// Close the most recently opened scope (LIFO). Its end stamp goes in StartQuery+1 -- using the stored
		// start slot, not the cursor, is what makes nesting correct (Begin A, Begin B, End B, End A).
		const uint32_t index = m_OpenScopes.back();
		m_OpenScopes.pop_back();
		vkCmdWriteTimestamp(m_CommandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_TimestampPool, m_Scopes[index].StartQuery + 1);
	}

	void VulkanCommandContext::BeginDebugLabel(const std::string& name, const float r, const float g, const float b)
	{
		// volk loads vkCmdBeginDebugUtilsLabelEXT only when VK_EXT_debug_utils is enabled; a null pointer
		// means the extension is off, so skip rather than crash (same guard as SetVulkanObjectName).
		if (vkCmdBeginDebugUtilsLabelEXT == nullptr)
		{
			return;
		}
		VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
		label.pLabelName = name.c_str();
		label.color[0] = r;
		label.color[1] = g;
		label.color[2] = b;
		label.color[3] = 1.0f;
		vkCmdBeginDebugUtilsLabelEXT(m_CommandBuffer, &label);
	}

	void VulkanCommandContext::EndDebugLabel()
	{
		if (vkCmdEndDebugUtilsLabelEXT == nullptr)
		{
			return;
		}
		vkCmdEndDebugUtilsLabelEXT(m_CommandBuffer);
	}

	void VulkanCommandContext::InsertDebugLabel(const std::string& name, const float r, const float g, const float b)
	{
		if (vkCmdInsertDebugUtilsLabelEXT == nullptr)
		{
			return;
		}
		VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
		label.pLabelName = name.c_str();
		label.color[0] = r;
		label.color[1] = g;
		label.color[2] = b;
		label.color[3] = 1.0f;
		vkCmdInsertDebugUtilsLabelEXT(m_CommandBuffer, &label);
	}

	std::vector<GpuScope> VulkanCommandContext::CollectGpuScopes()
	{
		std::vector<GpuScope> result;

		if (!m_TimestampsSupported)
		{
			return result;
		}

		// Resolve the prior recording's pairs (its submission has retired -- BeginFrame waited on this slot's
		// fence before re-recording). m_Scopes still holds that recording's records. ms = (end-start)*tick.
		if (m_ScopesRecorded && !m_Scopes.empty())
		{
			const uint32_t queryCount = m_ScopeQueryCursor; // pairs written this recording
			std::vector<uint64_t> stamps(queryCount, 0);
			const VkDevice device = GetVulkanDevice();

			// FS-invocation results for the stats queries begun this recording (all were ended in
			// EndRenderPass, so [0, cursor) are complete -- no VK_NOT_READY, no WAIT bit needed).
			std::vector<uint64_t> frags(m_StatsQueryCursor, 0);
			const bool statsOk = m_PipelineStatsSupported && m_StatsQueryCursor > 0 &&
			                     vkGetQueryPoolResults(device, m_PipelineStatsPool, 0, m_StatsQueryCursor,
			                                           frags.size() * sizeof(uint64_t), frags.data(),
			                                           sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;

			if (vkGetQueryPoolResults(device, m_TimestampPool, 0, queryCount,
			                          stamps.size() * sizeof(uint64_t), stamps.data(),
			                          sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
			{
				result.reserve(m_Scopes.size());
				for (const ScopeRecord& scope : m_Scopes)
				{
					const uint64_t start = stamps[scope.StartQuery];
					const uint64_t end = stamps[scope.StartQuery + 1];
					const float ms = static_cast<float>(end - start) * m_TimestampPeriodNs * 1e-6f;
					const uint64_t fi = (statsOk && scope.StatsQuery != UINT32_MAX) ? frags[scope.StatsQuery] : 0;
					const double nsPerTick = m_TimestampPeriodNs;
					result.push_back({.Name = scope.Name,
					                  .Milliseconds = ms,
					                  .Depth = scope.Depth,
					                  .FragInvocations = fi,
					                  .StartNs = static_cast<uint64_t>(static_cast<double>(start) * nsPerTick),
					                  .EndNs = static_cast<uint64_t>(static_cast<double>(end) * nsPerTick),
					                  .Queue = m_Queue});
				}
			}
		}

		// Reset both pools for this frame's recording (outside any render pass -- called at frame start) and
		// clear the records; this frame's BeginGpuScope / BeginRenderPass calls will repopulate them.
		vkCmdResetQueryPool(m_CommandBuffer, m_TimestampPool, 0, kMaxGpuScopes * 2);
		if (m_PipelineStatsPool != VK_NULL_HANDLE)
		{
			vkCmdResetQueryPool(m_CommandBuffer, m_PipelineStatsPool, 0, kMaxGpuScopes);
		}
		m_Scopes.clear();
		m_OpenScopes.clear();
		m_ScopeQueryCursor = 0;
		m_StatsQueryCursor = 0;
		m_ActiveStatsQuery = UINT32_MAX;
		return result;
	}

	void VulkanCommandContext::BindVertexBuffer(const Ref<Buffer>& vertexBuffer,
	                                            const uint32_t binding,
	                                            const uint64_t offset)
	{
		const auto vkBuffer = std::static_pointer_cast<VulkanBuffer>(vertexBuffer);
		const VkBuffer buf = vkBuffer->GetHandle();
		const VkDeviceSize offs = offset;

		vkCmdBindVertexBuffers(m_CommandBuffer, binding, 1, &buf, &offs);
	}

	void VulkanCommandContext::BindGlobalResources()
	{
		SS_CORE_ASSERT(m_CurrentPipelineLayout != VK_NULL_HANDLE, "Must bind pipeline before global resources");

		// Bind Set 3 (Bindless)
		VkDescriptorSet bindlessSet = VulkanBindlessManager::Get().GetDescriptorSet();
		vkCmdBindDescriptorSets(m_CommandBuffer,
		                        m_CurrentBindPoint,
		                        m_CurrentPipelineLayout,
		                        3, 1, &bindlessSet, 0, nullptr);
	}

	void VulkanCommandContext::Draw(const uint32_t vertexCount, const uint32_t instanceCount,
	                                const uint32_t firstVertex)
	{
		vkCmdDraw(m_CommandBuffer, vertexCount, instanceCount, firstVertex, 0);
	}

	void VulkanCommandContext::DrawIndexed(const Ref<Buffer>& indexBuffer,
	                                       const IndexType indexType,
	                                       const uint32_t indexCount,
	                                       const uint32_t instanceCount,
	                                       const uint32_t firstIndex,
	                                       const int32_t vertexOffset,
	                                       const uint32_t firstInstance)
	{
		// Assume indexBuffer wraps a VulkanBuffer with index data.
		const auto vkIndexBuffer = std::static_pointer_cast<VulkanBuffer>(indexBuffer);
		const VkBuffer buf = vkIndexBuffer->GetHandle();

		const VkIndexType vkIndexType =
		    indexType == IndexType::UInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;

		vkCmdBindIndexBuffer(m_CommandBuffer, buf, 0, vkIndexType);
		vkCmdDrawIndexed(m_CommandBuffer, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
	}

	void VulkanCommandContext::Dispatch(const uint32_t groupX,
	                                    const uint32_t groupY,
	                                    const uint32_t groupZ)
	{
		vkCmdDispatch(m_CommandBuffer, groupX, groupY, groupZ);
	}
}
