#pragma once

#include "Snowstorm/ECS/System.hpp"
#include "Snowstorm/Project/RecentProjects.hpp"

#include <vector>

namespace Snowstorm
{
	class EditorNotificationsSingleton;

	class EditorMenuSystem final : public System
	{
	public:
		explicit EditorMenuSystem(const WorldRef world)
		    : System(world)
		{
		}

		void Execute(Timestep ts) override;

	private:
		// Open/SaveAs scene via native file dialogs, then hand off to EditorCommandsSingleton.
		// Shared by the File menu items and the Ctrl+O / Ctrl+Shift+S shortcuts so both paths
		// behave (and toast) identically.
		void OpenSceneAction(EditorNotificationsSingleton& notify);
		bool RefuseSaveWhilePossessing(EditorNotificationsSingleton& notify);
		void SaveSceneAction(EditorNotificationsSingleton& notify);
		void SaveSceneAsAction(EditorNotificationsSingleton& notify);

		void DrawImportAssetPopup(EditorNotificationsSingleton& notify);

		// New Project modal: separate Name + Location fields (Location has a "..." browse-folder
		// button), mirroring Hazel's UI_ShowNewProjectPopup. The actual project directory becomes
		// Location/Name (a fresh subfolder Create scaffolds), not the browsed folder itself.
		void DrawNewProjectPopup(EditorNotificationsSingleton& notify);

		// Start screen modal (#105): recent projects (newest first, missing ones pruned) plus New/Open.
		// Shown when EditorCommandsSingleton::ShowStartScreen is set at boot; Escape or "Continue"
		// dismisses it onto the project the editor already booted.
		void DrawStartScreen(EditorNotificationsSingleton& notify);

		// Keyboard & mouse shortcut reference window (Help menu). Keep its contents in sync with the
		// actual bindings whenever a shortcut is added or changed — see CLAUDE.md.
		void DrawShortcutsWindow();

		bool m_ShowImportPopup = false;
		bool m_ShowNewProjectPopup = false;
		bool m_ShowShortcuts = false;
		std::vector<RecentProject> m_StartScreenRecents;
		char m_ImportPathBuffer[512] = {};
		char m_NewProjectNameBuffer[128] = {};
		char m_NewProjectLocationBuffer[512] = {};
	};
}
