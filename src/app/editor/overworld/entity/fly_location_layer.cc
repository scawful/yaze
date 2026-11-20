#include "app/editor/overworld/entity/fly_location_layer.h"

#include <filesystem>
#include <memory>
#include <utility>

#include "app/emu/debug/symbol_provider.h"
#include "app/gui/canvas/canvas_draw.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

const char* FlyWorldLabel(int world) {
  switch (world) {
    case 0:
      return tr("Light World");
    case 1:
      return tr("Dark World");
    case 2:
      return tr("Special Overworld");
    default:
      return tr("Unknown");
  }
}

const char* FlySourceLabel(zelda3::FlyLocationSource source) {
  return source == zelda3::FlyLocationSource::kVanilla ? tr("Vanilla")
                                                       : tr("Expanded");
}

bool FlyMarkerHovered(const gui::CanvasRuntime& runtime, FlyMarkerPoint point) {
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 origin(runtime.canvas_p0.x + runtime.scrolling.x,
                      runtime.canvas_p0.y + runtime.scrolling.y);
  const ImVec2 mouse(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
  const float scale = runtime.scale;
  const float x = static_cast<float>(point.x) * scale;
  const float y = static_cast<float>(point.y) * scale;
  const float size = 16.0f * scale;
  return mouse.x >= x && mouse.x <= x + size && mouse.y >= y &&
         mouse.y <= y + size;
}

std::string ExistingProjectFile(const project::YazeProject& project,
                                const std::string& path) {
  if (path.empty()) {
    return {};
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path raw(path);
  if (raw.is_absolute() && fs::is_regular_file(raw, ec) && !ec) {
    return raw.string();
  }
  const std::string absolute = project.GetAbsolutePath(path);
  if (!absolute.empty() && fs::is_regular_file(absolute, ec) && !ec) {
    return absolute;
  }
  if (!project.filepath.empty()) {
    const fs::path beside = fs::path(project.filepath).parent_path() / raw;
    if (fs::is_regular_file(beside, ec) && !ec) {
      return beside.string();
    }
  }
  return {};
}

std::string ProjectSymbolFile(const project::YazeProject& project) {
  const std::string candidates[] = {
      project.z3dk_settings.artifact_paths.symbols_mlb,
      project.z3dk_settings.symbols_path,
      project.symbols_filename,
      project.atlas.symbols,
      project.GetZ3dkArtifactPath("symbols.mlb"),
  };
  for (const std::string& candidate : candidates) {
    const std::string resolved = ExistingProjectFile(project, candidate);
    if (!resolved.empty()) {
      return resolved;
    }
  }
  return {};
}

}  // namespace

absl::Span<const zelda3::ExpandedFlyTable> EditorExpandedFlyTables() {
  // Membership lists plus the $32-byte cached-exit drop-off records.
  // Special overworld is $80-$BF. Dark world is $40-$7F.
  static constexpr zelda3::ExpandedFlyTable kTables[] = {
      {0x80, 0xC0, "SpecialTravelDest_Areas", "SpecialTravelDest_Masks",
       "SpecialSoaring_Caches"},
      {0x40, 0x80, "AbyssTravelDest_Areas", "AbyssTravelDest_Masks",
       "AbyssSoaring_Caches"},
  };
  return kTables;
}

zelda3::FlySymbolLookup MakeFlySymbolLookup(
    const project::YazeProject* project) {
  if (project == nullptr) {
    return {};
  }
  const std::string path = ProjectSymbolFile(*project);
  if (path.empty()) {
    return {};
  }
  auto symbols = std::make_shared<emu::debug::SymbolProvider>();
  if (!symbols->LoadSymbolFile(path).ok() || symbols->GetSymbolCount() == 0) {
    return {};
  }
  return [symbols](std::string_view name) -> std::optional<uint32_t> {
    const std::optional<emu::debug::Symbol> symbol =
        symbols->FindSymbol(std::string(name));
    if (!symbol.has_value()) {
      return std::nullopt;
    }
    return symbol->address;
  };
}

void DrawFlyLocations(const gui::CanvasRuntime& runtime,
                      const OverworldCanvasLayout& layout, int current_world,
                      absl::Span<const zelda3::FlyLocation> locations,
                      bool draw_labels, bool allow_tooltip) {
  const ImVec4 marker = gui::GetInfoColor();
  const zelda3::FlyLocation* hovered = nullptr;
  for (const zelda3::FlyLocation& location : locations) {
    const FlyMarkerPoint point =
        FlyMarkerCanvasPoint(layout, location, current_world);
    if (!point.visible) {
      continue;
    }
    gui::DrawRect(runtime, point.x, point.y, 16, 16, marker);
    gui::DrawText(runtime, ICON_MD_FLIGHT_TAKEOFF, point.x, point.y);
    if (draw_labels) {
      gui::DrawText(runtime, FormatFlyLocationLabel(location), point.x + 18,
                    point.y);
    }
    if (allow_tooltip && hovered == nullptr &&
        FlyMarkerHovered(runtime, point)) {
      hovered = &location;
    }
  }
  if (hovered == nullptr || !ImGui::BeginTooltip()) {
    return;
  }
  ImGui::Text("%s %s", ICON_MD_FLIGHT_TAKEOFF,
              FormatFlyLocationLabel(*hovered).c_str());
  ImGui::Separator();
  ImGui::Text("%s: %s", tr("World"), FlyWorldLabel(hovered->world));
  ImGui::Text("%s: %d", tr("Pin"), hovered->pin_index + 1);
  ImGui::Text("%s: $%02X  %s", tr("Map"), hovered->map_id,
              hovered->label.c_str());
  ImGui::Text("%s: (%d, %d)", tr("Coordinates"), hovered->x, hovered->y);
  ImGui::Text("%s: %s", tr("Source"), FlySourceLabel(hovered->source));
  ImGui::EndTooltip();
}

}  // namespace yaze::editor
