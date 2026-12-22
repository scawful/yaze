#include "gfx_group_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/graphics/gfx_group_editor_internal.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/color.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/macro.h"

namespace yaze {
namespace editor {

using ImGui::BeginChild;
using ImGui::BeginCombo;
using ImGui::BeginGroup;
using ImGui::BeginTabItem;
using ImGui::BeginTable;
using ImGui::EndChild;
using ImGui::EndCombo;
using ImGui::EndGroup;
using ImGui::EndTabItem;
using ImGui::EndTable;
using ImGui::GetContentRegionAvail;
using ImGui::GetStyle;
using ImGui::IsItemClicked;
using ImGui::SameLine;
using ImGui::Selectable;
using ImGui::Separator;
using ImGui::SetNextItemWidth;
using ImGui::SliderFloat;
using ImGui::TableHeadersRow;
using ImGui::TableNextColumn;
using ImGui::TableNextRow;
using ImGui::TableSetupColumn;
using ImGui::Text;

using gfx::kPaletteGroupNames;
using gfx::PaletteCategory;

namespace {

// Constants for sheet display
constexpr int kSheetDisplayHeight = 64;  // 2x scale from 32px sheets
constexpr float kDefaultScale = 2.0f;
constexpr int kTileSize = 16;  // 8px tiles at 2x scale

// Width of a table column of "Slot N" hex inputs. The column is fixed and
// the sheet previews take the rest, so the inputs stay usable when the
// panel is narrower than the previews (a stretch column shrank to nothing).
float SlotInputsColumnWidth() {
  const ImGuiStyle& style = ImGui::GetStyle();
  return ImGui::CalcTextSize("Slot 00").x +
         gui::LayoutHelpers::GetSliderWidth() + 2 * ImGui::GetFrameHeight() +
         4 * style.ItemInnerSpacing.x + 2 * style.CellPadding.x;
}

// Draw a single sheet with proper scaling and unique ID, invoking `on_canvas_item`
// while the canvas's background InvisibleButton is ImGui's LastItem (so drag-drop
// targets attach cleanly to the canvas rectangle).
template <typename Callback>
void DrawScaledSheet(gui::Canvas& canvas, gfx::Bitmap& sheet, int unique_id,
                     float scale, Callback&& on_canvas_item) {
  gui::IdScope sheet_scope(unique_id);

  // Each sheet viewer is read-only; declare it so future canvas surfaces
  // (cursors, hover hints, context-menu items) can default appropriately
  // without the caller threading the policy through every frame.
  canvas.GetConfig().role = gui::CanvasRole::kPreviewOnly;

  // Calculate scaled dimensions
  int display_width = static_cast<int>(gfx::kTilesheetWidth * scale);
  int display_height = static_cast<int>(gfx::kTilesheetHeight * scale);

  // Draw canvas background
  canvas.DrawBackground(ImVec2(display_width + 1, display_height + 1));
  on_canvas_item();
  canvas.DrawContextMenu();

  // Draw bitmap with proper scale
  canvas.DrawBitmap(sheet, 2, scale);

  // Draw grid at scaled tile size
  canvas.DrawGrid(static_cast<int>(8 * scale));
  canvas.DrawOverlay();
}

void DrawScaledSheet(gui::Canvas& canvas, gfx::Bitmap& sheet, int unique_id,
                     float scale = kDefaultScale) {
  DrawScaledSheet(canvas, sheet, unique_id, scale, []() {});
}

}  // namespace

gfx::Bitmap* GfxGroupEditor::PrepareSheetPreview(
    int sheet_id, gfx::SheetRole role, gfx::Bitmap& preview, int slot,
    std::optional<zelda3::GfxSheetWindowWorld> world) {
  EnsureBaselineCaptured();
  UpdateCurrentPalette();
  if (!game_data_ || sheet_id < 0 ||
      sheet_id >= zelda3::GraphicsSheetStore::kSheetCount ||
      (world ? !zelda3::IsUsableSpriteSheet(*game_data_, sheet_id, *world)
             : !game_data_->sheet_store.HasSheet(sheet_id))) {
    Text("Sheet 0x%02X is not loaded", sheet_id);
    return nullptr;
  }
  const auto pixels = world ? game_data_->GraphicsSheetPixels(sheet_id, world)
                            : game_data_->sheet_store.Sheet(sheet_id);
  const bool changed =
      !preview.surface() || preview.vector().size() != pixels.size() ||
      !std::equal(pixels.begin(), pixels.end(), preview.vector().begin());
  if (changed)
    preview.Create(128, 32, 8,
                   std::vector<uint8_t>(pixels.begin(), pixels.end()));
  std::optional<gfx::SnesPalette> host_palette;
  const gfx::SnesPalette* palette = nullptr;
  if (Ws().override_palette && current_palette_) {
    palette = current_palette_;
  } else if (sheet_palette_provider_ && slot >= 0) {
    host_palette = sheet_palette_provider_(slot);
    if (host_palette && !host_palette->empty()) {
      palette = &*host_palette;
    }
  }
  if (!palette) {
    palette =
        internal::ResolveRoleDefaultPalette(role, game_data_->palette_groups);
  }
  if (palette && preview.palette() != *palette) {
    preview.SetPalette(*palette);
    if (preview.texture())
      preview.UpdateTexture();
  } else if (changed && preview.texture()) {
    preview.UpdateTexture();
  }
  internal::EnsureSheetTextureQueued(preview);
  return &preview;
}

absl::Status GfxGroupEditor::Update() {
  if (!host_surface_hint_.empty()) {
    ImGui::TextDisabled("%s", host_surface_hint_.c_str());
    Separator();
  }

  EnsureBaselineCaptured();
  UpdateCurrentPalette();

  // Palette controls at top for all tabs
  DrawPaletteControls();
  Separator();

  if (gui::BeginThemedTabBar("##GfxGroupEditorTabs")) {
    if (BeginTabItem(tr("Matrix"))) {
      DrawGroupsMatrix();
      EndTabItem();
    }

    if (BeginTabItem(tr("Blocksets"))) {
      gui::InputHexByte("Selected Blockset", &Ws().selected_blockset,
                        static_cast<uint8_t>(0x24));
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, "blockset", std::to_string(Ws().selected_blockset),
          absl::StrFormat("Blockset 0x%02X", Ws().selected_blockset));
      DrawBlocksetViewer();
      EndTabItem();
    }

    if (BeginTabItem(tr("Roomsets"))) {
      gui::InputHexByte("Selected Roomset", &Ws().selected_roomset,
                        static_cast<uint8_t>(81));
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, "roomset", std::to_string(Ws().selected_roomset),
          absl::StrFormat("Roomset 0x%02X", Ws().selected_roomset));
      DrawRoomsetViewer();
      EndTabItem();
    }

    if (BeginTabItem(tr("Spritesets"))) {
      gui::InputHexByte("Selected Spriteset", &Ws().selected_spriteset,
                        static_cast<uint8_t>(143));
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, "spriteset", std::to_string(Ws().selected_spriteset),
          absl::StrFormat("Spriteset 0x%02X", Ws().selected_spriteset));
      DrawActorComparison(Ws().selected_spriteset);
      DrawSpritesetUsage(Ws().selected_spriteset);
      DrawSpritesetViewer();
      EndTabItem();
    }

    gui::EndThemedTabBar();
  }

  return absl::OkStatus();
}

void GfxGroupEditor::DrawActorComparison(int id) {
  if (!game_data_ || !rom_ || !rom_->is_loaded() || id < 0 ||
      id >= zelda3::kSpriteBlocksetTableCount)
    return;
  const auto* project =
      Ws().project_provider ? Ws().project_provider() : nullptr;
  const std::string path = project ? project->SpriteRequirementsPath() : "";
  const std::string root = project && !project->code_folder.empty()
                               ? project->GetAbsolutePath(project->code_folder)
                               : "";
  const bool open = ImGui::CollapsingHeader("Compare enemies");
  auto& selected_actors_ = Ws().compare_actors;
  const bool refresh = open && ImGui::SmallButton("Reload project rules");
  if (refresh || root != source_root_ || path != requirements_path_) {
    if (root != source_root_ || path != requirements_path_) {
      scene_index_ = 0;
    }
    source_root_ = root;
    requirements_path_ = path;
    build_assignments_ = zelda3::ReadSpriteBuildAssignments(root);
    actor_catalog_.reset();
    catalog_error_.clear();
    usage_areas_.reset();
    usage_rooms_.reset();
    if (!path.empty()) {
      auto result = zelda3::LoadSpriteRequirementsFromFile(path, root);
      if (result.ok())
        actor_catalog_ = std::move(*result);
      else
        catalog_error_ = result.status().ToString();
    }
  }
  RefreshSpriteUsage(false);
  if (!open)
    return;
  if (!actor_catalog_) {
    ImGui::TextWrapped("%s", catalog_error_.empty()
                                 ? "Select a project with sprite requirements."
                                 : catalog_error_.c_str());
    return;
  }
  const auto& catalog = *actor_catalog_;
  if (ImGui::BeginCombo("Enemies", "Choose actors",
                        ImGuiComboFlags_HeightLarge)) {
    for (int n = 0; n < 256; ++n) {
      const auto* entry = catalog.Find(n);
      const auto pose = Ws().poses.find(n);
      if (!entry && pose == Ws().poses.end())
        continue;
      const auto label = absl::StrFormat(
          "$%02X  %s", n, entry ? entry->name : pose->second.name);
      auto it = std::find(selected_actors_.begin(), selected_actors_.end(), n);
      const bool picked = it != selected_actors_.end();
      if (ImGui::Selectable(label.c_str(), picked,
                            ImGuiSelectableFlags_NoAutoClosePopups)) {
        if (picked)
          selected_actors_.erase(it);
        else
          selected_actors_.push_back(n);
      }
    }
    ImGui::EndCombo();
  }
  if (!selected_actors_.empty() && ImGui::SmallButton("Clear enemies"))
    selected_actors_.clear();
  if (Ws().poses.empty())
    ImGui::TextWrapped(
        "For individual poses, open a custom sprite in Frame ownership, "
        "confirm the actor ID and snapshot its poses.");

  std::vector<zelda3::SpritePoseReads> poses;
  for (auto id_byte : selected_actors_) {
    auto found = Ws().poses.find(id_byte);
    if (found == Ws().poses.end())
      continue;
    auto& snap = found->second;
    gui::IdScope actor_scope(id_byte);
    ImGui::TextWrapped("$%02X   %s (snapshot)", id_byte, snap.name.c_str());
    const auto label = [](int i) -> std::string {
      if (i == 0)
        return "Project rules";
      if (i == 1)
        return "All captured frames";
      return absl::StrFormat("Frame %d", i - 2);
    };
    if (ImGui::BeginCombo("Pose", label(snap.choice).c_str())) {
      for (int i = 0; i < static_cast<int>(snap.page_one.size()) + 2; ++i)
        if (ImGui::Selectable(label(i).c_str(), i == snap.choice))
          snap.choice = i;
      ImGui::EndCombo();
    }
    if (ImGui::SmallButton("Discard snapshot")) {
      Ws().poses.erase(found);
      continue;
    }
    if (snap.choice == 0)
      continue;
    zelda3::SpritePoseReads reads{id_byte, {}};
    if (snap.choice == 1) {
      for (const auto& tiles : snap.page_one)
        reads.tiles |= tiles;
    } else {
      reads.tiles = snap.page_one[snap.choice - 2];
    }
    if (reads.tiles.none())
      ImGui::TextDisabled("No page 1 tiles in this pose");
    poses.push_back(reads);
  }

  using Scope = zelda3::SpriteRequirementScope;
  std::vector<zelda3::SpriteLocationContext> scenes;
  std::vector<std::string> labels;
  for (const auto& [room, info] : *usage_rooms_) {
    if (info.SpriteRow() != id)
      continue;
    scenes.push_back(
        {Scope::kDungeon, room, room, -1, static_cast<uint8_t>(id)});
    labels.push_back(absl::StrFormat("Room $%03X", room));
  }
  for (const auto& [area, info] : *usage_areas_) {
    for (int phase = 0; phase < 3; ++phase) {
      if (info.sprite_graphics[phase] != id)
        continue;
      scenes.push_back({Scope::kOverworld, area, info.parent, phase,
                        static_cast<uint8_t>(id)});
      labels.push_back(absl::StrFormat("Map $%02X  phase %d", area, phase));
    }
  }
  if (scenes.empty()) {
    ImGui::TextWrapped("No scene resolved for this set. Usage is unknown.");
    return;
  }
  if (scene_index_ >= static_cast<int>(scenes.size()))
    scene_index_ = 0;
  if (ImGui::BeginCombo("Scene", labels[scene_index_].c_str())) {
    for (int i = 0; i < static_cast<int>(labels.size()); ++i)
      if (ImGui::Selectable(labels[i].c_str(), i == scene_index_))
        scene_index_ = i;
    ImGui::EndCombo();
  }
  auto& ctx = scenes[scene_index_];
  const bool dungeon = ctx.scope == Scope::kDungeon;
  const bool direct_c9 =
      dungeon && ctx.context_id == 0xC9 &&
      zelda3::HasDirectC9Row(*rom_, build_assignments_.direct_c9_row);
  if (dungeon)
    ImGui::Text("Room header $%02X   Set $%02X",
                usage_rooms_->at(ctx.context_id).spriteset, id);
  auto row = game_data_->spriteset_ids[id];
  for (int slot = 0; slot < 4; ++slot) {
    if (auto byte = build_assignments_.RawByte(id, slot))
      row[slot] = *byte;
    if (row[slot] > 0xFE - 0x73) {
      ImGui::Text("Invalid raw byte in slot %d", slot);
      return;
    }
  }
  ctx.raw_sheets = zelda3::RawSpritesetToGlobalSheets(row);
  ctx.effective_sheets = zelda3::ApplyLoadTimeSheetOverrides(
      ctx.raw_sheets, ctx.scope, ctx.context_id, id, selected_actors_,
      &catalog.contracts());
  const auto world =
      ctx.scope == Scope::kOverworld
          ? game_data_->OverworldMapWindowWorld(ctx.context_id)
          : std::optional{game_data_->RoomWindowWorld(ctx.context_id)};
  if (!world) {
    ImGui::TextWrapped("The sheet world for this scene is unresolved.");
    return;
  }
  ImGui::Text("Sheet world %d", static_cast<int>(*world));
  if (auto duplicate = build_assignments_.DuplicateMushroomSheet(row, *world))
    ImGui::TextWrapped(
        "Remove duplicate $%02X assignments before saving this row.",
        *duplicate);
  const auto report =
      zelda3::CompareSpriteGroup(selected_actors_, ctx, catalog, poses);
  const auto& actors = report.actors;
  const auto& reads = report.reads;
  const auto& writes = report.writes;
  const auto& overlaps = report.overlaps;
  if (!actors.empty()) {
    if (std::any_of(ctx.effective_sheets.begin(), ctx.effective_sheets.end(),
                    [&](int sheet) {
                      return sheet && !zelda3::IsUsableSpriteSheet(
                                          *game_data_, sheet, *world);
                    }))
      ImGui::TextWrapped("One or more sheets are unavailable in this world.");
    else if (report.missing_sheet)
      ImGui::TextWrapped("This set lacks required graphics.");
    else if (overlaps.any())
      ImGui::TextWrapped("An upload overlaps another actor.");
    else if (report.incomplete)
      ImGui::TextWrapped(
          "Compatibility unresolved. See individual rules below.");
    else
      ImGui::TextWrapped("All listed sheets match. No known upload conflicts.");
  }
  ImGui::TextWrapped(
      "Selected actors only. Project rules predict loads. Unmarked tiles are "
      "unresolved.");
  for (const auto& f : actors) {
    const auto& load = f.load;
    ImGui::Text("$%02X  %s", load.sprite_id, load.resolved_name.c_str());
    if (load.status == zelda3::SpriteLoadStatus::kMissingSheet) {
      for (const auto& req : {load.expected_primary, load.expected_alt}) {
        if (!req || req->slot >= 4)
          continue;
        for (auto sheet : req->allowed_sheets)
          ImGui::Text("Needs $%02X in slot %d (has $%02X)", sheet, req->slot,
                      ctx.effective_sheets[req->slot]);
      }
    } else if (load.matched_slot >= 0) {
      ImGui::Text("Sheet matches slot %d", load.matched_slot);
    }
    if (!f.limitation.empty())
      ImGui::TextWrapped("%s", f.limitation.c_str());
    if (f.reads.any() || f.writes.any())
      ImGui::Text("%zu known reads   %zu known writes", f.reads.count(),
                  f.writes.count());
  }
  if (!actors.empty() && ImGui::TreeNode("Other sets for this scene")) {
    ImGui::TextWrapped(
        "Existing sets for the selected actors. Check other residents before "
        "changing the assignment. Editing a set affects all its users.");
    std::array<int, zelda3::kSpriteBlocksetTableCount> rooms{}, phases{};
    for (const auto& [room, info] : *usage_rooms_) {
      const int set = info.SpriteRow();
      if (set >= 0 && set < zelda3::kSpriteBlocksetTableCount)
        ++rooms[set];
    }
    for (const auto& [area, info] : *usage_areas_)
      for (auto set : info.sprite_graphics)
        if (set < zelda3::kSpriteBlocksetTableCount)
          ++phases[set];
    int matches = 0;
    for (int other = 0; other < zelda3::kSpriteBlocksetTableCount; ++other) {
      if (other == id)
        continue;
      const auto header =
          zelda3::RoomGfxInfo::HeaderForRow(ctx.context_id, other, direct_c9);
      if (dungeon
              ? (!header || (!rooms[other] &&
                             !(direct_c9 && other == 0x22 && phases[other])))
              : !phases[other])
        continue;
      auto candidate = ctx;
      candidate.effective_spr_gfx = other;
      auto bytes = game_data_->spriteset_ids[other];
      for (int i = 0; i < 4; ++i)
        bytes[i] = build_assignments_.RawByte(other, i).value_or(bytes[i]);
      if (build_assignments_.DuplicateMushroomSheet(bytes, *world))
        continue;
      if (std::any_of(bytes.begin(), bytes.end(),
                      [](auto b) { return b > 0xFE - 0x73; }))
        continue;
      candidate.raw_sheets = zelda3::RawSpritesetToGlobalSheets(bytes);
      candidate.effective_sheets = zelda3::ApplyLoadTimeSheetOverrides(
          candidate.raw_sheets, candidate.scope, candidate.context_id, other,
          selected_actors_, &catalog.contracts());
      const auto comparison = zelda3::CompareSpriteGroup(
          selected_actors_, candidate, catalog, poses);
      if (comparison.missing_sheet || comparison.overlaps.any() ||
          std::none_of(
              comparison.actors.begin(), comparison.actors.end(),
              [](const auto& a) { return a.load.matched_slot >= 0; }) ||
          std::any_of(comparison.actors.begin(), comparison.actors.end(),
                      [](const auto& a) { return !a.load.ok(); }))
        continue;
      const auto& sheets = candidate.effective_sheets;
      if (std::any_of(sheets.begin(), sheets.end(), [&](int sheet) {
            return sheet &&
                   !zelda3::IsUsableSpriteSheet(*game_data_, sheet, *world);
          }))
        continue;
      if (dungeon)
        ImGui::Text("Room header $%02X", *header);
      ImGui::TextWrapped("Set $%02X   %02X %02X %02X %02X%s", other, sheets[0],
                         sheets[1], sheets[2], sheets[3],
                         comparison.incomplete ? "   partial" : "");
      ImGui::TextDisabled("%d rooms, %d map phases", rooms[other],
                          phases[other]);
      ++matches;
    }
    if (!matches)
      ImGui::TextWrapped("No alternative with a confirmed sheet match.");
    ImGui::TreePop();
  }
  ImGui::TextWrapped(
      "Blue reads, gold uploads, red overlap. Hover for actors.");
  const float cell =
      std::clamp(ImGui::GetContentRegionAvail().x / 16.f, 4.f, 18.f);
  for (int slot = 0; slot < 4; ++slot) {
    const int sheet = ctx.effective_sheets[slot];
    gui::IdScope scope(slot);
    ImGui::Text("Slot %d   $%02X   $%02X-$%02X", slot, sheet, slot * 64,
                slot * 64 + 63);
    if (sheet) {
      auto* preview =
          PrepareSheetPreview(sheet, gfx::RoleForSpritesetSlot(slot),
                              actor_previews_[slot], -1, world);
      if (preview && preview->texture()) {
        const auto pos = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(cell * 16, cell * 4));
        ImGui::GetWindowDrawList()->AddImage(
            (ImTextureID)preview->texture(), pos,
            ImVec2(pos.x + cell * 16, pos.y + cell * 4));
      }
    } else {
      ImGui::TextDisabled("Unassigned");
    }
    const auto origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(cell * 16, cell * 4));
    auto* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < 64; ++i) {
      const int tile = slot * 64 + i;
      const ImVec2 p(origin.x + (i % 16) * cell, origin.y + (i / 16) * cell);
      const ImVec2 end(p.x + cell - 1, p.y + cell - 1);
      const auto color =
          overlaps[tile] ? IM_COL32(236, 78, 72, 255)  // yaze-lint: allow-color
          : writes[tile]
              ? IM_COL32(237, 177, 60, 255)            // yaze-lint: allow-color
          : reads[tile] ? IM_COL32(59, 165, 240, 255)  // yaze-lint: allow-color
                        : ImGui::GetColorU32(ImGuiCol_FrameBg);
      draw->AddRectFilled(p, end, color);
      if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, end)) {
        ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
        ImGui::Text("Tile $%02X", tile);
        if (!reads[tile] && !writes[tile])
          ImGui::TextUnformatted("No recorded claim");
        for (const auto& actor : actors) {
          if (actor.reads[tile] || actor.writes[tile])
            ImGui::Text("%s %s", actor.load.resolved_name.c_str(),
                        actor.writes[tile] ? "writes" : "reads");
        }
        ImGui::EndTooltip();
      }
    }
    if (!sheet)
      continue;
    if (!ImGui::TreeNode("Shared sheet users"))
      continue;
    bool shared = false;
    for (int other = 0; other < zelda3::kSpriteBlocksetTableCount; ++other) {
      if (other == id)
        continue;
      for (int pos = 0; pos < 4; ++pos) {
        const int raw = build_assignments_.RawByte(other, pos)
                            .value_or(game_data_->spriteset_ids[other][pos]);
        if (!raw || raw + 0x73 != sheet)
          continue;
        shared = true;
        std::string users;
        for (const auto& [room, info] : *usage_rooms_)
          if (info.SpriteRow() == other)
            users += absl::StrFormat(" room $%03X", room);
        for (const auto& [area, info] : *usage_areas_)
          for (int phase = 0; phase < 3; ++phase)
            if (info.sprite_graphics[phase] == other)
              users += absl::StrFormat(" map $%02X phase %d", area, phase);
        ImGui::TextWrapped("Set $%02X%s", other,
                           users.empty() ? " (users unknown)" : users.c_str());
        break;
      }
    }
    if (!shared)
      ImGui::TextDisabled("No other matching rows found");
    ImGui::TreePop();
  }
  if (overlaps.any())
    ImGui::TextWrapped(
        "%zu tiles overlap an upload. Separate the actors or choose another "
        "slot.",
        overlaps.count());
  ImGui::TextWrapped(
      "For a local change use a separate set and separate sheet pixels.");
}

void GfxGroupEditor::RefreshSpriteUsage(bool force) {
  if (!rom_ || !rom_->is_loaded() || !game_data_)
    return;
  auto live = sprite_usage_ ? sprite_usage_() : SpriteAssignments{};
  if (!force && usage_rom_ == rom_ && usage_rooms_ && usage_areas_ &&
      live == last_assignments_)
    return;
  usage_areas_ = zelda3::CollectOverworldAreaGfx(*rom_, game_data_);
  usage_rooms_ =
      zelda3::CollectRoomGfx(*rom_, build_assignments_.direct_c9_row);
  const bool direct =
      zelda3::HasDirectC9Row(*rom_, build_assignments_.direct_c9_row);
  pending_assignments_ = false;
  for (const auto& [room, header] : live.rooms) {
    auto [it, inserted] = usage_rooms_->try_emplace(room);
    auto& info = it->second;
    pending_assignments_ |= inserted || info.spriteset != header;
    info.spriteset = header;
    info.direct_row =
        direct && zelda3::RoomGfxInfo::IsWindmillHeader(room, header);
  }
  for (const auto& [area, phases] : live.areas) {
    auto it = usage_areas_->find(area);
    if (it != usage_areas_->end()) {
      pending_assignments_ |= it->second.sprite_graphics != phases;
      it->second.sprite_graphics = phases;
    }
  }
  usage_rom_ = rom_;
  last_assignments_ = std::move(live);
}

void GfxGroupEditor::DrawSpritesetUsage(int id) {
  if (!ImGui::TreeNodeEx("Used by##SpritesetUsage",
                         ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  const bool refresh = ImGui::SmallButton(ICON_MD_REFRESH " Refresh");
  HOVER_HINT(
      "Re-read saved assignments and include unsaved room and map edits");
  if (refresh)
    RefreshSpriteUsage(true);
  if (pending_assignments_)
    ImGui::TextWrapped(
        "Includes room or map assignments that differ from the last ROM scan.");
  if (!rom_ || !rom_->is_loaded() || !usage_areas_.has_value() ||
      !usage_rooms_.has_value()) {
    ImGui::TextDisabled(tr("Load a ROM to see usage."));
    ImGui::TreePop();
    return;
  }
  if (usage_areas_->empty()) {
    ImGui::TextDisabled("%s", tr("Overworld graphics data unavailable. Check "
                                 "the ROM layout and refresh."));
    ImGui::TreePop();
    return;
  }

  auto hex_list = [](const std::vector<int>& ids) {
    return ids.empty() ? std::string("-")
                       : absl::StrJoin(ids, " ", [](std::string* out, int v) {
                           out->append(absl::StrFormat("$%02X", v));
                         });
  };
  const auto usage =
      zelda3::FindSpritesetUsage(id, *usage_areas_, *usage_rooms_);
  static constexpr const char* kStates[] = {
      "OW areas, state 0 (start)", "OW areas, state 1", "OW areas, state 2"};
  {
    gui::ScopedTabularFont tabular_font;
    for (int state = 0; state < 3; ++state) {
      ImGui::TextWrapped("%s (%zu): %s", kStates[state],
                         usage.ow_areas_by_state[state].size(),
                         hex_list(usage.ow_areas_by_state[state]).c_str());
    }
    ImGui::TextWrapped("Rooms using set $%02X (%zu): %s", id,
                       usage.rooms.size(), hex_list(usage.rooms).c_str());
  }
  if (id < zelda3::kDungeonSpritesetBase && usage.rooms.empty()) {
    ImGui::TextDisabled(
        "%s", tr("Dungeon rooms use spritesets $40-$8F (header + $40)."));
  }
  ImGui::TreePop();
}

void GfxGroupEditor::DrawBlocksetViewer(bool sheet_only) {
  if (!game_data()) {
    Text(tr("No game data loaded"));
    return;
  }

  if (Ws().selected_blockset >= game_data()->main_blockset_ids.size()) {
    Text("Main graphics group is unavailable");
    return;
  }
  gui::IdScope viewer_scope("BlocksetViewer");
  EnsureBaselineCaptured();
  auto& ws = Ws();
  if (!sheet_only) {
    DrawResetGroupControls(GroupKind::kMain, ws.selected_blockset);
  }

  // Previews sit above the slot list so the sheets are the first thing in
  // the group, each followed by its assignment control when editing.
  const float cell = std::max(
      96.0f, (GetContentRegionAvail().x - 3 * GetStyle().ItemSpacing.x) / 4.0f);
  if (BeginTable("##BlocksetPreviewGrid", 4,
                 ImGuiTableFlags_SizingStretchSame)) {
    for (int idx = 0; idx < 8; idx++) {
      if (idx % 4 == 0) {
        TableNextRow();
      }
      TableNextColumn();
      gui::IdScope slot_scope(idx);
      int sheet_id = game_data()->main_blockset_ids[ws.selected_blockset][idx];
      const bool slot_mod = IsMainSlotModified(ws.selected_blockset, idx);
      {
        gui::ScopedTabularFont tabular_font;
        if (slot_mod) {
          ImGui::TextColored(gui::GetWarningColor(), ICON_MD_EDIT " Slot %d",
                             idx);
        } else {
          Text("Slot %d", idx);
        }
      }
      if (!sheet_only) {
        SameLine();
        DrawSlotSheetSwapper(GroupKind::kMain, ws.selected_blockset, idx,
                             sheet_id, gfx::RoleForBlocksetSlot(idx), idx);
      }
      auto* sheet = PrepareSheetPreview(sheet_id, gfx::RoleForBlocksetSlot(idx),
                                        blockset_previews_[idx], idx);
      if (sheet) {
        const float scale = std::clamp(cell / gfx::kTilesheetWidth, 0.5f, 2.0f);
        int unique_id = (ws.selected_blockset << 16) | (idx << 8) | sheet_id;
        DrawScaledSheet(blockset_canvases_[idx], *sheet, unique_id, scale,
                        [&]() {
                          if (!sheet_only) {
                            AcceptSlotSheetDrop(GroupKind::kMain,
                                                ws.selected_blockset, idx);
                          }
                        });
      }
    }
    EndTable();
  }

  if (!sheet_only) {
    DrawAssignmentControls(GroupKind::kMain);
  }
}

void GfxGroupEditor::DrawRoomsetViewer() {
  if (!game_data()) {
    Text(tr("No game data loaded"));
    return;
  }

  if (Ws().selected_roomset >= game_data()->room_blockset_ids.size()) {
    ImGui::TextUnformatted("Roomset is unavailable");
    return;
  }
  gui::IdScope viewer_scope("RoomsetViewer");
  EnsureBaselineCaptured();
  auto& ws = Ws();
  Text("%s", tr("Roomsets overwrite slots 3-6 of the main blockset"));
  DrawResetGroupControls(GroupKind::kRoomset, ws.selected_roomset);

  // Thumbnails stay short so the slot list and sheet picker remain on screen.
  const float cell = std::max(
      96.0f, (GetContentRegionAvail().x - 3 * GetStyle().ItemSpacing.x) / 4.0f);
  const float preview_h = cell * (static_cast<float>(gfx::kTilesheetHeight) /
                                  static_cast<float>(gfx::kTilesheetWidth));
  if (BeginTable("##RoomsetPreviewGrid", 4,
                 ImGuiTableFlags_SizingStretchSame)) {
    TableNextRow();
    for (int idx = 0; idx < 4; idx++) {
      TableNextColumn();
      gui::IdScope slot_scope(idx);
      int sheet_id = game_data()->room_blockset_ids[ws.selected_roomset][idx];
      const int display_slot = idx + 3;
      const bool slot_mod = IsRoomsetSlotModified(ws.selected_roomset, idx);
      {
        gui::ScopedTabularFont tabular_font;
        if (slot_mod) {
          ImGui::TextColored(gui::GetWarningColor(),
                             ICON_MD_EDIT " Slot %d:", display_slot);
        } else {
          Text("Slot %d:", display_slot);
        }
      }
      SameLine();
      DrawSlotSheetSwapper(GroupKind::kRoomset, ws.selected_roomset, idx,
                           sheet_id, gfx::RoleForRoomsetSlot(idx),
                           display_slot);
      if (sheet_id == 0) {
        ImGui::Dummy(ImVec2(cell, preview_h));
        AcceptSlotSheetDrop(GroupKind::kRoomset, ws.selected_roomset, idx);
        continue;
      }
      auto* sheet = PrepareSheetPreview(sheet_id, gfx::RoleForRoomsetSlot(idx),
                                        roomset_previews_[idx], display_slot);
      if (sheet && sheet->texture()) {
        ImGui::Image((ImTextureID)(intptr_t)sheet->texture(),
                     ImVec2(cell, preview_h));
        AcceptSlotSheetDrop(GroupKind::kRoomset, ws.selected_roomset, idx);
      } else {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(cell, preview_h));
        AcceptSlotSheetDrop(GroupKind::kRoomset, ws.selected_roomset, idx);
        ImGui::GetWindowDrawList()->AddRect(
            origin, ImVec2(origin.x + cell, origin.y + preview_h),
            ImGui::GetColorU32(ImGuiCol_Border));
      }
    }
    EndTable();
  }

  if (BeginChild("##RoomsetListChild", ImVec2(0, 120),
                 ImGuiChildFlags_Borders)) {
    gui::ScopedTabularFont tabular_font;
    for (int idx = 0; idx < 0x52; idx++) {
      gui::IdScope roomset_scope(idx);
      std::string roomset_label = absl::StrFormat("$%02X", idx);
      bool is_selected = (ws.selected_roomset == static_cast<uint8_t>(idx));
      if (Selectable(roomset_label.c_str(), is_selected)) {
        ws.selected_roomset = static_cast<uint8_t>(idx);
      }
      if ((idx + 1) % 8 != 0) {
        SameLine();
      }
    }
  }
  EndChild();
  DrawAssignmentControls(GroupKind::kRoomset);
}

void GfxGroupEditor::DrawSpritesetViewer(bool sheet_only) {
  if (!game_data()) {
    Text(tr("No game data loaded"));
    return;
  }

  gui::IdScope viewer_scope("SpritesetViewer");
  EnsureBaselineCaptured();
  auto& ws = Ws();
  if (!sheet_only) {
    DrawResetGroupControls(GroupKind::kSpriteset, ws.selected_spriteset);
  }

  if (BeginTable("##SpritesTable", sheet_only ? 1 : 2,
                 ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable,
                 ImVec2(0, 0))) {
    if (!sheet_only) {
      TableSetupColumn("Inputs", ImGuiTableColumnFlags_WidthFixed,
                       SlotInputsColumnWidth());
    }
    TableSetupColumn("Sheets", ImGuiTableColumnFlags_WidthStretch);
    TableHeadersRow();
    TableNextRow();

    if (!sheet_only) {
      TableNextColumn();
      BeginGroup();
      Text("%s", tr("Sprite sheet IDs (base $73 / 115+):"));
      for (int idx = 0; idx < 4; idx++) {
        gui::IdScope input_scope(idx);
        if (auto forced =
                build_assignments_.RawByte(ws.selected_spriteset, idx)) {
          const int stored =
              game_data_->spriteset_ids[ws.selected_spriteset][idx];
          // Compare like for like. Zero means no sheet, never sheet $73.
          const auto sheet_name = [](int raw) {
            return raw ? absl::StrFormat(
                             "$%02X",
                             raw + zelda3::kSpriteBlocksetGlobalSheetBase)
                       : std::string("empty");
          };
          ImGui::Text("Slot %d   Saved %s   Build %s", idx,
                      sheet_name(stored).c_str(), sheet_name(*forced).c_str());
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Build sets this slot. Raw bytes $%02X to $%02X.",
                              stored, *forced);
          continue;
        }
        const bool slot_mod =
            IsSpritesetSlotModified(ws.selected_spriteset, idx);
        const std::string slot_label =
            slot_mod ? absl::StrFormat(ICON_MD_EDIT " Slot %d", idx)
                     : absl::StrFormat("Slot %d", idx);
        {
          gui::ScopedTabularFont tabular_font;
          SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
          auto raw = game_data()->spriteset_ids[ws.selected_spriteset][idx];
          if (gui::InputHexByte(slot_label.c_str(), &raw)) {
            const auto status = EditGraphicsSheet(
                GroupKind::kSpriteset, ws.selected_spriteset, idx,
                zelda3::kSpriteBlocksetGlobalSheetBase + raw);
            assignment_error_ =
                status.ok() ? "" : std::string(status.message());
          }
        }
        AcceptSlotSheetDrop(GroupKind::kSpriteset, ws.selected_spriteset, idx);
        SameLine();
        DrawSlotSheetSwapper(
            GroupKind::kSpriteset, ws.selected_spriteset, idx,
            115 + game_data()->spriteset_ids[ws.selected_spriteset][idx],
            gfx::RoleForSpritesetSlot(idx), idx);
      }
      EndGroup();
    }

    TableNextColumn();
    BeginGroup();
    for (int idx = 0; idx < 4; idx++) {
      int sheet_offset = game_data()->spriteset_ids[ws.selected_spriteset][idx];
      if (!sheet_offset) {
        ImGui::Text("Slot %d  unassigned", idx);
        continue;
      }
      int sheet_id = 115 + sheet_offset;
      auto* sheet = PrepareSheetPreview(
          sheet_id, gfx::RoleForSpritesetSlot(idx), spriteset_previews_[idx]);
      if (!sheet)
        continue;

      // Unique ID combining spriteset, slot, and sheet
      int unique_id =
          (0x2000) | (ws.selected_spriteset << 8) | (idx << 4) | sheet_offset;
      DrawScaledSheet(
          spriteset_canvases_[idx], *sheet, unique_id, ws.view_scale, [&]() {
            if (!sheet_only &&
                !build_assignments_.RawByte(ws.selected_spriteset, idx)) {
              AcceptSlotSheetDrop(GroupKind::kSpriteset, ws.selected_spriteset,
                                  idx);
            }
          });
    }
    EndGroup();
    EndTable();
  }
  if (!assignment_error_.empty())
    ImGui::TextWrapped("%s", assignment_error_.c_str());
}

namespace {
void DrawPaletteFromPaletteGroup(gfx::SnesPalette& palette) {
  if (palette.empty()) {
    return;
  }
  for (size_t color_idx = 0; color_idx < palette.size(); color_idx++) {
    gui::IdScope color_scope(static_cast<int>(color_idx));
    if ((color_idx % 8) != 0) {
      SameLine(0.0f, GetStyle().ItemSpacing.y);
    }

    // Small icon of the color in the palette
    gui::SnesColorButton(absl::StrCat("Palette", color_idx), palette[color_idx],
                         ImGuiColorEditFlags_NoAlpha |
                             ImGuiColorEditFlags_NoPicker |
                             ImGuiColorEditFlags_NoTooltip);
  }
}
}  // namespace

void GfxGroupEditor::DrawPaletteControls() {
  if (!game_data()) {
    return;
  }

  auto& ws = Ws();

  // View scale control
  Text(ICON_MD_ZOOM_IN " View");
  SameLine();
  SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
  SliderFloat("##ViewScale", &ws.view_scale, 1.0f, 4.0f, "%.1fx");
  SameLine();

  // Palette category selector
  Text(ICON_MD_PALETTE " Palette");
  SameLine();
  SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());

  // Use the category names array for display
  static constexpr int kNumPaletteCategories = 14;
  if (BeginCombo(
          "##PaletteCategory",
          gfx::kPaletteCategoryNames[ws.selected_palette_category].data())) {
    for (int cat = 0; cat < kNumPaletteCategories; cat++) {
      auto category = static_cast<PaletteCategory>(cat);
      bool is_selected = (ws.selected_palette_category == category);
      if (Selectable(gfx::kPaletteCategoryNames[category].data(),
                     is_selected)) {
        ws.selected_palette_category = category;
        ws.selected_palette_index = 0;
        EnsureBaselineCaptured();
        UpdateCurrentPalette();
      }
      if (is_selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    EndCombo();
  }

  SameLine();
  SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
  if (gui::InputHexByte("##PaletteIndex", &ws.selected_palette_index)) {
    EnsureBaselineCaptured();
    UpdateCurrentPalette();
  }

  SameLine();
  ImGui::Checkbox(tr("Override palette"), &ws.override_palette);
  if (gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                      ImGui::GetIO().KeyAlt) &&
      ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("When off, each sheet renders against its slot's role-default "
           "palette (overworld main/aux/animated, sprites, hud, dungeon).\n"
           "When on, the palette picked above is forced onto every sheet."));
  }

  SameLine();
  if (gui::ToggleButton("Hover Details##GfxGroupHoverDetails",
                        show_hover_details_)) {
    show_hover_details_ = !show_hover_details_;
  }
  HOVER_HINT("Show override palette details on hover (or hold Alt to peek)");

  // Show current palette preview
  if (current_palette_ && !current_palette_->empty()) {
    SameLine();
    DrawPaletteFromPaletteGroup(*current_palette_);
  }
}

void GfxGroupEditor::UpdateCurrentPalette() {
  if (!game_data()) {
    current_palette_ = nullptr;
    return;
  }

  auto& ws = Ws();
  auto& groups = game_data()->palette_groups;
  gfx::PaletteGroup* group = nullptr;
  switch (ws.selected_palette_category) {
    case PaletteCategory::kSword:
      group = &groups.swords;
      break;
    case PaletteCategory::kShield:
      group = &groups.shields;
      break;
    case PaletteCategory::kClothes:
      group = &groups.armors;
      break;
    case PaletteCategory::kWorldColors:
      group = &groups.overworld_main;
      break;
    case PaletteCategory::kAreaColors:
      group = &groups.overworld_aux;
      break;
    case PaletteCategory::kGlobalSprites:
      group = &groups.global_sprites;
      break;
    case PaletteCategory::kSpritesAux1:
      group = &groups.sprites_aux1;
      break;
    case PaletteCategory::kSpritesAux2:
      group = &groups.sprites_aux2;
      break;
    case PaletteCategory::kSpritesAux3:
      group = &groups.sprites_aux3;
      break;
    case PaletteCategory::kDungeons:
      group = &groups.dungeon_main;
      break;
    case PaletteCategory::kWorldMap:
    case PaletteCategory::kDungeonMap:
      group = &groups.overworld_mini_map;
      break;
    case PaletteCategory::kTriforce:
    case PaletteCategory::kCrystal:
      group = &groups.object_3d;
      break;
    default:
      group = nullptr;
      break;
  }
  if (group == nullptr || group->empty()) {
    ws.selected_palette_index = 0;
    current_palette_ = nullptr;
    return;
  }
  const int max_index = static_cast<int>(group->size()) - 1;
  const int clamped =
      std::clamp(static_cast<int>(ws.selected_palette_index), 0, max_index);
  ws.selected_palette_index =
      static_cast<decltype(ws.selected_palette_index)>(clamped);
  current_palette_ = group->mutable_palette(clamped);
}

void GfxGroupEditor::DrawGroupsMatrix() {
  if (!game_data_ || !rom_ || !rom_->is_loaded()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_TABLE_ROWS;
    empty.title = tr("No ROM loaded");
    empty.detail = tr("Load a ROM to browse graphics groups.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  EnsureBaselineCaptured();
  ImGui::TextWrapped(
      "%s",
      tr("Overview of every blockset, roomset, and spriteset. Click a row to "
         "edit it in the detail tabs."));
  gui::SearchBox("##GfxMatrixFilter", matrix_filter_, sizeof(matrix_filter_),
                 tr("Filter kind, ID ($12), or sheet hex..."));
  if (matrix_filter_[0] != '\0' &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    matrix_filter_[0] = '\0';
  }

  std::string needle = matrix_filter_;
  std::transform(
      needle.begin(), needle.end(), needle.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::string hex_needle = needle;
  if (hex_needle.rfind("0x", 0) == 0) {
    hex_needle.erase(0, 2);
  } else if (!hex_needle.empty() && hex_needle[0] == '$') {
    hex_needle.erase(0, 1);
  }

  auto sheet_list = [](const auto& row) {
    std::string text;
    for (size_t i = 0; i < row.size(); ++i) {
      if (i)
        text += " ";
      text += absl::StrFormat("%02X", row[i]);
    }
    return text;
  };

  struct MatrixRow {
    GroupKind kind;
    int id;
    const char* kind_label;
    std::string sheets;
    bool modified;
  };
  std::vector<MatrixRow> rows;
  const size_t total_rows = game_data_->main_blockset_ids.size() +
                            game_data_->room_blockset_ids.size() +
                            game_data_->spriteset_ids.size();
  rows.reserve(total_rows);

  auto maybe_add = [&](GroupKind kind, int id, const char* kind_label,
                       std::string sheets, bool modified) {
    if (!needle.empty()) {
      std::string kind_low = kind_label;
      std::transform(
          kind_low.begin(), kind_low.end(), kind_low.begin(),
          [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      std::string sheets_low = sheets;
      std::transform(
          sheets_low.begin(), sheets_low.end(), sheets_low.begin(),
          [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      const std::string id_hex = absl::StrFormat("%02x", id);
      const bool matches = kind_low.find(needle) != std::string::npos ||
                           (modified && std::string("modified").find(needle) !=
                                            std::string::npos) ||
                           (!hex_needle.empty() &&
                            (id_hex.find(hex_needle) != std::string::npos ||
                             sheets_low.find(hex_needle) != std::string::npos));
      if (!matches) {
        return;
      }
    }
    rows.push_back(
        MatrixRow{kind, id, kind_label, std::move(sheets), modified});
  };

  for (size_t i = 0; i < game_data_->main_blockset_ids.size(); ++i) {
    maybe_add(GroupKind::kMain, static_cast<int>(i), tr("Blockset"),
              sheet_list(game_data_->main_blockset_ids[i]),
              ModifiedSlotCount(GroupKind::kMain, static_cast<int>(i)) > 0);
  }
  for (size_t i = 0; i < game_data_->room_blockset_ids.size(); ++i) {
    maybe_add(GroupKind::kRoomset, static_cast<int>(i), tr("Roomset"),
              sheet_list(game_data_->room_blockset_ids[i]),
              ModifiedSlotCount(GroupKind::kRoomset, static_cast<int>(i)) > 0);
  }
  for (size_t i = 0; i < game_data_->spriteset_ids.size(); ++i) {
    maybe_add(
        GroupKind::kSpriteset, static_cast<int>(i), tr("Spriteset"),
        sheet_list(game_data_->spriteset_ids[i]),
        ModifiedSlotCount(GroupKind::kSpriteset, static_cast<int>(i)) > 0);
  }

  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled("Showing %zu / %zu groups", rows.size(), total_rows);
  }

  if (rows.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_FILTER_LIST_OFF;
    empty.title = tr("No matching graphics groups");
    empty.detail =
        tr("No blockset, roomset, or spriteset matches the active filter.");
    empty.action_label = tr("Clear filter");
    empty.on_action = [this]() {
      matrix_filter_[0] = '\0';
    };
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }

  if (!BeginTable("##GfxGroupsMatrix", 3,
                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                  ImVec2(0, GetContentRegionAvail().y))) {
    return;
  }
  TableSetupColumn(tr("Kind"), ImGuiTableColumnFlags_WidthFixed,
                   gui::ScaledPx(104));
  TableSetupColumn(tr("Id"), ImGuiTableColumnFlags_WidthFixed,
                   gui::ScaledPx(56));
  TableSetupColumn(tr("Sheets"));
  TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(rows.size()));
  while (clipper.Step()) {
    for (int idx = clipper.DisplayStart; idx < clipper.DisplayEnd; ++idx) {
      const auto& row = rows[static_cast<size_t>(idx)];
      TableNextRow();
      TableNextColumn();
      if (row.modified) {
        ImGui::TextColored(gui::GetWarningColor(), ICON_MD_EDIT " %s",
                           row.kind_label);
      } else {
        ImGui::TextUnformatted(row.kind_label);
      }
      TableNextColumn();
      const bool selected =
          row.kind == GroupKind::kMain
              ? (Ws().selected_blockset == static_cast<uint8_t>(row.id))
              : (row.kind == GroupKind::kRoomset
                     ? (Ws().selected_roomset == static_cast<uint8_t>(row.id))
                     : (Ws().selected_spriteset ==
                        static_cast<uint8_t>(row.id)));
      const std::string sel_id =
          absl::StrFormat("##mtx_%d_%d", static_cast<int>(row.kind), row.id);
      if (Selectable(sel_id.c_str(), selected,
                     ImGuiSelectableFlags_SpanAllColumns)) {
        if (row.kind == GroupKind::kMain) {
          Ws().selected_blockset = static_cast<uint8_t>(row.id);
        } else if (row.kind == GroupKind::kRoomset) {
          Ws().selected_roomset = static_cast<uint8_t>(row.id);
        } else {
          Ws().selected_spriteset = static_cast<uint8_t>(row.id);
        }
      }
      SameLine();
      {
        gui::ScopedTabularFont tabular_font;
        Text("$%02X", static_cast<unsigned>(row.id));
      }
      TableNextColumn();
      {
        gui::ScopedTabularFont tabular_font;
        ImGui::TextUnformatted(row.sheets.c_str());
      }
    }
  }
  EndTable();
}

}  // namespace editor
}  // namespace yaze
