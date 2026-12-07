#include "core/project.h"

#include <string>

#include "absl/strings/str_format.h"
#include "imgui/imgui.h"

namespace yaze {
namespace project {

void ResourceLabelManager::DisplayLabels(bool* p_open) {
  if (!p_open || !*p_open)
    return;

  // Basic implementation - can be enhanced later
  if (ImGui::Begin("Resource Labels", p_open)) {
    ImGui::Text("Resource Labels Manager");
    ImGui::Text("Labels loaded: %s", labels_loaded_ ? "Yes" : "No");
    ImGui::Text("Total types: %zu", labels_.size());

    for (const auto& [type, type_labels] : labels_) {
      if (ImGui::TreeNode(type.c_str())) {
        ImGui::Text("Labels: %zu", type_labels.size());
        for (const auto& [key, value] : type_labels) {
          ImGui::Text("%s = %s", key.c_str(), value.c_str());
        }
        ImGui::TreePop();
      }
    }
  }
  ImGui::End();
}

void ResourceLabelManager::SelectableLabelWithNameEdit(
    bool selected, const std::string& type, const std::string& key,
    const std::string& defaultValue) {
  const auto custom_label = GetLabel(type, key);
  const auto& label = custom_label.empty() ? defaultValue : custom_label;
  if (ImGui::Selectable(
          absl::StrFormat("%s: %s", key.c_str(), label.c_str()).c_str(),
          selected)) {
    // Handle selection
  }
}

}  // namespace project
}  // namespace yaze
