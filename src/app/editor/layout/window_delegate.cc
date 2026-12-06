#include "app/editor/layout/window_delegate.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "absl/strings/str_format.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/platform_paths.h"

namespace yaze {
namespace editor {

namespace {

ImGuiWindow* FindDelegateWindow(const std::string& window_id) {
  if (!ImGui::GetCurrentContext() || window_id.empty()) {
    return nullptr;
  }
  return ImGui::FindWindowByName(window_id.c_str());
}

FloatingWindowBoundsResult ClampWindowRectToMonitors(const ImVec2& pos,
                                                     const ImVec2& size) {
  FloatingWindowBoundsInput input;
  input.pos = pos;
  input.size = size;
  const ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (!ctx) {
    return ChromeLayoutSolver::ClampFloatingWindowToWorkAreas(input);
  }
  const ImGuiViewport* main_vp = ImGui::GetMainViewport();
  if (main_vp) {
    input.fallback_work_area = {main_vp->WorkPos, main_vp->WorkSize};
  }
  const bool viewports_enabled =
      (ctx->IO.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0;
  input.clamp_entire_window = !viewports_enabled;
  if (viewports_enabled) {
    const ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    input.work_areas.reserve(static_cast<size_t>(platform_io.Monitors.Size));
    for (int i = 0; i < platform_io.Monitors.Size; ++i) {
      const ImGuiPlatformMonitor& monitor = platform_io.Monitors[i];
      if (monitor.WorkSize.x > 1.0f && monitor.WorkSize.y > 1.0f) {
        input.work_areas.push_back({monitor.WorkPos, monitor.WorkSize});
      }
    }
  }
  return ChromeLayoutSolver::ClampFloatingWindowToWorkAreas(input);
}

void ClampLiveFloatingWindow(ImGuiWindow* window) {
  if (!window || window->DockIsActive || window->DockId != 0 ||
      window->DockNode != nullptr) {
    return;
  }
  const ImVec2 size = window->Collapsed ? window->Size : window->SizeFull;
  const FloatingWindowBoundsResult clamped =
      ClampWindowRectToMonitors(window->Pos, size);
  if (!window->Collapsed && clamped.size_changed) {
    ImGui::SetWindowSize(window, clamped.size, ImGuiCond_Always);
  }
  if (clamped.pos_changed) {
    ImGui::SetWindowPos(window, clamped.pos, ImGuiCond_Always);
  }
}

}  // namespace

void WindowDelegate::ShowAllWindows() {
  // This is a placeholder - actual implementation would need to track
  // all registered windows and set their visibility flags
  printf("[WindowDelegate] ShowAllWindows() - %zu windows registered\n",
         registered_windows_.size());
}

void WindowDelegate::HideAllWindows() {
  // This is a placeholder - actual implementation would need to track
  // all registered windows and set their visibility flags
  printf("[WindowDelegate] HideAllWindows() - %zu windows registered\n",
         registered_windows_.size());
}

void WindowDelegate::ShowWindow(const std::string& window_id) {
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] ShowWindow: %s\n", window_id.c_str());
    // Actual implementation would set window visibility flag
  }
}

void WindowDelegate::HideWindow(const std::string& window_id) {
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] HideWindow: %s\n", window_id.c_str());
    // Actual implementation would set window visibility flag
  }
}

void WindowDelegate::ToggleWindow(const std::string& window_id) {
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] ToggleWindow: %s\n", window_id.c_str());
    // Actual implementation would toggle window visibility flag
  }
}

bool WindowDelegate::IsWindowVisible(const std::string& window_id) const {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    return !window->Hidden && window->WasActive;
  }
  if (!IsWindowRegistered(window_id)) {
    return false;
  }
  return true;
}

void WindowDelegate::FocusWindow(const std::string& window_id) {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    ClampLiveFloatingWindow(window);
    ImGui::FocusWindow(window);
    return;
  }
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] FocusWindow: %s\n", window_id.c_str());
  }
}

void WindowDelegate::MaximizeWindow(const std::string& window_id) {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    if (window->DockId == 0 && !window->DockIsActive) {
      const ImGuiViewport* target_vp =
          window->Viewport ? window->Viewport : ImGui::GetMainViewport();
      if (target_vp && target_vp->WorkSize.x > 1.0f &&
          target_vp->WorkSize.y > 1.0f) {
        const FloatingWindowBoundsResult clamped =
            ClampWindowRectToMonitors(target_vp->WorkPos, target_vp->WorkSize);
        ImGui::SetWindowSize(window, clamped.size, ImGuiCond_Always);
        ImGui::SetWindowPos(window, clamped.pos, ImGuiCond_Always);
      }
    }
    return;
  }
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] MaximizeWindow: %s\n", window_id.c_str());
  }
}

void WindowDelegate::RestoreWindow(const std::string& window_id) {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    ClampLiveFloatingWindow(window);
    return;
  }
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] RestoreWindow: %s\n", window_id.c_str());
  }
}

void WindowDelegate::CenterWindow(const std::string& window_id) {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    const ImGuiViewport* target_vp =
        window->Viewport ? window->Viewport : ImGui::GetMainViewport();
    if (target_vp && target_vp->WorkSize.x > 1.0f &&
        target_vp->WorkSize.y > 1.0f) {
      const ImVec2 win_size =
          window->Collapsed ? window->Size : window->SizeFull;
      const ImVec2 centered_pos(
          target_vp->WorkPos.x + (target_vp->WorkSize.x - win_size.x) * 0.5f,
          target_vp->WorkPos.y + (target_vp->WorkSize.y - win_size.y) * 0.5f);
      const FloatingWindowBoundsResult clamped =
          ClampWindowRectToMonitors(centered_pos, win_size);
      if (!window->Collapsed && clamped.size_changed) {
        ImGui::SetWindowSize(window, clamped.size, ImGuiCond_Always);
      }
      ImGui::SetWindowPos(window, clamped.pos, ImGuiCond_Always);
    }
    return;
  }
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] CenterWindow: %s\n", window_id.c_str());
  }
}

void WindowDelegate::DockWindow(const std::string& window_id,
                                ImGuiDir dock_direction) {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    ClampLiveFloatingWindow(window);
    ImGui::FocusWindow(window);
    return;
  }
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] DockWindow: %s to direction %d\n",
           window_id.c_str(), static_cast<int>(dock_direction));
  }
}

void WindowDelegate::UndockWindow(const std::string& window_id) {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    if (window->DockId != 0 || window->DockIsActive) {
      ImGui::SetWindowDock(window, 0, ImGuiCond_Always);
    }
    ClampLiveFloatingWindow(window);
    return;
  }
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] UndockWindow: %s\n", window_id.c_str());
  }
}

void WindowDelegate::SetDockSpace(const std::string& dock_space_id,
                                  const ImVec2& size) {
  printf("[WindowDelegate] SetDockSpace: %s (%.1f x %.1f)\n",
         dock_space_id.c_str(), size.x, size.y);
  // Actual implementation would create/configure dock space
}

absl::Status WindowDelegate::SaveLayout(const std::string& preset_name) {
  if (preset_name.empty()) {
    return absl::InvalidArgumentError("Layout preset name cannot be empty");
  }

  std::string file_path = GetLayoutFilePath(preset_name);

  try {
    // Create directory if it doesn't exist
    std::filesystem::path dir = std::filesystem::path(file_path).parent_path();
    if (!std::filesystem::exists(dir)) {
      std::filesystem::create_directories(dir);
    }

    // Save layout data (placeholder implementation)
    std::ofstream file(file_path);
    if (!file.is_open()) {
      return absl::InternalError(
          absl::StrFormat("Failed to open layout file: %s", file_path));
    }

    file << "# YAZE Layout Preset: " << preset_name << "\n";
    file << "# Generated by WindowDelegate\n";
    file << "# TODO: Implement actual layout serialization\n";

    file.close();

    printf("[WindowDelegate] Saved layout: %s\n", preset_name.c_str());
    return absl::OkStatus();

  } catch (const std::exception& e) {
    return absl::InternalError(
        absl::StrFormat("Failed to save layout: %s", e.what()));
  }
}

absl::Status WindowDelegate::LoadLayout(const std::string& preset_name) {
  if (preset_name.empty()) {
    return absl::InvalidArgumentError("Layout preset name cannot be empty");
  }

  std::string file_path = GetLayoutFilePath(preset_name);

  try {
    if (!std::filesystem::exists(file_path)) {
      return absl::NotFoundError(
          absl::StrFormat("Layout file not found: %s", file_path));
    }

    std::ifstream file(file_path);
    if (!file.is_open()) {
      return absl::InternalError(
          absl::StrFormat("Failed to open layout file: %s", file_path));
    }

    // Load layout data (placeholder implementation)
    std::string line;
    while (std::getline(file, line)) {
      // TODO: Parse and apply layout data
    }

    file.close();

    printf("[WindowDelegate] Loaded layout: %s\n", preset_name.c_str());
    return absl::OkStatus();

  } catch (const std::exception& e) {
    return absl::InternalError(
        absl::StrFormat("Failed to load layout: %s", e.what()));
  }
}

absl::Status WindowDelegate::ResetLayout() {
  printf("[WindowDelegate] ResetLayout()\n");
  if (ImGui::GetCurrentContext()) {
    static const char kEmptyIni[] = "\n";
    ImGui::LoadIniSettingsFromMemory(kEmptyIni, sizeof(kEmptyIni) - 1);
  }

  auto ini_path = util::PlatformPaths::GetImGuiIniPath();
  if (ini_path.ok()) {
    std::error_code ec;
    std::filesystem::remove(*ini_path, ec);
    if (ec) {
      printf("[WindowDelegate] Failed to remove ImGui ini: %s\n",
             ec.message().c_str());
    }
  }
  return absl::OkStatus();
}

std::vector<std::string> WindowDelegate::GetAvailableLayouts() const {
  std::vector<std::string> layouts;

  try {
    auto layouts_dir = util::PlatformPaths::GetAppDataSubdirectory("layouts");
    if (!layouts_dir.ok()) {
      return layouts;
    }
    for (const auto& entry :
         std::filesystem::directory_iterator(*layouts_dir)) {
      if (entry.is_regular_file() && entry.path().extension() == ".ini") {
        layouts.push_back(entry.path().stem().string());
      }
    }
  } catch (const std::exception& e) {
    printf("[WindowDelegate] Error scanning layouts: %s\n", e.what());
  }

  return layouts;
}

std::vector<std::string> WindowDelegate::GetVisibleWindows() const {
  std::vector<std::string> visible;
  visible.reserve(registered_windows_.size());
  for (const auto& [window_id, info] : registered_windows_) {
    (void)info;
    if (IsWindowVisible(window_id)) {
      visible.push_back(window_id);
    }
  }
  return visible;
}

std::vector<std::string> WindowDelegate::GetHiddenWindows() const {
  std::vector<std::string> hidden;
  hidden.reserve(registered_windows_.size());
  for (const auto& [window_id, info] : registered_windows_) {
    (void)info;
    if (!IsWindowVisible(window_id)) {
      hidden.push_back(window_id);
    }
  }
  return hidden;
}

ImVec2 WindowDelegate::GetWindowSize(const std::string& window_id) const {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    return window->Collapsed ? window->Size : window->SizeFull;
  }
  if (!IsWindowRegistered(window_id)) {
    return ImVec2(0, 0);
  }
  return ImVec2(400, 300);
}

ImVec2 WindowDelegate::GetWindowPosition(const std::string& window_id) const {
  if (ImGuiWindow* window = FindDelegateWindow(window_id)) {
    return window->Pos;
  }
  if (!IsWindowRegistered(window_id)) {
    return ImVec2(0, 0);
  }
  return ImVec2(100, 100);
}

void WindowDelegate::ShowWindowsInCategory(const std::string& category) {
  printf("[WindowDelegate] ShowWindowsInCategory: %s\n", category.c_str());
  // TODO: Implement category-based window showing
}

void WindowDelegate::HideWindowsInCategory(const std::string& category) {
  printf("[WindowDelegate] HideWindowsInCategory: %s\n", category.c_str());
  // TODO: Implement category-based window hiding
}

void WindowDelegate::ShowOnlyWindow(const std::string& window_id) {
  printf("[WindowDelegate] ShowOnlyWindow: %s\n", window_id.c_str());
  // TODO: Implement show-only functionality
}

void WindowDelegate::RegisterWindow(const std::string& window_id,
                                    const std::string& category) {
  WindowInfo info;
  info.id = window_id;
  info.category = category;
  info.is_registered = true;

  registered_windows_[window_id] = info;
  printf("[WindowDelegate] Registered window: %s (category: %s)\n",
         window_id.c_str(), category.c_str());
}

void WindowDelegate::UnregisterWindow(const std::string& window_id) {
  auto it = registered_windows_.find(window_id);
  if (it != registered_windows_.end()) {
    registered_windows_.erase(it);
    printf("[WindowDelegate] Unregistered window: %s\n", window_id.c_str());
  }
}

void WindowDelegate::LoadDeveloperLayout() {
  if (apply_preset_callback_) {
    apply_preset_callback_("Developer");
  }
}

void WindowDelegate::LoadDesignerLayout() {
  if (apply_preset_callback_) {
    apply_preset_callback_("Designer");
  }
}

void WindowDelegate::LoadModderLayout() {
  if (apply_preset_callback_) {
    apply_preset_callback_("Modder");
  }
}

void WindowDelegate::LoadMinimalLayout() {
  if (apply_preset_callback_) {
    apply_preset_callback_("Minimal");
  }
}

bool WindowDelegate::IsWindowRegistered(const std::string& window_id) const {
  auto it = registered_windows_.find(window_id);
  return it != registered_windows_.end() && it->second.is_registered;
}

std::string WindowDelegate::GetLayoutFilePath(
    const std::string& preset_name) const {
  auto layouts_dir = util::PlatformPaths::GetAppDataSubdirectory("layouts");
  if (layouts_dir.ok()) {
    return (*layouts_dir / absl::StrFormat("%s.ini", preset_name.c_str()))
        .string();
  }
  return absl::StrFormat("yaze_layout_%s.ini", preset_name);
}

void WindowDelegate::ApplyLayoutToWindow(const std::string& window_id,
                                         const std::string& layout_data) {
  if (IsWindowRegistered(window_id)) {
    printf("[WindowDelegate] ApplyLayoutToWindow: %s\n", window_id.c_str());
    // TODO: Implement layout application
  }
}

void WindowDelegate::SaveWorkspaceLayout() {
  std::filesystem::path layout_path = "yaze_workspace.ini";
  auto workspace_dir =
      util::PlatformPaths::GetAppDataSubdirectory("workspaces");
  if (workspace_dir.ok()) {
    layout_path = *workspace_dir / "yaze_workspace.ini";
  }
  ImGui::SaveIniSettingsToDisk(layout_path.string().c_str());
  printf("[WindowDelegate] Workspace layout saved to %s\n",
         layout_path.string().c_str());
}

void WindowDelegate::LoadWorkspaceLayout() {
  std::filesystem::path layout_path = "yaze_workspace.ini";
  auto workspace_dir =
      util::PlatformPaths::GetAppDataSubdirectory("workspaces");
  if (workspace_dir.ok()) {
    layout_path = *workspace_dir / "yaze_workspace.ini";
  }
  ImGui::LoadIniSettingsFromDisk(layout_path.string().c_str());
  printf("[WindowDelegate] Workspace layout loaded from %s\n",
         layout_path.string().c_str());
}

}  // namespace editor
}  // namespace yaze
