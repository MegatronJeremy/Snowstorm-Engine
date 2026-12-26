#pragma once

#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Render/DescriptorSet.hpp"
#include "Snowstorm/Render/Pipeline.hpp"
#include "Snowstorm/Render/PixelPerfect.hpp"
#include "Snowstorm/Render/RenderTarget.hpp"

#include <string>
#include <unordered_map>
#include <vector>

namespace Snowstorm
{
	class CommandContext;
	class RenderGraph;

	// Integer nearest upscale of a pixel-perfect camera's reference-size image into the present target,
	// black outside it. Owns those images, one per viewport.
	class PixelUpscalePass final
	{
	public:
		// The image the viewport's sprites are drawn into, recreated when its size changes.
		[[nodiscard]] Ref<RenderTarget> EnsureTarget(const std::string& viewport, uint32_t width, uint32_t height);

		// Adds the pass reading the viewport's image from EnsureTarget and writing `present`.
		void AddToGraph(RenderGraph& graph, const std::string& viewport, uint32_t frameIndex,
		                const PixelPerfectFrame& frame, const Ref<RenderTarget>& present);

	private:
		struct View
		{
			Ref<RenderTarget> Source;
			std::vector<Ref<DescriptorSet>> Sets; // per frame in flight
		};

		void EnsurePipeline(PixelFormat colorFormat);
		void Draw(CommandContext& ctx, View& view, uint32_t frameIndex, const PixelPerfectFrame& frame,
		          PixelFormat colorFormat);

		Ref<Pipeline> m_Pipeline;
		PixelFormat m_ColorFormat = PixelFormat::Unknown;
		std::unordered_map<std::string, View> m_Views; // node-based: graph lambdas hold references into it
	};
}
