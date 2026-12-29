# Snowstorm-Editor: play modes and project selection

## Play modes

`SimulationStateSingleton::Mode` is `Edit`, `Play` or `PlayGame`. `Play` is the in-editor run where the editor camera and selection stay live (Unreal's Simulate, toolbar entry "In Editor (Simulate)"). Standalone (#67) launches `Snowstorm-Runtime` and leaves the editor world untouched. `PlayGame` is possessed play-in-editor (#68: the game's camera and input replace the editor's). `IsPlaying()` is true for both play modes, so the snapshot/restore and the `RunsInEditMode()` gate cover them alike. `IsPossessing()` is true only in `PlayGame`. The toolbar's *In Editor (Possess)* starts `PlayGame` with `InputStateSingleton::GameCaptured` set: editor-only bindings gate on `EditorKeysBlocked()`, the editor fly camera stands down and the cursor locks. `StepPlayInput` (`Input/PlayInputRouting.hpp`, pure, `PlayInputRoutingTests`) decides capture: Escape or Shift+F1 releases, Escape again stops, a viewport click recaptures, and an active text field keeps its own keys. `CaptureCursorLock` (same header) shows the cursor on the captured-to-released edge, so no further click is needed. While input is captured, the viewport renders the scene's Primary camera: `GameViewBinding` (`Render/GameViewCamera.hpp`, `GameViewCameraTests`) points that camera's `CameraTargetComponent` at the viewport, so render, gizmo and picking follow it through `ResolveViewportCamera`, and release or Stop hands the viewport back to the editor camera. The camera is `FindScenePrimaryCamera`'s, and `PrimaryCameraSystem` keeps at most one authored camera Primary. The editor camera's target is parked while a game camera holds the viewport, so a camera cut in game code never shows the editor view for a frame. A `PlayerStartComponent` marks where possessed play begins: when the scene has no Primary camera on entering it, `SpawnPlayCameraIfNone` creates a "Player Camera" with the editor camera's lens at `SelectSpawnPose` (`World/SpawnPose.hpp`, `PlayerStartTests`), else at the editor camera. It is ordinary play-world content, so Stop's restore removes it, and *Save* and *Save As* are refused during possessed play so it cannot reach the scene file. A scene that loses its Primary camera mid-play keeps the editor camera and a warning says so. Opening or creating a scene or switching project during play ends play first (Unreal ends PIE when a level is opened): the editor is in Edit mode on the new scene, and nothing of the old one is restored (`AbandonPlay`, `Singletons/PlaySession.hpp`, `PlaySessionTests`). A scene file that does not exist leaves the running play alone. One that fails to parse leaves an empty, untitled scene, so *Save* asks for a path. Cursor lock, key routing and the on-screen camera switch are unverified on a GPU.

## Editor project selection

The editor keeps a per-user recent-projects list in `%APPDATA%/Snowstorm/RecentProjects.json`
(`RecentProjects.hpp`: newest first, capped at 10, written whenever a project opens). Boot order,
decided by the pure `RecentProjects::DecideBoot`: an explicit `startup.project` (CLI/env/cfg, anything
but the default) wins, then `--editor.picker` shows the start screen, then the most recent project that still exists opens directly, and otherwise the start screen shows. The start screen is a modal over the
default project (recent list, New, Open, Continue). *File > Recent Projects* offers the same list.
The Runtime keeps its implicit CWD project, and the Editor still falls back to one when the
.ssproj is unreadable, so `Project::GetActive()` is non-null before the picker is dismissed.

Opening a scene places the Scene-view camera from the first of: `camera.override`, the
`<scene>.world.editor` sidecar (rewritten on scene close), the scene's Primary camera pose
(`FindScenePrimaryCamera`), a fit to the renderable bounds. The bounds fit stays last because in a scene whose floor spans the bounds it can land
at floor height, leaving the floor edge-on and invisible.
