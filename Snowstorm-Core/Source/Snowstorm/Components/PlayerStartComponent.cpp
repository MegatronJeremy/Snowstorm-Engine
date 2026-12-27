#include "PlayerStartComponent.hpp"

#include "Snowstorm/Components/ComponentRegistry.hpp"

#include <rttr/registration.h>

namespace Snowstorm
{
	using namespace rttr;

	RTTR_REGISTRATION
	{
		registration::class_<PlayerStartComponent>("Snowstorm::PlayerStartComponent")
		    .property("Enabled", &PlayerStartComponent::Enabled);
	}

	AUTO_REGISTER_COMPONENT(PlayerStartComponent);
}
