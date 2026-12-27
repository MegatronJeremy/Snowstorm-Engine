#pragma once

#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Render/PixelPerfect.hpp"

#include <glm/vec2.hpp>

#include <optional>

namespace Snowstorm
{
	inline bool IsPixelPerfect(const CameraComponent& cam)
	{
		return cam.RenderPath == CameraComponent::RenderPathType::Canvas2D &&
		       cam.Projection == CameraComponent::ProjectionType::Orthographic && cam.PixelsPerUnit > 0.0f;
	}

	// Set when the camera renders into its own reference-size target (RenderSystem::RenderCanvas2D).
	inline std::optional<PixelPerfectFrame> LowResFrame(const CameraComponent& cam, const int viewportW,
	                                                    const int viewportH)
	{
		if (!IsPixelPerfect(cam) || !HasReferenceResolution(cam.ReferenceResolution.x, cam.ReferenceResolution.y))
		{
			return std::nullopt;
		}
		return ComputePixelPerfectFrame(viewportW, viewportH, cam.ReferenceResolution.x, cam.ReferenceResolution.y);
	}

	// The part of a viewport that the camera's projection covers, in viewport pixels. Screen-space tools
	// (gizmos, picking, cursor UV) map through this rect rather than the whole viewport.
	struct CameraImageRect
	{
		glm::vec2 Offset{0.0f, 0.0f};
		glm::vec2 Size{0.0f, 0.0f};
	};

	inline CameraImageRect ImageRectOf(const CameraComponent& cam, const glm::vec2& viewportSize)
	{
		const auto frame = LowResFrame(cam, static_cast<int>(viewportSize.x), static_cast<int>(viewportSize.y));
		if (!frame)
		{
			return {{0.0f, 0.0f}, viewportSize};
		}
		// The frame counts rows from the displayed bottom (present targets are stored bottom row first), and
		// this rect from the top. The two differ by a pixel when the remainder is odd.
		const int top = static_cast<int>(viewportSize.y) - frame->TargetHeight * frame->Scale - frame->OffsetY;
		return {{static_cast<float>(frame->OffsetX), static_cast<float>(top)},
		        {static_cast<float>(frame->TargetWidth * frame->Scale),
		         static_cast<float>(frame->TargetHeight * frame->Scale)}};
	}
}
