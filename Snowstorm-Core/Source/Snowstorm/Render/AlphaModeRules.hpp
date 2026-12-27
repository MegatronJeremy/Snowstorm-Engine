#pragma once

#include "Snowstorm/Assets/MaterialAsset.hpp"

#include <cstdint>

namespace Snowstorm
{
	// Only Blend needs its own pipeline (blend on, depth write off); Opaque and Mask share one.
	[[nodiscard]] constexpr bool AlphaModeUsesBlendPipeline(const AlphaMode mode)
	{
		return mode == AlphaMode::Blend;
	}

	// The material and RT GPU layouts carry only the mask flag, so Blend reads as opaque there.
	[[nodiscard]] constexpr bool AlphaModeSetsMaskFlag(const AlphaMode mode)
	{
		return mode == AlphaMode::Mask;
	}

	// A Blend material routes through the sorted transparent pass only with render.transparent on and a built
	// blend pipeline; otherwise it renders as opaque.
	[[nodiscard]] constexpr bool IsSortedTransparentRule(const bool transparentPassOn, const AlphaMode mode, const bool hasBlendPipeline)
	{
		return transparentPassOn && AlphaModeUsesBlendPipeline(mode) && hasBlendPipeline;
	}

	enum class ShadowCasterRoute : uint8_t
	{
		Solid,       // position-only depth draw
		AlphaTested, // clips albedo.a * BaseColor.a against AlphaCutoff
		Skip,        // every texel is below the cutoff, so nothing is cast
	};

	// How a material casts into a raster shadow map. A sorted-transparent (Blend) material casts a cutout at
	// its AlphaCutoff. With the transparent pass off, Blend is drawn solid and so casts solid.
	[[nodiscard]] constexpr ShadowCasterRoute RouteShadowCaster(const bool maskFlag, const bool sortedTransparent,
	                                                            const bool hasAlbedoTexture, const float baseAlpha,
	                                                            const float alphaCutoff)
	{
		// Exact with or without a texture, since texel alpha is at most 1.
		if (sortedTransparent && baseAlpha < alphaCutoff)
		{
			return ShadowCasterRoute::Skip;
		}
		return (maskFlag || sortedTransparent) && hasAlbedoTexture ? ShadowCasterRoute::AlphaTested : ShadowCasterRoute::Solid;
	}
}
