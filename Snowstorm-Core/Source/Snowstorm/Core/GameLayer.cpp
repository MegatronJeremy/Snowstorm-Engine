#include "Snowstorm/Core/GameLayer.hpp"

#include "Snowstorm/Assets/AssetCook.hpp"
#include "Snowstorm/Assets/AssetManagerSingleton.hpp"
#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/GameCameraRule.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Project/Project.hpp"
#include "Snowstorm/Project/ProjectSerializer.hpp"
#include "Snowstorm/Systems/CoreSystems.hpp"
#include "Snowstorm/Systems/ViewportResizeRule.hpp"
#include "Snowstorm/World/Entity.hpp"
#include "Snowstorm/World/SceneSerializer.hpp"
#include "Snowstorm/World/World.hpp"

#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/CameraControllerComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/RenderTargetComponent.hpp"
#include "Snowstorm/Components/TagComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/ViewportComponent.hpp"
#include "Snowstorm/Components/VisibilityComponents.hpp"

#include "Snowstorm/Render/RendererUtils.hpp"
#include "Snowstorm/Render/Shader.hpp"
#include "Snowstorm/Render/SceneBounds.hpp"
#include "Snowstorm/Core/PlatformDetection.hpp"
#include <spdlog/fmt/fmt.h>
#include "Snowstorm/Utility/EnginePaths.hpp"

#ifdef SS_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace Snowstorm
{
	namespace
	{
		// A player that cannot show what it was asked to show says so and exits: the alternative is an
		// engine default sky over no geometry, which reads as a rendering bug. Headless runs (smoke, perf,
		// quality capture) only log, since a modal dialog would hang them; the [error] fails their gate.
		void FailBoot(const std::string& what)
		{
			SS_CORE_ERROR("Runtime: {}", what);
#ifdef SS_PLATFORM_WINDOWS
			const bool headless = CVars::Headless.Get() || CVars::SmokeFrames.Get() > 0 || CVars::PerfBenchFrames.Get() > 0 ||
			                      CVars::QualityCaptureFrames.Get() > 0;
			if (!headless)
			{
				MessageBoxA(nullptr, what.c_str(), "Snowstorm-Runtime cannot start", MB_OK | MB_ICONERROR);
			}
#endif
			Application::Get().Close();
		}

		// The window size, or render.resolution when forced. The present pass scales it to the window.
		ViewportResizeRule::Resolved RuntimeViewportSize()
		{
			const auto& window = Application::Get().GetWindow();
			return ViewportResizeRule::ResolveSize(false, {}, {window.GetWidth(), window.GetHeight()},
			                                       CVars::ResolutionWidth.Get(), CVars::ResolutionHeight.Get());
		}
	}

	GameLayer::GameLayer(std::function<void(World&)> registerGameSystems, std::string defaultProject)
	    : Layer("GameLayer"), m_RegisterGameSystems(std::move(registerGameSystems)),
	      m_DefaultProject(std::move(defaultProject))
	{
	}

	void GameLayer::OnAttach()
	{
		m_World = CreateRef<World>();

		// Boot the real startup project (startup.project, default Projects/Sandbox/Sandbox.ssproj), same as
		// the editor. Content resolves under the project dir; engine assets (shaders/caches) stay CWD-relative.
		// Fall back to a CWD-rooted implicit project if the .ssproj is missing (fail-soft).
		if (!Project::GetActive())
		{
			// A game boots ITS OWN project unless told otherwise, which is what separates a game
			// executable from the generic player. Snowstorm-Pong used to load Sandbox/Sponza and run no
			// Pong at all, because startup.project defaults to the engine's sample.
			//
			// "Told otherwise" is detected by comparing against the CVar's compiled default, since CVars
			// are resolved before CreateApplication runs and a game therefore cannot change the default
			// itself. The one ambiguity: passing --startup.project with exactly the engine default is
			// indistinguishable from not passing it, and yields the game's project.
			std::filesystem::path ssproj = CVars::StartupProject.Get();
			if (!m_DefaultProject.empty() && ssproj == std::filesystem::path(CVars::StartupProject.GetDefault()))
			{
				ssproj = m_DefaultProject;
			}
			// Repo-root-relative paths must also resolve when the working directory is the exe's own folder
			// (a double-click, Explorer, a shortcut).
			ssproj = ResolveStartupPath(ssproj);
			Ref<Project> project = CreateRef<Project>();
			if (!ssproj.empty() && std::filesystem::exists(ssproj) && ProjectSerializer::Deserialize(*project, ssproj))
			{
				SS_CORE_INFO("Loaded startup project '{}' (dir '{}')", ssproj.string(), project->GetProjectDirectory().string());
			}
			else
			{
				SS_CORE_WARN("Startup project '{}' not found; using an implicit project at the working directory", ssproj.string());
				project = CreateRef<Project>();
				project->SetProjectDirectory(std::filesystem::current_path());
			}
			Project::SetActive(project);
			CVarRegistry::Get().LoadProjectSettings(project->GetProjectDirectory());
		}

		// Runtime systems resolve project-relative scenes/assets, so an active project is a host
		// invariant after bootstrap. Stop cleanly in Release rather than dereferencing null later.
		const Ref<Project> activeProject = Project::GetActive();
		SS_CORE_VERIFY(activeProject, "Runtime bootstrap completed without an active project");
		if (!activeProject)
		{
			Application::Get().Close();
			return;
		}

		// Resolve the asset handles referenced by the scene.
		if (!m_World->GetSingleton<AssetManagerSingleton>().LoadRegistry(activeProject->GetAssetRegistryPath()))
		{
			FailBoot(fmt::format("Failed to load the asset registry '{}' (project '{}', working directory '{}'). "
			                     "Every mesh and material in the scene would be missing.",
			                     activeProject->GetAssetRegistryPath().string(), activeProject->GetProjectDirectory().string(),
			                     std::filesystem::current_path().string()));
			return;
		}

		// The SAME engine systems the editor runs, minus the editor/UI systems on top.
		RegisterCoreSystems(*m_World);

		// Then the game's own systems, if this host brought any. After the engine's, on purpose: within a
		// phase, systems run in registration order.
		if (m_RegisterGameSystems)
		{
			m_RegisterGameSystems(*m_World);
		}

		// The viewport is host-owned (window-sized), so create it before the scene loads. The CAMERA, in
		// contrast, is scene-owned (#147): a scene can author a gameplay camera, and the runtime uses it.
		const UUID viewportId = CreateRuntimeViewport();

		// A runtime has no authoring tools, so it loads a pre-authored scene. The editor
		// writes this file on first run (EditorLayer::LoadOrCreateStartupWorld). A startup.scene override
		// (SS_STARTUP_SCENE) boots a chosen scene instead -- parity with the editor, so a headless harness
		// (quality-bench, #153) can target any scene without editing the project.
		m_ScenePath = activeProject->GetStartScenePath().string();
		if (const std::string& sceneOverride = CVars::StartupScene.Get(); !sceneOverride.empty())
		{
			m_ScenePath = ResolveStartupPath(sceneOverride).string();
		}
		if (!SceneSerializer::Deserialize(*m_World, m_ScenePath))
		{
			FailBoot(fmt::format("Failed to load the startup scene '{}' (project '{}', working directory '{}'). "
			                     "Check that the file exists and that startup.project / startup.scene name it.",
			                     m_ScenePath, activeProject->GetProjectDirectory().string(),
			                     std::filesystem::current_path().string()));
			return;
		}

		// Cooking is a mode, not a scene: everything the registry names is loaded regardless of what the
		// startup scene happens to reference, which is the whole point (a lazy cache holds only what a run
		// touched). The scene still loads first so a cook also warms whatever it pulls in.
		if (CVars::CookAssets.Get())
		{
			m_Cooking = true;
			const CookRequest requested = CookAllRegistryAssets(*m_World);
			SS_CORE_INFO("Cook: requested {} mesh(es), {} texture(s), {} material(s); waiting for the queue.",
			             requested.Meshes, requested.Textures, requested.Materials);
		}

		// Bind a camera to the viewport AFTER the scene is loaded: use the scene's authored camera if it has
		// one, else fall back to a default. Must be after Deserialize so an authored camera is visible here.
		ConfigureSceneCamera(viewportId);

		// The scene renders into an offscreen RenderTarget; with no ImGui backend, RenderSystem's
		// PresentPass blits the primary viewport onto the swapchain (#4); OnUpdate keeps the viewport at
		// RuntimeViewportSize.
	}

	UUID GameLayer::CreateRuntimeViewport() const
	{
		// Viewport (offscreen render target the camera draws into). RuntimeInitSystem builds/rebuilds the
		// GPU RenderTarget for any ViewportComponent, so we only supply the size here.
		auto viewport = m_World->CreateEntity("Runtime Viewport");
		const auto size = RuntimeViewportSize().Size;
		SS_CORE_INFO("Runtime: render resolution {}x{}.", size.W, size.H);
		viewport.AddComponent<ViewportComponent>(glm::vec2{static_cast<float>(size.W), static_cast<float>(size.H)});
		return viewport.GetComponent<IDComponent>().Id;
	}

	void GameLayer::ConfigureSceneCamera(const UUID viewportId) const
	{
		auto& reg = m_World->GetRegistry();

		// Find the scene's MAIN camera: the one authored camera flagged Primary (Unity Camera.main / Unreal
		// model). Primary is the deliberate "this is the game view" mark; the runtime does NOT invent a main
		// camera by grabbing an arbitrary non-Primary one, so which camera you see is always the authored
		// choice, never entt iteration order. (The editor's Scene-view camera is DoNotSerialize + editor-only,
		// so it never appears in the runtime.)
		const entt::entity authored = FindScenePrimaryCamera(reg);
		const GameCameraPlan plan = DecideGameCamera(authored != entt::null,
		                                             authored != entt::null && reg.any_of<TransformComponent>(authored),
		                                             CVars::CameraOverride.Get());
		if (!plan.HasCamera)
		{
			// No Primary camera → a defined, safe no-camera state: nothing renders to the swapchain, so the
			// window shows the clear color (RenderSystem adds no Present pass when no viewport resolves a
			// camera). Deleting the Primary camera lands here rather than hijacking to a random camera or
			// crashing. Warn once so the empty view is diagnosable, not silent. Set a Primary camera to fix.
			SS_CORE_WARN("Runtime: scene has no Primary camera; nothing to render (clear color). "
			             "Mark a camera Primary in the editor to give the runtime a view.");
			return;
		}

		// Retarget the authored camera at the runtime viewport. Its serialized TargetViewportUUID (if any)
		// pointed at a viewport that doesn't exist in the runtime (viewports aren't serialized), so rebind it.
		// Ensure the pieces needed to DRIVE and CULL it exist even if the author only placed a bare
		// Transform + CameraComponent (fail-soft, since the author need not know the full component set).
		Entity cam{authored, m_World.get()};
		if (plan.AddTransform)
		{
			cam.AddComponent<TransformComponent>();
		}
		reg.Ensure<CameraControllerComponent>(authored); // free-look, same as the editor
		reg.Ensure<CameraTargetComponent>(authored);
		reg.Write<CameraTargetComponent>(authored).TargetViewportUUID = viewportId;
		// The runtime renders the Game layer; make sure the authored camera sees it.
		reg.Ensure<CameraVisibilityComponent>(authored);
		reg.Write<CameraVisibilityComponent>(authored).Mask = Visibility::Game;

		// Headless viewpoint override (#158): pin the camera pose from camera.override = "px,py,pz,rx,ry,rz"
		// (world position + Euler rotation, radians). Set before the first update so CameraControllerSystem
		// seeds its look target from this pose (and, with no headless input, holds it). Lets the quality-bench
		// harness capture arbitrary viewpoints in the runtime without editing the scene.
		if (plan.ApplyOverride)
		{
			const glm::vec3 pos = plan.OverridePosition;
			const glm::vec3 rot = plan.OverrideRotation;
			auto& tr = reg.Write<TransformComponent>(authored);
			tr.Position = pos;
			tr.Rotation = rot;
			SS_CORE_INFO("Runtime: camera.override pos=({:.3f},{:.3f},{:.3f}) rot=({:.3f},{:.3f},{:.3f}).",
			             pos.x, pos.y, pos.z, rot.x, rot.y, rot.z);
		}

		SS_CORE_INFO("Runtime: using authored scene camera '{}'.",
		             reg.any_of<TagComponent>(authored) ? reg.Read<TagComponent>(authored).Tag : std::string("<camera>"));
	}

	std::string GameLayer::SmokeUnsettled() const
	{
		return m_World ? m_World->GetSingleton<AssetManagerSingleton>().UnsettledReason() : std::string{};
	}

	void GameLayer::OnUpdate(const Timestep ts)
	{
		// RuntimeInitSystem rebuilds the render target when the viewport size changes (#146). A minimized
		// window reports 0x0; keep the last size so the target is not rebuilt at nothing.
		if (const auto resolved = RuntimeViewportSize(); resolved.Valid)
		{
			const glm::vec2 size{static_cast<float>(resolved.Size.W), static_cast<float>(resolved.Size.H)};
			auto& reg = m_World->GetRegistry();
			for (const entt::entity e : reg.view<ViewportComponent>())
			{
				if (reg.Read<ViewportComponent>(e).Size != size)
				{
					reg.Write<ViewportComponent>(e).Size = size;
				}
			}
		}

		m_World->OnUpdate(ts);

		m_Readiness.Update(
		    m_World->GetSingleton<AssetManagerSingleton>().PendingLoadCount(),
		    Application::Get().GetServiceManager().GetService<ShaderLibrary>().PendingCompileCount());
		if (m_Readiness.BecameReady())
		{
			SS_CORE_INFO("Scene ready: no asset loads or shader compiles pending.");
		}

		if (m_Cooking)
		{
			// Textures decode on workers and upload on the main thread, so the cook is not finished when
			// the requests are made, only when the queue drains. Meshes were already forced synchronously.
			const auto& assets = m_World->GetSingleton<AssetManagerSingleton>();
			if (assets.PendingLoadCount() == 0)
			{
				SS_CORE_INFO("Cook: complete.");
				Application::Get().Close();
			}
		}
	}

}
