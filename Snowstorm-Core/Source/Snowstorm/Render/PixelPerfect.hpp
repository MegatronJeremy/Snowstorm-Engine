#pragma once

#include <algorithm>
#include <cmath>

namespace Snowstorm
{
	// Pixel-perfect 2D camera math (#340). A texel is 1/PixelsPerUnit world units; the camera is
	// pixel-perfect when every texel spans the same whole number of screen pixels.

	// Largest integer factor at which the reference resolution fits the viewport, at least 1 so a viewport
	// smaller than the reference still renders (cropped) rather than collapsing. A non-positive reference
	// axis does not constrain; with no constraint at all the factor is 1.
	inline int PixelPerfectScale(float viewportW, float viewportH, float referenceW, float referenceH)
	{
		int scale = 0;
		const auto fit = [&scale](float viewport, float reference)
		{
			if (reference < 1.0f)
				return;
			const int s = std::max(1, static_cast<int>(std::floor(viewport / reference)));
			scale = scale == 0 ? s : std::min(scale, s);
		};
		fit(viewportW, referenceW);
		fit(viewportH, referenceH);
		return std::max(scale, 1);
	}

	// Full view height in world units at which one texel covers exactly `scale` screen pixels.
	inline float PixelPerfectOrthographicSize(float viewportH, float pixelsPerUnit, int scale)
	{
		return viewportH / (pixelsPerUnit * static_cast<float>(std::max(scale, 1)));
	}

	// Camera position along one axis such that both view edges lie on the texel grid. An odd extent puts
	// the view centre half a texel off the grid.
	inline float SnapToTexel(float worldCoord, float pixelsPerUnit, int extentTexels = 0)
	{
		const float half = static_cast<float>(extentTexels & 1) * 0.5f;
		return (std::round(worldCoord * pixelsPerUnit - half) + half) / pixelsPerUnit;
	}

	// The low-resolution image a pixel-perfect camera renders, and where its integer upscale lands.
	struct PixelPerfectFrame
	{
		int Scale = 1;
		int TargetWidth = 0;
		int TargetHeight = 0;
		// First column and row of the upscaled image in the present target, whose row 0 is displayed at the
		// bottom. Negative when the viewport is smaller than the reference, which crops the image centred.
		int OffsetX = 0;
		int OffsetY = 0;
	};

	// A set reference axis fixes the target's extent, so the viewport remainder is letterboxed. An unset
	// one takes as many whole texels as the viewport holds, even so the camera stays on the grid.
	inline PixelPerfectFrame ComputePixelPerfectFrame(int viewportW, int viewportH, float referenceW, float referenceH)
	{
		// Bounds the allocation: the reference is free-form scene data.
		constexpr float kMaxExtent = 8192.0f;
		const float refW = std::floor(std::min(referenceW, kMaxExtent));
		const float refH = std::floor(std::min(referenceH, kMaxExtent));

		PixelPerfectFrame f;
		f.Scale = PixelPerfectScale(static_cast<float>(viewportW), static_cast<float>(viewportH), refW, refH);
		const auto extent = [&f](int viewport, float reference)
		{
			return reference >= 1.0f ? static_cast<int>(reference) : std::max(2, (viewport / f.Scale) & ~1);
		};
		f.TargetWidth = extent(viewportW, refW);
		f.TargetHeight = extent(viewportH, refH);
		// An arithmetic shift rounds toward negative infinity, so cropping and letterboxing split alike.
		f.OffsetX = (viewportW - f.TargetWidth * f.Scale) >> 1;
		f.OffsetY = (viewportH - f.TargetHeight * f.Scale) >> 1;
		return f;
	}

	// Without a reference resolution there is no low-resolution image: the camera draws at viewport size.
	inline bool HasReferenceResolution(float referenceW, float referenceH)
	{
		return referenceW >= 1.0f || referenceH >= 1.0f;
	}
}
