#include "app/editor/oracle/panels/world_atlas_panel.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/editor/oracle/panels/apothecary_panel.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "core/project.h"
#include "core/project_plan.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

ImU32 ToU32(const ImVec4& c) {
  return ImGui::ColorConvertFloat4ToU32(c);
}

ImVec4 WithAlpha(ImVec4 c, float alpha) {
  c.w = std::clamp(alpha, 0.0f, 1.0f);
  return c;
}

bool ContainsFold(std::string_view hay, std::string_view needle) {
  if (needle.empty())
    return true;
  return absl::StrContains(absl::AsciiStrToLower(hay),
                           absl::AsciiStrToLower(needle));
}

float EmSize() {
  return std::max(ImGui::GetFontSize(), 1.0f);
}

float ButtonWidth(const char* label) {
  const float em = EmSize();
  return ImGui::CalcTextSize(label, nullptr, true).x + em * 1.15f;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= right;
}

void SameLineIfFits(float next_width, float spacing = -1.0f) {
  if (!CanFitSameLine(next_width, spacing)) {
    return;
  }
  if (spacing >= 0.0f) {
    ImGui::SameLine(0.0f, spacing);
  } else {
    ImGui::SameLine();
  }
}

bool CompactButton(const char* label) {
  const float em = EmSize();
  gui::StyleVarGuard vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.55f, em * 0.25f)},
      {ImGuiStyleVar_FrameRounding, em * 0.34f},
  });
  return ImGui::Button(label);
}

bool ChipButton(const char* label, bool active, const ImVec4& tint) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 surface = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 fill = active ? tint : ImVec4(tint.x, tint.y, tint.z, 0.16f);
  const ImVec4 composite = active ? fill : gui::CompositeColor(fill, surface);
  gui::StyleColorGuard colors({
      {ImGuiCol_Button, active ? fill : surface},
      {ImGuiCol_ButtonHovered,
       ImVec4(tint.x, tint.y, tint.z, active ? 0.92f : 0.32f)},
      {ImGuiCol_ButtonActive, tint},
      {ImGuiCol_Border, ImVec4(tint.x, tint.y, tint.z, 0.65f)},
      {ImGuiCol_Text, gui::TextColorForFill(composite, text_primary, bg)},
  });
  gui::StyleVarGuard vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.58f, em * 0.25f)},
      {ImGuiStyleVar_FrameRounding, em * 0.38f},
      {ImGuiStyleVar_FrameBorderSize, 1.0f},
  });
  return ImGui::Button(label);
}

void DrawPillBadge(const char* text, const ImVec4& accent, bool solid = false) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 fill = solid ? ImVec4(accent.x, accent.y, accent.z, 0.92f)
                            : ImVec4(accent.x, accent.y, accent.z, 0.20f);
  const ImVec4 composite = gui::CompositeColor(fill, bg);
  const ImVec4 fg = gui::TextColorForFill(composite, text_primary, bg);

  const ImVec2 ts = ImGui::CalcTextSize(text, nullptr, true);
  const float pad_x = em * 0.50f;
  const float pad_y = em * 0.18f;
  const ImVec2 size(ts.x + pad_x * 2.0f, ts.y + pad_y * 2.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImGui::Dummy(size);
  if (ImGui::IsRectVisible(p0, ImVec2(p0.x + size.x, p0.y + size.y))) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = em * 0.45f;
    draw->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                        ImGui::ColorConvertFloat4ToU32(fill), rounding);
    draw->AddRect(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                  ImGui::ColorConvertFloat4ToU32(
                      ImVec4(accent.x, accent.y, accent.z, 0.65f)),
                  rounding, 1.0f);
    draw->AddText(ImVec2(p0.x + pad_x, p0.y + pad_y),
                  ImGui::ColorConvertFloat4ToU32(fg), text);
  }
}

ImVec4 PillColorForButtonType(gui::ButtonType type) {
  switch (type) {
    case gui::ButtonType::Success:
      return gui::GetSuccessColor();
    case gui::ButtonType::Warning:
      return gui::GetWarningColor();
    case gui::ButtonType::Error:
      return gui::GetErrorColor();
    case gui::ButtonType::Info:
      return gui::GetInfoColor();
    default:
      return gui::ConvertColorToImVec4(
          gui::ThemeManager::Get().GetCurrentTheme().text_secondary);
  }
}

ImVec4 LayerColor(const std::string& layer) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (layer == "heart")
    return gui::ConvertColorToImVec4(theme.error);
  if (layer == "entrance")
    return gui::ConvertColorToImVec4(theme.info);
  if (layer == "hole")
    return gui::ConvertColorToImVec4(theme.accent.ShiftHue(65.0f));
  if (layer == "secret")
    return gui::ConvertColorToImVec4(theme.warning);
  if (layer == "warp")
    return gui::ConvertColorToImVec4(theme.text_primary);
  if (layer == "chest")
    return gui::ConvertColorToImVec4(theme.warning.ShiftHue(-18.0f));
  if (layer == "npc")
    return gui::ConvertColorToImVec4(theme.info.ShiftHue(-35.0f));
  if (layer == "boss")
    return gui::ConvertColorToImVec4(theme.error.ShiftHue(-45.0f));
  if (layer == "enemy")
    return gui::ConvertColorToImVec4(theme.error.ShiftHue(10.0f));
  if (layer == "object")
    return gui::ConvertColorToImVec4(theme.text_secondary);
  if (layer == "item")
    return gui::ConvertColorToImVec4(theme.warning.ShiftHue(15.0f));
  return gui::ConvertColorToImVec4(theme.success);
}

ImVec4 PinColor(const std::string& kind) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (kind == "idea")
    return gui::ConvertColorToImVec4(theme.info);
  if (kind == "todo")
    return gui::ConvertColorToImVec4(theme.warning);
  if (kind == "question")
    return gui::ConvertColorToImVec4(theme.warning.ShiftHue(-12.0f));
  if (kind == "bug")
    return gui::ConvertColorToImVec4(theme.error);
  return gui::ConvertColorToImVec4(theme.success);
}

bool RectsIntersect(float ax0, float ay0, float ax1, float ay1, float bx0,
                    float by0, float bx1, float by1) {
  return ax0 < bx1 && ax1 > bx0 && ay0 < by1 && ay1 > by0;
}

}  // namespace

float WorldAtlasPanel::ComputeCanvasHeaderFontSize(float base_font_size,
                                                   float zoom) {
  const float em = std::max(base_font_size, 10.0f);
  return std::clamp(em * std::max(0.90f, 2.8f * zoom), em * 0.90f, em * 2.2f);
}

ImVec2 WorldAtlasPanel::ComputeBadgeSize(const ImVec2& text_size,
                                         float base_font_size) {
  const float em = std::max(base_font_size, 10.0f);
  return ImVec2(text_size.x + em * 0.70f, text_size.y + em * 0.36f);
}

WorldAtlasPanel::WorldAtlasPanel() = default;

WorldAtlasPanel::~WorldAtlasPanel() {
  ReleaseAllTileTextures();
}

void WorldAtlasPanel::OnClose() {
  ReleaseAllTileTextures();
}

void WorldAtlasPanel::ReleaseAllTileTextures() {
  for (auto& [key, entry] : tile_cache_) {
    if (entry.bitmap) {
      gfx::Arena::Get().RetireBitmap(*entry.bitmap);
    }
  }
  tile_cache_.clear();
  lru_order_.clear();
}

void WorldAtlasPanel::LoadFromDirectory(const std::filesystem::path& dir) {
  ReleaseAllTileTextures();
  board_dir_ = dir;
  initialized_ = true;
  rom_changes_.Invalidate();
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  RebuildDungeonLayout();
  RebuildBeatHighlightSets();
  RebuildPendingWorkSets();
  fit_pending_ = true;
}

void WorldAtlasPanel::EnsureInitialized() {
  auto* project = ContentRegistry::Context::current_project();
  if (manifest_ == nullptr && project != nullptr) {
    if (auto* backend = ContentRegistry::Context::hack_workflow_backend()) {
      manifest_ = backend->ResolveManifest(project);
    } else if (project->hack_manifest.loaded()) {
      manifest_ = &project->hack_manifest;
    }
  }
  if (!initialized_) {
    initialized_ = true;
    board_dir_ = ResolvePlanningBoardDir(project);
    (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
    SyncWithLiveRom();
    RebuildDungeonLayout();
    RebuildBeatHighlightSets();
    RebuildPendingWorkSets();
    fit_pending_ = true;
  } else {
    SyncWithLiveRom();
  }
}

bool WorldAtlasPanel::IsLiveRomActive() const {
  auto* rom = ContentRegistry::Context::rom();
  auto* game_data = ContentRegistry::Context::game_data();
  return rom && rom->is_loaded() && game_data && snapshot_.rom_reconciled;
}

void WorldAtlasPanel::SyncWithLiveRom() {
  auto* rom = ContentRegistry::Context::rom();
  auto* game_data = ContentRegistry::Context::game_data();
  const bool rom_loaded = (rom != nullptr && rom->is_loaded());
  if (!rom_changes_.Changed(rom) && game_data == live_game_data_ptr_)
    return;

  live_game_data_ptr_ = game_data;
  ReleaseAllTileTextures();
  live_overworld_.reset();

  if (!rom_loaded) {
    if (snapshot_.rom_reconciled || !snapshot_.rom_scan_error.empty()) {
      (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
      RebuildDungeonLayout();
      RebuildBeatHighlightSets();
      RebuildPendingWorkSets();
    }
    return;
  }

  if (game_data != nullptr) {
    auto ow = std::make_unique<zelda3::Overworld>(rom, game_data);
    if (ow->Load(rom).ok()) {
      live_overworld_ = std::move(ow);
    }
  }
  // Start from the board so rooms, markers and synthetic entries removed from
  // the ROM cannot survive a rescan.
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  auto scan = ReconcilePlanningBoardWithRom(
      &snapshot_, rom, live_overworld_.get(), game_data, manifest_);
  if (!scan.ok()) {
    snapshot_.rom_scan_error = std::string(scan.status().message());
    live_overworld_.reset();
  }

  RebuildDungeonLayout();
  RebuildBeatHighlightSets();
  RebuildPendingWorkSets();
}

void WorldAtlasPanel::RefreshFromBoard() {
  auto* project = ContentRegistry::Context::current_project();
  if (board_dir_.empty()) {
    board_dir_ = ResolvePlanningBoardDir(project);
  }
  ReleaseAllTileTextures();
  (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
  rom_changes_.Invalidate();
  SyncWithLiveRom();
  RebuildDungeonLayout();
  RebuildBeatHighlightSets();
  RebuildPendingWorkSets();
  status_message_ = absl::StrFormat(
      "%s: %zu areas, %zu rooms, %zu pins",
      snapshot_.rom_reconciled ? "Live ROM reconciled" : "Board cache",
      snapshot_.areas.size(), snapshot_.rooms.size(), snapshot_.pins.size());
  status_is_error_ = false;
}

void WorldAtlasPanel::RebuildDungeonLayout() {
  const std::vector<core::DungeonEntry> empty_dungeons;
  const auto& reg_dungeons =
      (manifest_ != nullptr && manifest_->HasProjectRegistry())
          ? manifest_->project_registry().dungeons
          : empty_dungeons;
  dungeon_layout_ = ComputeDungeonClusterLayout(
      snapshot_.rooms, reg_dungeons, dungeon_filter_, dungeon_grid_mode_);
}

void WorldAtlasPanel::RebuildBeatHighlightSets() {
  beat_highlight_maps_.clear();
  beat_highlight_rooms_.clear();
  if (beat_filter_id_.empty()) {
    return;
  }
  const TrackerBeat* beat = snapshot_.FindBeat(beat_filter_id_);
  if (beat == nullptr) {
    return;
  }
  const auto targets =
      ExtractNavigationTargetsForBeat(*beat, snapshot_.entries, manifest_);
  for (const auto& t : targets) {
    if (t.kind == NavigationTarget::Kind::kOverworldMap && t.numeric_id >= 0) {
      beat_highlight_maps_.insert(t.numeric_id);
      if (const AtlasArea* area =
              FindAreaForOverworldMap(snapshot_, t.numeric_id)) {
        if (auto base_id = ParseStoryEventIntLoose("0x" + area->id)) {
          beat_highlight_maps_.insert(*base_id);
        }
      }
    } else if (t.kind == NavigationTarget::Kind::kDungeonRoom &&
               t.numeric_id >= 0) {
      beat_highlight_rooms_.insert(FormatRoomHexId(t.numeric_id));
    } else if (t.kind == NavigationTarget::Kind::kDungeonArea &&
               manifest_ != nullptr && manifest_->HasProjectRegistry()) {
      for (const auto& d : manifest_->project_registry().dungeons) {
        if (absl::StrContains(absl::AsciiStrToLower(t.target),
                              absl::AsciiStrToLower(d.id)) ||
            absl::StrContains(absl::AsciiStrToLower(t.label),
                              absl::AsciiStrToLower(d.name))) {
          for (const auto& r : d.rooms) {
            if (r.id >= 0) {
              beat_highlight_rooms_.insert(FormatRoomHexId(r.id));
            }
          }
        }
      }
    }
  }
}

size_t WorldAtlasPanel::pending_pin_count() const {
  size_t count = 0;
  for (const auto& p : snapshot_.pins) {
    if (!p.done) {
      ++count;
    }
  }
  return count;
}

void WorldAtlasPanel::RebuildPendingWorkSets() {
  pending_maps_.clear();
  pending_rooms_.clear();

  auto add_target = [&](const NavigationTarget& t) {
    if (t.kind == NavigationTarget::Kind::kOverworldMap && t.numeric_id >= 0) {
      pending_maps_.insert(t.numeric_id);
      if (const AtlasArea* area =
              FindAreaForOverworldMap(snapshot_, t.numeric_id)) {
        if (auto base_id = ParseStoryEventIntLoose("0x" + area->id)) {
          pending_maps_.insert(*base_id);
        }
      }
    } else if (t.kind == NavigationTarget::Kind::kDungeonRoom &&
               t.numeric_id >= 0) {
      pending_rooms_.insert(FormatRoomHexId(t.numeric_id));
    }
  };

  for (const auto& pin : snapshot_.pins) {
    if (pin.done) {
      continue;
    }
    if (pin.world == "dungeons") {
      if (auto rid = RoomNumericIdFromDungeonPixel(pin.x, pin.y)) {
        pending_rooms_.insert(FormatRoomHexId(*rid));
      }
    } else {
      if (auto mid = OverworldMapIdFromWorldPixel(snapshot_, pin.world, pin.x,
                                                  pin.y)) {
        pending_maps_.insert(*mid);
      }
      if (const AtlasArea* area =
              FindAreaAtWorldPixel(snapshot_, pin.world, pin.x, pin.y)) {
        if (auto base_id = ParseStoryEventIntLoose("0x" + area->id)) {
          pending_maps_.insert(*base_id);
        }
      }
    }
    for (const auto& t : ExtractNavigationTargets(pin.text, manifest_)) {
      add_target(t);
    }
  }

  for (const auto& entry : snapshot_.entries) {
    if (!entry.is_open) {
      continue;
    }
    for (const auto& t : ExtractNavigationTargetsForEntry(entry, manifest_)) {
      add_target(t);
    }
  }

  for (const auto& call : snapshot_.open_calls) {
    for (const auto& t : ExtractNavigationTargets(call.text, manifest_)) {
      add_target(t);
    }
  }

  if (auto* project = ContentRegistry::Context::current_project()) {
    const std::string plan_path = project->PlanningFilePath();
    if (!plan_path.empty()) {
      if (auto plan_or = core::ProjectPlan::LoadFromFile(plan_path);
          plan_or.ok()) {
        auto is_item_finished = [](const std::string& status) {
          const std::string st = absl::AsciiStrToLower(status);
          return st == "implemented" || st == "done" || st == "dropped";
        };
        for (const auto& step : plan_or->route_steps) {
          std::string step_status;
          if (step.extra.is_object() && step.extra.contains("status") &&
              step.extra["status"].is_string()) {
            step_status =
                absl::AsciiStrToLower(step.extra["status"].get<std::string>());
          }
          if (step_status == "done" || step_status == "complete" ||
              step_status == "completed" || step_status == "implemented" ||
              step_status == "skipped") {
            continue;
          }
          const auto step_items = plan_or->ItemsAtStep(step.id);
          if (!step_items.empty() &&
              std::all_of(step_items.begin(), step_items.end(),
                          [&](const core::PlanRouteItem* it) {
                            return it != nullptr &&
                                   is_item_finished(it->status);
                          })) {
            continue;
          }
          for (const auto& raw : step.targets) {
            for (const auto& t : ExtractNavigationTargets(raw, manifest_)) {
              add_target(t);
            }
          }
        }
        for (const auto& item : plan_or->route_items) {
          if (is_item_finished(item.status)) {
            continue;
          }
          for (const auto& t : ExtractNavigationTargets(
                   absl::StrCat(item.where, " ", item.note), manifest_)) {
            add_target(t);
          }
        }
      }
    }
  }
}

void WorldAtlasPanel::ConsumeBridgeRequests() {
  auto req = OracleAtlasBridge::Get().ConsumeAtlasFocus(&bridge_serial_);
  if (!req.has_value()) {
    return;
  }
  if (!req->beat_id.empty()) {
    beat_filter_id_ = req->beat_id;
    RebuildBeatHighlightSets();
  }
  switch (req->kind) {
    case AtlasFocusRequest::Kind::kOverworldMap:
      if (req->numeric_id >= 0) {
        FocusOverworldMapId(req->numeric_id);
      }
      break;
    case AtlasFocusRequest::Kind::kDungeonRoom:
      if (req->numeric_id >= 0) {
        FocusDungeonRoomId(req->numeric_id);
      }
      break;
    case AtlasFocusRequest::Kind::kPin:
      if (!req->pin_id.empty()) {
        FocusPinId(req->pin_id);
      }
      break;
    case AtlasFocusRequest::Kind::kWorld:
      if (req->world == "abyss")
        SetViewMode(ViewMode::kAbyss, true);
      else if (req->world == "special")
        SetViewMode(ViewMode::kSpecial, true);
      else if (req->world == "dungeons")
        SetViewMode(ViewMode::kDungeons, true);
      else if (req->world == "kalyxo")
        SetViewMode(ViewMode::kKalyxo, true);
      else
        SetViewMode(ViewMode::kIsland, true);
      break;
    case AtlasFocusRequest::Kind::kBeatFilter:
      if (!beat_highlight_maps_.empty() && beat_highlight_rooms_.empty()) {
        SetViewMode(ViewMode::kIsland, true);
      } else if (beat_highlight_maps_.empty() &&
                 !beat_highlight_rooms_.empty()) {
        SetViewMode(ViewMode::kDungeons, true);
      }
      break;
    case AtlasFocusRequest::Kind::kNone:
      break;
  }
}

gfx::TextureHandle WorldAtlasPanel::CacheBitmapInLru(
    const std::string& cache_key, std::unique_ptr<gfx::Bitmap> bmp) {
  while (tile_cache_.size() >= kMaxCachedTextures && !lru_order_.empty()) {
    const std::string evict_key = lru_order_.back();
    lru_order_.pop_back();
    auto ev_it = tile_cache_.find(evict_key);
    if (ev_it != tile_cache_.end()) {
      if (ev_it->second.bitmap) {
        gfx::Arena::Get().RetireBitmap(*ev_it->second.bitmap);
      }
      tile_cache_.erase(ev_it);
    }
  }

  lru_order_.push_front(cache_key);
  CachedTile entry;
  entry.lru_it = lru_order_.begin();
  if (!bmp) {
    entry.load_failed = true;
    tile_cache_.emplace(cache_key, std::move(entry));
    return nullptr;
  }
  if (bmp->is_active() && bmp->surface() != nullptr) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, bmp.get());
  }
  gfx::TextureHandle handle = bmp->texture();
  entry.bitmap = std::move(bmp);
  tile_cache_.emplace(cache_key, std::move(entry));
  return handle;
}

gfx::TextureHandle WorldAtlasPanel::AcquireTileTexture(
    const std::string& rel_path, int* decodes_remaining) {
  if (rel_path.empty() || board_dir_.empty()) {
    return nullptr;
  }
  auto it = tile_cache_.find(rel_path);
  if (it != tile_cache_.end()) {
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
    if (it->second.load_failed || !it->second.bitmap) {
      return nullptr;
    }
    return it->second.bitmap->texture();
  }

  if (decodes_remaining != nullptr && *decodes_remaining <= 0) {
    return nullptr;
  }
  if (decodes_remaining != nullptr) {
    --(*decodes_remaining);
  }

  const std::filesystem::path full_path = board_dir_ / "atlas" / rel_path;
  auto img_or = LoadPngFileToRgba(full_path);
  if (!img_or.ok() || img_or->width <= 0 || img_or->height <= 0 ||
      img_or->rgba.empty()) {
    return CacheBitmapInLru(rel_path, nullptr);
  }
  auto bmp = std::make_unique<gfx::Bitmap>();
  bmp->Create(img_or->width, img_or->height, 32, img_or->rgba);
  return CacheBitmapInLru(rel_path, std::move(bmp));
}

gfx::TextureHandle WorldAtlasPanel::AcquireLiveOverworldTexture(
    int map_id, int* decodes_remaining) {
  if (!live_overworld_ || !live_overworld_->is_loaded() || map_id < 0 ||
      map_id >= zelda3::kExpandedMapCount) {
    return nullptr;
  }
  const std::string key = absl::StrFormat("live_ow:%02X", map_id);
  if (auto it = tile_cache_.find(key); it != tile_cache_.end()) {
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
    if (it->second.load_failed || !it->second.bitmap)
      return nullptr;
    return it->second.bitmap->texture();
  }

  if (decodes_remaining != nullptr && *decodes_remaining <= 0) {
    return nullptr;
  }
  if (decodes_remaining != nullptr) {
    --(*decodes_remaining);
  }

  if (!live_overworld_->EnsureMapBuilt(map_id).ok()) {
    return CacheBitmapInLru(key, nullptr);
  }
  const auto* ow_map = live_overworld_->overworld_map(map_id);
  if (!ow_map || ow_map->bitmap_data().empty()) {
    return CacheBitmapInLru(key, nullptr);
  }
  auto bmp = std::make_unique<gfx::Bitmap>();
  bmp->Create(zelda3::kOverworldMapSize, zelda3::kOverworldMapSize, 8,
              ow_map->bitmap_data());
  bmp->SetPalette(ow_map->current_palette());
  return CacheBitmapInLru(key, std::move(bmp));
}

gfx::TextureHandle WorldAtlasPanel::AcquireLiveRoomTexture(
    int room_id, int* decodes_remaining) {
  auto* rom = ContentRegistry::Context::rom();
  auto* game_data = ContentRegistry::Context::game_data();
  if (!rom || !rom->is_loaded() || !game_data || room_id < 0) {
    return nullptr;
  }
  const std::string key = absl::StrFormat("live_room:%03X", room_id);
  if (auto it = tile_cache_.find(key); it != tile_cache_.end()) {
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
    if (it->second.load_failed || !it->second.bitmap)
      return nullptr;
    return it->second.bitmap->texture();
  }

  if (decodes_remaining != nullptr && *decodes_remaining <= 0) {
    return nullptr;
  }
  if (decodes_remaining != nullptr) {
    --(*decodes_remaining);
  }

  auto room = zelda3::LoadRoomFromRom(rom, room_id);
  room.SetGameData(game_data);
  room.LoadSprites(/*resolve_names=*/false);
  room.LoadChests();
  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  zelda3::RoomLayerManager layer_mgr;
  layer_mgr.ApplyLayerMerging(room.layer_merging());
  layer_mgr.ApplyRoomEffect(room.effect());
  layer_mgr.ApplyGameLayerRegisters(room.GameLayerRegisters());
  auto& composite = room.GetCompositeBitmap(layer_mgr);
  if (!composite.is_active() || composite.width() <= 0 ||
      composite.height() <= 0 || composite.vector().empty()) {
    return CacheBitmapInLru(key, nullptr);
  }

  auto bmp = std::make_unique<gfx::Bitmap>();
  bmp->Create(composite.width(), composite.height(), 8, composite.vector());
  bmp->SetPalette(composite.palette());
  return CacheBitmapInLru(key, std::move(bmp));
}

std::string WorldAtlasPanel::ViewModeKey() const {
  switch (view_mode_) {
    case ViewMode::kIsland:
      return "island";
    case ViewMode::kKalyxo:
      return "kalyxo";
    case ViewMode::kAbyss:
      return "abyss";
    case ViewMode::kSpecial:
      return "special";
    case ViewMode::kDungeons:
      return "dungeons";
  }
  return "island";
}

void WorldAtlasPanel::SetViewMode(ViewMode mode, bool fit_now) {
  view_mode_ = mode;
  fit_pending_ = fit_now;
}

void WorldAtlasPanel::ComputeStageBounds(ImVec2* min_out,
                                         ImVec2* max_out) const {
  const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
  if (view_mode_ == ViewMode::kIsland) {
    *min_out = ImVec2(0.0f, 0.0f);
    *max_out = ImVec2(16.0f * s, 8.0f * s);
  } else if (view_mode_ == ViewMode::kDungeons) {
    *min_out = ImVec2(0.0f, 0.0f);
    *max_out = ImVec2(std::max(s, dungeon_layout_.total_width),
                      std::max(s, dungeon_layout_.total_height));
  } else {
    *min_out = ImVec2(0.0f, 0.0f);
    *max_out = ImVec2(8.0f * s, 8.0f * s);
  }
}

void WorldAtlasPanel::CenterOnStagePoint(float stage_x, float stage_y,
                                         float target_zoom) {
  zoom_ = std::clamp(target_zoom, 0.10f, 4.0f);
  pan_.x = last_canvas_size_.x * 0.5f - stage_x * zoom_;
  pan_.y = last_canvas_size_.y * 0.5f - stage_y * zoom_;
  fit_pending_ = false;
}

void WorldAtlasPanel::FocusOverworldMapId(int map_id) {
  if (map_id < 0 || map_id >= 0xC0)
    return;
  const AtlasArea* area = FindAreaForOverworldMap(snapshot_, map_id);
  std::string world =
      area != nullptr
          ? area->world
          : (map_id < 0x40 ? "kalyxo" : (map_id < 0x80 ? "abyss" : "special"));
  if (world == "abyss") {
    SetViewMode(ViewMode::kAbyss, false);
  } else if (world == "special" && view_mode_ != ViewMode::kIsland) {
    SetViewMode(ViewMode::kSpecial, false);
  } else if (world == "kalyxo" && view_mode_ != ViewMode::kIsland) {
    SetViewMode(ViewMode::kKalyxo, false);
  } else if (view_mode_ == ViewMode::kDungeons) {
    SetViewMode(world == "abyss" ? ViewMode::kAbyss : ViewMode::kIsland, false);
  }

  const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
  const ImVec2 orig = ComputeAtlasWorldOrigin(ViewModeKey(), world, s);
  if (area != nullptr) {
    const float cx = orig.x + (area->col + area->w * 0.5f) * s;
    const float cy = orig.y + (area->row + area->h * 0.5f) * s;
    CenterOnStagePoint(cx, cy, area->w > 1 ? 0.55f : 0.85f);
    selection_kind_ = SelectionKind::kArea;
    selected_id_ = area->id;
    selected_map_id_ = map_id;
  } else {
    const int local = map_id & 0x3F;
    const float cx = orig.x + ((local % 8) + 0.5f) * s;
    const float cy = orig.y + ((local / 8) + 0.5f) * s;
    CenterOnStagePoint(cx, cy, 0.85f);
    selection_kind_ = SelectionKind::kArea;
    selected_id_ = FormatMapHexId(map_id);
    selected_map_id_ = map_id;
  }
}

void WorldAtlasPanel::FocusDungeonRoomId(int room_id) {
  if (room_id < 0 || room_id > 0x13F)
    return;
  const std::string hex = FormatRoomHexId(room_id);
  SetViewMode(ViewMode::kDungeons, false);
  if (!dungeon_filter_.empty() &&
      !dungeon_layout_.room_positions.contains(hex)) {
    dungeon_filter_.clear();
    RebuildDungeonLayout();
  }
  auto pos_it = dungeon_layout_.room_positions.find(hex);
  if (pos_it != dungeon_layout_.room_positions.end()) {
    const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
    CenterOnStagePoint(pos_it->second.x + s * 0.5f, pos_it->second.y + s * 0.5f,
                       0.90f);
  }
  selection_kind_ = SelectionKind::kRoom;
  selected_id_ = hex;
}

void WorldAtlasPanel::FocusPinId(const std::string& pin_id) {
  for (const auto& p : snapshot_.pins) {
    if (p.id != pin_id)
      continue;
    layers_.pins = true;
    if (p.world == "dungeons") {
      SetViewMode(ViewMode::kDungeons, false);
      if (!dungeon_filter_.empty()) {
        dungeon_filter_.clear();
        RebuildDungeonLayout();
      }
    } else if (p.world == "abyss") {
      SetViewMode(ViewMode::kAbyss, false);
    } else if (p.world == "special" && view_mode_ != ViewMode::kIsland) {
      SetViewMode(ViewMode::kSpecial, false);
    } else if (p.world == "kalyxo" && view_mode_ != ViewMode::kIsland) {
      SetViewMode(ViewMode::kKalyxo, false);
    }
    float sx = 0.0f;
    float sy = 0.0f;
    if (WorldToStagePixel(p.world, p.x, p.y, &sx, &sy)) {
      CenterOnStagePoint(sx, sy, 1.0f);
    }
    selection_kind_ = SelectionKind::kPin;
    selected_id_ = p.id;
    break;
  }
}

bool WorldAtlasPanel::IsLayerEnabled(const std::string& layer) const {
  if (layer == "pin")
    return layers_.pins;
  if (layer == "lbl")
    return layers_.labels;
  if (layer == "entrance")
    return layers_.entrances;
  if (layer == "hole")
    return layers_.holes;
  if (layer == "warp")
    return layers_.warps;
  if (layer == "secret")
    return layers_.secrets;
  if (layer == "chest")
    return layers_.chests;
  if (layer == "npc")
    return layers_.npcs;
  if (layer == "boss")
    return layers_.bosses;
  if (layer == "heart")
    return layers_.hearts;
  if (layer == "enemy")
    return layers_.enemies;
  if (layer == "object")
    return layers_.objects;
  if (layer == "item")
    return layers_.items;
  return false;
}

bool WorldAtlasPanel::WorldToStagePixel(const std::string& world, float wx,
                                        float wy, float* sx_out,
                                        float* sy_out) const {
  const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
  if (world == "dungeons") {
    if (view_mode_ != ViewMode::kDungeons)
      return false;
    const std::string room_id = RoomIdFromDungeonPixel(wx, wy);
    auto it = dungeon_layout_.room_positions.find(room_id);
    if (it == dungeon_layout_.room_positions.end())
      return false;
    const int n = ParseStoryEventIntLoose("0x" + room_id).value_or(0);
    const float gx = static_cast<float>(n % 16) * s;
    const float gy = static_cast<float>(n / 16) * s;
    *sx_out = it->second.x + (wx - gx);
    *sy_out = it->second.y + (wy - gy);
    return true;
  }
  if (view_mode_ == ViewMode::kDungeons)
    return false;
  if (view_mode_ == ViewMode::kIsland) {
    if (world != "kalyxo" && world != "special")
      return false;
  } else if (view_mode_ == ViewMode::kKalyxo && world != "kalyxo") {
    return false;
  } else if (view_mode_ == ViewMode::kAbyss && world != "abyss") {
    return false;
  } else if (view_mode_ == ViewMode::kSpecial && world != "special") {
    return false;
  }
  const ImVec2 orig = ComputeAtlasWorldOrigin(ViewModeKey(), world, s);
  *sx_out = orig.x + wx;
  *sy_out = orig.y + wy;
  return true;
}

bool WorldAtlasPanel::StageToWorldPixel(float sx, float sy,
                                        std::string* world_out, float* wx_out,
                                        float* wy_out) const {
  const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
  if (view_mode_ == ViewMode::kDungeons) {
    for (const auto& [rid, pos] : dungeon_layout_.room_positions) {
      if (sx >= pos.x && sx < pos.x + s && sy >= pos.y && sy < pos.y + s) {
        const int n = ParseStoryEventIntLoose("0x" + rid).value_or(0);
        const float gx = static_cast<float>(n % 16) * s;
        const float gy = static_cast<float>(n / 16) * s;
        *world_out = "dungeons";
        *wx_out = gx + (sx - pos.x);
        *wy_out = gy + (sy - pos.y);
        return true;
      }
    }
    return false;
  }
  if (view_mode_ == ViewMode::kIsland) {
    if (sx >= 0.0f && sx < 8.0f * s && sy >= 0.0f && sy < 8.0f * s) {
      *world_out = "kalyxo";
      *wx_out = sx;
      *wy_out = sy;
      return true;
    }
    if (sx >= 8.0f * s && sx < 16.0f * s && sy >= 0.0f && sy < 8.0f * s) {
      *world_out = "special";
      *wx_out = sx - 8.0f * s;
      *wy_out = sy;
      return true;
    }
    return false;
  }
  if (sx >= 0.0f && sx < 8.0f * s && sy >= 0.0f && sy < 8.0f * s) {
    *world_out = ViewModeKey();
    *wx_out = sx;
    *wy_out = sy;
    return true;
  }
  return false;
}

void WorldAtlasPanel::Draw(bool* /*p_open*/) {
  EnsureInitialized();
  ConsumeBridgeRequests();

  if (!snapshot_.board_dir_exists && !snapshot_.rom_reconciled) {
    DrawToolbar();
    ImGui::Separator();
    gui::DrawEmptyState({ICON_MD_PUBLIC, "Planning Board Atlas Not Found",
                         "Open a Zelda ROM for live atlas rendering or set "
                         "ORACLE_PLANNING_BOARD_DIR to load board cache.",
                         "Retry Lookup", [this]() {
                           initialized_ = false;
                           EnsureInitialized();
                         }});
    return;
  }

  DrawToolbar();
  ImGui::Separator();

  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float inspector_w =
      (selection_kind_ != SelectionKind::kNone)
          ? std::clamp(avail_w * 0.28f, em * 18.0f, em * 25.0f)
          : 0.0f;
  const float canvas_w = std::max(
      em * 14.0f, avail_w - inspector_w -
                      (inspector_w > 0.0f ? style.ItemSpacing.x : 0.0f));

  if (ImGui::BeginChild(
          "##atlas_canvas_host", ImVec2(canvas_w, 0.0f), false,
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    DrawCanvas();
  }
  ImGui::EndChild();

  if (inspector_w > 0.0f) {
    ImGui::SameLine();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    gui::StyleColorGuard insp_col(
        {{ImGuiCol_ChildBg, gui::ConvertColorToImVec4(theme.surface)},
         {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
    gui::StyleVarGuard insp_var(
        {{ImGuiStyleVar_ChildRounding, em * 0.40f},
         {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.70f, em * 0.55f)}});
    if (ImGui::BeginChild("##atlas_inspector", ImVec2(inspector_w, 0.0f),
                          ImGuiChildFlags_Borders)) {
      DrawInspector();
    }
    ImGui::EndChild();
  }

  DrawPinComposerModal();
}

void WorldAtlasPanel::DrawWorkflowMenuPopup() {
  if (!ImGui::BeginPopup("##atlas_panels_popup")) {
    return;
  }
  struct NavEntry {
    const char* icon;
    const char* label;
    const char* id;
  };
  static constexpr NavEntry kEntries[] = {
      {ICON_MD_ASSIGNMENT, "Plan Overview", "planning.overview"},
      {ICON_MD_ROUTE, "Route", "planning.route"},
      {ICON_MD_TIMELINE, "Item Progression", "oracle.item_progression"},
      {ICON_MD_SCIENCE, "Apothecary", "oracle.apothecary"},
      {ICON_MD_ACCOUNT_TREE, "Story Event Graph", "oracle.story_event_graph"},
      {ICON_MD_DASHBOARD, "Progression State", "oracle.progression_dashboard"},
      {ICON_MD_VERIFIED, "Hack Validation", "oracle.validation"},
      {ICON_MD_VIEW_MODULE, "Menu Inspector", "oracle.menu_inspector"},
      {ICON_MD_STICKY_NOTE_2, "Annotations", "oracle.annotations"},
      {ICON_MD_COLLECTIONS_BOOKMARK, "Sheet Browser",
       "graphics.sheet_browser_v2"},
      {ICON_MD_COLLECTIONS, "Project Assets", "graphics.project_assets"},
  };
  for (const auto& e : kEntries) {
    if (ImGui::MenuItem(absl::StrFormat("%s %s", e.icon, e.label).c_str())) {
      if (std::string_view(e.id) == "graphics.sheet_browser_v2") {
        RequestCatalogTileBrowserFocus({});
      }
      OpenWorkflowPanel(e.id);
    }
  }
  ImGui::EndPopup();
}

void WorldAtlasPanel::DrawOptionsPopup() {
  if (!ImGui::BeginPopup("##atlas_options_popup")) {
    return;
  }
  const float em = EmSize();
  ImGui::Checkbox("Hover details (Alt)##WorldAtlasHover", &show_hover_details_);
  ImGui::Separator();
  ImGui::SetNextItemWidth(em * 11.0f);
  float slider_z = zoom_;
  if (ImGui::SliderFloat("Zoom##atlas_zslider", &slider_z, 0.10f, 4.00f,
                         "%.2fx")) {
    pan_ = ComputeZoomToCursorPan(
        zoom_, pan_,
        ImVec2(last_canvas_size_.x * 0.5f, last_canvas_size_.y * 0.5f),
        slider_z);
    zoom_ = slider_z;
  }
  ImGui::TextDisabled("Tile cache: %zu / %zu", tile_cache_.size(),
                      kMaxCachedTextures);
  ImGui::EndPopup();
}

void WorldAtlasPanel::DrawLayersPopover() {
  if (!ImGui::BeginPopup("##atlas_layers_popup")) {
    return;
  }
  const float em = EmSize();
  if (CompactButton("Show All")) {
    layers_.pins = layers_.labels = layers_.entrances = layers_.holes =
        layers_.warps = layers_.secrets = layers_.chests = layers_.npcs =
            layers_.bosses = layers_.hearts = layers_.enemies =
                layers_.objects = true;
  }
  ImGui::SameLine();
  if (CompactButton("Defaults")) {
    layers_ = LayerVisibility{};
  }
  ImGui::Separator();

  struct LayerToggle {
    const char* label;
    bool* flag;
    const char* layer_key;
  };
  LayerToggle toggles[] = {
      {"Pins", &layers_.pins, "pin"},
      {"Labels", &layers_.labels, "lbl"},
      {"Entrances", &layers_.entrances, "entrance"},
      {"Holes", &layers_.holes, "hole"},
      {"Warps", &layers_.warps, "warp"},
      {"Secrets", &layers_.secrets, "secret"},
      {"Chests", &layers_.chests, "chest"},
      {"NPCs", &layers_.npcs, "npc"},
      {"Bosses", &layers_.bosses, "boss"},
      {"Heart Pieces", &layers_.hearts, "heart"},
      {"Enemies", &layers_.enemies, "enemy"},
      {"Objects", &layers_.objects, "object"},
  };
  if (ImGui::BeginTable("##atlas_layer_grid", 2,
                        ImGuiTableFlags_SizingFixedFit)) {
    for (size_t i = 0; i < std::size(toggles); ++i) {
      if ((i % 2) == 0) {
        ImGui::TableNextRow();
      }
      ImGui::TableNextColumn();
      const ImVec4 c = LayerColor(toggles[i].layer_key);
      gui::IdScope lscope(static_cast<int>(i));
      const ImVec2 dot_pos = ImGui::GetCursorScreenPos();
      const float r = em * 0.28f;
      ImGui::GetWindowDrawList()->AddCircleFilled(
          ImVec2(dot_pos.x + r, dot_pos.y + ImGui::GetFrameHeight() * 0.5f), r,
          ToU32(c));
      ImGui::Dummy(ImVec2(r * 2.2f, ImGui::GetFrameHeight()));
      ImGui::SameLine(0.0f, em * 0.25f);
      ImGui::Checkbox(toggles[i].label, toggles[i].flag);
    }
    ImGui::EndTable();
  }
  ImGui::EndPopup();
}

void WorldAtlasPanel::DrawToolbar() {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 warn_col = gui::ConvertColorToImVec4(theme.warning);

  if (!snapshot_.rom_scan_error.empty()) {
    gui::StatusBadge("ROM scan failed", gui::ButtonType::Warning);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", snapshot_.rom_scan_error.c_str());
  } else if (IsLiveRomActive() &&
             (view_mode_ == ViewMode::kDungeons || live_overworld_)) {
    gui::StatusBadge("Live ROM", gui::ButtonType::Success);
  } else if (snapshot_.rom_reconciled) {
    gui::StatusBadge("Live ROM (Scan)", gui::ButtonType::Info);
  } else {
    gui::StatusBadge("Board Cache", snapshot_.board_dir_exists
                                        ? gui::ButtonType::Info
                                        : gui::ButtonType::Warning);
  }
  ImGui::SameLine();

  // Row 1: Concise world tabs + Layers + Pending + Drop Pin + Panels + Options
  struct ViewDef {
    ViewMode mode;
    const char* label;
    const char* tooltip;
  };
  static constexpr ViewDef kViews[] = {
      {ViewMode::kIsland, "Island", "Island (Kalyxo + Lyra Sea)"},
      {ViewMode::kKalyxo, "Kalyxo", "Kalyxo (Light World)"},
      {ViewMode::kAbyss, "Abyss", "Eon Abyss (Dark World)"},
      {ViewMode::kSpecial, "Special", "East Kalyxo / Lyra Sea (Special)"},
      {ViewMode::kDungeons, "Dungeons", "Dungeon room clusters & grid"},
  };
  for (size_t i = 0; i < std::size(kViews); ++i) {
    if (i > 0) {
      SameLineIfFits(ButtonWidth(kViews[i].label));
    }
    const bool active = view_mode_ == kViews[i].mode;
    if (ChipButton(kViews[i].label, active,
                   active ? accent_col : surface_col)) {
      SetViewMode(kViews[i].mode, true);
    }
    if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details_)) {
      ImGui::SetTooltip("%s", kViews[i].tooltip);
    }
  }

  const int enabled_layers =
      (layers_.pins ? 1 : 0) + (layers_.labels ? 1 : 0) +
      (layers_.entrances ? 1 : 0) + (layers_.holes ? 1 : 0) +
      (layers_.warps ? 1 : 0) + (layers_.secrets ? 1 : 0) +
      (layers_.chests ? 1 : 0) + (layers_.npcs ? 1 : 0) +
      (layers_.bosses ? 1 : 0) + (layers_.hearts ? 1 : 0) +
      (layers_.enemies ? 1 : 0) + (layers_.objects ? 1 : 0);
  const std::string layers_lbl =
      absl::StrFormat(ICON_MD_LAYERS " Layers (%d/12)", enabled_layers);
  SameLineIfFits(ButtonWidth(layers_lbl.c_str()));
  if (ChipButton(layers_lbl.c_str(), enabled_layers < 12,
                 enabled_layers < 12 ? accent_col : surface_col)) {
    ImGui::OpenPopup("##atlas_layers_popup");
  }
  DrawLayersPopover();

  const std::string pending_lbl =
      absl::StrFormat(ICON_MD_TASK_ALT " Pending (%zu)",
                      pending_maps_.size() + pending_rooms_.size());
  SameLineIfFits(ButtonWidth(pending_lbl.c_str()));
  if (ChipButton(pending_lbl.c_str(), pending_work_only_,
                 pending_work_only_ ? warn_col : surface_col)) {
    SetPendingWorkOnly(!pending_work_only_);
  }

  SameLineIfFits(ButtonWidth(ICON_MD_PIN_DROP " Drop Pin"));
  if (ChipButton(ICON_MD_PIN_DROP " Drop Pin", drop_pin_mode_,
                 drop_pin_mode_ ? accent_col : surface_col)) {
    drop_pin_mode_ = !drop_pin_mode_;
  }

  SameLineIfFits(ButtonWidth(ICON_MD_APPS " Panels"));
  if (CompactButton(ICON_MD_APPS " Panels##AtlasPanels")) {
    ImGui::OpenPopup("##atlas_panels_popup");
  }
  DrawWorkflowMenuPopup();

  SameLineIfFits(ButtonWidth(ICON_MD_TUNE " Options"));
  if (CompactButton(ICON_MD_TUNE " Options##AtlasOptions")) {
    ImGui::OpenPopup("##atlas_options_popup");
  }
  DrawOptionsPopup();

  // Row 2: Dungeon mode controls (when active) + Zoom + Search + Beat Filter + Refresh
  bool row2_started = false;
  auto row2_same_line = [&](float w) {
    if (row2_started) {
      SameLineIfFits(w);
    }
    row2_started = true;
  };

  if (view_mode_ == ViewMode::kDungeons) {
    row2_same_line(ButtonWidth("Clustered"));
    if (ChipButton("Clustered", !dungeon_grid_mode_,
                   !dungeon_grid_mode_ ? accent_col : surface_col)) {
      dungeon_grid_mode_ = false;
      RebuildDungeonLayout();
      fit_pending_ = true;
    }
    row2_same_line(ButtonWidth("16x20 Grid"));
    if (ChipButton("16x20 Grid", dungeon_grid_mode_,
                   dungeon_grid_mode_ ? accent_col : surface_col)) {
      dungeon_grid_mode_ = true;
      RebuildDungeonLayout();
      fit_pending_ = true;
    }
    if (!dungeon_grid_mode_) {
      const float dflt_w =
          std::min(ImGui::GetContentRegionAvail().x, em * 13.5f);
      row2_same_line(dflt_w);
      ImGui::SetNextItemWidth(dflt_w);
      const char* preview =
          dungeon_filter_.empty() ? "All Dungeons" : dungeon_filter_.c_str();
      if (ImGui::BeginCombo("##dungeon_filter", preview)) {
        if (ImGui::Selectable("All Dungeons", dungeon_filter_.empty())) {
          dungeon_filter_.clear();
          RebuildDungeonLayout();
          fit_pending_ = true;
        }
        for (const auto& grp : dungeon_layout_.groups) {
          if (grp.room_ids.empty())
            continue;
          const std::string lbl =
              absl::StrFormat("%s (%zu)", grp.name, grp.room_ids.size());
          if (ImGui::Selectable(lbl.c_str(), dungeon_filter_ == grp.name)) {
            dungeon_filter_ = grp.name;
            RebuildDungeonLayout();
            fit_pending_ = true;
          }
        }
        ImGui::EndCombo();
      }
    }
  }

  const std::string zoom_pct =
      absl::StrFormat("%.0f%%##atlas_z100", zoom_ * 100.0f);
  row2_same_line(ButtonWidth("-") + ButtonWidth("Fit") +
                 ButtonWidth(zoom_pct.c_str()) + ButtonWidth("+") + em * 1.5f);
  if (CompactButton("-##atlas_zout")) {
    const float next_z = std::clamp(zoom_ / 1.25f, 0.10f, 4.0f);
    pan_ = ComputeZoomToCursorPan(
        zoom_, pan_,
        ImVec2(last_canvas_size_.x * 0.5f, last_canvas_size_.y * 0.5f), next_z);
    zoom_ = next_z;
  }
  ImGui::SameLine(0.0f, em * 0.25f);
  if (CompactButton("Fit##atlas_fit")) {
    fit_pending_ = true;
  }
  ImGui::SameLine(0.0f, em * 0.25f);
  if (CompactButton(zoom_pct.c_str())) {
    pan_ = ComputeZoomToCursorPan(
        zoom_, pan_,
        ImVec2(last_canvas_size_.x * 0.5f, last_canvas_size_.y * 0.5f), 1.0f);
    zoom_ = 1.0f;
  }
  ImGui::SameLine(0.0f, em * 0.25f);
  if (CompactButton("+##atlas_zin")) {
    const float next_z = std::clamp(zoom_ * 1.25f, 0.10f, 4.0f);
    pan_ = ComputeZoomToCursorPan(
        zoom_, pan_,
        ImVec2(last_canvas_size_.x * 0.5f, last_canvas_size_.y * 0.5f), next_z);
    zoom_ = next_z;
  }

  const float search_w = std::min(ImGui::GetContentRegionAvail().x, em * 13.5f);
  row2_same_line(search_w);
  ImGui::SetNextItemWidth(search_w);
  if (ImGui::InputTextWithHint("##atlas_search", "Jump: $23, $04B, pin...",
                               &search_query_,
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    const std::string q = absl::AsciiStrToLower(search_query_);
    if (auto hex = ParseStoryEventIntLoose(search_query_)) {
      if (*hex <= 0xBF && snapshot_.FindArea(FormatMapHexId(*hex))) {
        FocusOverworldMapId(*hex);
      } else if (*hex <= 0x13F && snapshot_.FindRoom(FormatRoomHexId(*hex))) {
        FocusDungeonRoomId(*hex);
      }
    } else {
      bool jumped = false;
      for (const auto& r : snapshot_.rooms) {
        if (ContainsFold(r.label, q) || ContainsFold(r.id, q)) {
          FocusDungeonRoomId(r.id_int);
          jumped = true;
          break;
        }
      }
      if (!jumped) {
        for (const auto& p : snapshot_.pins) {
          if (ContainsFold(p.text, q) || ContainsFold(p.author, q)) {
            FocusPinId(p.id);
            break;
          }
        }
      }
    }
  }
  if (!search_query_.empty()) {
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##clear_atlas_q",
                                ImGui::GetFrameHeight())) {
      search_query_.clear();
    }
  }

  const float beat_w = std::min(ImGui::GetContentRegionAvail().x, em * 12.0f);
  row2_same_line(beat_w);
  ImGui::SetNextItemWidth(beat_w);
  std::string beat_preview = "Beat: (All)";
  if (!beat_filter_id_.empty()) {
    if (const auto* b = snapshot_.FindBeat(beat_filter_id_)) {
      beat_preview = absl::StrCat("Beat: ", b->short_label);
    }
  }
  if (ImGui::BeginCombo("##atlas_beat_filter", beat_preview.c_str())) {
    if (ImGui::Selectable("(All Beats)", beat_filter_id_.empty())) {
      beat_filter_id_.clear();
      RebuildBeatHighlightSets();
    }
    for (const auto& b : snapshot_.beats) {
      const std::string lbl = absl::StrCat(b.short_label, " — ", b.label);
      if (ImGui::Selectable(lbl.c_str(), beat_filter_id_ == b.id)) {
        beat_filter_id_ = b.id;
        RebuildBeatHighlightSets();
      }
    }
    ImGui::EndCombo();
  }

  row2_same_line(ImGui::GetFrameHeight());
  if (gui::CenteredIconButton(ICON_MD_REFRESH "##atlas_refresh",
                              ImGui::GetFrameHeight())) {
    RefreshFromBoard();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Refresh Atlas from Planning Board");
  }

  if (!status_message_.empty()) {
    SameLineIfFits(ImGui::CalcTextSize(status_message_.c_str()).x);
    gui::ColoredText(status_message_.c_str(), status_is_error_
                                                  ? gui::GetErrorColor()
                                                  : gui::GetSuccessColor());
  }
}

void WorldAtlasPanel::DrawCanvas() {
  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  if (canvas_size.x < 40.0f || canvas_size.y < 40.0f)
    return;
  last_canvas_size_ = canvas_size;

  if (fit_pending_) {
    ImVec2 bmin, bmax;
    ComputeStageBounds(&bmin, &bmax);
    ComputeFitZoomAndPan(
        bmin, bmax, canvas_size, &zoom_, &pan_, 0.94f, 0.10f,
        view_mode_ == ViewMode::kDungeons && !dungeon_filter_.empty() ? 1.4f
                                                                      : 4.0f);
    fit_pending_ = false;
  }

  ImGui::SetCursorScreenPos(canvas_pos);
  ImGui::InvisibleButton("##atlas_stage", canvas_size,
                         ImGuiButtonFlags_MouseButtonLeft |
                             ImGuiButtonFlags_MouseButtonMiddle |
                             ImGuiButtonFlags_MouseButtonRight);

  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();

  if (hovered) {
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0.0f) {
      const float next_z =
          std::clamp(zoom_ * std::pow(1.14f, wheel), 0.10f, 4.0f);
      const ImVec2 mouse_rel(ImGui::GetIO().MousePos.x - canvas_pos.x,
                             ImGui::GetIO().MousePos.y - canvas_pos.y);
      pan_ = ComputeZoomToCursorPan(zoom_, pan_, mouse_rel, next_z);
      zoom_ = next_z;
    }
  }
  if (active && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 2.0f) ||
                 ImGui::IsMouseDragging(ImGuiMouseButton_Right, 2.0f) ||
                 ImGui::IsMouseDragging(ImGuiMouseButton_Left, 5.0f))) {
    const ImVec2 delta = ImGui::GetIO().MouseDelta;
    pan_.x += delta.x;
    pan_.y += delta.y;
  }

  const bool clicked = hovered &&
                       ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                       !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f);
  const bool dbl_clicked =
      hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
  const ImVec2 mouse = ImGui::GetIO().MousePos;

  const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
  auto to_screen = [&](float sx, float sy) -> ImVec2 {
    return ImVec2(canvas_pos.x + pan_.x + sx * zoom_,
                  canvas_pos.y + pan_.y + sy * zoom_);
  };

  // Visible world/stage rect for culling
  const float vis_x0 = (0.0f - pan_.x) / zoom_;
  const float vis_y0 = (0.0f - pan_.y) / zoom_;
  const float vis_x1 = (canvas_size.x - pan_.x) / zoom_;
  const float vis_y1 = (canvas_size.y - pan_.y) / zoom_;

  ImDrawList* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 bg_col = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 surf_col = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 border_col = gui::ConvertColorToImVec4(theme.border);
  const ImVec4 text_col = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 muted_col = gui::ConvertColorToImVec4(theme.text_secondary);
  draw->PushClipRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);
  draw->AddRectFilled(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      ToU32(bg_col));

  int decodes_remaining = 8;
  const bool beat_active = !beat_filter_id_.empty();
  const bool filter_active = beat_active || pending_work_only_;
  const ImU32 dim_overlay = ToU32(WithAlpha(bg_col, 0.68f));
  const ImU32 hl_border = ToU32(gui::ConvertColorToImVec4(theme.accent));
  const ImU32 sel_border =
      ToU32(gui::ConvertColorToImVec4(theme.selection_primary));
  const ImU32 grid_border = ToU32(WithAlpha(border_col, 0.66f));

  std::string hovered_tooltip;
  std::string click_target_kind;
  std::string click_target_id;
  int click_marker_idx = -1;
  int click_map_id = -1;

  const float em = EmSize();
  auto draw_tile_placeholder = [&](ImVec2 p0, ImVec2 p1, const char* id_str) {
    draw->AddRectFilled(p0, p1, ToU32(surf_col));
    draw->AddLine(p0, p1, ToU32(WithAlpha(border_col, 0.47f)));
    const ImVec4 tile_clip(p0.x, p0.y, p1.x - em * 0.25f, p1.y - em * 0.25f);
    draw->AddText(
        nullptr, em * 0.95f, ImVec2(p0.x + em * 0.40f, p0.y + em * 0.35f),
        ToU32(WithAlpha(muted_col, 0.86f)), id_str, nullptr, 0.0f, &tile_clip);
  };

  if (view_mode_ == ViewMode::kDungeons) {
    // Dungeon group headers
    if (!dungeon_grid_mode_ && layers_.labels) {
      const float fs = ComputeCanvasHeaderFontSize(em, zoom_);
      const ImVec4 warn_col = gui::ConvertColorToImVec4(theme.warning);
      for (const auto& hd : dungeon_layout_.headers) {
        const ImVec2 hp = to_screen(hd.x, hd.y + 12.0f);
        if (hp.x > canvas_pos.x + canvas_size.x ||
            hp.y > canvas_pos.y + canvas_size.y) {
          continue;
        }
        const std::string txt =
            absl::StrFormat("%s (%d)", hd.name, hd.room_count);
        const ImVec2 ts =
            ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0f, txt.c_str());
        const ImVec2 box_sz = ComputeBadgeSize(ts, fs);
        const ImVec2 hp_max(hp.x + box_sz.x, hp.y + box_sz.y);
        draw->AddRectFilled(hp, hp_max, ToU32(WithAlpha(bg_col, 0.82f)),
                            em * 0.30f);
        draw->AddRect(hp, hp_max, ToU32(WithAlpha(warn_col, 0.55f)),
                      em * 0.30f);
        draw->AddText(nullptr, fs,
                      ImVec2(hp.x + (box_sz.x - ts.x) * 0.5f,
                             hp.y + (box_sz.y - ts.y) * 0.5f),
                      ToU32(WithAlpha(warn_col, 0.96f)), txt.c_str());
      }
    }

    for (const auto& r : snapshot_.rooms) {
      auto pos_it = dungeon_layout_.room_positions.find(r.id);
      if (pos_it == dungeon_layout_.room_positions.end())
        continue;
      const float rx = pos_it->second.x;
      const float ry = pos_it->second.y;
      if (!RectsIntersect(rx, ry, rx + s, ry + s, vis_x0, vis_y0, vis_x1,
                          vis_y1)) {
        continue;
      }

      const ImVec2 p0 = to_screen(rx, ry);
      const ImVec2 p1 = to_screen(rx + s, ry + s);
      gfx::TextureHandle tex =
          IsLiveRomActive()
              ? AcquireLiveRoomTexture(r.id_int, &decodes_remaining)
              : AcquireTileTexture(r.img, &decodes_remaining);
      if (tex != nullptr) {
        if (zoom_ >= 1.0f) {
          gui::ScopedNearestSampling nearest(draw);
          draw->AddImage((ImTextureID)(intptr_t)tex, p0, p1);
        } else {
          draw->AddImage((ImTextureID)(intptr_t)tex, p0, p1);
        }
      } else {
        draw_tile_placeholder(p0, p1, ("$" + r.id).c_str());
      }

      const bool matches_beat =
          !beat_active || beat_highlight_rooms_.contains(r.id);
      const bool matches_pending =
          !pending_work_only_ || pending_rooms_.contains(r.id);
      const bool is_hl = filter_active && matches_beat && matches_pending;
      if (filter_active && !is_hl) {
        draw->AddRectFilled(p0, p1, dim_overlay);
      }

      const bool is_sel =
          (selection_kind_ == SelectionKind::kRoom && selected_id_ == r.id);
      draw->AddRect(p0, p1,
                    is_sel ? sel_border : (is_hl ? hl_border : grid_border),
                    0.0f, is_sel ? 3.0f : (is_hl ? 2.5f : 1.0f));

      if (layers_.labels) {
        const std::string lbl = "$" + r.id;
        const ImVec2 ts = ImGui::CalcTextSize(lbl.c_str());
        const ImVec2 bsz = ComputeBadgeSize(ts, em);
        if (s * zoom_ >= bsz.x + em * 0.6f) {
          draw->AddRectFilled(p0, ImVec2(p0.x + bsz.x, p0.y + bsz.y),
                              ToU32(WithAlpha(bg_col, 0.80f)));
          draw->AddText(ImVec2(p0.x + (bsz.x - ts.x) * 0.5f,
                               p0.y + (bsz.y - ts.y) * 0.5f),
                        ToU32(WithAlpha(text_col, 0.96f)), lbl.c_str());
        }
      }

      if (layers_.chests && !r.chests.empty()) {
        const std::string ch_lbl = absl::StrFormat("C%zu", r.chests.size());
        const ImVec2 ts = ImGui::CalcTextSize(ch_lbl.c_str());
        const ImVec2 bsz = ComputeBadgeSize(ts, em);
        if (s * zoom_ >= bsz.x + em * 1.2f) {
          const float margin = em * 0.28f;
          const ImVec2 cb(p1.x - margin - bsz.x, p0.y + margin);
          const ImVec4 chest_fill = LayerColor("chest");
          draw->AddRectFilled(cb, ImVec2(cb.x + bsz.x, cb.y + bsz.y),
                              ToU32(chest_fill), em * 0.25f);
          draw->AddText(
              ImVec2(cb.x + (bsz.x - ts.x) * 0.5f,
                     cb.y + (bsz.y - ts.y) * 0.5f),
              ToU32(gui::TextColorForFill(chest_fill, text_col, bg_col)),
              ch_lbl.c_str());
        }
      }

      if (hovered && mouse.x >= p0.x && mouse.x < p1.x && mouse.y >= p0.y &&
          mouse.y < p1.y) {
        hovered_tooltip = absl::StrFormat("$%s %s", r.id, r.label);
        if (clicked) {
          click_target_kind = "room";
          click_target_id = r.id;
        }
        if (dbl_clicked) {
          (void)DispatchProjectWorkflowTargetJump("room:0x" + r.id);
        }
      }
    }
  } else {
    // Overworld views: Island, Kalyxo, Abyss, Special
    const std::string mode_key = ViewModeKey();
    std::vector<std::string> visible_worlds;
    if (view_mode_ == ViewMode::kIsland) {
      visible_worlds = {"kalyxo", "special"};
    } else {
      visible_worlds = {mode_key};
    }

    for (const auto& area : snapshot_.areas) {
      if (std::find(visible_worlds.begin(), visible_worlds.end(), area.world) ==
          visible_worlds.end()) {
        continue;
      }
      const ImVec2 orig = ComputeAtlasWorldOrigin(mode_key, area.world, s);
      const float ax = orig.x + static_cast<float>(area.col) * s;
      const float ay = orig.y + static_cast<float>(area.row) * s;
      const float aw = static_cast<float>(area.w) * s;
      const float ah = static_cast<float>(area.h) * s;

      if (!RectsIntersect(ax, ay, ax + aw, ay + ah, vis_x0, vis_y0, vis_x1,
                          vis_y1)) {
        continue;
      }

      const ImVec2 p0 = to_screen(ax, ay);
      const ImVec2 p1 = to_screen(ax + aw, ay + ah);
      const int area_base_id =
          ParseStoryEventIntLoose("0x" + area.id).value_or(-1);
      if (IsLiveRomActive() && live_overworld_ && area_base_id >= 0) {
        bool all_ok = true;
        for (int dy = 0; dy < area.h; ++dy) {
          for (int dx = 0; dx < area.w; ++dx) {
            const int sub_id = area_base_id + dy * 8 + dx;
            const ImVec2 sp0 = to_screen(ax + static_cast<float>(dx) * s,
                                         ay + static_cast<float>(dy) * s);
            const ImVec2 sp1 = to_screen(ax + static_cast<float>(dx + 1) * s,
                                         ay + static_cast<float>(dy + 1) * s);
            gfx::TextureHandle sub_tex =
                AcquireLiveOverworldTexture(sub_id, &decodes_remaining);
            if (sub_tex != nullptr) {
              if (zoom_ >= 1.0f) {
                gui::ScopedNearestSampling nearest(draw);
                draw->AddImage((ImTextureID)(intptr_t)sub_tex, sp0, sp1);
              } else {
                draw->AddImage((ImTextureID)(intptr_t)sub_tex, sp0, sp1);
              }
            } else {
              all_ok = false;
            }
          }
        }
        if (!all_ok) {
          draw_tile_placeholder(p0, p1, ("$" + area.id).c_str());
        }
      } else {
        gfx::TextureHandle tex =
            AcquireTileTexture(area.img, &decodes_remaining);
        if (tex != nullptr) {
          if (zoom_ >= 1.0f) {
            gui::ScopedNearestSampling nearest(draw);
            draw->AddImage((ImTextureID)(intptr_t)tex, p0, p1);
          } else {
            draw->AddImage((ImTextureID)(intptr_t)tex, p0, p1);
          }
        } else {
          draw_tile_placeholder(p0, p1, ("$" + area.id).c_str());
        }
      }

      const int base_map_id =
          ParseStoryEventIntLoose("0x" + area.id).value_or(-1);
      bool matches_beat = !beat_active;
      bool matches_pending = !pending_work_only_;
      if (filter_active && base_map_id >= 0) {
        for (int dy = 0; dy < area.h; ++dy) {
          for (int dx = 0; dx < area.w; ++dx) {
            const int mid = base_map_id + dy * 8 + dx;
            if (!matches_beat && beat_highlight_maps_.contains(mid)) {
              matches_beat = true;
            }
            if (!matches_pending && pending_maps_.contains(mid)) {
              matches_pending = true;
            }
          }
        }
      }
      const bool is_hl = filter_active && matches_beat && matches_pending;
      if (filter_active && !is_hl) {
        draw->AddRectFilled(p0, p1, dim_overlay);
      }

      const bool is_sel =
          (selection_kind_ == SelectionKind::kArea && selected_id_ == area.id);
      draw->AddRect(p0, p1,
                    is_sel ? sel_border : (is_hl ? hl_border : grid_border),
                    0.0f, is_sel ? 3.0f : (is_hl ? 2.5f : 1.0f));

      if (layers_.labels) {
        const std::string lbl = "$" + area.id;
        const ImVec2 ts = ImGui::CalcTextSize(lbl.c_str());
        const ImVec2 bsz = ComputeBadgeSize(ts, em);
        if (s * zoom_ >= bsz.x + em * 0.5f) {
          draw->AddRectFilled(p0, ImVec2(p0.x + bsz.x, p0.y + bsz.y),
                              ToU32(WithAlpha(bg_col, 0.80f)));
          draw->AddText(ImVec2(p0.x + (bsz.x - ts.x) * 0.5f,
                               p0.y + (bsz.y - ts.y) * 0.5f),
                        ToU32(WithAlpha(text_col, 0.96f)), lbl.c_str());
        }
      }

      if (hovered && mouse.x >= p0.x && mouse.x < p1.x && mouse.y >= p0.y &&
          mouse.y < p1.y) {
        hovered_tooltip = absl::StrFormat("Area $%s (%s, %dx%d)", area.id,
                                          area.world, area.w, area.h);
        if (clicked) {
          click_target_kind = "area";
          click_target_id = area.id;
          click_map_id = base_map_id;
        }
        if (dbl_clicked && base_map_id >= 0) {
          (void)DispatchProjectWorkflowTargetJump(
              absl::StrFormat("ow:0x%02X", base_map_id));
        }
      }
    }

    // Island Kalyxo <-> Special seam line
    if (view_mode_ == ViewMode::kIsland) {
      const ImVec2 s0 = to_screen(8.0f * s, 0.0f);
      const ImVec2 s1 = to_screen(8.0f * s, 8.0f * s);
      draw->AddLine(
          s0, s1,
          ToU32(WithAlpha(gui::ConvertColorToImVec4(theme.warning), 0.76f)),
          2.5f);
    }

    // Markers (viewport culled)
    for (size_t i = 0; i < snapshot_.markers.size(); ++i) {
      const auto& m = snapshot_.markers[i];
      if (!IsLayerEnabled(m.layer))
        continue;
      if (std::find(visible_worlds.begin(), visible_worlds.end(), m.world) ==
          visible_worlds.end()) {
        continue;
      }
      const ImVec2 orig = ComputeAtlasWorldOrigin(mode_key, m.world, s);
      const float sx = orig.x + m.x + 8.0f;
      const float sy = orig.y + m.y + 8.0f;
      if (sx < vis_x0 - 24.0f || sx > vis_x1 + 24.0f || sy < vis_y0 - 24.0f ||
          sy > vis_y1 + 24.0f) {
        continue;
      }

      const ImVec2 mp = to_screen(sx, sy);
      const float r_px =
          std::clamp(6.0f * std::sqrt(zoom_ / 0.25f), 4.0f, 10.0f);
      const ImU32 mc = ToU32(LayerColor(m.layer));
      const bool m_sel = (selection_kind_ == SelectionKind::kMarker &&
                          selected_marker_index_ == static_cast<int>(i));

      if (m.layer == "secret" || m.layer == "item") {
        draw->AddQuadFilled(
            ImVec2(mp.x, mp.y - r_px), ImVec2(mp.x + r_px, mp.y),
            ImVec2(mp.x, mp.y + r_px), ImVec2(mp.x - r_px, mp.y), mc);
      } else {
        draw->AddCircleFilled(mp, r_px, mc);
        draw->AddCircle(mp, r_px + 1.0f,
                        m_sel ? sel_border : ToU32(WithAlpha(bg_col, 0.90f)), 0,
                        m_sel ? 2.5f : 1.5f);
      }

      if (hovered &&
          std::hypot(mouse.x - mp.x, mouse.y - mp.y) <= r_px + 4.0f) {
        hovered_tooltip =
            absl::StrFormat("%s (%s · $%s)", m.label, m.layer, m.map);
        if (clicked) {
          click_target_kind = "marker";
          click_marker_idx = static_cast<int>(i);
        }
      }
    }
  }

  // Planning Pins (in both Overworld and Dungeons views)
  if (layers_.pins) {
    for (const auto& p : snapshot_.pins) {
      if (pending_work_only_ && p.done) {
        continue;
      }
      float sx = 0.0f;
      float sy = 0.0f;
      if (!WorldToStagePixel(p.world, p.x, p.y, &sx, &sy))
        continue;
      if (sx < vis_x0 - 40.0f || sx > vis_x1 + 40.0f || sy < vis_y0 - 40.0f ||
          sy > vis_y1 + 40.0f) {
        continue;
      }

      const ImVec2 pp = to_screen(sx, sy);
      const ImVec4 pc = PinColor(p.kind);
      const bool p_sel =
          (selection_kind_ == SelectionKind::kPin && selected_id_ == p.id);
      const float rad = std::clamp(em * (p_sel ? 0.65f : 0.50f), 6.0f, 14.0f);
      draw->AddCircleFilled(pp, rad,
                            ToU32(WithAlpha(pc, p.done ? 0.45f : 0.95f)));
      draw->AddCircle(pp, rad + 1.5f,
                      p_sel ? sel_border : ToU32(WithAlpha(bg_col, 0.94f)), 0,
                      p_sel ? 2.5f : 1.6f);
      if (layers_.labels && zoom_ >= 0.16f) {
        std::string short_txt =
            p.text.substr(0, std::min<size_t>(26, p.text.size()));
        if (p.text.size() > 26)
          short_txt += "...";
        const float pin_fs = std::max(11.0f, em * 0.92f);
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(pin_fs, FLT_MAX, 0.0f,
                                                          short_txt.c_str());
        const ImVec2 bsz = ComputeBadgeSize(ts, pin_fs);
        const ImVec2 tag_p0(pp.x + rad + em * 0.30f, pp.y - bsz.y * 0.5f);
        draw->AddRectFilled(tag_p0, ImVec2(tag_p0.x + bsz.x, tag_p0.y + bsz.y),
                            ToU32(WithAlpha(surf_col, 0.90f)), em * 0.30f);
        draw->AddRect(tag_p0, ImVec2(tag_p0.x + bsz.x, tag_p0.y + bsz.y),
                      ToU32(WithAlpha(pc, 0.80f)), em * 0.30f);
        draw->AddText(nullptr, pin_fs,
                      ImVec2(tag_p0.x + (bsz.x - ts.x) * 0.5f,
                             tag_p0.y + (bsz.y - ts.y) * 0.5f),
                      ToU32(WithAlpha(text_col, p.done ? 0.50f : 0.96f)),
                      short_txt.c_str());
      }

      if (hovered && std::hypot(mouse.x - pp.x, mouse.y - pp.y) <= rad + 5.0f) {
        hovered_tooltip =
            absl::StrFormat("[%s] %s (%s)", p.kind, p.text, p.author);
        if (clicked) {
          click_target_kind = "pin";
          click_target_id = p.id;
        }
      }
    }
  }

  draw->PopClipRect();

  // Resolve click action (Drop Pin takes priority over tile selection)
  if (clicked) {
    if (drop_pin_mode_) {
      const float sx = (mouse.x - canvas_pos.x - pan_.x) / zoom_;
      const float sy = (mouse.y - canvas_pos.y - pan_.y) / zoom_;
      std::string world;
      float wx = 0.0f;
      float wy = 0.0f;
      if (StageToWorldPixel(sx, sy, &world, &wx, &wy)) {
        draft_pin_ = AtlasPin{};
        draft_pin_.world = world;
        draft_pin_.x = wx;
        draft_pin_.y = wy;
        draft_pin_.kind = "note";
        draft_pin_.author = "scawful";
        show_pin_composer_ = true;
        open_pin_popup_ = true;
        drop_pin_mode_ = false;
      }
    } else if (click_target_kind == "pin") {
      selection_kind_ = SelectionKind::kPin;
      selected_id_ = click_target_id;
    } else if (click_target_kind == "marker") {
      selection_kind_ = SelectionKind::kMarker;
      selected_marker_index_ = click_marker_idx;
    } else if (click_target_kind == "room") {
      selection_kind_ = SelectionKind::kRoom;
      selected_id_ = click_target_id;
    } else if (click_target_kind == "area") {
      selection_kind_ = SelectionKind::kArea;
      selected_id_ = click_target_id;
      selected_map_id_ = click_map_id;
    }
  }

  if (!hovered_tooltip.empty() && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", hovered_tooltip.c_str());
  }
}

void WorldAtlasPanel::DrawInspector() {
  const float em = EmSize();
  const float close_sz = ImGui::GetFrameHeight();
  const float right_x =
      ImGui::GetCursorPosX() +
      std::max(0.0f, ImGui::GetContentRegionAvail().x - close_sz);
  const float saved_x = ImGui::GetCursorPosX();
  const float saved_y = ImGui::GetCursorPosY();
  ImGui::SetCursorPosX(right_x);
  if (gui::CenteredIconButton(ICON_MD_CLOSE "##CloseAtlasInspector",
                              close_sz)) {
    selection_kind_ = SelectionKind::kNone;
    selected_id_.clear();
    selected_marker_index_ = -1;
    selected_map_id_ = -1;
    return;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Close inspector");
  }
  ImGui::SetCursorPos(ImVec2(saved_x, saved_y));

  if (selection_kind_ == SelectionKind::kArea) {
    const AtlasArea* area = snapshot_.FindArea(selected_id_);
    const int map_id =
        selected_map_id_ >= 0
            ? selected_map_id_
            : ParseStoryEventIntLoose("0x" + selected_id_).value_or(-1);
    ImGui::Text("Overworld Area $%s", selected_id_.c_str());
    if (area != nullptr) {
      ImGui::TextDisabled("World: %s  |  Size: %s (%dx%d)", area->world.c_str(),
                          area->size.c_str(), area->w, area->h);
      ImGui::Text("Entrances: %d  |  Holes: %d  |  Sprites: %d",
                  area->entrances, area->holes, area->sprites);
    }
    if (map_id >= 0) {
      if (CompactButton(ICON_MD_MAP " Open in Editor")) {
        (void)DispatchProjectWorkflowTargetJump(
            absl::StrFormat("ow:0x%02X", map_id));
      }
    }
    if (!beat_filter_id_.empty()) {
      if (CompactButton(ICON_MD_TIMELINE " Open Beat in Progression")) {
        OracleAtlasBridge::Get().FocusProgressionBeat(beat_filter_id_);
        OpenWorkflowPanel("oracle.item_progression");
      }
    }
    if (area != nullptr) {
      if (CompactButton(ICON_MD_PIN_DROP " Pin Here")) {
        const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
        draft_pin_ = AtlasPin{};
        draft_pin_.world = area->world;
        draft_pin_.x = (area->col + area->w * 0.5f) * s;
        draft_pin_.y = (area->row + area->h * 0.5f) * s;
        draft_pin_.kind = "note";
        draft_pin_.author = "scawful";
        show_pin_composer_ = true;
        open_pin_popup_ = true;
      }
    }
  } else if (selection_kind_ == SelectionKind::kRoom) {
    const AtlasRoom* room = snapshot_.FindRoom(selected_id_);
    if (room == nullptr) {
      ImGui::TextDisabled("Room $%s not found in index.", selected_id_.c_str());
      return;
    }
    ImGui::Text("Room $%s", room->id.c_str());
    ImGui::TextWrapped("%s", room->label.c_str());
    if (!room->gfx.empty()) {
      ImGui::TextDisabled("GFX: %s", room->gfx.c_str());
    }
    if (CompactButton(ICON_MD_VIEW_MODULE " Open in Editor")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x" + room->id);
    }
    if (!beat_filter_id_.empty()) {
      if (CompactButton(ICON_MD_TIMELINE " Open Beat in Progression")) {
        OracleAtlasBridge::Get().FocusProgressionBeat(beat_filter_id_);
        OpenWorkflowPanel("oracle.item_progression");
      }
    }
    if (CompactButton(ICON_MD_PIN_DROP " Pin Room")) {
      const float s = static_cast<float>(std::max(1, snapshot_.screen_size));
      draft_pin_ = AtlasPin{};
      draft_pin_.world = "dungeons";
      draft_pin_.x = static_cast<float>(room->id_int % 16) * s + s * 0.5f;
      draft_pin_.y = static_cast<float>(room->id_int / 16) * s + s * 0.5f;
      draft_pin_.kind = "note";
      draft_pin_.author = "scawful";
      show_pin_composer_ = true;
      open_pin_popup_ = true;
    }
    if (!room->chests.empty()) {
      ImGui::Separator();
      ImGui::Text("Chests (%zu):", room->chests.size());
      for (const auto& ch : room->chests) {
        ImGui::BulletText("%s (%s)%s", ch.vanilla_name.c_str(), ch.item.c_str(),
                          ch.big ? " [BIG]" : "");
      }
    }
    if (!room->sprites.empty()) {
      ImGui::Separator();
      ImGui::Text("Sprites (%zu):", room->sprites.size());
      for (size_t i = 0; i < std::min<size_t>(room->sprites.size(), 12); ++i) {
        const auto& sp = room->sprites[i];
        ImGui::BulletText("%s (%s)", sp.name.c_str(), sp.cat.c_str());
        ImGui::SameLine();
        ImGui::PushID(static_cast<int>(i));
        if (gui::CenteredIconButton(ICON_MD_SCIENCE "##apoth_sp",
                                    ImGui::GetFrameHeight())) {
          ApothecaryPanel::RequestFocusEntry("sprite-$" +
                                             absl::AsciiStrToLower(sp.id));
          OpenWorkflowPanel("oracle.apothecary");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Inspect sprite $%s in Apothecary", sp.id.c_str());
        }
        ImGui::PopID();
      }
    }
  } else if (selection_kind_ == SelectionKind::kMarker) {
    if (selected_marker_index_ < 0 ||
        static_cast<size_t>(selected_marker_index_) >=
            snapshot_.markers.size()) {
      return;
    }
    const auto& m =
        snapshot_.markers[static_cast<size_t>(selected_marker_index_)];
    DrawPillBadge(m.layer.c_str(),
                  PillColorForButtonType(gui::ButtonType::Info));
    ImGui::TextWrapped("%s", m.label.c_str());
    ImGui::TextDisabled("World: %s  Map: $%s  (%d, %d)", m.world.c_str(),
                        m.map.c_str(), static_cast<int>(m.x),
                        static_cast<int>(m.y));
    if (!m.detail.empty()) {
      ImGui::TextWrapped("%s", m.detail.c_str());
    }
    if (!m.map.empty()) {
      if (auto mid = ParseStoryEventIntLoose("0x" + m.map)) {
        if (CompactButton(
                absl::StrFormat(ICON_MD_MAP " Open in Editor ($%02X)", *mid)
                    .c_str())) {
          (void)DispatchProjectWorkflowTargetJump(
              absl::StrFormat("ow:0x%02X", *mid));
        }
      }
    }
    if (!m.room.empty()) {
      if (CompactButton(
              absl::StrFormat(ICON_MD_VIEW_MODULE " Open Dest Room $%s", m.room)
                  .c_str())) {
        (void)DispatchProjectWorkflowTargetJump("room:0x" + m.room);
      }
    }
    if (!m.dest_map.empty()) {
      if (CompactButton(
              absl::StrFormat("Go to Warp OW $%s", m.dest_map).c_str())) {
        if (auto mid = ParseStoryEventIntLoose("0x" + m.dest_map)) {
          FocusOverworldMapId(*mid);
        }
      }
    }
  } else if (selection_kind_ == SelectionKind::kPin) {
    const AtlasPin* pin = nullptr;
    for (const auto& p : snapshot_.pins) {
      if (p.id == selected_id_) {
        pin = &p;
        break;
      }
    }
    if (pin == nullptr)
      return;
    DrawPillBadge(pin->kind.c_str(),
                  PillColorForButtonType(gui::ButtonType::Info));
    if (!pin->review_status.empty()) {
      SameLineIfFits(ImGui::CalcTextSize(pin->review_status.c_str()).x +
                     em * 1.1f);
      DrawPillBadge(pin->review_status.c_str(),
                    PillColorForButtonType(pin->review_status == "approved"
                                               ? gui::ButtonType::Success
                                               : gui::ButtonType::Warning));
    }
    ImGui::TextWrapped("%s", pin->text.c_str());
    ImGui::TextDisabled("Author: %s  |  World: %s (%d, %d)",
                        pin->author.c_str(), pin->world.c_str(),
                        static_cast<int>(pin->x), static_cast<int>(pin->y));
    if (!pin->ts.empty()) {
      ImGui::TextDisabled("TS: %s", pin->ts.c_str());
    }
    if (!pin->ref.empty()) {
      ImGui::TextWrapped("Ref: %s", pin->ref.c_str());
    }

    bool done_val = pin->done;
    if (ImGui::Checkbox("Done##pin_done", &done_val)) {
      bool new_done = false;
      auto st = ToggleAtlasPinDone(board_dir_, pin->id, &new_done);
      if (st.ok()) {
        (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
        RebuildPendingWorkSets();
        status_message_ = new_done ? "Marked pin done." : "Reopened pin.";
        status_is_error_ = false;
      } else {
        status_message_ = std::string(st.message());
        status_is_error_ = true;
      }
    }
    SameLineIfFits(ButtonWidth(ICON_MD_EDIT " Edit Pin"));
    if (CompactButton(ICON_MD_EDIT " Edit Pin")) {
      draft_pin_ = *pin;
      show_pin_composer_ = true;
      open_pin_popup_ = true;
    }

    if (pin->world == "dungeons") {
      const std::string rid = RoomIdFromDungeonPixel(pin->x, pin->y);
      if (CompactButton(
              (ICON_MD_VIEW_MODULE " Open in Editor (Room $" + rid + ")")
                  .c_str())) {
        (void)DispatchProjectWorkflowTargetJump("room:0x" + rid);
      }
    } else if (auto mid = OverworldMapIdFromWorldPixel(snapshot_, pin->world,
                                                       pin->x, pin->y)) {
      if (CompactButton(
              absl::StrFormat(ICON_MD_MAP " Open in Editor (OW $%02X)", *mid)
                  .c_str())) {
        (void)DispatchProjectWorkflowTargetJump(
            absl::StrFormat("ow:0x%02X", *mid));
      }
    } else if (const AtlasArea* area = FindAreaAtWorldPixel(
                   snapshot_, pin->world, pin->x, pin->y)) {
      if (CompactButton((ICON_MD_MAP " Open in Editor (Area $" + area->id + ")")
                            .c_str())) {
        (void)DispatchProjectWorkflowTargetJump("ow:0x" + area->id);
      }
    }
  }
}

void WorldAtlasPanel::DrawPinComposerModal() {
  if (!show_pin_composer_) {
    return;
  }
  const float em = EmSize();
  if (open_pin_popup_) {
    ImGui::OpenPopup("Planning Pin Composer##atlas_pin_modal");
    open_pin_popup_ = false;
  }
  if (ImGui::BeginPopupModal("Planning Pin Composer##atlas_pin_modal",
                             &show_pin_composer_,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("World: %s  (%d, %d)", draft_pin_.world.c_str(),
                static_cast<int>(draft_pin_.x), static_cast<int>(draft_pin_.y));

    static constexpr const char* kKinds[] = {"note", "idea", "todo", "question",
                                             "bug"};
    ImGui::SetNextItemWidth(em * 14.0f);
    if (ImGui::BeginCombo("Kind", draft_pin_.kind.c_str())) {
      for (const char* k : kKinds) {
        if (ImGui::Selectable(k, draft_pin_.kind == k)) {
          draft_pin_.kind = k;
        }
      }
      ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(em * 18.0f);
    ImGui::InputText("Author", &draft_pin_.author);
    ImGui::SetNextItemWidth(em * 18.0f);
    ImGui::InputText("Ref", &draft_pin_.ref);
    ImGui::InputTextMultiline("Note", &draft_pin_.text,
                              ImVec2(em * 25.0f, em * 6.5f));

    if (ImGui::Button("Save Pin")) {
      AtlasPin saved;
      auto st = SaveAtlasPin(board_dir_, draft_pin_, &saved);
      if (st.ok()) {
        (void)LoadPlanningBoardSnapshot(board_dir_, &snapshot_);
        RebuildPendingWorkSets();
        selection_kind_ = SelectionKind::kPin;
        selected_id_ = saved.id;
        status_message_ = "Saved pin " + saved.id;
        status_is_error_ = false;
        show_pin_composer_ = false;
        ImGui::CloseCurrentPopup();
      } else {
        status_message_ = std::string(st.message());
        status_is_error_ = true;
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      show_pin_composer_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

REGISTER_PANEL(WorldAtlasPanel);

}  // namespace yaze::editor
