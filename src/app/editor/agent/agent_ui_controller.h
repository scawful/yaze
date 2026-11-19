#ifndef YAZE_APP_EDITOR_AGENT_AGENT_UI_CONTROLLER_H_
#define YAZE_APP_EDITOR_AGENT_AGENT_UI_CONTROLLER_H_

#include <map>
#include <string>

#include "absl/status/status.h"
#include "core/asar_wrapper.h"
#include "core/project.h"

namespace yaze {

class Rom;

namespace editor {

class ToastManager;
class ProposalDrawer;
class RightDrawerManager;
class WorkspaceWindowManager;
class UserSettings;
class AgentEditor;
class AgentUIContext;

// The in-app agent chat editor was removed. This stub keeps EditorManager's
// call sites compiling. Review boards and the proposal drawer are separate.
class AgentUiController {
 public:
  void Initialize(ToastManager*, ProposalDrawer*, RightDrawerManager*,
                  WorkspaceWindowManager*, UserSettings*) {}
  void ApplyUserSettingsDefaults(bool = false) {}
  void SetRomContext(Rom*) {}
  void SetProjectContext(project::YazeProject*) {}
  void SetAsarWrapperContext(core::AsarWrapper*) {}
  void SetAssemblySymbolTableContext(
      const std::map<std::string, core::AsarSymbol>*) {}
  absl::Status Update() { return absl::OkStatus(); }
  void ShowAgent() {}
  void ShowChatHistory() {}
  bool IsAvailable() const { return false; }
  void DrawPopups() {}
  AgentEditor* GetAgentEditor() { return nullptr; }
  AgentUIContext* GetContext() { return nullptr; }
  const AgentUIContext* GetContext() const { return nullptr; }
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_AGENT_AGENT_UI_CONTROLLER_H_
