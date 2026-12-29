#pragma once

#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Math/Math.hpp"
#include "Snowstorm/Render/Buffer.hpp"
#include "Snowstorm/Render/DescriptorSet.hpp"
#include "Snowstorm/Render/Light2DMath.hpp"
#include "Snowstorm/Render/Pipeline.hpp"
#include "Snowstorm/Render/RenderTarget.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Snowstorm
{
	class CommandContext;
	class RenderGraph;

	// The 2D light buffer (#345): an RGBA16F image per Canvas2D viewport, cleared to the ambient colour, with
	// the point lights added into it. Lit sprites multiply by it. As in SpritePass, every viewport's lights for
	// a frame share one buffer, uploaded by the first draw.
	class Light2DPass final
	{
	public:
		// Appends the "Lights2D" pass and returns the buffer it fills.
		[[nodiscard]] Ref<Texture> AddToGraph(RenderGraph& graph, const std::string& viewport, uint32_t frameIndex,
		                                      uint64_t frameCounter, const glm::mat4& viewProjection,
		                                      const Light2DFrame& lights, uint32_t width, uint32_t height);

		[[nodiscard]] const Ref<TextureView>& GetBuffer(const std::string& viewport) const { return m_Buffers.at(viewport); }

		// The bindless index of the viewport's buffer. AddToGraph must have run for that viewport.
		[[nodiscard]] uint32_t GetBindlessIndex(const std::string& viewport) const;

	private:
		void EnsurePipeline();
		void Upload(uint32_t frameIndex);
		void Draw(CommandContext& ctx, uint32_t frameIndex, const glm::mat4& viewProjection, uint32_t first,
		          uint32_t count);

		Ref<Pipeline> m_Pipeline;
		std::unordered_map<std::string, Ref<TextureView>> m_Buffers; // by viewport

		std::vector<Light2DInstance> m_Staged;
		uint64_t m_StagedFrame = UINT64_MAX;
		uint64_t m_UploadedFrame = UINT64_MAX;

		// Per frame in flight.
		std::vector<Ref<Buffer>> m_InstanceBuffers;
		std::vector<Ref<DescriptorSet>> m_Sets;
	};
}
