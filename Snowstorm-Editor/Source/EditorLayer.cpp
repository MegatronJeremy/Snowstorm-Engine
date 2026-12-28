#include "EditorLayer.hpp"

#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <cstddef> // offsetof
#include <filesystem>
#include <fstream>
#include <limits>

#include "Examples/MandelbrotSet/MandelbrotControllerComponent.hpp"
#include "Examples/MandelbrotSet/MandelbrotControllerSystem.hpp"
#include "Singletons/EditorNotificationsSingleton.hpp"
#include "Snowstorm/Assets/AssetManagerSingleton.hpp"
#include "Snowstorm/Core/Application.hpp"
#include "Snowstorm/Core/JobSystem.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Utility/CVar.hpp"
#include "Snowstorm/Core/MeshDiagnostics.hpp"
#include "Snowstorm/Render/Neural/NeuralWeights.hpp"
#include "Snowstorm/Debug/Instrumentor.hpp"

#include "Snowstorm/Components/ComponentRegistry.hpp"
#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/DoNotSerializeComponent.hpp"
#include "Snowstorm/Components/CameraControllerComponent.hpp"
#include "Snowstorm/Components/CameraControllerRuntimeComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/MaterialComponent.hpp"
#include "Snowstorm/Components/MaterialOverridesComponent.hpp"
#include "Snowstorm/Components/MeshComponent.hpp"
#include "Snowstorm/Components/RenderTargetComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/ViewportComponent.hpp"
#include "Snowstorm/Components/VisibilityComponents.hpp"
#include "Snowstorm/ECS/ParallelEcsBenchmark.hpp"
#include "Snowstorm/ECS/SystemManager.hpp"
#include "Snowstorm/Lighting/LightingComponents.hpp"
#include "Snowstorm/Math/CameraFraming.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/RendererUtils.hpp"
#include "Snowstorm/Render/SceneBounds.hpp"
#include "Snowstorm/Systems/CoreSystems.hpp"

#include "PongGame.hpp"
#include "Singletons/EditorCommandsSingleton.hpp"
#include "Singletons/EditorHistorySingleton.hpp"
#include "Singletons/EditorSelectionSingleton.hpp"
#include "Singletons/PlaySession.hpp"
#include "Snowstorm/World/EditorHooksSingleton.hpp"
#include "Snowstorm/Components/ViewportInteractionComponent.hpp"
#include "Snowstorm/Core/KeyCodes.hpp"
#include "Snowstorm/Input/InputStateSingleton.hpp"
#include "Snowstorm/Input/PlayInputRouting.hpp"
#include "Snowstorm/World/SimulationStateSingleton.hpp"
#include "Snowstorm/World/SceneSerializer.hpp"
#include <chrono>
#include "Snowstorm/Project/Project.hpp"
#include "Snowstorm/Project/ProjectSerializer.hpp"
#include "Snowstorm/Project/RecentProjects.hpp"

#include "StressScene.hpp"

#include "System/CameraFocusSystem.hpp"
#include "System/ConsoleSystem.hpp"
#include "System/ContentBrowserSystem.hpp"
#include "System/CVarPanelSystem.hpp"
#include "System/LoadingOverlaySystem.hpp"
#include "Singletons/EditorStatusBarSingleton.hpp"
#include "System/DockspaceSetupSystem.hpp"
#include "System/StatusBarSystem.hpp"
#include "System/EditorExtensionSystem.hpp"
#include "System/EditorMenuSystem.hpp"
#include "System/EditorNotificationSystem.hpp"
#include "System/SceneHierarchySystem.hpp"
#include "System/ViewportDisplaySystem.hpp"
#include "System/ViewportResizeSystem.hpp"

namespace Snowstorm
{
	EditorLayer::EditorLayer()
	    : Layer("EditorLayer"), m_Extensions(EditorExtensions::TakeRegistered())
	{
	}

	void EditorLayer::OnAttach()
	{
		SS_PROFILE_FUNCTION();

		m_ActiveWorld = CreateRef<World>();

		// Boot the real startup project (a .ssproj, default Projects/Sandbox/Sandbox.ssproj) instead of
		// synthesizing an implicit one. Its ProjectDirectory becomes the .ssproj's folder, so all content
		// (registry, scenes, meshes, ...) resolves under Projects/Sandbox/, while engine assets (shaders,
		// fonts, caches) stay CWD-relative at the repo root. If the .ssproj is missing/unreadable, fall
		// back to a CWD-rooted implicit project so a stripped checkout still runs (fail-soft).
		bool showStartScreen = false;
		if (!Project::GetActive())
		{
			std::filesystem::path ssproj = CVars::StartupProject.Get();

			// Start-screen policy (#105): an explicit startup.project wins, else the most recent project
			// that still exists opens directly, else the picker shows over the default project.
			const std::vector<RecentProject> recents = RecentProjects::Load(RecentProjects::StorePath());
			const bool explicitStartup = ssproj != std::filesystem::path(CVars::StartupProject.GetDefault());
			const BootDecision boot = RecentProjects::DecideBoot(
			    recents, ssproj, explicitStartup, CVars::EditorPicker.Get(),
			    [](const std::filesystem::path& p)
			    { return std::filesystem::exists(p); });
			if (boot.Action == BootAction::OpenRecent)
				ssproj = boot.Path;
			showStartScreen = boot.Action == BootAction::ShowPicker;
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

		// From this boundary onward every editor World/system may rely on an active project. Keep the
		// lifecycle failure explicit in Release too instead of allowing a later null dereference.
		const Ref<Project> activeProject = Project::GetActive();
		SS_CORE_VERIFY(activeProject, "Editor bootstrap completed without an active project");
		if (!activeProject)
		{
			Application::Get().Close();
			return;
		}

		// Apply the startup VSync preference (backend defaults to FIFO/on).
		Renderer::SetVSync(CVars::VSync.Get());

		InitializeActiveWorld();
		// The default project behind the picker is a placeholder; recording it would reorder the user's recents.
		if (!showStartScreen)
			NoteProjectOpened(*activeProject);
		else
			m_ActiveWorld->GetSingleton<EditorCommandsSingleton>().ShowStartScreen = true;

		LoadOrCreateStartupWorld();

		std::vector<IEditorExtension*> active;
		for (const Scope<IEditorExtension>& extension : m_Extensions)
		{
			SS_CORE_INFO("Editor extension '{}'", extension->Name());
			extension->OnAttach();
			extension->OnProjectOpened(*activeProject);
			active.push_back(extension.get());
		}
		EditorExtensions::SetActive(std::move(active));
	}

	void EditorLayer::InitializeActiveWorld()
	{
		World* world = m_ActiveWorld.get();

		// EditorCommandsSingleton is an editor concept (menu/shortcut callbacks); it used to be registered by
		// Core's World ctor, but Core no longer names it (#162). Register it here, before the command-hook
		// block below uses it, so every fresh editor World (boot, project switch) has it. The other editor
		// singletons register later in RegisterEditorSystems; this one is earlier because InitializeActiveWorld
		// wires its callbacks immediately.
		m_ActiveWorld->GetSingletonManager().RegisterSingleton<EditorCommandsSingleton>();

		// Load asset registry DB early
		{
			auto& assets = m_ActiveWorld->GetSingleton<AssetManagerSingleton>();
			assets.LoadRegistry(Project::GetActive()->GetAssetRegistryPath());

			// Let the inspector show asset handles as filenames instead of raw UUIDs.
			SetAssetNameResolver([world](const uint64_t handle) -> std::string
			                     {
				if (const AssetMetadata* meta = world->GetSingleton<AssetManagerSingleton>().GetMetadata(AssetHandle{handle}))
				{
					return meta->Path.filename().string();
				}
				return {}; });

			// Let the inspector's UUID fields offer a picker over registry assets of the right type.
			SetAssetListProvider([world](const int assetTypeValue) -> std::vector<AssetChoice>
			                     {
				std::vector<AssetChoice> out;
				const auto wanted = static_cast<AssetType>(assetTypeValue);
				world->GetSingleton<AssetManagerSingleton>().IterateAssets([&](const AssetMetadata& meta)
				{
					if (meta.Type == wanted)
					{
						out.push_back({meta.Handle.Value(), meta.Path.filename().string()});
					}
				});
				return out; });
		}

		// Hook editor commands for menu systems etc.
		{
			auto& cmds = m_ActiveWorld->GetSingleton<EditorCommandsSingleton>();
			cmds.SaveScene = [this]() -> bool
			{
				return SaveActiveScene();
			};

			cmds.HasScenePath = [this]() -> bool
			{
				return !m_ActiveScenePath.empty();
			};

			cmds.OpenScene = [this](const std::string& path) -> bool
			{
				// Callers pass either an ABSOLUTE path (the native Open dialog) or a PROJECT-RELATIVE one
				// (the Content Browser stores project-relative paths like "assets/scenes/Foo.world", matching
				// the registry). A relative path is meaningless against the CWD (= repo root, where the demo
				// content no longer lives), so resolve it against the active project's directory first,
				// following the same rule AssetManager::ResolveAssetPath uses for registry entries.
				std::filesystem::path resolved = path;
				if (resolved.is_relative())
				{
					if (const Ref<Project> project = Project::GetActive())
					{
						resolved = project->GetProjectDirectory() / resolved;
					}
				}

				// Defer to the next frame boundary (see m_PendingScenePath): UI systems run mid-frame,
				// and loading inline would destroy GPU resources the in-progress frame still uses.
				if (!std::filesystem::exists(resolved))
				{
					return false;
				}
				m_PendingScenePath = resolved.string();
				m_HasPendingScene = true;
				return true;
			};

			cmds.NewScene = [this]()
			{
				// Deferred to the frame boundary (see m_HasPendingNewScene): clearing the scene
				// mid-frame destroys GPU resources the in-flight frame still binds.
				m_HasPendingNewScene = true;
			};

			cmds.SaveSceneAs = [this](const std::string& path) -> bool
			{
				if (!SaveWorldToFile(path))
				{
					return false;
				}
				m_ActiveScenePath = path;
				return true;
			};

			cmds.SetStartupScene = [this](const std::string& scenePath) -> bool
			{
				const Ref<Project> project = Project::GetActive();
				if (!project)
				{
					return false;
				}

				// Empty path = the currently open scene (File-menu entry point). It must already have a file
				// path, since an untitled scene can't be a startup target (there's nothing on disk to load).
				const std::string target = scenePath.empty() ? m_ActiveScenePath : scenePath;
				if (target.empty())
				{
					return false;
				}

				// StartScene is stored PROJECT-RELATIVE (composed with the project dir by GetStartScenePath),
				// so relativize before writing. A path already relative is kept as-is; an absolute one (the
				// current scene path, or a Content Browser abs path) is made relative to the project dir. If
				// it lies outside the project, std::filesystem::relative yields a ".."-path, which we still
				// store: a scene outside the project is unusual but not something to silently reject.
				std::filesystem::path rel = target;
				if (rel.is_absolute())
				{
					std::error_code ec;
					std::filesystem::path r = std::filesystem::relative(rel, project->GetProjectDirectory(), ec);
					if (!ec && !r.empty())
					{
						rel = r;
					}
				}

				project->GetConfig().StartScene = rel;
				if (!SaveProject())
				{
					SS_CORE_ERROR("SetStartupScene: failed to save project after setting StartScene='{}'", rel.generic_string());
					return false;
				}
				return true;
			};

			cmds.NewProject = [this](const std::filesystem::path& directory, const std::string& name) -> bool
			{
				return CreateProject(directory, name);
			};

			cmds.OpenProject = [this](const std::filesystem::path& ssprojPath) -> bool
			{
				// Deferred to the frame boundary (see m_PendingProjectPath): OpenProject destroys the
				// active World, and this lambda runs from a system OF that World, so opening inline
				// would free the caller mid-execution.
				if (!std::filesystem::exists(ssprojPath))
				{
					return false;
				}
				RequestProjectOpen(ssprojPath);
				return true;
			};

			cmds.SaveProject = [this]() -> bool
			{
				return SaveProject();
			};

			cmds.CreateEntity = [world]() -> Entity
			{
				return world->CreateEntity("Entity");
			};
			cmds.DeleteEntity = [world](const Entity e)
			{
				world->DestroyEntity(e);
			};
		}

		RegisterCoreSystems(*m_ActiveWorld); // engine systems (shared with a future runtime)

		// Games the editor can author and play. The editor links the game library and registers its
		// systems, the same shape as Unreal's editor loading the game module. After RegisterCoreSystems
		// on purpose; see DoomGame.hpp for why the order is load-bearing.
		RegisterPongSystems(*m_ActiveWorld);
		RegisterEditorSystems(); // editor-only systems on top

		// Create the editor's persistent Scene-view camera + viewport BEFORE any scene loads. They are
		// tagged DoNotSerialize (see CreateMainViewportEntity/CreateCameraEntities), so they survive scene
		// loads (World::ClearSceneEntities keeps them) and are never written to a .world. This is the
		// Unity/Unreal model: the editor owns the Scene-view camera, the scene does not. Effect: a camera +
		// viewport exist from frame 0, so the (default) sky renders immediately instead of a black viewport
		// while the deferred startup scene streams in.
		CreateMainViewportEntity();
		CreateCameraEntities();
	}

	void EditorLayer::RequestSceneLoad(const std::string& scenePath)
	{
		m_PendingScenePath = scenePath;
		m_HasPendingScene = true;
	}

	void EditorLayer::RequestProjectOpen(const std::filesystem::path& ssprojPath)
	{
		m_PendingProjectPath = ssprojPath;
		m_HasPendingProject = true;
	}

	bool EditorLayer::CreateProject(const std::filesystem::path& directory, const std::string& name)
	{
		if (directory.empty() || name.empty())
		{
			return false;
		}

		const Ref<Project> project = CreateRef<Project>();
		project->SetProjectDirectory(directory);
		project->SetProjectFileName(name + ".ssproj");
		project->GetConfig().Name = name;

		// Scaffold the asset folder tree: mirrors Hazel's CreateProject template folders, minus
		// Audio/Scripts (no audio or scripting system exists yet). Folder names come from (and match
		// the casing of) the config's relative paths, so ProjectConfig stays the single source of
		// truth, since a casing mismatch would break the day a case-sensitive platform lands.
		const std::filesystem::path assetsDir = directory / project->GetConfig().AssetDirectory;
		for (const char* sub : {"meshes", "materials", "scenes", "shaders", "textures"})
		{
			std::filesystem::create_directories(assetsDir / sub);
		}

		if (!ProjectSerializer::Serialize(*project, directory / project->GetProjectFileName()))
		{
			return false;
		}

		// Deferred, not a direct OpenProject call: CreateProject is reached from the File menu (a
		// system of the CURRENT World), and OpenProject destroys that World. The scaffold above is
		// pure file I/O, so it is safe to do inline; only the world swap must wait for the frame
		// boundary.
		RequestProjectOpen(directory / project->GetProjectFileName());
		return true;
	}

	bool EditorLayer::OpenProject(const std::filesystem::path& ssprojPath)
	{
		if (!std::filesystem::exists(ssprojPath))
		{
			return false;
		}

		const Ref<Project> project = CreateRef<Project>();
		if (!ProjectSerializer::Deserialize(*project, ssprojPath))
		{
			return false;
		}

		// Validate and deserialize the candidate before tearing down the current project. A malformed
		// user-selected .ssproj must leave the working project and its World intact.
		CloseProject();
		Project::SetActive(project);

		// CloseProject already drained the GPU and dropped the old World (if there was one), so build
		// the new project's World fresh and wire it up the same way OnAttach does.
		m_ActiveWorld = CreateRef<World>();
		m_GameView = {}; // its entity belongs to the replaced world
		InitializeActiveWorld();

		// Deferred, same as a normal "Open Scene". If the project has no start scene yet (e.g. a
		// brand-new project from CreateProject), TryLoadWorldFromFile warns and leaves the World
		// empty (camera/viewport only).
		RequestSceneLoad(Project::GetActive()->GetStartScenePath().string());

		// Point the active-scene path at the NEW project's start scene immediately, not only after a
		// successful load (TryLoadWorldFromFile sets it on success). Without this, a project whose
		// start scene doesn't exist yet would leave the path on the PREVIOUS project's scene, so the
		// next Ctrl+S would overwrite that old file with this project's empty world.
		m_ActiveScenePath = Project::GetActive()->GetStartScenePath().string();

		NoteProjectOpened(*project);

		for (const Scope<IEditorExtension>& extension : m_Extensions)
		{
			extension->OnProjectOpened(*project);
		}

		return true;
	}

	void EditorLayer::NoteProjectOpened(const Project& project) const
	{
		const std::filesystem::path file = RecentProjects::StorePath();
		if (file.empty() || project.GetProjectFileName().empty())
			return;

		std::vector<RecentProject> recents = RecentProjects::Load(file);
		const std::filesystem::path ssproj = project.GetProjectDirectory() / project.GetProjectFileName();
		RecentProjects::Touch(recents, {std::filesystem::absolute(ssproj), project.GetConfig().Name,
		                                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()});
		RecentProjects::Save(file, recents);
	}

	bool EditorLayer::SaveProject() const
	{
		const Ref<Project> project = Project::GetActive();
		if (!project)
		{
			return false;
		}

		return ProjectSerializer::Serialize(*project, project->GetProjectDirectory() / project->GetProjectFileName());
	}

	void EditorLayer::CloseProject()
	{
		if (!Project::GetActive())
		{
			return;
		}

		// The play snapshot outlives the World, so it would be restored into the next project's.
		EndPlayForSceneSwitch();

		for (const Scope<IEditorExtension>& extension : m_Extensions)
		{
			extension->OnProjectClosed();
		}

		// Save the project file only, deliberately NOT the scene. Whether unsaved scene edits
		// should survive a project switch is the user's call (Ctrl+S before switching); silently
		// writing the scene here would overwrite the file with edits they may have wanted to discard.
		SaveProject();

		// Drain in-flight CPU asset jobs BEFORE destroying the World. AssetManagerSingleton is
		// World-scoped, but its async mesh/texture loads run on the app-scoped JobSystem and capture
		// `this`, writing member state (m_CompletedMeshes/Textures) on completion. WaitIdle() below only
		// drains the GPU: a worker mid-load would still write to the singleton after we free the World,
		// corrupting the heap. WaitAll() blocks until every worker is idle, closing that window. (Any
		// completed-but-not-finalized CPU blobs are dropped with the singleton; they hold no GPU state.)
		Application::Get().GetServiceManager().GetService<JobSystem>().WaitAll();

		// Object lifetime does not depend on this: every GPU destructor retires through the deletion queues. It
		// is a safety net at a load boundary, paid once per project switch (Render/README.md, "Device drains").
		Renderer::WaitIdle();

		// Every external Ref<World> must be dropped before this, or the World (and its GPU resources)
		// outlives the project switch. Mirrors Hazel's CloseProject assert ("Scene will not be
		// destroyed... something is still holding scene refs!").
		SS_CORE_ASSERT(m_ActiveWorld.use_count() == 1,
		               "CloseProject: something besides m_ActiveWorld still holds a Ref<World>");

		m_ActiveWorld = nullptr;
		Project::SetActive(nullptr);
	}

	void EditorLayer::EndPlayForSceneSwitch()
	{
		if (!m_ActiveWorld)
		{
			return;
		}

		// Hands the viewport back to the editor camera before the load places it.
		m_GameView.Update(m_ActiveWorld->GetRegistry(), m_RenderTargetEntity.Handle(), false);
		AbandonPlay(m_ActiveWorld->GetSingleton<SimulationStateSingleton>(),
		            m_ActiveWorld->GetSingleton<InputStateSingleton>(), m_WasPlaying, m_PlaySnapshot);
	}

	bool EditorLayer::TryLoadWorldFromFile(const std::string& scenePath)
	{
		if (!std::filesystem::exists(scenePath))
		{
			// Fail loud: a silent false here hides "the scene never existed" (e.g. a brand-new
			// project's not-yet-created start scene) behind an unexplained empty viewport.
			SS_CORE_WARN("Scene '{}' does not exist; nothing loaded.", scenePath);
			return false;
		}

		SS_CORE_INFO("Loading scene '{}'", scenePath);

		// No GPU drain: the old scene's buffers, textures, views, samplers, pipelines and acceleration
		// structures retire through the deferred-deletion queue, which holds them until the frames in
		// flight that reference them have finished (#11).

		// "Open Scene" semantics: wipe scene entities first, but KEEP the editor's persistent Scene-view
		// camera + viewport (tagged DoNotSerialize) alive across the load, so the viewport keeps rendering
		// the sky through the transition instead of going black. ClearSceneEntities fires the OnSceneCleared
		// hook, which resets editor selection AND drops undo history (its commands reference UUIDs in the
		// world we're about to replace); see EditorLayer::RegisterEditorSystems.
		EndPlayForSceneSwitch();
		m_ActiveWorld->ClearSceneEntities();

		// The old scene's components are gone: drop the meshes and shaders only it
		// used instead of leaking them for the life of the app (#77).
		m_ActiveWorld->GetSingleton<AssetManagerSingleton>().EvictUnreferenced();

		if (!SceneSerializer::Deserialize(*m_ActiveWorld, scenePath))
		{
			SS_CORE_WARN("Failed to deserialize scene '{}'.", scenePath);
			// The old scene is already gone, so keeping its path would let Save overwrite it with nothing.
			m_ActiveScenePath.clear();
			return false;
		}

		PrewarmSceneTextures();
		MatchSceneViewRenderPath();

		m_ActiveScenePath = scenePath;

		// Restore this scene's saved editor camera viewpoint (editor-only sidecar). Absolute transform, so
		// no dependency on async-streamed bounds. If there's no sidecar (first time opening the scene),
		// start at the scene's Primary camera, else frame the renderable bounds so it opens looking at
		// content, not at nothing. A bounds fit can land at floor height in a scene whose floor spans it.
		// camera.override outranks all of them: a benchmark pins its viewpoint in code, and must not inherit
		// whatever pose this machine happened to leave in the sidecar.
		if (!ApplyCameraOverride() && !LoadEditorCameraSidecar(scenePath) && !AlignEditorCameraToPrimary())
		{
			FrameImportedSceneCamera();
		}

		SS_CORE_INFO("Scene '{}' loaded.", scenePath);
		return true;
	}

	void EditorLayer::PrewarmSceneTextures() const
	{
		auto& assets = m_ActiveWorld->GetSingleton<AssetManagerSingleton>();
		auto& reg = m_ActiveWorld->GetRegistry();

		for (const auto view = reg.view<MaterialOverridesComponent>(); const entt::entity e : view)
		{
			const auto& ov = reg.Read<MaterialOverridesComponent>(e);
			for (const MaterialOverride& o : ov.Overrides)
			{
				if (o.Type == MaterialOverrideType::Texture && o.Texture != 0)
				{
					(void)assets.GetTextureViewAsync(o.Texture); // reserve slot now, decode on a worker
				}
			}
		}
	}

	bool EditorLayer::BakeRequestedScene()
	{
		const std::string& request = CVars::BakeScene.Get();
		if (request.empty())
		{
			return false; // no bake requested
		}

		// Every bake follows the same ritual: a recipe populates the world, then we prewarm + save + close.
		// The editor's persistent camera + viewport already exist (created in OnAttach) and are used for
		// framing; they are DoNotSerialize, so the saved .world contains scene content only (no editor
		// camera/viewport), which is exactly the new model: scenes don't author the editor camera.
		const auto bake = [this](const std::string& outPath, const std::function<bool()>& populate)
		{
			if (!populate())
			{
				SS_CORE_ERROR("Scene bake produced nothing; not writing '{}'.", outPath);
				Application::Get().Close();
				return;
			}

			PrewarmSceneTextures();

			if (SaveWorldToFile(outPath))
			{
				SS_CORE_INFO("Baked scene to '{}'.", outPath);
				m_ActiveScenePath = outPath;
			}
			else
			{
				SS_CORE_ERROR("Failed to bake scene to '{}'.", outPath);
			}
			Application::Get().Close();
		};

		if (request == "stress")
		{
			bake((Project::GetActive()->GetAssetDirectory() / "scenes/Stress.world").string(), [this]
			     {
				StressSceneParams params;
				params.RotatorCount = CVars::StressRotators.Get();      // heavy data-parallel workload for #85 (0 = none)
				params.UniqueDrawCount = CVars::StressUniqueDraws.Get(); // unique-material draws to stress submission (0 = none)
				BuildStressScene(*m_ActiveWorld, params);
				return true; });
		}
		else
		{
			// Treat the value as a model path. Output name derives from the model's file stem, so any
			// model bakes to Assets/Scenes/<ModelStem>.world (not just the previously-hardcoded Sponza).
			const std::string outPath = (Project::GetActive()->GetAssetDirectory() / ("scenes/" + std::filesystem::path(request).stem().string() + ".world")).string();
			bake(outPath, [this, &request]
			     {
				auto& assets = m_ActiveWorld->GetSingleton<AssetManagerSingleton>();
				const std::vector<Entity> created = assets.ImportModel(request);
				SS_CORE_INFO("Model import '{}' produced {} parts.", request, created.size());
				if (created.empty())
				{
					return false;
				}
				AddDefaultLightRig();       // imported models carry no lights, so add a rig as scene content
				FrameImportedSceneCamera(); // fit the primary camera to the (unknown-scale) model bounds
				return true; });
		}

		return true; // a bake was requested; the app is closing
	}

	void EditorLayer::LoadOrCreateStartupWorld()
	{
		// One-shot: write the built-in identity refiner .ssnn (#99), then exit. This is the reference the
		// Python .ssnn writer's byte-parity test compares against: dumping it from the same SaveModel the
		// engine loads with guarantees the contract. Headless; runs before any scene loads.
		if (const std::string& ssnnPath = CVars::NeuralDumpIdentity.Get(); !ssnnPath.empty())
		{
			const Neural::NeuralModel identity = Neural::MakeIdentityRefiner();
			if (Neural::SaveModel(ssnnPath, identity))
			{
				SS_CORE_INFO("Wrote identity refiner to '{}'.", ssnnPath);
			}
			else
			{
				SS_CORE_ERROR("Failed to write identity refiner to '{}'.", ssnnPath);
			}
			Application::Get().Close();
			return;
		}

		// One-shot mesh diagnostic (CVar debug.dump_mesh_tangents, #74): analyze a model's UV/tangent
		// structure to the log, then exit. Headless-friendly; runs before anything loads a scene.
		if (const std::string& dumpPath = CVars::DumpMeshTangents.Get(); !dumpPath.empty())
		{
			DumpMeshTangentReport(dumpPath);
			Application::Get().Close();
			return;
		}

		// One-shot data-parallel ECS benchmark (CVar ecs.benchmark): time RotatorSystem serial vs parallel
		// across a sweep of entity counts, log a table, then exit. Headless (no scene/renderer needed).
		if (CVars::EcsBenchmark.Get())
		{
			RunParallelEcsBenchmark();
			Application::Get().Close();
			return;
		}

		// One-shot bake tool (CVar scene.bake): populate a fresh scene, save it to a .world, then exit.
		// "stress" = the procedural recipe; anything else is a model path to import. Returns true when a
		// bake was requested (the app is closing) so we don't also load a startup scene afterwards.
		if (BakeRequestedScene())
		{
			return;
		}

		// Resolve which scene to boot, then DEFER the actual load into the frame loop (via the same
		// pending-scene path the Content Browser uses). Loading in OnAttach would run the whole scene
		// deserialize + IBL bake + asset kick-off BEFORE the first frame ever presents, so the window
		// shows an uninitialized (white) framebuffer and the loading overlay (a UI-phase system) can't
		// run yet. Deferring lets the editor present frames immediately (clear color + loading bar) while
		// assets stream in. The one-shot tools above (dump/bake) stay synchronous since they exit the app.
		//
		// Optional startup-scene override (CVar startup.scene / env SS_STARTUP_SCENE): boot a chosen scene
		// headlessly (e.g. Sponza for the smoke harness). Existence is checked now; the load happens in
		// the frame loop. If the override is missing we fall through to the default.
		if (const std::string& overridePath = CVars::StartupScene.Get();
		    !overridePath.empty() && std::filesystem::exists(overridePath))
		{
			RequestSceneLoad(overridePath);
			return;
		}

		const std::string startupScenePath = Project::GetActive()->GetStartScenePath().string();
		if (std::filesystem::exists(startupScenePath))
		{
			RequestSceneLoad(startupScenePath);
			return;
		}

		// First-run: no saved scene exists. Create a default in-place (cheap: no heavy assets) and save
		// it; this is a one-time path so a brief synchronous build is fine. The camera + viewport already
		// exist (created persistently in OnAttach), so only scene content is added here.
		m_ActiveScenePath = startupScenePath;
		CreateDemoEntities();
		PrewarmSceneTextures();
		SaveActiveScene();
	}

	bool EditorLayer::SaveWorldToFile(const std::string& scenePath) const
	{
		if (!m_ActiveWorld)
		{
			return false;
		}

		SS_CORE_INFO("Saving scene '{}'", scenePath);

		if (!SceneSerializer::Serialize(*m_ActiveWorld, scenePath))
		{
			SS_CORE_WARN("Failed to serialize scene '{}'.", scenePath);
			return false;
		}

		// Save asset registry (so new imports persist)
		{
			auto& assets = m_ActiveWorld->GetSingleton<AssetManagerSingleton>();
			assets.SaveRegistry(Project::GetActive()->GetAssetRegistryPath());
		}

		// Persist the editor camera viewpoint for THIS scene as editor-only metadata (a "<scene>.editor"
		// sidecar), so reopening the scene returns the camera to where it was left: the per-scene position
		// that used to live in the (now host-owned, unserialized) camera entity.
		SaveEditorCameraSidecar(scenePath);

		// Mark the history's current depth as the clean baseline, so the status bar drops its "*" until
		// the next edit. Single choke point for all saves (Ctrl+S, bake, first-run), so this covers them.
		m_ActiveWorld->GetSingleton<EditorHistorySingleton>().MarkSaved();

		SS_CORE_INFO("Scene '{}' saved.", scenePath);
		return true;
	}

	bool EditorLayer::SaveActiveScene() const
	{
		if (m_ActiveScenePath.empty())
		{
			SS_CORE_WARN("No active scene path set; can't save.");
			return false;
		}

		return SaveWorldToFile(m_ActiveScenePath);
	}

	void EditorLayer::RegisterEditorSystems() const
	{
		auto& systemManager = m_ActiveWorld->GetSystemManager();
		auto& singletonManager = m_ActiveWorld->GetSingletonManager();

		singletonManager.RegisterSingleton<EditorNotificationsSingleton>();
		singletonManager.RegisterSingleton<EditorSelectionSingleton>();
		singletonManager.RegisterSingleton<EditorHistorySingleton>();
		singletonManager.RegisterSingleton<EditorStatusBarSingleton>();
		singletonManager.RegisterSingleton<SimulationStateSingleton>();

		// Install the editor-integration hooks (#162): Core-run systems (RotatorSystem, ComponentRegistry,
		// World::ClearSceneEntities) call these, but Core no longer names the editor's selection/history
		// types. Wire them to the real singletons here. Captured `world` outlives these callbacks (same
		// World owns both the hooks and the target singletons); the hooks singleton is registered by Core
		// in the World ctor, so it already exists; we only fill its callbacks.
		{
			World* world = m_ActiveWorld.get();
			auto& hooks = singletonManager.GetSingleton<EditorHooksSingleton>();

			hooks.ManipulatedEntity = [world]() -> entt::entity
			{
				const auto& sel = world->GetSingleton<EditorSelectionSingleton>();
				return (sel.GizmoActive && sel.Selected) ? sel.Selected.Handle() : entt::null;
			};

			hooks.HasPendingComponentEdit = [world]() -> bool
			{
				return world->GetSingleton<EditorHistorySingleton>().HasPendingEdit();
			};
			hooks.BeginComponentEdit = [world](const UUID target, const std::string& typeName, nlohmann::json before)
			{
				world->GetSingleton<EditorHistorySingleton>().BeginEdit(target, typeName, std::move(before));
			};
			hooks.FinalizeComponentEdit = [world](nlohmann::json after)
			{
				world->GetSingleton<EditorHistorySingleton>().FinalizeEdit(std::move(after));
			};

			hooks.OnSceneCleared = [world]()
			{
				// A scene wipe leaves selection/undo pointing at destroyed entities. Reset selection and
				// drop history (its commands reference a world that no longer exists). Consolidates what
				// World::ClearSceneEntities used to do inline for selection, plus the history Clear that
				// TryLoadWorldFromFile did separately.
				auto& sel = world->GetSingleton<EditorSelectionSingleton>();
				sel.Selected = {};
				sel.GizmoActive = false;
				world->GetSingleton<EditorHistorySingleton>().Clear();
			};
		}

		// Editor UI systems. The UI phase is empty in a packaged runtime, so the engine
		// systems (registered by RegisterCoreSystems) run identically with or without these.
		// StatusBarSystem first: it reserves the bottom strip via BeginViewportSideBar before
		// DockspaceSetupSystem sizes the dockspace to the (now-shrunk) viewport work-area.
		systemManager.RegisterSystem<StatusBarSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<DockspaceSetupSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<ViewportResizeSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<ViewportDisplaySystem>(SystemPhase::UI);
		systemManager.RegisterSystem<EditorMenuSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<EditorNotificationSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<SceneHierarchySystem>(SystemPhase::UI);
		systemManager.RegisterSystem<ContentBrowserSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<CameraFocusSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<LoadingOverlaySystem>(SystemPhase::UI);
		systemManager.RegisterSystem<CVarPanelSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<ConsoleSystem>(SystemPhase::UI);
		systemManager.RegisterSystem<EditorExtensionSystem>(SystemPhase::UI);

		// Editor example
		systemManager.RegisterSystem<MandelbrotControllerSystem>(SystemPhase::PreRender);
	}

	void EditorLayer::CreateMainViewportEntity()
	{
		const auto& window = Application::Get().GetWindow();
		const uint32_t windowWidth = window.GetWidth();
		const uint32_t windowHeight = window.GetHeight();

		m_RenderTargetEntity = m_ActiveWorld->CreateEntity("Main Viewport");

		// Editor-owned: persists across scene loads and is never written to a scene file (cf. Unity's
		// editor Scene-view camera/target, which live outside the scene). Combined with the persistent
		// editor camera, this guarantees a camera + viewport exist from frame 0 so the sky renders before
		// any scene loads (no black viewport during startup/scene transitions).
		m_RenderTargetEntity.AddComponent<DoNotSerializeComponent>();

		uint32_t vw = windowWidth;
		uint32_t vh = windowHeight;
		CVars::ApplyForcedResolution(vw, vh);
		m_RenderTargetEntity.AddComponent<ViewportComponent>(glm::vec2{static_cast<float>(vw), static_cast<float>(vh)});

		// Initial full-res targets; ViewportResizeSystem rebuilds Target at render.scale on the first frame.
		auto& rtc = m_RenderTargetEntity.AddComponent<RenderTargetComponent>();
		rtc.Target = CreateDefaultSceneRenderTarget(windowWidth, windowHeight, "Main Viewport");
		rtc.PresentTarget = CreatePresentTarget(windowWidth, windowHeight, "Main Viewport");
		rtc.PresentSampleView = CreatePresentSampleView(rtc.PresentTarget);
		rtc.AAIntermediateTarget = CreatePresentTarget(windowWidth, windowHeight, "Main Viewport AA");
		rtc.AAIntermediateSampleView = CreatePresentSampleView(rtc.AAIntermediateTarget);
		rtc.SceneUpscaleTarget = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport Upscale");
		rtc.GroundTruthTarget = CreateDefaultSceneRenderTarget(windowWidth, windowHeight, "Main Viewport GT");
		rtc.GroundTruthPresentTarget = CreatePresentTarget(windowWidth, windowHeight, "Main Viewport GT");
		rtc.GroundTruthPresentSampleView = CreatePresentSampleView(rtc.GroundTruthPresentTarget);
		// Motion-vector target (#44); ViewportResizeSystem rebuilds it at render.scale on the first frame.
		rtc.VelocityTarget = CreateVelocityTarget(windowWidth, windowHeight, "Main Viewport");
		// Depth+normal G-buffer (#124), full viewport res (the bilateral upsample guide must be full-res).
		rtc.GBufferNormalTarget = CreateDepthNormalTarget(windowWidth, windowHeight, "Main Viewport");
		// Half-res GI target (#124); ViewportResizeSystem rebuilds it at render.gi.scale on the first frame.
		rtc.GITarget = CreateGITarget(ScaledExtent(windowWidth, CVars::ClampedGIScale()),
		                              ScaledExtent(windowHeight, CVars::ClampedGIScale()), "Main Viewport");
		rtc.GITargetView = rtc.GITarget->GetDefaultView();
		// Full-res GI target (#124), full viewport res; the bilateral upsample renders into it.
		rtc.GIUpscaleTarget[0] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport GIUpscale0");
		rtc.GIUpscaleTarget[1] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport GIUpscale1");
		// Half-res AO target (#126); ViewportResizeSystem rebuilds it at render.ao.scale on the first frame.
		rtc.AOTarget = CreateAOTarget(ScaledExtent(windowWidth, CVars::ClampedAOScale()),
		                              ScaledExtent(windowHeight, CVars::ClampedAOScale()), "Main Viewport");
		rtc.AOTargetView = rtc.AOTarget->GetDefaultView();
		// Full-res AO target (#126), full viewport res; the bilateral upsample renders into it.
		rtc.AOUpscaleTarget[0] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport AOUpscale0");
		rtc.AOUpscaleTarget[1] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport AOUpscale1");
		// Half-res sun-shadow target (render.shadows.scale; ViewportResizeSystem rebuilds it on scale change).
		rtc.ShadowTarget = CreateAOTarget(ScaledExtent(windowWidth, CVars::ClampedShadowScale()),
		                                  ScaledExtent(windowHeight, CVars::ClampedShadowScale()), "Main Viewport Shadow");
		rtc.ShadowTargetView = rtc.ShadowTarget->GetDefaultView();
		// Full-res sun-shadow target, full viewport res; the bilateral upsample renders into it.
		rtc.ShadowUpscaleTarget[0] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport ShadowUpscale0");
		rtc.ShadowUpscaleTarget[1] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport ShadowUpscale1");
		// Demodulated specular twin of the shadow chain (its own half-res target + denoiser + full-res upscale).
		rtc.ShadowSpecTarget = CreateAOTarget(ScaledExtent(windowWidth, CVars::ClampedShadowScale()),
		                                      ScaledExtent(windowHeight, CVars::ClampedShadowScale()), "Main Viewport ShadowSpec");
		rtc.ShadowSpecTargetView = rtc.ShadowSpecTarget->GetDefaultView();
		rtc.ShadowSpecUpscaleTarget[0] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport ShadowSpecUpscale0");
		rtc.ShadowSpecUpscaleTarget[1] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport ShadowSpecUpscale1");
		// TAA history ping-pong (#44).
		rtc.HistoryTarget[0] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport History0");
		rtc.HistoryTarget[1] = CreateColorOnlyHDRTarget(windowWidth, windowHeight, "Main Viewport History1");
	}

	void EditorLayer::CreateDemoEntities() const
	{
		auto& assets = m_ActiveWorld->GetSingleton<AssetManagerSingleton>();

		// ---------------------------------------------------------------------
		// Import assets (registry entries)
		// ---------------------------------------------------------------------
		// Import paths are stored verbatim in AssetRegistry.json, so they stay relative (the
		// project's config AssetDirectory field, not the composed absolute GetAssetDirectory())
		// to keep the registry portable, matching the relative paths already committed there.
		const std::filesystem::path& assetDir = Project::GetActive()->GetConfig().AssetDirectory;

		const AssetHandle girlMeshH = assets.Import((assetDir / "meshes/girl.obj").generic_string(), AssetType::Mesh);
		const AssetHandle cubeMeshH = assets.Import((assetDir / "meshes/cube.obj").generic_string(), AssetType::Mesh);
		const AssetHandle quadMeshH = assets.Import((assetDir / "meshes/quad.obj").generic_string(), AssetType::Mesh);

		const AssetHandle whiteMatH = assets.Import((assetDir / "materials/White.ssmat").generic_string(), AssetType::Material);
		const AssetHandle blueMatH = assets.Import((assetDir / "materials/Blue.ssmat").generic_string(), AssetType::Material);
		const AssetHandle mandelbrotMatH = assets.Import((assetDir / "materials/Mandelbrot.ssmat").generic_string(), AssetType::Material);

		const AssetHandle checkerTexH = assets.Import((assetDir / "textures/Checkerboard.png").generic_string(), AssetType::Texture);

		// Helper for common renderable setup
		auto SetupRenderable = [&](Entity e, const AssetHandle meshH, const AssetHandle matH, const VisibilityMask visMask)
		{
			e.AddOrReplaceComponent<TransformComponent>();

			{
				auto& mc = e.AddOrReplaceComponent<MeshComponent>();
				mc.MeshHandle = meshH;
				mc.MeshInstance.reset(); // runtime-resolved (MeshResolveSystem)
			}

			{
				auto& matc = e.AddOrReplaceComponent<MaterialComponent>();
				matc.Material = matH;
				matc.MaterialInstance.reset(); // runtime-resolved (MaterialResolveSystem)
			}

			{
				auto& vis = e.AddOrReplaceComponent<VisibilityComponent>();
				vis.Mask = visMask;
			}
		};

		// ---------------------------------------------------------------------
		// Lights (optional visibility)
		// ---------------------------------------------------------------------
		{
			auto lightEnt = m_ActiveWorld->CreateEntity("Directional Light A");
			auto& light = lightEnt.AddComponent<DirectionalLightComponent>();
			light.Direction = glm::normalize(glm::vec3(1.0f, -1.0f, 0.5f));
			light.Color = glm::vec3(1.0f, 0.9f, 0.8f);
			light.Intensity = 1.0f;

			lightEnt.AddComponent<VisibilityComponent>().Mask = Visibility::Scene | Visibility::Game;
		}

		{
			auto lightEnt = m_ActiveWorld->CreateEntity("Directional Light B");
			auto& light = lightEnt.AddComponent<DirectionalLightComponent>();
			light.Direction = glm::normalize(glm::vec3(-0.8f, -0.6f, -0.5f));
			light.Color = glm::vec3(0.7f, 0.8f, 1.0f);
			light.Intensity = 0.8f;

			lightEnt.AddComponent<VisibilityComponent>().Mask = Visibility::Scene | Visibility::Game;
		}

		// ---------------------------------------------------------------------
		// Blue Girl (per-entity override: checkerboard texture)
		// ---------------------------------------------------------------------
		{
			auto e = m_ActiveWorld->CreateEntity("Blue Girl");
			SetupRenderable(e, girlMeshH, blueMatH, Visibility::Scene | Visibility::Game);

			// Per-entity overrides live in a separate serialized component
			{
				auto& ov = e.AddOrReplaceComponent<MaterialOverridesComponent>();
				MaterialOverride albedoOverride;
				albedoOverride.Name = "AlbedoTexture";
				albedoOverride.Type = MaterialOverrideType::Texture;
				albedoOverride.Texture = checkerTexH;
				ov.Overrides.push_back(albedoOverride);
			}

			e.WriteComponent<TransformComponent>().Position += glm::vec3(2.0f, 2.0f, 6.0f);
		}

		// ---------------------------------------------------------------------
		// Mandelbrot Girl
		// ---------------------------------------------------------------------
		{
			auto e = m_ActiveWorld->CreateEntity("Mandelbrot Girl");
			SetupRenderable(e, girlMeshH, mandelbrotMatH, Visibility::Scene | Visibility::Game);

			e.WriteComponent<TransformComponent>().Position += glm::vec3(3.0f);
		}

		// ---------------------------------------------------------------------
		// White Cube (per-entity override: checkerboard texture)
		// ---------------------------------------------------------------------
		{
			auto e = m_ActiveWorld->CreateEntity("White Cube");
			SetupRenderable(e, cubeMeshH, whiteMatH, Visibility::Scene | Visibility::Game);

			{
				auto& ov = e.AddOrReplaceComponent<MaterialOverridesComponent>();
				MaterialOverride albedoOverride;
				albedoOverride.Name = "AlbedoTexture";
				albedoOverride.Type = MaterialOverrideType::Texture;
				albedoOverride.Texture = checkerTexH;
				ov.Overrides.push_back(albedoOverride);
			}

			e.WriteComponent<TransformComponent>().Position += glm::vec3(-2.0f, -2.0f, 6.0f);
		}

		// ---------------------------------------------------------------------
		// Mandelbrot Quad
		// (often: Visibility::MaterialPreview only, but keeping Scene|Game like you wrote)
		// ---------------------------------------------------------------------
		{
			auto e = m_ActiveWorld->CreateEntity("Mandelbrot Quad");
			SetupRenderable(e, quadMeshH, mandelbrotMatH, Visibility::Scene | Visibility::Game);

			e.WriteComponent<TransformComponent>().Scale *= 10.0f;
		}

		// ---------------------------------------------------------------------
		// Controller entity (not renderable)
		// ---------------------------------------------------------------------
		{
			auto e = m_ActiveWorld->CreateEntity("Mandelbrot Controller Entity");
			auto& mcc = e.AddComponent<MandelbrotControllerComponent>();
			mcc.Material = mandelbrotMatH;
		}
	}

	void EditorLayer::CreateCameraEntities() const
	{
		// The viewport we want to target
		const UUID viewportId = m_RenderTargetEntity.GetComponent<IDComponent>().Id;

		// --- Editor Scene-view camera
		{
			auto cameraEntity = m_ActiveWorld->CreateEntity("Editor Camera");
			// Editor-owned Scene-view camera: persists across scene loads, never serialized (cf. Unity's
			// editor Scene camera, Unreal's viewport-client camera). It renders the editor viewport. Name is
			// display-only: its identity is DoNotSerializeComponent, not the tag.
			cameraEntity.AddComponent<DoNotSerializeComponent>();
			cameraEntity.AddComponent<TransformComponent>();

			// Serialized camera data (your new CameraComponent)
			{
				auto& cc = cameraEntity.AddComponent<CameraComponent>();
				cc.Projection = CameraComponent::ProjectionType::Perspective;
				cc.PerspectiveFOV = 0.785398f;
				cc.PerspectiveNear = 0.1f; // larger near = far better depth precision (avoids z-fighting)
				cc.PerspectiveFar = 1000.0f;
				// Primary is a GAMEPLAY-only concept (the authored main camera, Unity MainCamera / Unreal). The
				// editor Scene-view camera is identified by DoNotSerializeComponent and renders its viewport by
				// that identity (ResolveViewportCamera's else-first pick), so it must NOT claim Primary;
				// otherwise it competes with the scene's authored main camera. Explicitly false.
				cc.Primary = false;
				cc.FixedAspectRatio = false;
			}

			cameraEntity.AddComponent<CameraControllerComponent>();

			// Runtime target link data (serialized UUID + runtime cache resolved later)
			{
				auto& ct = cameraEntity.AddComponent<CameraTargetComponent>();
				ct.TargetViewportUUID = viewportId;
				// ct.TargetViewportEntity resolved by RuntimeInitSystem / PostLoadFixups
			}

			// What this camera renders
			{
				auto& cv = cameraEntity.AddComponent<CameraVisibilityComponent>();
				cv.Mask = Visibility::Scene; // Scene viewport sees scene
			}

			cameraEntity.WriteComponent<TransformComponent>().Position.z = 15.0f;
		}
	}

	Entity EditorLayer::FindEditorCamera() const
	{
		// The editor's Scene-view camera is identified by DoNotSerializeComponent, NOT by Primary. It's the only
		// DoNotSerialize camera the editor creates (CreateCameraEntities), so the tag is an unambiguous identity.
		// Primary is a separate, user-facing concept (Unity's MainCamera tag / the authored gameplay camera) that
		// the user can toggle off on the editor camera, so keying editor-camera identity on Primary meant the
		// editor "lost" its own camera the moment its Primary flag was cleared. Decoupled: identity = the tag.
		auto& reg = m_ActiveWorld->GetRegistry();
		for (const auto view = reg.view<CameraComponent, TransformComponent, DoNotSerializeComponent>();
		     const entt::entity e : view)
		{
			return Entity{e, m_ActiveWorld.get()};
		}
		return {};
	}

	void EditorLayer::MatchSceneViewRenderPath() const
	{
		const Entity editorCam = FindEditorCamera();
		if (!editorCam)
		{
			return;
		}

		auto& reg = m_ActiveWorld->GetRegistry();
		const CameraComponent defaults{};
		const entt::entity primaryEntity = FindScenePrimaryCamera(reg);
		const CameraComponent& primary = primaryEntity != entt::null ? reg.Read<CameraComponent>(primaryEntity) : defaults;

		auto& cc = reg.Write<CameraComponent>(editorCam.Handle());
		cc.RenderPath = primary.RenderPath;
		cc.BackgroundColor = primary.BackgroundColor;

		// A Canvas2D scene opens in the 2D Scene view at the camera's zoom; any other scene leaves it. Leaving
		// discards the saved 3D pose: the scene's own camera alignment or sidecar sets the new one next.
		if (!reg.any_of<CameraControllerRuntimeComponent>(editorCam.Handle()))
		{
			reg.emplace<CameraControllerRuntimeComponent>(editorCam.Handle());
		}
		auto& rt = reg.Write<CameraControllerRuntimeComponent>(editorCam.Handle());
		if (primary.RenderPath == CameraComponent::RenderPathType::Canvas2D)
		{
			cc.OrthographicSize = primary.OrthographicSize;
			rt.View2D = true;
		}
		else
		{
			if (rt.Active2D && rt.SavedWasPerspective)
			{
				cc.Projection = CameraComponent::ProjectionType::Perspective;
			}
			rt.View2D = false;
			rt.Active2D = false;
		}
	}

	bool EditorLayer::AlignEditorCameraToPrimary() const
	{
		const Entity editorCam = FindEditorCamera();
		auto& reg = m_ActiveWorld->GetRegistry();
		const entt::entity primary = FindScenePrimaryCamera(reg);
		if (!editorCam || primary == entt::null || !reg.all_of<TransformComponent>(primary))
		{
			return false;
		}

		const TransformComponent from = reg.Read<TransformComponent>(primary);
		auto& tr = reg.Write<TransformComponent>(editorCam.Handle());
		tr.Position = from.Position;
		tr.Rotation = from.Rotation;
		if (reg.any_of<CameraControllerRuntimeComponent>(editorCam.Handle()))
		{
			reg.Write<CameraControllerRuntimeComponent>(editorCam.Handle()).Initialized = false;
		}
		return true;
	}

	namespace
	{
		// The editor camera viewpoint lives beside its scene as "<scene>.editor": editor-only metadata,
		// deliberately NOT inside the .world (which is portable scene content). Mirrors how Unreal keeps the
		// per-level editor camera as editor data and Godot stores editor state separately from the scene.
		std::string EditorSidecarPath(const std::string& scenePath)
		{
			return scenePath + ".editor";
		}
	} // namespace

	void EditorLayer::SaveEditorCameraSidecar(const std::string& scenePath) const
	{
		const Entity cam = FindEditorCamera();
		if (!cam)
		{
			return;
		}

		const auto& tr = m_ActiveWorld->GetRegistry().Read<TransformComponent>(cam.Handle());

		nlohmann::json j;
		j["Version"] = 1;
		j["Camera"]["Position"] = {tr.Position.x, tr.Position.y, tr.Position.z};
		j["Camera"]["Rotation"] = {tr.Rotation.x, tr.Rotation.y, tr.Rotation.z};

		std::ofstream out(EditorSidecarPath(scenePath));
		if (out.is_open())
		{
			out << j.dump(2);
		}
	}

	bool EditorLayer::ApplyCameraOverride() const
	{
		glm::vec3 pos{};
		glm::vec3 rot{};
		if (!CVars::ParseCameraOverride(CVars::CameraOverride.Get(), pos, rot))
		{
			return false;
		}

		const Entity cam = FindEditorCamera();
		if (!cam)
		{
			return false;
		}

		auto& reg = m_ActiveWorld->GetRegistry();
		auto& tr = reg.Write<TransformComponent>(cam.Handle());
		tr.Position = pos;
		tr.Rotation = rot;
		if (reg.any_of<CameraControllerRuntimeComponent>(cam.Handle()))
		{
			reg.Write<CameraControllerRuntimeComponent>(cam.Handle()).Initialized = false;
		}

		SS_CORE_INFO("Editor: camera.override pos=({:.3f},{:.3f},{:.3f}) rot=({:.3f},{:.3f},{:.3f}).",
		             pos.x, pos.y, pos.z, rot.x, rot.y, rot.z);
		return true;
	}

	bool EditorLayer::LoadEditorCameraSidecar(const std::string& scenePath) const
	{
		std::ifstream in(EditorSidecarPath(scenePath));
		if (!in.is_open())
		{
			return false; // no saved viewpoint for this scene (e.g. first open); caller may auto-frame
		}

		nlohmann::json j;
		try
		{
			in >> j;
		}
		catch (const nlohmann::json::parse_error&)
		{
			return false;
		}

		const Entity cam = FindEditorCamera();
		if (!cam || !j.contains("Camera"))
		{
			return false;
		}

		const auto& c = j["Camera"];
		auto& reg = m_ActiveWorld->GetRegistry();
		auto& tr = reg.Write<TransformComponent>(cam.Handle());
		if (c.contains("Position") && c["Position"].is_array() && c["Position"].size() == 3)
		{
			tr.Position = {c["Position"][0], c["Position"][1], c["Position"][2]};
		}
		if (c.contains("Rotation") && c["Rotation"].is_array() && c["Rotation"].size() == 3)
		{
			tr.Rotation = {c["Rotation"][0], c["Rotation"][1], c["Rotation"][2]};
		}

		// The controller caches target yaw/pitch and re-seeds them from the transform only while
		// uninitialized. Drop that cache so the restored rotation isn't immediately eased back to the old
		// target on the next controller tick.
		if (reg.any_of<CameraControllerRuntimeComponent>(cam.Handle()))
		{
			reg.Write<CameraControllerRuntimeComponent>(cam.Handle()).Initialized = false;
		}

		return true;
	}

	void EditorLayer::AddDefaultLightRig() const
	{
		// A default key + fill directional rig, added as ordinary scene content (entities the user can
		// select, edit, or delete). Imported models carry geometry + materials only (lighting is a
		// scene-authoring decision), so a freshly imported showcase scene needs an explicit rig to be lit.
		{
			auto key = m_ActiveWorld->CreateEntity("Sun (key)");
			auto& dl = key.AddComponent<DirectionalLightComponent>();
			dl.Direction = glm::normalize(glm::vec3(-0.5f, -1.0f, -0.3f));
			dl.Color = glm::vec3(1.0f, 0.97f, 0.9f);
			dl.Intensity = 1.0f;
			key.AddComponent<VisibilityComponent>().Mask = Visibility::Scene | Visibility::Game;
		}
		{
			auto fill = m_ActiveWorld->CreateEntity("Sky (fill)");
			auto& dl = fill.AddComponent<DirectionalLightComponent>();
			dl.Direction = glm::normalize(glm::vec3(0.4f, -0.3f, 0.6f));
			dl.Color = glm::vec3(0.6f, 0.7f, 0.9f);
			dl.Intensity = 0.4f;
			fill.AddComponent<VisibilityComponent>().Mask = Visibility::Scene | Visibility::Game;
		}
	}

	void EditorLayer::FrameImportedSceneCamera() const
	{
		AABB scene;
		if (!ComputeWorldRenderableAABB(*m_ActiveWorld, scene))
		{
			SS_CORE_WARN("FrameImportedSceneCamera: no renderable meshes; leaving camera as-is.");
			return;
		}

		// Initial whole-scene framing: also fit the clip planes to the (unknown-scale) model.
		FramePrimaryCameraOnAABB(*m_ActiveWorld, scene, /*adjustClipPlanes=*/true);
	}

	void EditorLayer::OnDetach()
	{
		SS_PROFILE_FUNCTION();

		EditorExtensions::SetActive({});
		for (auto it = m_Extensions.rbegin(); it != m_Extensions.rend(); ++it)
		{
			(*it)->OnProjectClosed();
			(*it)->OnDetach();
		}

		// Persist user settings (render.*, display.*) so they survive a restart. Skipped in smoke/headless
		// runs (smoke.frames > 0) so automated runs stay side-effect-free and reproducible: they tear down
		// the layer stack too, so without this guard they'd overwrite the config with test state.
		if (CVars::SmokeFrames.Get() == 0)
		{
			if (const Ref<Project> project = Project::GetActive())
			{
				CVarRegistry::Get().SaveProjectSettings(project->GetProjectDirectory());
			}
		}
	}

	std::string EditorLayer::SmokeUnsettled() const
	{
		return m_ActiveWorld ? m_ActiveWorld->GetSingleton<AssetManagerSingleton>().UnsettledReason() : std::string{};
	}

	void EditorLayer::OnUpdate(const Timestep ts)
	{
		SS_PROFILE_FUNCTION();

		// Publish ImGui's input-capture state into the shared InputStateSingleton BEFORE the world runs its
		// systems this frame. Editor shortcuts (F/framing, gizmo keys, Ctrl+S, console toggle) and the
		// camera controller gate on WantCaptureKeyboard/Mouse to avoid firing while the user is typing in a
		// text field or interacting with a panel, but nothing was ever setting those flags (they defaulted
		// to false), so e.g. typing "F" in the console also framed the scene. ImGui is the authority on who
		// owns the keyboard/mouse this frame; copy its verdict here. Core stays ImGui-free: this lives in
		// the editor, the only place that links ImGui.
		{
			const ImGuiIO& io = ImGui::GetIO();
			auto& input = m_ActiveWorld->GetSingleton<InputStateSingleton>();
			input.WantCaptureKeyboard = io.WantCaptureKeyboard;
			input.WantCaptureMouse = io.WantCaptureMouse;
			input.WantTextInput = io.WantTextInput; // precise "a text field is active" (see InputStateSingleton)

			auto& sim = m_ActiveWorld->GetSingleton<SimulationStateSingleton>();
			bool viewportClicked = false;
			if (sim.IsPossessing() && input.MousePressedThisFrame.test(0))
			{
				auto& reg = m_ActiveWorld->GetRegistry();
				for (const entt::entity e : reg.view<ViewportInteractionComponent>())
				{
					viewportClicked = viewportClicked || reg.Read<ViewportInteractionComponent>(e).Hovered;
				}
			}
			const bool shift = input.Down.test(Key::LeftShift) || input.Down.test(Key::RightShift);
			const PlayInputStep step = StepPlayInput(
			    sim.IsPossessing(), input.GameCaptured,
			    {input.PressedThisFrame.test(Key::Escape), shift && input.PressedThisFrame.test(Key::F1), viewportClicked,
			     io.WantTextInput});
			input.GameCaptured = step.Captured;
			if (step.Stop)
			{
				sim.Current = SimulationStateSingleton::Mode::Edit;
			}
		}

		// Apply a deferred scene open at the frame boundary. A scene load is heavy (deserialize + asset
		// kick-off) and BLOCKS the frame it runs in, so if we ran it on the very first frame, that frame
		// wouldn't present until the load finished, leaving the window white/frozen. Instead, let the
		// pending scene wait until the editor chrome is actually VISIBLE, THEN load on the next frame, so
		// the image held on screen during the blocking load shows populated panels + a loading overlay.
		//
		// Why > 1 and not > 0: ImGui hides a window on its first "appearing" frame (it renders once
		// invisibly to measure auto-size), so on frame 0 every panel is Hidden: a frame-0 present shows
		// a black viewport with NO panels. The panels only become visible on frame 1. So we must let TWO
		// frames present (0: panels appearing/hidden, 1: panels visible) before blocking on the load on
		// frame 2; otherwise the load stalls with frame 0's panel-less image frozen on screen, which
		// read as "the editor starts blank and only fills in when the scene loads". (Mid-session opens
		// from the Content Browser already have visible panels on screen, so this wait is invisible there.)
		// Apply a deferred project open at the frame boundary, BEFORE the pending-scene check:
		// OpenProject replaces the whole World (and queues the new project's start scene as a pending
		// scene), so it must run first, and never from inside a UI system, which is a system of the
		// very World it would destroy (see RequestProjectOpen).
		if (m_HasPendingProject && m_FramesPresented > 1)
		{
			m_HasPendingProject = false;
			const std::filesystem::path path = std::move(m_PendingProjectPath);
			m_PendingProjectPath.clear();
			if (!OpenProject(path))
			{
				SS_CORE_ERROR("Failed to open project '{}'.", path.string());
			}
		}

		// Apply a deferred "New Scene" at the frame boundary: same GPU-safe recipe as a scene open
		// (retire-queue teardown, then wipe scene entities; the persistent editor camera/viewport survive), just
		// with nothing loaded afterwards. The empty active-scene path routes the next save through
		// Save Scene As.
		if (m_HasPendingNewScene && m_FramesPresented > 1)
		{
			m_HasPendingNewScene = false;
			EndPlayForSceneSwitch();
			m_ActiveWorld->ClearSceneEntities(); // OnSceneCleared hook resets selection + drops undo history
			MatchSceneViewRenderPath();
			m_ActiveScenePath.clear();
			SS_CORE_INFO("New scene created.");
		}

		if (m_HasPendingScene && m_FramesPresented > 1)
		{
			m_HasPendingScene = false;
			const std::string path = std::move(m_PendingScenePath);
			m_PendingScenePath.clear();
			TryLoadWorldFromFile(path);
		}
		++m_FramesPresented;

		// Play/Stop transition (detected at the frame boundary, like the scene-open above, so the world is
		// mutated with no render pass in flight). Edit->Play snapshots the world to a JSON string;
		// Play->Stop restores it, discarding any edits made while playing: play runs on a throwaway copy
		// (the UE model). Restore reuses the scene-transition recipe: Clear(), deserialize,
		// prewarm.
		{
			const bool playing = m_ActiveWorld->GetSingleton<SimulationStateSingleton>().IsPlaying();
			if (playing && !m_WasPlaying)
			{
				m_PlaySnapshot = SceneSerializer::SerializeToString(*m_ActiveWorld);
				// After the snapshot, so Stop's restore removes it.
				if (m_ActiveWorld->GetSingleton<SimulationStateSingleton>().IsPossessing())
				{
					SpawnPlayCameraIfNone(*m_ActiveWorld, FindEditorCamera().Handle());
				}
			}
			else if (!playing && m_WasPlaying)
			{
				// Keep the persistent editor camera/viewport (the play snapshot excludes them, since they
				// are DoNotSerialize); only scene content is restored from the snapshot. ClearSceneEntities
				// fires OnSceneCleared, which resets selection + drops undo history.
				m_ActiveWorld->ClearSceneEntities();
				SceneSerializer::DeserializeFromString(*m_ActiveWorld, m_PlaySnapshot);
				PrewarmSceneTextures();
				m_PlaySnapshot.clear();
			}
			m_WasPlaying = playing;

			// After the snapshot, so a lent camera is never in it, and after the restore, which destroys it.
			const auto& sim = m_ActiveWorld->GetSingleton<SimulationStateSingleton>();
			const auto& input = m_ActiveWorld->GetSingleton<InputStateSingleton>();
			m_GameView.Update(m_ActiveWorld->GetRegistry(), m_RenderTargetEntity.Handle(),
			                  sim.IsPossessing() && input.GameCaptured);
		}

		// Publish the current scene file + unsaved-changes flag to the status bar. Done here (once per
		// frame, before systems run) because m_ActiveScenePath is owned by the layer, not a singleton;
		// this is the single point that knows it, so the StatusBarSystem can stay a pure reader.
		{
			auto& statusBar = m_ActiveWorld->GetSingleton<EditorStatusBarSingleton>();
			const bool dirty = m_ActiveWorld->GetSingleton<EditorHistorySingleton>().IsDirty();
			statusBar.SetScene(m_ActiveScenePath, dirty);
		}

		m_ActiveWorld->OnUpdate(ts);
	}
}
