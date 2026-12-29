#pragma once

#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Math/Math.hpp"
#include "Snowstorm/Render/Passes/SpritePass.hpp"
#include "Snowstorm/Render/Pipeline.hpp"
#include "Snowstorm/Render/Texture.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace Snowstorm
{
	class RenderGraph;

	// Content-driven 2D light (#345, render.lights2d.gi): rasterises emissive and occluder sprites into a radiance
	// buffer, jump-floods a distance field from it and marches rays through that field into the light buffer.
	// Light2DRadiance.hpp is the CPU mirror. No descriptor sets of its own: every input is bindless.
	class Light2DGIPass final
	{
	public:
		struct Settings
		{
			uint32_t Rays = 32;
			float Intensity = 1.0f;
		};

		// Appends the passes, adding into `lightBuffer`, which an earlier pass must have cleared. `batch` holds
		// the sprites that emit or block, staged in `sprites`. Does nothing while the shaders compile.
		void AddToGraph(RenderGraph& graph, const std::string& viewport, SpritePass& sprites, SpritePass::Batch batch,
		                uint32_t frameIndex, uint64_t frameCounter, const glm::mat4& viewProjection,
		                const Ref<TextureView>& lightBuffer, Settings settings);

	private:
		// Per viewport.
		struct Buffers
		{
			Ref<TextureView> Radiance;
			Ref<TextureView> Field[2]; // the flood ping-pongs between them
		};

		[[nodiscard]] bool EnsurePipelines();

		Ref<Pipeline> m_Flood;
		Ref<Pipeline> m_Trace;
		std::unordered_map<std::string, Buffers> m_Buffers;
	};
}
