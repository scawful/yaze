#include "app/editor/shell/windows/private_rom_pictures.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/editor/shell/windows/proposal_preview.h"
#include "app/editor/shell/windows/proposal_preview_data.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "cli/handlers/rom/private_rom_preview.h"
#include "imgui/imgui.h"

namespace yaze::editor {

struct PrivateRomPictures::State {
  using Picture = cli::handlers::PrivateRomAreaPicture;
  std::unique_ptr<cli::handlers::PrivateRomPreview> comparison;
  std::vector<std::optional<absl::StatusOr<Picture>>> pictures;
  std::string error;
  // Work waits one frame so its progress line is on screen first.
  bool announced = false;
  size_t selected = 0;
  ProposalPreview before, after;

  static void DrawSide(ProposalPreview& preview, const char* side, size_t area,
                       const std::vector<uint8_t>& png,
                       const std::string& note) {
    if (png.empty()) {
      ImGui::TextUnformatted(side);
      gui::TextMutedWrapped("%s", note.c_str());
      return;
    }
    ProposalPreviewPage page;
    page.label = side;
    page.image_png = png;
    preview.DrawPage(absl::StrFormat("%s-%zu", side, area), page);
  }
};

PrivateRomPictures::PrivateRomPictures() : state_(std::make_unique<State>()) {}
PrivateRomPictures::~PrivateRomPictures() = default;

void PrivateRomPictures::Draw(const std::vector<uint8_t>& baseline,
                              const std::vector<uint8_t>& candidate,
                              const project::YazeProject* project) {
  auto& s = *state_;
  if (!ImGui::CollapsingHeader("Map pictures", ImGuiTreeNodeFlags_DefaultOpen))
    return;
  if (!s.error.empty()) {
    gui::TextMutedWrapped("%s", s.error.c_str());
    return;
  }
  if (!s.comparison) {
    if (!project)
      return;
    if (!s.announced) {
      s.announced = true;
      gui::TextMutedUnformatted("Comparing overworld maps...");
      return;
    }
    s.announced = false;
    auto comparison =
        cli::handlers::PrivateRomPreview::Create(baseline, candidate, project);
    if (!comparison.ok()) {
      s.error = absl::StrFormat("Map pictures are unavailable: %s",
                                comparison.status().message());
      return;
    }
    s.comparison = std::move(*comparison);
    s.pictures.resize(s.comparison->areas().size());
  }
  for (const auto& note : s.comparison->not_compared())
    gui::TextMutedWrapped("%s", note.c_str());
  const auto& areas = s.comparison->areas();
  if (areas.empty()) {
    gui::TextMutedWrapped("%s", s.comparison->EmptyReason().c_str());
    return;
  }
  if (areas.size() > 1) {
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##ChangedMaps", areas[s.selected].Label().c_str())) {
      for (size_t i = 0; i < areas.size(); ++i) {
        gui::IdScope area_id(static_cast<int>(i));
        if (ImGui::Selectable(areas[i].Label().c_str(), s.selected == i))
          s.selected = i;
      }
      ImGui::EndCombo();
    }
  } else {
    ImGui::TextUnformatted(areas.front().Label().c_str());
  }
  const auto& area = areas[s.selected];
  for (const auto& map : area.maps)
    ImGui::TextWrapped("%02X: %s", map.diff.map_id, map.Summary().c_str());
  auto& picture = s.pictures[s.selected];
  if (!picture) {
    if (!s.announced) {
      s.announced = true;
      gui::TextMutedUnformatted("Drawing maps...");
      return;
    }
    s.announced = false;
    picture.emplace(s.comparison->Render(area));
  }
  if (!picture->ok()) {
    gui::TextMutedWrapped("%s",
                          std::string(picture->status().message()).c_str());
    return;
  }
  if (ImGui::BeginTable("##BeforeAfter", 2,
                        ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextColumn();
    State::DrawSide(s.before, "Before", s.selected, (**picture).before_png,
                    (**picture).before_note);
    ImGui::TableNextColumn();
    State::DrawSide(s.after, "After", s.selected, (**picture).after_png,
                    (**picture).after_note);
    ImGui::EndTable();
  }
  for (const auto& warning : (**picture).warnings)
    gui::TextMutedWrapped("%s", warning.c_str());
  // A redrawn screen lists hundreds of cells, so the list stays closed and
  // below the pictures.
  if (ImGui::TreeNode("Every change")) {
    for (const auto& map : area.maps) {
      for (const auto& sentence : map.Sentences())
        ImGui::TextWrapped("%02X: %s", map.diff.map_id, sentence.c_str());
    }
    ImGui::TreePop();
  }
}

}  // namespace yaze::editor
