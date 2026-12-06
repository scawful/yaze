#include "app/editor/dungeon/inspectors/door_editor_content.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_rendering_helpers.h"
#include "app/editor/dungeon/interaction/door_interaction_handler.h"
#include "app/editor/events/core_events.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

namespace {

ImVec4 DoorTypeAccent(const gui::Theme& theme, zelda3::DoorType type) {
  const int type_val = static_cast<int>(type);
  if (type_val <= 0x12) {
    return theme.dungeon.object_door;
  }
  if (type_val <= 0x1E) {
    return theme.agent.status_warning;
  }
  return theme.agent.status_success;
}

// Semantic icon prefix used by both the placement picker and the "Selected
// Door" swap combo. Keeps supported types scannable by category.
const char* DoorTypeIcon(zelda3::DoorType type) {
  switch (type) {
    case zelda3::DoorType::NormalDoor:
    case zelda3::DoorType::NormalDoorLower:
    case zelda3::DoorType::NormalDoorOneSidedShutter:
    case zelda3::DoorType::ExplicitRoomDoor:
      return ICON_MD_DOOR_FRONT;
    case zelda3::DoorType::ExitLower:
    case zelda3::DoorType::CaveExit:
    case zelda3::DoorType::FancyDungeonExit:
    case zelda3::DoorType::FancyDungeonExitLower:
    case zelda3::DoorType::LitCaveExitLower:
      return ICON_MD_EXIT_TO_APP;
    case zelda3::DoorType::DoubleSidedShutter:
    case zelda3::DoorType::DoubleSidedShutterLower:
    case zelda3::DoorType::BottomSidedShutter:
    case zelda3::DoorType::BottomShutterLower:
    case zelda3::DoorType::TopSidedShutter:
    case zelda3::DoorType::TopShutterLower:
    case zelda3::DoorType::CurtainDoor:
      return ICON_MD_VIEW_DAY;
    case zelda3::DoorType::EyeWatchDoor:
      return ICON_MD_VISIBILITY;
    case zelda3::DoorType::SmallKeyDoor:
    case zelda3::DoorType::BigKeyDoor:
    case zelda3::DoorType::UnopenableBigKeyDoor:
      return ICON_MD_KEY;
    case zelda3::DoorType::SmallKeyStairsUp:
    case zelda3::DoorType::SmallKeyStairsDown:
    case zelda3::DoorType::SmallKeyStairsUpLower:
    case zelda3::DoorType::SmallKeyStairsDownLower:
      return ICON_MD_STAIRS;
    case zelda3::DoorType::DashWall:
      return ICON_MD_BOLT;
    case zelda3::DoorType::BombableDoor:
    case zelda3::DoorType::BombableCaveExit:
    case zelda3::DoorType::ExplodingWall:
      return ICON_MD_WHATSHOT;
    case zelda3::DoorType::WaterfallDoor:
      return ICON_MD_WATER_DROP;
    case zelda3::DoorType::ExitMarker:
      return ICON_MD_FLAG;
    case zelda3::DoorType::LayerSwapMarker:
    case zelda3::DoorType::DungeonSwapMarker:
      return ICON_MD_SWAP_HORIZ;
    default:
      return ICON_MD_DOOR_SLIDING;
  }
}

std::string ShortDoorTypeLabel(zelda3::DoorType type) {
  switch (type) {
    case zelda3::DoorType::NormalDoor:
      return "Normal";
    case zelda3::DoorType::NormalDoorLower:
      return "Lower";
    case zelda3::DoorType::ExitLower:
      return "Exit Low";
    case zelda3::DoorType::CaveExit:
      return "Cave";
    case zelda3::DoorType::DoubleSidedShutter:
      return "2-Side";
    case zelda3::DoorType::EyeWatchDoor:
      return "Eye";
    case zelda3::DoorType::SmallKeyDoor:
      return "S-Key";
    case zelda3::DoorType::BigKeyDoor:
      return "B-Key";
    case zelda3::DoorType::SmallKeyStairsUp:
      return "Up";
    case zelda3::DoorType::SmallKeyStairsDown:
      return "Down";
    case zelda3::DoorType::SmallKeyStairsUpLower:
      return "Up Low";
    case zelda3::DoorType::SmallKeyStairsDownLower:
      return "Down Low";
    case zelda3::DoorType::DashWall:
      return "Dash";
    case zelda3::DoorType::BombableDoor:
      return "Bomb";
    case zelda3::DoorType::BombableCaveExit:
      return "Bomb Exit";
    case zelda3::DoorType::UnopenableBigKeyDoor:
      return "B-Key Lock";
    case zelda3::DoorType::ExplodingWall:
      return "Blast";
    case zelda3::DoorType::CurtainDoor:
      return "Curtain";
    case zelda3::DoorType::BottomSidedShutter:
      return "Bottom";
    case zelda3::DoorType::TopSidedShutter:
      return "Top";
    case zelda3::DoorType::FancyDungeonExit:
      return "Exit";
    case zelda3::DoorType::FancyDungeonExitLower:
      return "Exit Low";
    case zelda3::DoorType::LitCaveExitLower:
      return "Lit Low";
    case zelda3::DoorType::WaterfallDoor:
      return "Water";
    case zelda3::DoorType::ExitMarker:
      return "Marker";
    case zelda3::DoorType::LayerSwapMarker:
      return "Layer";
    case zelda3::DoorType::DungeonSwapMarker:
      return "Swap";
    case zelda3::DoorType::NormalDoorOneSidedShutter:
      return "1-Side";
    case zelda3::DoorType::DoubleSidedShutterLower:
      return "2-Side L";
    case zelda3::DoorType::ExplicitRoomDoor:
      return "Explicit";
    case zelda3::DoorType::BottomShutterLower:
      return "Bottom L";
    case zelda3::DoorType::TopShutterLower:
      return "Top L";
  }
  return "Door";
}

std::string FormatExpandedDoorFlags(const zelda3::ExpandedDoorDef& def) {
  struct FlagName {
    uint8_t bit;
    const char* name;
  };
  static constexpr FlagName kFlags[] = {
      {zelda3::kExpandedDoorFlagLowerLayer, "lower layer"},
      {zelda3::kExpandedDoorFlagDrawSurround, "draws surround"},
      {zelda3::kExpandedDoorFlagMinecartPortal, "minecart portal"},
      {zelda3::kExpandedDoorFlagPersistent068C, "persistent $068C"},
      {zelda3::kExpandedDoorFlagCustomGfx, "custom graphics"},
  };
  std::string text;
  for (const FlagName& flag : kFlags) {
    if ((def.flags & flag.bit) != 0) {
      if (!text.empty()) {
        text += ", ";
      }
      text += flag.name;
    }
  }
  return text.empty() ? std::string("none") : text;
}

}  // namespace

const zelda3::ExpandedEntityCatalog*
DoorEditorContent::ResolveExpandedCatalog() {
  Rom* rom = canvas_viewer_ != nullptr ? canvas_viewer_->rom() : nullptr;
  auto catalog = expanded_lookup_.ResolveShared(rom);
  if (catalog != nullptr && canvas_viewer_ != nullptr) {
    auto& handler = canvas_viewer_->object_interaction()
                        .entity_coordinator()
                        .door_handler();
    if (handler.expanded_catalog() != catalog.get()) {
      handler.SetExpandedEntityCatalogShared(catalog);
    }
  }
  return catalog.get();
}

void DoorEditorContent::StartDoorPlacement(zelda3::DoorType type) {
  selected_door_type_ = type;
  door_placement_mode_ = true;
  if (ResolveCanvasViewer()) {
    ResolveExpandedCatalog();
    canvas_viewer_->object_interaction().SetDoorPlacementMode(true, type);
  }
}

void DoorEditorContent::DrawExpandedDoorSummary(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedDoorDef& def, const zelda3::Room* room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  gui::TextWrapScope wrap(0.0f);
  ImGui::TextColored(theme.selection_primary, "0x%02X  %s", def.door_type,
                     ExpandedDoorDisplayName(def).c_str());
  if (!def.slug.empty()) {
    ImGui::TextColored(theme.text_secondary, "%s", def.slug.c_str());
  }
  ImGui::Text("Type byte: 0x%02X", def.door_type);
  ImGui::Text("Base behavior: %s", ExpandedDoorBaseBehaviorLabel(def).c_str());
  const std::string composition = FormatExpandedDoorComposition(def);
  ImGui::Text("Composition: %s",
              composition.empty() ? "none" : composition.c_str());
  ImGui::Text("Faces: %s", FormatExpandedDoorFaces(def).c_str());
  ImGui::Text("Flags: %s", FormatExpandedDoorFlags(def).c_str());
  if (def.resident_fingerprints.has_value()) {
    if (room == nullptr) {
      ImGui::TextColored(theme.text_secondary, "%s",
                         tr("Open a room to compare its graphics with this "
                            "art."));
    } else {
      const absl::Status art =
          catalog.VerifyDoorResidentArt(def.door_type, room->get_gfx_buffer());
      if (art.ok()) {
        ImGui::TextColored(gui::GetSuccessColor(),
                           ICON_MD_CHECK_CIRCLE " Resident art verified");
      } else {
        ImGui::TextColored(gui::GetWarningColor(),
                           ICON_MD_WARNING " Resident art mismatch: %s",
                           std::string(art.message()).c_str());
      }
    }
  }
}

void DoorEditorContent::DrawExpandedDoorSection(
    const zelda3::ExpandedEntityCatalog& catalog, bool can_edit, float height) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  gui::SectionHeader(ICON_MD_DOOR_SLIDING, "Expanded Doors ($80-$FE)",
                     theme.primary);
  if (ImGui::BeginChild("##ExpandedDoorGrid", ImVec2(0, height),
                        ImGuiChildFlags_Borders)) {
    gui::DisabledScope disabled_edit(!can_edit);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float line_height = ImGui::GetTextLineHeight();
    const float pad = std::max(2.0f, style.FramePadding.y * 0.5f);
    const float row_height = line_height * 2.0f + pad * 2.0f;
    for (const auto& [raw_type, def] : catalog.doors()) {
      const auto type = static_cast<zelda3::DoorType>(raw_type);
      gui::IdScope door_scope(static_cast<int>(raw_type));
      const bool selected = selected_door_type_ == type;
      const bool picked = ImGui::Selectable("##ExpandedDoorRow", selected, 0,
                                            ImVec2(0.0f, row_height));
      gui::AutoRegisterLastItem("selectable",
                                absl::StrFormat("place_door_%02X", raw_type));
      if (ImGui::IsItemVisible()) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        const float text_width = std::max(4.0f, max.x - min.x - pad * 2.0f);
        std::string detail = def.slug.empty() ? std::string() : def.slug + "  ";
        const std::string composition = FormatExpandedDoorComposition(def);
        detail += composition.empty()
                      ? FormatExpandedDoorFaces(def)
                      : composition + "  " + FormatExpandedDoorFaces(def);
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(min, max, true);
        draw->AddText(ImVec2(min.x + pad, min.y + pad),
                      ImGui::GetColorU32(theme.text_primary),
                      workbench::DungeonBrowserEllipsize(
                          absl::StrFormat("0x%02X  %s", raw_type,
                                          ExpandedDoorDisplayName(def)),
                          text_width)
                          .c_str());
        draw->AddText(
            ImVec2(min.x + pad, min.y + pad + line_height),
            ImGui::GetColorU32(theme.text_secondary),
            workbench::DungeonBrowserEllipsize(detail, text_width).c_str());
        draw->PopClipRect();
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            tr("%s (0x%02X)\nBase: %s\nClick to select for placement"),
            ExpandedDoorDisplayName(def).c_str(), raw_type,
            ExpandedDoorBaseBehaviorLabel(def).c_str());
      }
      if (picked && can_edit) {
        StartDoorPlacement(type);
      }
    }
  }
  ImGui::EndChild();
}

DungeonCanvasViewer* DoorEditorContent::ResolveCanvasViewer() {
  if (canvas_viewer_provider_) {
    canvas_viewer_ = canvas_viewer_provider_();
  }
  return canvas_viewer_;
}

void DoorEditorContent::CancelPlacement() {
  door_placement_mode_ = false;
  if (ResolveCanvasViewer()) {
    canvas_viewer_->object_interaction().SetDoorPlacementMode(
        false, zelda3::DoorType::NormalDoor);
  }
}

void DoorEditorContent::OnClose() {
  CancelPlacement();
}

void DoorEditorContent::Draw(bool* /*p_open*/) {
  DrawContent(true);
}

void DoorEditorContent::OpenDoorTileEditor(size_t door_index) {
  if (auto* bus = ContentRegistry::Context::event_bus()) {
    bus->Publish(OpenDoorTileEditorRequestEvent::Create(current_room_id_,
                                                        door_index, rooms_));
  }
}

void DoorEditorContent::DrawInWorkbench() {
  gui::AutoWidgetScope scope("Dungeon/DoorEditor");
  ResolveCanvasViewer();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const zelda3::ExpandedEntityCatalog* expanded_catalog =
      ResolveExpandedCatalog();
  const bool placing =
      canvas_viewer_ &&
      canvas_viewer_->object_interaction().IsDoorPlacementActive();
  if (placing) {
    selected_door_type_ = canvas_viewer_->object_interaction()
                              .entity_coordinator()
                              .door_handler()
                              .GetDoorType();
    ImGui::TextColored(
        theme.agent.status_warning, ICON_MD_PLACE " Placing: %s",
        DoorTypeDisplayName(selected_door_type_, expanded_catalog).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Done (Esc)##WbDoorDone") ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      CancelPlacement();
    }
    gui::AutoRegisterLastItem("button", "finish_door_placement");
  }
  constexpr const char* categories[] = {"All doors", "Room links", "Exits",
                                        "Key doors", "Expanded ($80-$FE)"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories);
  workbench::DrawDungeonBrowserViewControls(browser_state_);
  std::vector<std::pair<int, std::string>> entries;
  for (auto type : zelda3::GetPlaceableDoorTypes()) {
    if (browser_state_.category == 4)
      break;  // Expanded doors only.
    if (browser_state_.category == 1 && !zelda3::IsRoomConnectionDoorType(type))
      continue;
    if (browser_state_.category == 2 && !zelda3::IsExitDoorType(type))
      continue;
    if (browser_state_.category == 3 &&
        !(type == zelda3::DoorType::SmallKeyDoor ||
          type == zelda3::DoorType::BigKeyDoor ||
          type == zelda3::DoorType::UnopenableBigKeyDoor ||
          type == zelda3::DoorType::SmallKeyStairsUp ||
          type == zelda3::DoorType::SmallKeyStairsDown ||
          type == zelda3::DoorType::SmallKeyStairsUpLower ||
          type == zelda3::DoorType::SmallKeyStairsDownLower))
      continue;
    const int id = static_cast<int>(type);
    const std::string name(zelda3::GetDoorTypeName(type));
    if (workbench::DungeonBrowserMatches(browser_state_.search, id, name))
      entries.emplace_back(id, name);
  }
  if (ExpandedCatalogHasDoors(expanded_catalog) &&
      (browser_state_.category == 0 || browser_state_.category == 4)) {
    const std::string folded_query =
        workbench::DungeonBrowserFold(browser_state_.search);
    for (const auto& [raw_type, def] : expanded_catalog->doors()) {
      const std::string name = ExpandedDoorDisplayName(def);
      if (workbench::DungeonBrowserMatches(browser_state_.search, raw_type,
                                           name) ||
          workbench::DungeonBrowserFold(def.slug).find(folded_query) !=
              std::string::npos) {
        entries.emplace_back(raw_type, name);
      }
    }
  }
  if (browser_state_.sort == 1)
    std::stable_sort(entries.begin(), entries.end(),
                     [](const auto& a, const auto& b) {
                       return workbench::DungeonBrowserFold(a.second) <
                              workbench::DungeonBrowserFold(b.second);
                     });
  std::array<SDL_Color, 256> colors{};
  const zelda3::Room* room =
      rooms_ && current_room_id_ >= 0 &&
              current_room_id_ < static_cast<int>(rooms_->size())
          ? &(*rooms_)[current_room_id_]
          : nullptr;
  if (room) {
    const auto& palette = room->rendered_palette();
    std::copy_n(palette.begin(), std::min(palette.size(), colors.size()),
                colors.begin());
  }
  const bool can_place = CanEditRoom();
  int selected_door_index = -1;
  if (HasMatchingViewer() &&
      canvas_viewer_->object_interaction().HasEntitySelection()) {
    const auto sel = canvas_viewer_->object_interaction().GetSelectedEntity();
    if (sel.type == EntityType::Door) {
      selected_door_index = static_cast<int>(sel.index);
    }
  }
  if (expanded_catalog != nullptr &&
      zelda3::IsExpandedDoorType(selected_door_type_)) {
    if (const auto* expanded_def = expanded_catalog->FindDoor(
            static_cast<uint8_t>(selected_door_type_))) {
      const float summary_height = std::clamp(
          ImGui::GetContentRegionAvail().y * 0.35f,
          ImGui::GetFrameHeight() * 4.0f, ImGui::GetFontSize() * 12.0f);
      if (ImGui::BeginChild("##ExpandedDoorSummary", ImVec2(0, summary_height),
                            ImGuiChildFlags_Borders)) {
        DrawExpandedDoorSummary(*expanded_catalog, *expanded_def, room);
      }
      ImGui::EndChild();
    }
  }
  const float footer_reserve = (room != nullptr && !room->GetDoors().empty())
                                   ? ImGui::GetFrameHeightWithSpacing() * 1.4f
                                   : 0.0f;
  if (ImGui::BeginChild("##DoorLibrary", ImVec2(0, -footer_reserve),
                        ImGuiChildFlags_None)) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_icon_w = std::max(56.0f, ImGui::GetFontSize() * 4.2f);
    const int cols = std::max(
        1, static_cast<int>((avail_w + spacing) / (min_icon_w + spacing)));
    const float icon_w = std::max(
        1.0f, (avail_w - (cols - 1) * spacing) / static_cast<float>(cols));
    int col = 0;
    {
      gui::DisabledScope disabled_place(!can_place);
      for (const auto& [id, name] : entries) {
        const auto type = static_cast<zelda3::DoorType>(id);
        gui::IdScope door_scope(id);
        auto draw_preview = [&](ImVec2 pos, ImVec2 size) {
          if (!room)
            return false;
          const auto& preview = GetOrCreateDoorPreview(type, *room);
          return DungeonRenderingHelpers::DrawSpritePreview(
              ImGui::GetWindowDrawList(), preview.pixels,
              SDL_Rect{0, 0, preview.width, preview.height}, pos,
              ImVec2(pos.x + size.x, pos.y + size.y), colors,
              DungeonRenderingHelpers::kBackgroundBufferTransparentIndex);
        };
        bool picked = false;
        if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
          picked = workbench::DrawDungeonBrowserIcon(
              id, name, selected_door_type_ == type, icon_w, draw_preview,
              absl::StrFormat("%02X", id));
          ++col;
          if (col < cols) {
            ImGui::SameLine(0.0f, spacing);
          } else {
            col = 0;
          }
        } else {
          picked = workbench::DrawDungeonBrowserRow(
              id, name, selected_door_type_ == type, draw_preview,
              absl::StrFormat("%02X", id));
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("place_door_%02X", id));
        if (ImGui::BeginPopupContextItem("##DoorLibCtx")) {
          if (ImGui::MenuItem("Select for Placement", nullptr, false,
                              can_place)) {
            StartDoorPlacement(type);
          }
          if (ImGui::MenuItem("Copy Door Type ID")) {
            const std::string hex = absl::StrFormat("0x%02X", id);
            ImGui::SetClipboardText(hex.c_str());
          }
          ImGui::EndPopup();
        }
        if (picked && can_place) {
          StartDoorPlacement(type);
        }
      }
    }
    if (entries.empty())
      ImGui::TextDisabled("No matches");
  }
  ImGui::EndChild();
  if (room != nullptr && !room->GetDoors().empty()) {
    const size_t target_door =
        (selected_door_index >= 0 &&
         selected_door_index < static_cast<int>(room->GetDoors().size()))
            ? static_cast<size_t>(selected_door_index)
            : 0;
    const std::string btn_label =
        selected_door_index >= 0
            ? absl::StrFormat(ICON_MD_TUNE
                              " Edit Door Tiles & Pixels... (#%zu)",
                              target_door)
            : std::string(ICON_MD_TUNE " Edit Door Tiles & Pixels...");
    if (ImGui::Button(btn_label.c_str(), ImVec2(-1, 0))) {
      if (HasMatchingViewer() && selected_door_index < 0) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Door,
                                                          target_door);
      }
      OpenDoorTileEditor(target_door);
    }
    gui::AutoRegisterLastItem("button", "edit_door_tiles_pixels");
  }
}

bool DoorEditorContent::HasMatchingViewer() const {
  if (!canvas_viewer_ || !rooms_ || canvas_viewer_->rooms() != rooms_ ||
      current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size()) ||
      canvas_viewer_->current_room_id() != current_room_id_) {
    return false;
  }
  const auto* context = canvas_viewer_->object_interaction()
                            .entity_coordinator()
                            .tile_handler()
                            .context();
  return context && context->current_room_id == current_room_id_;
}

bool DoorEditorContent::CanEditRoom() const {
  return HasMatchingViewer() && canvas_viewer_->IsObjectInteractionEnabled() &&
         !canvas_viewer_->header_read_only();
}

const DoorEditorContent::CachedDoorPreview&
DoorEditorContent::GetOrCreateDoorPreview(zelda3::DoorType type,
                                          const zelda3::Room& room) {
  if (cached_door_graphics_revision_ != room.graphics_revision()) {
    door_preview_cache_.clear();
    cached_door_graphics_revision_ = room.graphics_revision();
  }
  const int type_key = static_cast<int>(type);
  auto it = door_preview_cache_.find(type_key);
  if (it != door_preview_cache_.end()) {
    return it->second;
  }

  CachedDoorPreview cached;
  Rom* rom = canvas_viewer_ ? canvas_viewer_->rom() : nullptr;
  const auto& gfx_buffer = room.get_gfx_buffer();
  if (rom && rom->is_loaded() && !gfx_buffer.empty()) {
    zelda3::ObjectDrawer drawer(rom, current_room_id_, gfx_buffer.data());
    zelda3::DoorDirection preview_direction = zelda3::DoorDirection::North;
    if (zelda3::IsExpandedDoorType(type)) {
      const auto* catalog = ResolveExpandedCatalog();
      drawer.SetExpandedEntityCatalog(catalog);
      const auto* expanded_def =
          catalog != nullptr ? catalog->FindDoor(static_cast<uint8_t>(type))
                             : nullptr;
      if (expanded_def != nullptr && expanded_def->composition.has_value() &&
          !expanded_def->composition->supported_faces.empty() &&
          !expanded_def->composition->SupportsFace(preview_direction)) {
        preview_direction = expanded_def->composition->supported_faces.front();
      }
    }
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    bg1.EnsureBitmapInitialized();
    bg2.EnsureBitmapInitialized();

    zelda3::ObjectDrawer::DoorDef door_def;
    door_def.type = type;
    door_def.direction = preview_direction;
    door_def.position = 0;

    drawer.DrawDoor(door_def, 0, bg1, bg2, nullptr, nullptr, nullptr);

    auto [tile_x, tile_y] = door_def.GetTileCoords();
    auto dims = door_def.GetDimensions();
    const int start_x = tile_x * 8;
    const int start_y = tile_y * 8;
    const int w = std::max(1, dims.width_tiles * 8);
    const int h = std::max(1, dims.height_tiles * 8);

    cached.width = w;
    cached.height = h;
    cached.pixels.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 255);

    const auto& bg1_bmp = bg1.bitmap();
    const auto& bg2_bmp = bg2.bitmap();
    const auto& bg1_data = bg1_bmp.vector();
    const auto& bg2_data = bg2_bmp.vector();

    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int bmp_x = start_x + x;
        const int bmp_y = start_y + y;
        if (bmp_x >= 0 && bmp_x < 512 && bmp_y >= 0 && bmp_y < 512) {
          const int idx = bmp_y * 512 + bmp_x;
          uint8_t px = 255;
          if (idx < static_cast<int>(bg1_data.size()) && bg1_data[idx] != 255) {
            px = bg1_data[idx];
          } else if (idx < static_cast<int>(bg2_data.size()) &&
                     bg2_data[idx] != 255) {
            px = bg2_data[idx];
          }
          cached.pixels[y * w + x] = px;
        }
      }
    }
  }

  auto [inserted_it, _] =
      door_preview_cache_.emplace(type_key, std::move(cached));
  return inserted_it->second;
}

void DoorEditorContent::DrawContent(bool show_room_doors) {
  ResolveCanvasViewer();
  const bool can_edit = CanEditRoom();
  door_placement_mode_ =
      HasMatchingViewer() &&
      canvas_viewer_->object_interaction().IsDoorPlacementActive();
  if (door_placement_mode_) {
    selected_door_type_ = canvas_viewer_->object_interaction()
                              .entity_coordinator()
                              .door_handler()
                              .GetDoorType();
  }
  gui::AutoWidgetScope automation_scope("Dungeon/DoorEditor");

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const zelda3::ExpandedEntityCatalog* expanded_catalog =
      ResolveExpandedCatalog();
  static constexpr auto kDoorTypes = zelda3::GetPlaceableDoorTypes();

  const zelda3::Room* active_room =
      (rooms_ && current_room_id_ >= 0 &&
       current_room_id_ < static_cast<int>(rooms_->size()))
          ? &(*rooms_)[current_room_id_]
          : nullptr;

  std::array<SDL_Color, 256> color_table{};
  if (active_room) {
    const auto& pal = active_room->rendered_palette();
    for (size_t p_idx = 0; p_idx < std::min<size_t>(pal.size(), 256); ++p_idx) {
      color_table[p_idx] = pal[p_idx];
    }
  }

  if (show_room_doors && HasMatchingViewer() &&
      canvas_viewer_->object_interaction().HasEntitySelection() &&
      canvas_viewer_->object_interaction().GetSelectedEntity().type ==
          EntityType::Door) {
    const size_t sel_idx =
        canvas_viewer_->object_interaction().GetSelectedEntity().index;
    gui::SectionHeader(ICON_MD_SELECT_ALL, "Selected Door", theme.primary);
    if (open_selection_inspector_callback_ &&
        ImGui::Button(ICON_MD_OPEN_IN_NEW " Inspect Selected", ImVec2(-1, 0))) {
      open_selection_inspector_callback_();
    }
    if (ImGui::Button(ICON_MD_TUNE " Edit Door Tiles & Pixels...",
                      ImVec2(-1, 0))) {
      OpenDoorTileEditor(sel_idx);
    }
    gui::AutoRegisterLastItem("button", "edit_door_tiles_pixels");
    if (expanded_catalog != nullptr && active_room != nullptr &&
        sel_idx < active_room->GetDoors().size() &&
        zelda3::IsExpandedDoorType(active_room->GetDoors()[sel_idx].type)) {
      if (const auto* expanded_def = expanded_catalog->FindDoor(
              static_cast<uint8_t>(active_room->GetDoors()[sel_idx].type))) {
        DrawExpandedDoorSummary(*expanded_catalog, *expanded_def, active_room);
      }
    }
    ImGui::Spacing();
  }

  gui::SectionHeader(ICON_MD_DOOR_FRONT, "Door Styles", theme.primary);
  ImGui::TextWrapped("Select a door style, then click a wall to place it.");

  if (door_placement_mode_) {
    ImGui::TextColored(
        theme.agent.status_warning, ICON_MD_PLACE " Active: %s",
        DoorTypeDisplayName(selected_door_type_, expanded_catalog).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Done (Esc)") ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      CancelPlacement();
    }
  }

  constexpr float kDoorCardHeight = 48.0f;
  constexpr float kDoorCardSpacing = 6.0f;
  constexpr float kMinDoorCardWidth = 94.0f;

  const bool has_expanded_doors = ExpandedCatalogHasDoors(expanded_catalog);
  const float grid_height =
      show_room_doors ? 150.0f
                      : std::max(1.0f, ImGui::GetContentRegionAvail().y *
                                           (has_expanded_doors ? 0.5f : 1.0f));
  ImGui::BeginChild("##DoorTypeGrid", ImVec2(0, grid_height),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);
  {
    gui::DisabledScope disabled_edit(!can_edit);
    const float panel_width = ImGui::GetContentRegionAvail().x;
    const int items_per_row =
        std::max(1, static_cast<int>((panel_width + kDoorCardSpacing) /
                                     (kMinDoorCardWidth + kDoorCardSpacing)));
    const float card_width = std::max(
        kMinDoorCardWidth,
        (panel_width - (items_per_row - 1) * kDoorCardSpacing) / items_per_row);

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    int col = 0;
    for (size_t i = 0; i < kDoorTypes.size(); ++i) {
      const auto door_type = kDoorTypes[i];
      const bool is_selected = selected_door_type_ == door_type;
      const int type_val = static_cast<int>(door_type);
      gui::IdScope door_scope(static_cast<int>(i));

      const ImVec2 card_pos = ImGui::GetCursorScreenPos();

      gui::StyleColorGuard btn_colors({
          {ImGuiCol_Button,
           is_selected ? theme.selection_pulsing : theme.agent.panel_bg_darker},
      });

      const bool picked =
          ImGui::Button("##door_card", ImVec2(card_width, kDoorCardHeight));
      gui::AutoRegisterLastItem("button",
                                absl::StrFormat("place_door_%02X", type_val));
      if (picked && can_edit) {
        StartDoorPlacement(door_type);
      }

      const ImVec2 preview_box_min(card_pos.x + 4.0f, card_pos.y + 4.0f);
      const ImVec2 preview_box_max(card_pos.x + 36.0f,
                                   card_pos.y + kDoorCardHeight - 4.0f);
      bool drew = false;
      if (active_room) {
        const auto& preview = GetOrCreateDoorPreview(door_type, *active_room);
        SDL_Rect bounds{0, 0, preview.width, preview.height};
        if (bounds.w > 0 && bounds.h > 0 && !preview.pixels.empty()) {
          drew = DungeonRenderingHelpers::DrawSpritePreview(
              draw_list, preview.pixels, bounds, preview_box_min,
              preview_box_max, color_table,
              DungeonRenderingHelpers::kBackgroundBufferTransparentIndex);
        }
      }
      if (!drew) {
        draw_list->AddRect(preview_box_min, preview_box_max,
                           ImGui::GetColorU32(theme.agent.status_inactive),
                           2.0f);
        draw_list->AddText(
            ImVec2(preview_box_min.x + 7.0f, preview_box_min.y + 8.0f),
            ImGui::GetColorU32(theme.agent.status_inactive),
            DoorTypeIcon(door_type));
      }

      const std::string id_text = absl::StrFormat("%02X", type_val);
      const std::string name_text = ShortDoorTypeLabel(door_type);
      draw_list->AddText(ImVec2(card_pos.x + 40.0f, card_pos.y + 6.0f),
                         ImGui::GetColorU32(theme.primary), id_text.c_str());
      draw_list->AddText(ImVec2(card_pos.x + 40.0f, card_pos.y + 24.0f),
                         ImGui::GetColorU32(is_selected ? theme.text_primary
                                                        : theme.text_secondary),
                         name_text.c_str());

      if (is_selected) {
        draw_list->AddRect(
            card_pos,
            ImVec2(card_pos.x + card_width, card_pos.y + kDoorCardHeight),
            ImGui::GetColorU32(theme.selection_primary), 4.0f, 2.0f);
      }

      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("%s (0x%02X)\nClick to select for placement"),
            std::string(zelda3::GetDoorTypeName(door_type)).c_str(), type_val);
      }

      col++;
      if (col < items_per_row && i < kDoorTypes.size() - 1) {
        ImGui::SameLine(0, kDoorCardSpacing);
      } else {
        col = 0;
      }
    }
  }
  ImGui::EndChild();

  if (has_expanded_doors) {
    ImGui::Spacing();
    DrawExpandedDoorSection(
        *expanded_catalog, can_edit,
        show_room_doors ? ImGui::GetFontSize() * 9.0f
                        : std::max(ImGui::GetFontSize() * 6.0f,
                                   ImGui::GetContentRegionAvail().y -
                                       ImGui::GetFrameHeightWithSpacing()));
  }

  if (!show_room_doors || !rooms_ || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    return;
  }

  const auto& room = (*rooms_)[current_room_id_];
  const auto& doors = room.GetDoors();

  ImGui::Spacing();
  gui::SectionHeader(ICON_MD_LIST, "Doors In Room", theme.primary);
  if (doors.empty()) {
    ImGui::TextColored(theme.text_secondary,
                       ICON_MD_INFO " No doors in this room");
    return;
  }

  int selected_door_index = -1;
  if (HasMatchingViewer() &&
      canvas_viewer_->object_interaction().HasEntitySelection()) {
    const auto selected_entity =
        canvas_viewer_->object_interaction().GetSelectedEntity();
    if (selected_entity.type == EntityType::Door) {
      selected_door_index = static_cast<int>(selected_entity.index);
    }
  }

  if (selected_door_index >= 0 &&
      selected_door_index < static_cast<int>(doors.size())) {
    bool type_changed = false;
    uint8_t raw_type = static_cast<uint8_t>(doors[selected_door_index].type);
    {
      gui::DisabledScope disabled_edit(!can_edit);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(tr("Selected raw type"));
      ImGui::SameLine();
      ImGui::SetNextItemWidth(72.0f);
      type_changed = gui::InputScalarDeferred(
          "##SelectedDoorRawType", ImGuiDataType_U8, &raw_type, "%02X",
          ImGuiInputTextFlags_CharsHexadecimal,
          {reinterpret_cast<uintptr_t>(rooms_),
           static_cast<uint64_t>(current_room_id_),
           static_cast<uint64_t>(selected_door_index)});
      gui::AutoRegisterLastItem("input_scalar", "selected_door_raw_type",
                                "Selected door raw type byte");
    }
    if (type_changed && can_edit) {
      canvas_viewer_->object_interaction()
          .entity_coordinator()
          .door_handler()
          .MutateDoorType(selected_door_index,
                          static_cast<zelda3::DoorType>(raw_type));
    }
  }

  // Bulk type actions use the type picked in the card grid above. Each is one
  // undo step and reports its count through the bulk-edit toast.
  if (HasMatchingViewer()) {
    const std::string type_name =
        DoorTypeDisplayName(selected_door_type_, expanded_catalog);
    gui::DisabledScope disabled_bulk(!can_edit);
    const std::string all_label = absl::StrFormat(
        "%s %s##SetAllDoorsType", ICON_MD_DONE_ALL,
        absl::StrFormat("Set all %zu to %s", doors.size(), type_name));
    if (ImGui::Button(all_label.c_str())) {
      canvas_viewer_->object_interaction().SetAllDoorsType(selected_door_type_);
    }
    gui::AutoRegisterLastItem("button", "set_all_doors_type",
                              "Set the type of every door in the room");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", can_edit
                                  ? tr("Give every door in this room the type "
                                       "picked above. One undo step.")
                                  : tr("This room is read-only."));
    }
    ImGui::SameLine();
    const bool has_selected_door =
        selected_door_index >= 0 &&
        selected_door_index < static_cast<int>(doors.size());
    {
      gui::DisabledScope disabled_selected(!has_selected_door);
      const std::string selected_label =
          absl::StrFormat("%s##SetSelectedDoorType",
                          absl::StrFormat("Set selected to %s", type_name));
      if (ImGui::Button(selected_label.c_str())) {
        canvas_viewer_->object_interaction().SetSelectedDoorsType(
            selected_door_type_);
      }
      gui::AutoRegisterLastItem("button", "set_selected_doors_type",
                                "Set the type of the selected door");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", !can_edit ? tr("This room is read-only.")
                              : has_selected_door
                                  ? tr("Give the selected door the type "
                                       "picked above. One undo step.")
                                  : tr("Select a door on the canvas or in the "
                                       "list below first."));
    }
  }

  ImGui::BeginChild("##DoorList", ImVec2(0, 0), ImGuiChildFlags_Borders);
  for (size_t i = 0; i < doors.size(); ++i) {
    const auto& door = doors[i];
    const auto [tile_x, tile_y] = door.GetTileCoords();
    const std::string type_name =
        DoorTypeDisplayName(door.type, expanded_catalog);
    const std::string dir_name(zelda3::GetDoorDirectionName(door.direction));

    gui::IdScope door_scope(static_cast<int>(i));
    const std::string row_label = absl::StrFormat("[%zu] %s", i, type_name);
    const bool row_selected = ImGui::Selectable(
        row_label.c_str(), selected_door_index == static_cast<int>(i));
    gui::AutoRegisterLastItem("selectable", absl::StrFormat("door_row_%zu", i),
                              "Select a door in the current dungeon room");
    if (row_selected) {
      if (HasMatchingViewer()) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Door, i);
      }
    }
    if (ImGui::BeginPopupContextItem("##RoomDoorCtx")) {
      if (ImGui::MenuItem("Select")) {
        if (HasMatchingViewer()) {
          canvas_viewer_->object_interaction().SelectEntity(EntityType::Door,
                                                            i);
        }
      }
      if (ImGui::MenuItem(ICON_MD_TUNE " Edit Door Tiles & Pixels...")) {
        if (HasMatchingViewer()) {
          canvas_viewer_->object_interaction().SelectEntity(EntityType::Door,
                                                            i);
        }
        OpenDoorTileEditor(i);
      }
      if (ImGui::MenuItem("Copy Door Type ID")) {
        const std::string hex =
            absl::StrFormat("0x%02X", static_cast<int>(door.type));
        ImGui::SetClipboardText(hex.c_str());
      }
      if (ImGui::MenuItem(ICON_MD_DELETE " Delete", nullptr, false,
                          can_edit && HasMatchingViewer())) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Door, i);
        (void)canvas_viewer_->object_interaction().HandleDeleteSelected();
      }
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::TextColored(theme.text_secondary, "(%s @ %d,%d)", dir_name.c_str(),
                       tile_x, tile_y);
  }
  ImGui::EndChild();
}

}  // namespace yaze::editor
