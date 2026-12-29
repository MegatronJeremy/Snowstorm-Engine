#pragma once

#include "Snowstorm/Components/CameraPathComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Render/RendererService.hpp"

namespace Snowstorm
{
	// The camera half of a FrameViewInfo: the pose, and the route frame it was posed at.
	inline void StampCameraView(RendererService::FrameViewInfo& view, const TransformComponent* transform,
	                            const CameraPathComponent* path)
	{
		if (!transform)
		{
			return;
		}
		view.CameraPosition = transform->Position;
		view.CameraRotation = transform->Rotation;
		if (path)
		{
			view.PathFrame = path->Frame;
			view.PathActive = path->Started;
		}
	}
}
