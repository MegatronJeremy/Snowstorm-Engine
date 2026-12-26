#include "LoadingOverlaySystem.hpp"

#include "Snowstorm/Assets/AssetManagerSingleton.hpp"
#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Systems/LoadingStatus.hpp"

#include <imgui.h>

namespace Snowstorm
{
	void LoadingOverlaySystem::Execute(Timestep)
	{
		auto& assets = SingletonView<AssetManagerSingleton>();
		auto& shaderLib = Application::Get().GetServiceManager().GetService<ShaderLibrary>();

		const uint32_t assetPending = assets.PendingLoadCount();
		const uint32_t shaderPending = shaderLib.PendingCompileCount();

		const LoadingStatus status = MakeLoadingStatus(
		    shaderPending, shaderLib.PendingCompileTotal(), assetPending, assets.PendingLoadTotal());
		if (!status.Visible())
		{
			return;
		}

		const ImGuiViewport* vp = ImGui::GetMainViewport();
		const ImVec2 center = {vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f};

		ImGui::SetNextWindowPos(center, ImGuiCond_Always, {0.5f, 0.5f});
		ImGui::SetNextWindowBgAlpha(0.85f);

		constexpr ImGuiWindowFlags flags =
		    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
		    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;

		if (ImGui::Begin("##LoadingOverlay", nullptr, flags))
		{
			for (uint32_t i = 0; i < status.Count; ++i)
			{
				const auto& bar = status.Bars[i];
				ImGui::Text("%s %u / %u", bar.Label, bar.Progress.Done, bar.Progress.Total);
				ImGui::ProgressBar(bar.Progress.Fraction, ImVec2(260.0f, 0.0f));
			}
		}
		ImGui::End();
	}
}
