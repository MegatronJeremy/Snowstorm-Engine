#include "Light2DComponent.hpp"

#include "ComponentRegistry.hpp"

#include <rttr/registration.h>

namespace Snowstorm
{
	RTTR_REGISTRATION
	{
		using namespace rttr;

		registration::enumeration<Light2DType>("Light2DType")(
		    value("Point", Light2DType::Point),
		    value("Global", Light2DType::Global));

		registration::class_<Light2DComponent>("Snowstorm::Light2DComponent")
		    .property("Type", &Light2DComponent::Type)
		    .property("Color", &Light2DComponent::Color)(metadata("Color", true))
		    .property("Intensity", &Light2DComponent::Intensity)(metadata("Min", 0.0f), metadata("Speed", 0.01f))
		    .property("Radius", &Light2DComponent::Radius)(metadata("Min", 0.0f), metadata("Speed", 0.1f))
		    .property("Falloff", &Light2DComponent::Falloff)(metadata("Min", 0.01f), metadata("Speed", 0.01f));
	}

	AUTO_REGISTER_COMPONENT(Light2DComponent);
}
