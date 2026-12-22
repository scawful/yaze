#include "app/editor/graphics/ui/usage/usage_preview_view.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_sheet_slots.h"

namespace yaze::editor {

namespace {

constexpr uint64_t kFnvOffset = 1469598103934665603ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

float EmSize() {
  return std::max(ImGui::GetFontSize(), 1.0f);
}

float VisibleLabelReserve(const char* label) {
  const float label_w = ImGui::CalcTextSize(label, nullptr, true).x;
  return label_w > 0.0f ? ImGui::GetStyle().ItemInnerSpacing.x + label_w : 0.0f;
}

float ResponsiveLabeledItemWidth(const char* label, float width_em) {
  const float avail = std::max(
      1.0f, ImGui::GetContentRegionAvail().x - VisibleLabelReserve(label));
  return std::min(avail, EmSize() * width_em);
}

float LabeledControlWidth(const char* label, float box_w) {
  return box_w + VisibleLabelReserve(label);
}

float ButtonWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x +
         ImGui::GetStyle().FramePadding.x * 2.0f;
}

float CheckboxWidth(const char* label) {
  return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
         ImGui::CalcTextSize(label, nullptr, true).x;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= line_right;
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

uint64_t HashBytes(uint64_t hash, const std::vector<uint8_t>& bytes) {
  for (const uint8_t b : bytes) {
    hash = (hash ^ b) * kFnvPrime;
  }
  return hash;
}

void QueueTexture(gfx::Bitmap& bitmap) {
  gfx::Arena::Get().QueueTextureCommand(
      bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                       : gfx::Arena::TextureCommandType::CREATE,
      &bitmap);
}

std::string PagePaletteKey(const core::CustomGfxAsset& asset, int page) {
  const size_t index = static_cast<size_t>(std::max(0, page));
  return index < asset.pages.size() && !asset.pages[index].palette_key.empty()
             ? asset.pages[index].palette_key
             : "primary";
}

}  // namespace

bool MatchesSharedUseFilter(int room_id, uint16_t object_id, bool shares_pixels,
                            bool shares_palette, std::string_view query) {
  std::string needle;
  needle.reserve(query.size());
  for (unsigned char ch : query) {
    if (!std::isspace(ch)) {
      needle.push_back(static_cast<char>(std::tolower(ch)));
    }
  }
  if (needle.empty()) {
    return true;
  }
  std::string hex_needle = needle;
  if (hex_needle.rfind("0x", 0) == 0) {
    hex_needle.erase(0, 2);
  } else if (!hex_needle.empty() && hex_needle[0] == '$') {
    hex_needle.erase(0, 1);
  }
  const std::string room_hex3 = absl::StrFormat("%03x", room_id);
  const std::string room_hex2 = absl::StrFormat("%02x", room_id);
  const std::string obj_hex3 = absl::StrFormat("%03x", object_id);
  if (!hex_needle.empty() && (room_hex3.find(hex_needle) != std::string::npos ||
                              room_hex2.find(hex_needle) != std::string::npos ||
                              obj_hex3.find(hex_needle) != std::string::npos)) {
    return true;
  }
  if (shares_pixels &&
      std::string("pixels").find(needle) != std::string::npos) {
    return true;
  }
  if (shares_palette &&
      std::string("palette").find(needle) != std::string::npos) {
    return true;
  }
  return false;
}

void UsagePreviewView::SetRom(Rom* rom) {
  rom_ = rom;
  // Explicit rebinding also covers replacement at the same Rom address.
  InvalidateTables();
}

void UsagePreviewView::SetGameData(zelda3::GameData* game_data) {
  game_data_ = game_data;
  InvalidateTables();
}

void UsagePreviewView::InvalidateTables() {
  shared_scan_ready_ = false;
  shared_scan_status_.clear();
  shared_use_filter_[0] = '\0';
  shared_targets_.clear();
  shared_uses_.clear();
  shared_preview_room_ = -1;
  shared_room_preview_.Reset();
  source_dirty_ = true;
  source_render_time_ = -1.0;
  source_model_revision_.reset();
  live_tile16_hash_ = 0;
  tile16_uses_live_source_ = false;
  tables_ready_ = false;
  room_blocks_.clear();
  fallback_room_blocks_.clear();
  live_rooms_.clear();
  live_room_revisions_.clear();
  rooms_for_sheet_.clear();
  object_rects_.clear();
  current_live_room_ = -1;
  group_hash_ = 0;
  last_render_time_ = -1.0;
  room_gfx_.clear();
  areas_.reset();
  tile16_preview_ = usage_preview::Tile16UsagePreview{};
  tile16s_.clear();
  room_preview_.Reset();
  configured_spriteset_ = -1;
  last_sheet_ = 0xFFFF;
  dirty_ = true;
}

void UsagePreviewView::EnsureTables() {
  if (!rom_ || !rom_->is_loaded() || !game_data_)
    return;
  uint64_t hash = kFnvOffset;
  auto groups = [&](const auto& table) {
    for (const auto& row : table)
      for (const auto id : row)
        hash = (hash ^ id) * kFnvPrime;
  };
  groups(game_data_->main_blockset_ids);
  groups(game_data_->room_blockset_ids);
  groups(game_data_->spriteset_ids);
  hash = (hash ^ game_data_->project_direct_c9_row) * kFnvPrime;
  if (tables_ready_ && group_hash_ == hash)
    return;
  group_hash_ = hash;
  room_gfx_ = zelda3::CollectRoomGfx(*rom_, game_data_->project_direct_c9_row);
  fallback_room_blocks_ =
      usage_preview::CollectRoomSheetBlocks(rom_, game_data_, room_gfx_);
  room_preview_.Reset();
  last_sheet_ = 0xFFFF;
  dirty_ = true;
  tables_ready_ = true;
}

void UsagePreviewView::RefreshRoomContexts() {
  auto contexts = live_rooms_provider_ ? live_rooms_provider_()
                                       : usage_preview::LiveRoomContexts{};
  auto blocks = fallback_room_blocks_;
  std::map<int, uint64_t> revisions;
  int current = -1;
  for (auto it = contexts.begin(); it != contexts.end();) {
    auto* room = it->second.room;
    if (!room || room->rom() != rom_ || room->game_data() != game_data_ ||
        !room->IsLoaded() || room->id() != it->first) {
      it = contexts.erase(it);
      continue;
    }
    std::copy_n(room->blocks().begin(), 16, blocks[it->first].begin());
    revisions[it->first] = room->composite_source_revision();
    if (it->second.current)
      current = it->first;
    ++it;
  }
  const bool changed = blocks != room_blocks_ ||
                       revisions != live_room_revisions_ ||
                       current != current_live_room_;
  if (changed || last_sheet_ != state_->current_sheet_id) {
    const int previous =
        room_choice_ >= 0 &&
                room_choice_ < static_cast<int>(rooms_for_sheet_.size())
            ? rooms_for_sheet_[room_choice_]
            : -1;
    rooms_for_sheet_ =
        usage_preview::RoomsUsingSheet(blocks, state_->current_sheet_id, true);
    // Keep the selected live room inspectable even if it stops loading the
    // edited sheet; that absence is useful feedback, not a reason to hide it.
    if (current >= 0 &&
        std::find(rooms_for_sheet_.begin(), rooms_for_sheet_.end(), current) ==
            rooms_for_sheet_.end())
      rooms_for_sheet_.push_back(current);
    const int preferred =
        current != current_live_room_ || last_sheet_ != state_->current_sheet_id
            ? current
            : previous;
    const auto selected =
        std::find(rooms_for_sheet_.begin(), rooms_for_sheet_.end(), preferred);
    room_choice_ = selected == rooms_for_sheet_.end()
                       ? 0
                       : static_cast<int>(selected - rooms_for_sheet_.begin());
    dirty_ = true;
    last_render_time_ = -1.0;
  }
  room_blocks_ = std::move(blocks);
  live_room_revisions_ = std::move(revisions);
  live_rooms_ = std::move(contexts);
  current_live_room_ = current;
}

uint64_t UsagePreviewView::HashWatchedSheets(bool include_room_context) const {
  uint64_t hash = kFnvOffset;
  // Other sheet editors can commit a sheet this room uses without adding it
  // to GraphicsEditor's modified_sheets. Watch only the chosen room's store
  // revisions here; membership refresh must not rasterize loaded rooms.
  if (include_room_context && room_choice_ >= 0 &&
      room_choice_ < static_cast<int>(rooms_for_sheet_.size())) {
    const auto found = room_blocks_.find(rooms_for_sheet_[room_choice_]);
    if (found != room_blocks_.end()) {
      for (const auto sheet : found->second) {
        hash = (hash ^ sheet) * kFnvPrime;
        hash = (hash ^ game_data_->sheet_store.Revision(sheet)) * kFnvPrime;
      }
    }
  }
  std::set<uint16_t> ids = state_->modified_sheets;
  ids.insert(state_->current_sheet_id);
  if (state_->source_context) {
    for (const auto& target : state_->source_context->targets) {
      ids.insert(target.sheet_id);
    }
    for (const auto& slot : state_->source_context->resolved.slots) {
      ids.insert(slot.sheet_id);
    }
  }
  const auto sheets = usage_preview::SnapshotSessionSheets(ids, game_data_);
  for (const auto& [id, pixels] : sheets) {
    hash = (hash ^ id) * kFnvPrime;
    hash = HashBytes(hash, pixels);
  }
  return hash;
}

usage_preview::SheetPixels UsagePreviewView::Snapshot() const {
  std::set<uint16_t> ids = state_->modified_sheets;
  ids.insert(state_->current_sheet_id);
  return usage_preview::SnapshotSessionSheets(ids, game_data_);
}

int UsagePreviewView::SelectedTileIndex() const {
  const auto& selection = state_->selection;
  if (follow_selection_ && selection.is_active) {
    const int tile = (selection.y / 8) * 16 + selection.x / 8;
    return std::clamp(tile, 0, 63);
  }
  return tile_index_;
}

void UsagePreviewView::ShowImage(gfx::Bitmap& bitmap,
                                 const usage_preview::PreviewImage& image) {
  if (image.empty()) {
    return;
  }
  const bool indexed =
      image.format == usage_preview::PreviewImage::Format::kIndexed;
  const int depth = indexed ? 8 : 32;
  std::vector<SDL_Color> colors(image.colors.begin(), image.colors.end());
  if (image.index0_transparent) {
    colors[0].a = 0;
  }
  if (bitmap.width() != image.width || bitmap.height() != image.height ||
      !bitmap.is_active() || bitmap.depth() != depth) {
    bitmap.Create(image.width, image.height, depth, image.pixels);
  } else {
    bitmap.set_data(image.pixels);
  }
  if (indexed)
    bitmap.SetPalette(colors);
  bitmap.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  QueueTexture(bitmap);
}

void UsagePreviewView::DrawBitmapFit(gfx::Bitmap& bitmap,
                                     const std::vector<SDL_Rect>& rects,
                                     float max_scale, bool fit_height,
                                     focused_tile::ImageRect* out_rect) {
  if (!bitmap.is_active() || bitmap.width() <= 0 || !bitmap.texture()) {
    ImGui::TextDisabled("%s", tr("Rendering..."));
    return;
  }
  const auto available = ImGui::GetContentRegionAvail();
  float scale =
      std::min(max_scale, std::max(1.0f, available.x) / bitmap.width());
  if (fit_height) {
    scale = std::min(scale, std::max(1.0f, available.y) / bitmap.height());
  } else {
    scale = std::max(0.5f, scale);
  }
  const ImVec2 size(bitmap.width() * scale, bitmap.height() * scale);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Image((ImTextureID)(intptr_t)bitmap.texture(), size);
  if (out_rect != nullptr) {
    *out_rect = focused_tile::ImageRect{
        origin.x, origin.y, size.x, size.y, bitmap.width(), bitmap.height()};
  }
  auto* draw_list = ImGui::GetWindowDrawList();
  const ImU32 color = ImGui::GetColorU32(gui::GetWarningColor());
  for (const auto& r : rects) {
    draw_list->AddRect(
        ImVec2(origin.x + r.x * scale, origin.y + r.y * scale),
        ImVec2(origin.x + (r.x + r.w) * scale, origin.y + (r.y + r.h) * scale),
        color, 0.0f, 1.5f);
  }
}

void UsagePreviewView::DrawSourcePreview(bool show_controls, bool force_live) {
  source_surface_ = {};  // valid only when this call draws the image
  if (!state_ || !game_data_ || !state_->source_context ||
      state_->source_context->owner != game_data_ ||
      !state_->source_context->render_preview) {
    ImGui::TextDisabled("%s", tr("No source preview available."));
    return;
  }
  auto& source = *state_->source_context;
  if (show_controls) {
    ImGui::TextUnformatted(tr("Source preview"));
    SameLineIfFits(CheckboxWidth(tr("Live")));
    ImGui::Checkbox(tr("Live"), &live_);
    gui::AutoRegisterLastItem("checkbox", "Live source preview");
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::SmallIconButton(ICON_MD_REFRESH "##SourceRefresh")) {
      source_dirty_ = true;
      source_render_time_ = -1.0;
    }
    gui::AutoRegisterLastItem("button", "Refresh source preview");
    HOVER_HINT("Render unsaved source pixels now");
  }
  if (!source.palette_error.empty()) {
    // Never present an old image as a successfully refreshed source.
    source_dirty_ = true;
    source_render_time_ = -1.0;
    ImGui::TextWrapped("%s", source.palette_error.c_str());
    return;
  }
  const auto revision = gfx::PaletteManager::Get().ColorRevision(game_data_);
  if (rendered_source_revision_ != state_->source_context_revision ||
      source_palette_revision_ != revision) {
    if (rendered_source_revision_ != state_->source_context_revision)
      source_model_revision_.reset();
    rendered_source_revision_ = state_->source_context_revision;
    source_palette_revision_ = revision;
    source_dirty_ = true;
    source_render_time_ = -1.0;
  }
  const bool live = live_ || force_live;
  if (live && source.preview_revision) {
    const auto current = source.preview_revision();
    if (!current.ok()) {
      source_status_ = std::string(current.status().message());
      source_dirty_ = true;
      source_render_time_ = -1.0;
      ImGui::TextWrapped("%s", source_status_.c_str());
      return;
    }
    if (!source_model_revision_ || *source_model_revision_ != *current) {
      source_model_revision_ = *current;
      source_dirty_ = true;
    }
  }
  // The independent Room chooser must not invalidate the captured Source.
  const uint64_t hash =
      live ? HashWatchedSheets(/*include_room_context=*/false) : source_hash_;
  if (hash != source_hash_) {
    source_hash_ = hash;
    source_dirty_ = true;
  }
  const double now = ImGui::GetTime();
  if (source_dirty_ && (force_live || source_render_time_ < 0.0 ||
                        !ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                        now - source_render_time_ >= kMinRenderInterval)) {
    const auto rendered = source.render_preview();
    source_status_ = rendered.ok() ? std::string()
                                   : std::string(rendered.status().message());
    if (rendered.ok()) {
      if (rendered->empty())
        source_status_ = tr("Source preview is empty.");
      else
        ShowImage(source_bitmap_, *rendered);
    }
    source_dirty_ = false;
    // Rendering may refresh source caches. Sample after that work so a
    // renderer's own revision does not cause another render every frame.
    if (rendered.ok() && source.preview_revision) {
      const auto current = source.preview_revision();
      if (current.ok())
        source_model_revision_ = *current;
    }
    source_render_time_ = now;
  }
  if (!source_status_.empty()) {
    ImGui::TextWrapped("%s", source_status_.c_str());
    return;
  }
  if (!force_live) {
    DrawSharedUses();
  }
  DrawBitmapFit(source_bitmap_, {}, force_live ? 16.0f : 2.0f, true,
                &source_surface_);
}

uint64_t UsagePreviewView::SharedUsesHash(
    const usage_preview::LiveRoomContexts& rooms) const {
  uint64_t hash = kFnvOffset;
  auto add = [&](uint64_t value) {
    hash = (hash ^ value) * kFnvPrime;
  };
  add(state_->source_context_revision);
  add(state_->source_context ? state_->source_context->selected_target : 0);
  add(state_->current_sheet_id);
  add(shared_whole_pattern_);
  add(gfx::PaletteManager::Get().ColorRevision(game_data_));
  add(zelda3::CustomObjectManager::Get().asset_generation());
  for (const auto& [id, context] : rooms) {
    add(id);
    add(reinterpret_cast<uintptr_t>(context.room));
    add(context.entrance_slot);
    if (context.room && context.room->rom() == rom_ &&
        context.room->game_data() == game_data_) {
      add(context.room->composite_source_revision());
      for (const auto sheet : context.room->blocks()) {
        add(sheet);
        add(game_data_->sheet_store.Revision(sheet));
      }
    }
  }
  return hash;
}

absl::Status UsagePreviewView::ScanSharedUses(
    const usage_preview::LiveRoomContexts& rooms) {
  shared_scan_ready_ = false;
  shared_uses_.clear();
  shared_targets_.clear();
  shared_preview_room_ = -1;
  if (!rom_ || !rom_->is_loaded() || !game_data_ || !state_->SourceTarget() ||
      !state_->source_context->resolve_live_source) {
    return absl::FailedPreconditionError(
        "Reopen Edit Graphics from a live source to find shared uses.");
  }
  const auto& source = *state_->source_context;
  GraphicsEditContext fresh;
  RETURN_IF_ERROR(source.resolve_live_source(fresh));
  if (fresh.owner != game_data_ ||
      fresh.resolved.surface != source.resolved.surface ||
      fresh.resolved.id != source.resolved.id ||
      fresh.resolved.parent_id != source.resolved.parent_id) {
    return absl::FailedPreconditionError(
        "Graphics source changed; reopen Edit Graphics from the source.");
  }
  // Validate against the captured source without redirecting pending edits.
  auto validated = source;
  RETURN_IF_ERROR(UpdateGraphicsContextPalettes(validated, std::move(fresh)));
  if (shared_whole_pattern_) {
    shared_targets_ = std::move(validated.targets);
  } else {
    shared_targets_.push_back(validated.targets.at(source.selected_target));
  }
  shared_uses_ = usage_preview::FindLoadedRoomSourceUses(
      rom_, game_data_, rooms, shared_targets_);
  shared_scan_hash_ = SharedUsesHash(rooms);
  shared_scan_ready_ = true;
  return absl::OkStatus();
}

void UsagePreviewView::DrawSharedUses() {
  const bool expanded = ImGui::CollapsingHeader(
      tr("Shared uses in loaded rooms"), ImGuiTreeNodeFlags_NoAutoOpenOnLog);
  gui::AutoRegisterLastItem("header", "Shared uses in loaded rooms");
  if (!expanded)
    return;
  const auto rooms = live_rooms_provider_ ? live_rooms_provider_()
                                          : usage_preview::LiveRoomContexts{};
  if (shared_scan_ready_ && shared_scan_hash_ != SharedUsesHash(rooms)) {
    shared_scan_ready_ = false;
    shared_uses_.clear();
    shared_preview_room_ = -1;
    shared_scan_status_ =
        tr("Source or loaded rooms changed. Find shared uses again.");
  }
  if (ImGui::RadioButton(tr("Current tile##SharedScope"),
                         !shared_whole_pattern_)) {
    shared_whole_pattern_ = false;
    shared_scan_ready_ = false;
    shared_preview_room_ = -1;
  }
  gui::AutoRegisterLastItem("radio", "Shared uses current tile");
  if (ImGui::RadioButton(tr("Source pattern##SharedScope"),
                         shared_whole_pattern_)) {
    shared_whole_pattern_ = true;
    shared_scan_ready_ = false;
    shared_preview_room_ = -1;
  }
  gui::AutoRegisterLastItem("radio", "Shared uses source pattern");
  if (ImGui::Button(tr("Find shared uses"))) {
    const auto status = ScanSharedUses(rooms);
    shared_scan_status_ =
        status.ok() ? std::string() : std::string(status.message());
  }
  gui::AutoRegisterLastItem("button", "Find shared uses");
  ImGui::TextWrapped(
      "%s", tr("Loaded dungeon rooms only. Doors, layout, sprites, unloaded "
               "rooms and untraced drawing are not covered. Matches are "
               "possible uses, not a prediction of visible changes."));
  if (!shared_scan_status_.empty())
    ImGui::TextWrapped("%s", shared_scan_status_.c_str());
  if (!shared_scan_ready_)
    return;
  if (gui::SearchBox("##SharedUseFilter", shared_use_filter_,
                     sizeof(shared_use_filter_),
                     tr("Filter room ($04A), object, or pixels/palette..."))) {
    // Filtering happens immediately on the next pass.
  }
  if (shared_use_filter_[0] != '\0' &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    shared_use_filter_[0] = '\0';
  }

  struct SharedUseRow {
    int room_id = -1;
    std::string error;
    const usage_preview::SourceObjectUse* object = nullptr;
  };
  std::vector<SharedUseRow> filtered_rows;
  size_t matches = 0, filtered_matches = 0, unknown = 0, failed = 0;
  for (const auto& room : shared_uses_) {
    matches += room.objects.size();
    unknown += room.unknown_objects;
    failed += !room.error.empty();
    if (!room.error.empty() && shared_use_filter_[0] == '\0') {
      filtered_rows.push_back(SharedUseRow{room.room_id, room.error, nullptr});
    }
    for (const auto& object : room.objects) {
      if (MatchesSharedUseFilter(room.room_id, object.object_id,
                                 object.shares_pixels, object.shares_palette,
                                 shared_use_filter_)) {
        ++filtered_matches;
        filtered_rows.push_back(SharedUseRow{room.room_id, {}, &object});
      }
    }
  }
  {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ScopedTabularFont tabular_font;
    if (shared_use_filter_[0] != '\0') {
      ImGui::Text(tr("Showing %zu / %zu objects (%zu loaded rooms)"),
                  filtered_matches, matches, shared_uses_.size());
    } else {
      ImGui::Text(tr("%zu objects / %zu loaded rooms"), matches,
                  shared_uses_.size());
    }
    ImGui::TextDisabled(tr("%zu unknown objects; %zu rooms unavailable"),
                        unknown, failed);
  }
  ImGui::TextWrapped("%s", tr("Pixels = same sheet and tile. Palette = shared "
                              "source color addresses; unmapped colors are "
                              "not counted."));
  if (ImGui::TreeNodeEx(tr("Source tiles and palettes"),
                        ImGuiTreeNodeFlags_NoAutoOpenOnLog)) {
    gui::ScopedTabularFont tabular_font;
    for (const auto& target : shared_targets_) {
      ImGui::Text("Sheet $%02X / tile $%02X", target.sheet_id,
                  target.tile_index);
      if (target.writable_palette) {
        const auto& mapping = *target.writable_palette;
        ImGui::Text("Row %u, %s half", mapping.row,
                    mapping.half_offset == 8 ? "right" : "left");
        for (size_t i = 1; i < mapping.colors.size(); ++i) {
          if (const auto& address = mapping.colors[i])
            ImGui::Text("%zu: %s / %d / %d", i,
                        zelda3::PaletteAddressGroupName(address->group),
                        address->palette_index, address->color_index);
        }
      } else {
        ImGui::TextWrapped("%s", target.palette_address_limitation.c_str());
      }
    }
    ImGui::TreePop();
  }
  if (ImGui::BeginChild("##SharedUseResults",
                        ImVec2(0, 8 * ImGui::GetFontSize()),
                        ImGuiChildFlags_Borders)) {
    if (filtered_rows.empty()) {
      gui::EmptyStateOptions empty;
      empty.compact = true;
      if (shared_use_filter_[0] != '\0') {
        empty.icon = ICON_MD_FILTER_LIST_OFF;
        empty.title = tr("No matching shared uses");
        empty.detail =
            tr("No traced room or object matches the active filter.");
        empty.action_label = tr("Clear filter");
        empty.on_action = [this]() {
          shared_use_filter_[0] = '\0';
        };
      } else {
        empty.icon = ICON_MD_SEARCH_OFF;
        empty.title = tr("No traced matches in loaded rooms");
        empty.detail =
            tr("This does not establish exclusive use across unloaded rooms.");
      }
      gui::DrawEmptyState(empty);
    } else {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(filtered_rows.size()));
      while (clipper.Step()) {
        for (int row_idx = clipper.DisplayStart; row_idx < clipper.DisplayEnd;
             ++row_idx) {
          const auto& row = filtered_rows[static_cast<size_t>(row_idx)];
          gui::IdScope row_scope(row_idx);
          if (row.object == nullptr) {
            gui::ScopedTabularFont tabular_font;
            ImGui::TextColored(gui::GetWarningColor(),
                               ICON_MD_WARNING " $%03X: %s", row.room_id,
                               row.error.c_str());
            continue;
          }
          const auto& object = *row.object;
          const auto label = absl::StrFormat(
              "$%03X / object $%03X #%zu: %s%s%s", row.room_id,
              object.object_id, object.object_index,
              object.shares_pixels ? "Pixels" : "",
              object.shares_pixels && object.shares_palette ? " + " : "",
              object.shares_palette ? "Palette" : "");
          bool clicked = false;
          {
            gui::ScopedTabularFont tabular_font;
            clicked = ImGui::Selectable(
                label.c_str(),
                shared_preview_room_ == row.room_id &&
                    shared_preview_object_ == object.object_index);
          }
          if (clicked) {
            const auto live = rooms.find(row.room_id);
            const auto status =
                live == rooms.end()
                    ? absl::FailedPreconditionError("Room is no longer loaded")
                    : shared_room_preview_.Render(rom_, game_data_, row.room_id,
                                                  {}, false, live->second.room);
            shared_scan_status_ =
                status.ok() ? std::string() : std::string(status.message());
            if (status.ok()) {
              shared_preview_room_ = row.room_id;
              shared_preview_object_ = object.object_index;
              QueueTexture(shared_room_preview_.mutable_bitmap());
              shared_scan_hash_ = SharedUsesHash(rooms);
            }
          }
          gui::AutoRegisterLastItem("selectable", label);
          if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
            gui::ScopedTabularFont tabular_font;
            for (const auto& reference : object.references)
              ImGui::Text("Sheet $%02X / tile $%02X / row %d / slot %d",
                          reference.sheet, reference.tile_word & 0x3F,
                          (reference.tile_word >> 10) & 7, reference.slot);
            ImGui::EndTooltip();
          }
        }
      }
    }
  }
  ImGui::EndChild();
  if (shared_preview_room_ >= 0) {
    gui::ScopedTabularFont tabular_font;
    ImGui::Text("Room $%03X / object #%zu", shared_preview_room_,
                shared_preview_object_);
    DrawBitmapFit(
        shared_room_preview_.mutable_bitmap(),
        shared_room_preview_.ObjectRectsForObject(shared_preview_object_),
        0.5f);
  }
}

void UsagePreviewView::Draw() {
  FinishReleasedPaint();
  const bool has_rom =
      (rom_ != nullptr && rom_->is_loaded() && game_data_ != nullptr);
  const std::optional<uint64_t> active_scratch =
      state_ != nullptr ? state_->active_scratch_asset_id : std::nullopt;
  const bool has_scratch = active_scratch.has_value() &&
                           scratch_asset_provider_ &&
                           scratch_asset_provider_(*active_scratch) != nullptr;

  // Auto-switch to the Assembled tab whenever a custom/scratch asset opens or
  // becomes active so artists never stare at "No dungeon room loads this sheet".
  if (active_scratch != last_active_scratch_id_) {
    last_active_scratch_id_ = active_scratch;
    assembled_source_initialized_ = false;
    metatile_hash_ = 0;
    if (active_scratch.has_value()) {
      mode_ = Mode::kMetatile;
      request_assembled_tab_ = true;
      pose_playing_ = true;
    }
  }

  if (!has_rom && !has_scratch) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_PREVIEW;
    empty.title = tr("No usage preview");
    empty.detail = tr("Load a ROM or open a custom sheet to preview.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }

  bool source_changed = false;
  bool render_now = false;
  if (has_rom) {
    EnsureTables();
    RefreshRoomContexts();
    const auto palette_revision =
        gfx::PaletteManager::Get().ColorRevision(game_data_);
    if (palette_revision != palette_revision_) {
      palette_revision_ = palette_revision;
      dirty_ = true;
      // Cached generic renderers must reload colors too, even without a stroke.
      room_preview_.Reset();
      tile16_preview_ = usage_preview::Tile16UsagePreview{};
    }
    source_changed =
        source_context_revision_ != state_->source_context_revision;
    if (source_changed) {
      source_context_revision_ = state_->source_context_revision;
      dirty_ = true;
      last_render_time_ = -1.0;
    }
    const uint16_t sheet = state_->current_sheet_id;
    if (sheet != last_sheet_) {
      last_sheet_ = sheet;
      spritesets_for_sheet_.clear();
      for (int ss = 0; ss < static_cast<int>(game_data_->spriteset_ids.size());
           ++ss) {
        const auto slots = zelda3::SpriteSheetSlots(
            game_data_->spriteset_ids[ss], zelda3::IsUnderworldSpriteset(ss));
        // Slots 4-7 are the spriteset's own sheets; 0-3 are shared by all.
        if (std::find(slots.begin() + 4, slots.end(), sheet) != slots.end()) {
          spritesets_for_sheet_.push_back(ss);
        }
      }
      // Dungeon spritesets that a room uses come first: they have a room
      // sprite palette to preview with.
      std::stable_partition(spritesets_for_sheet_.begin(),
                            spritesets_for_sheet_.end(), [this](int ss) {
                              return std::any_of(
                                  room_gfx_.begin(), room_gfx_.end(),
                                  [ss](const auto& room) {
                                    return room.second.spriteset +
                                               zelda3::kDungeonSpritesetBase ==
                                           ss;
                                  });
                            });
      spriteset_choice_ = 0;
      configured_spriteset_ = -1;
      areas_for_sheet_.clear();
      area_choice_ = 0;
      dirty_ = true;
    }

    {
      gui::ScopedTabularFont tabular_font;
      ImGui::Text(tr("Sheet $%02X"), sheet);
    }
    SameLineIfFits(CheckboxWidth(tr("Live")));
    ImGui::Checkbox(tr("Live"), &live_);
    HOVER_HINT(
        "Re-render while you draw (at most 10 times a second, and when the "
        "stroke ends). Unsaved edits only; the ROM is not written.");
    SameLineIfFits(CheckboxWidth(tr("Pin")));
    if (ImGui::Checkbox(tr("Pin"), &pin_target_)) {
      if (pin_target_) {
        pinned_room_choice_ = room_choice_;
        pinned_spriteset_choice_ = spriteset_choice_;
        pinned_area_choice_ = area_choice_;
      }
    }
    HOVER_HINT(
        "Keep the current room / spriteset / Tile16 area when changing sheets");
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::SmallIconButton(ICON_MD_REFRESH "##UsageRefresh")) {
      dirty_ = true;
      last_render_time_ = -1.0;
      source_dirty_ = true;
      source_render_time_ = -1.0;
      metatile_hash_ = 0;
    }
    HOVER_HINT("Render now");

    if (pin_target_) {
      room_choice_ = pinned_room_choice_;
      spriteset_choice_ = pinned_spriteset_choice_;
      area_choice_ = pinned_area_choice_;
    }

    // Throttle: re-render when the watched pixels changed, no more than every
    // kMinRenderInterval, and always once the mouse is released (stroke end).
    // During an active paint stroke only hash the pinned/active target sheets —
    // wide room-context / multi-map census waits for mouse-up to avoid ImGui hits.
    const double now = ImGui::GetTime();
    const bool stroke_active = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool wide_scope = mode_ == Mode::kRoom || mode_ == Mode::kTile16;
    const uint64_t hash =
        live_ ? HashWatchedSheets(/*include_room_context=*/wide_scope &&
                                  !stroke_active && !pin_target_)
              : last_hash_;
    if (hash != last_hash_) {
      last_hash_ = hash;
      dirty_ = true;
    }
    render_now = dirty_ && (last_render_time_ < 0.0 || !stroke_active ||
                            now - last_render_time_ >= kMinRenderInterval);
    if (render_now) {
      last_render_time_ = now;
      dirty_ = false;
    }
    // Shared-use / multi-room census is expensive; invalidate only on mouse-up
    // so mid-stroke paints never trigger a wide re-scan.
    if (!stroke_active && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
        wide_scope) {
      shared_scan_ready_ = false;
      dirty_ = true;
    }
  } else {
    // Scratch/custom asset without a loaded ROM always focuses Assembled.
    mode_ = Mode::kMetatile;
  }

  if (ImGui::BeginTabBar("##UsagePreviewTabs")) {
    if (has_rom && state_->source_context &&
        state_->source_context->render_preview &&
        state_->source_context->owner == game_data_) {
      const bool select_source =
          source_changed && !has_scratch && !request_assembled_tab_;
      if (ImGui::BeginTabItem(
              tr("Source"), nullptr,
              select_source ? ImGuiTabItemFlags_SetSelected : 0)) {
        DrawSourcePreview(false);
        ImGui::EndTabItem();
      }
    }
    if (has_rom && ImGui::BeginTabItem(tr("Room"))) {
      if (mode_ != Mode::kRoom) {
        mode_ = Mode::kRoom;
        dirty_ = true;
      }
      DrawRoomContext(render_now);
      ImGui::EndTabItem();
    }
    if (has_rom && ImGui::BeginTabItem(tr("Sprite"))) {
      if (mode_ != Mode::kSprite) {
        mode_ = Mode::kSprite;
        dirty_ = true;
      }
      DrawSpriteContext(render_now, ImGui::GetIO().DeltaTime);
      ImGui::EndTabItem();
    }
    if (has_rom && ImGui::BeginTabItem(tr("Tile16"))) {
      if (mode_ != Mode::kTile16) {
        mode_ = Mode::kTile16;
        dirty_ = true;
      }
      DrawTile16Context(render_now);
      ImGui::EndTabItem();
    }
    const ImGuiTabItemFlags assembled_flags =
        request_assembled_tab_ ? ImGuiTabItemFlags_SetSelected : 0;
    const bool show_assembled = ImGui::BeginTabItem(
        absl::StrCat(tr("Assembled"), "###AssembledPreviewTab").c_str(),
        nullptr, assembled_flags);
    gui::AutoRegisterLastItem("tab", "Assembled");
    if (request_assembled_tab_) {
      request_assembled_tab_ = false;
    }
    if (show_assembled) {
      if (mode_ != Mode::kMetatile) {
        mode_ = Mode::kMetatile;
        metatile_hash_ = 0;
      }
      DrawMetatileAssembler();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  if (!status_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetWarningColor(), "%s", status_.c_str());
  }
}

void UsagePreviewView::DrawCompact() {
  if (state_->source_context && state_->source_context->render_preview &&
      state_->source_context->owner == game_data_) {
    DrawSourcePreview(false);
    return;
  }
  Draw();
}

void UsagePreviewView::DrawRoomContext(bool render_now) {
  if (rooms_for_sheet_.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_MEETING_ROOM;
    empty.title = tr("No rooms load this sheet");
    empty.detail = tr("No dungeon room loads this sheet in its blockset.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  room_choice_ = std::clamp(room_choice_, 0,
                            static_cast<int>(rooms_for_sheet_.size()) - 1);
  const int room_id = rooms_for_sheet_[room_choice_];
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Room"), 10.0f));
  {
    gui::ScopedTabularFont tabular_font;
    if (ImGui::BeginCombo(tr("Room"),
                          absl::StrFormat("$%03X", room_id).c_str())) {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rooms_for_sheet_.size()));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const bool selected = i == room_choice_;
          if (ImGui::Selectable(
                  absl::StrFormat("$%03X", rooms_for_sheet_[i]).c_str(),
                  selected)) {
            room_choice_ = i;
            dirty_ = true;
          }
        }
      }
      ImGui::EndCombo();
    }
  }
  const std::string room_count_est =
      absl::StrFormat("%zu rooms", rooms_for_sheet_.size());
  SameLineIfFits(std::max(ImGui::CalcTextSize(room_count_est.c_str()).x,
                          ImGui::CalcTextSize(tr("%zu rooms")).x));
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled(tr("%zu rooms"), rooms_for_sheet_.size());
  }
  if (ImGui::Checkbox(tr("Objects only"), &objects_only_)) {
    dirty_ = true;
  }
  HOVER_HINT("Hide the floor and layout layers; show object layers only.");
  const char* outline_full = tr("Outline objects using this sheet");
  const char* outline_label =
      CheckboxWidth(outline_full) <= ImGui::GetContentRegionAvail().x
          ? outline_full
          : tr("Outline objects");
  SameLineIfFits(CheckboxWidth(outline_label));
  ImGui::Checkbox(outline_label, &outline_objects_);

  if (render_now || room_preview_.room_id() != room_id) {
    const auto live = live_rooms_.find(room_id);
    auto* room = live == live_rooms_.end() ? nullptr : live->second.room;
    const auto status = room_preview_.Render(rom_, game_data_, room_id,
                                             Snapshot(), objects_only_, room);
    if (room)
      live_room_revisions_[room_id] = room->composite_source_revision();
    status_ = status.ok() ? std::string() : std::string(status.message());
    if (!status.ok()) {
      object_rects_.clear();
      return;
    }
    object_rects_ =
        room_preview_.ObjectRectsUsingSheet(state_->current_sheet_id);
    QueueTexture(room_preview_.mutable_bitmap());
  }
  const auto live = live_rooms_.find(room_id);
  const auto* context = live == live_rooms_.end() ? nullptr : &live->second;
  const auto blocks = room_preview_.blocks();
  const bool loads_sheet = std::find(blocks.begin(), blocks.end(),
                                     state_->current_sheet_id) != blocks.end();
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s%s",
                        usage_preview::RoomContextLabel(context).c_str(),
                        loads_sheet ? "" : " · Sheet not loaded");
  }
  if (ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
    ImGui::TextUnformatted(
        context ? context->provenance.c_str()
                : "ROM room header / default entrance (not live room edits)");
    ImGui::TextUnformatted(
        "Session sheet pixels and graphics-group assignments");
    {
      gui::ScopedTabularFont tabular_font;
      ImGui::Text(
          "%zu objects with traced references; %zu unknown/unattributed",
          object_rects_.size(), room_preview_.unknown_objects());
      ImGui::Text("BG sheets: %02X %02X %02X %02X %02X %02X %02X %02X",
                  blocks[0], blocks[1], blocks[2], blocks[3], blocks[4],
                  blocks[5], blocks[6], blocks[7]);
    }
    ImGui::TextUnformatted(
        "Object traces only; doors, layout and sprites are unscanned.");
    ImGui::TextUnformatted(
        "Loaded sheets and traced references do not prove a visible pixel "
        "change.");
    ImGui::TextUnformatted(
        "Coverage can be partial. Unknown includes covered, custom or untraced "
        "drawing.");
    int shown = 0;
    {
      gui::ScopedTabularFont tabular_font;
      for (const auto& use : room_preview_.tile_references()) {
        if (use.sheet != state_->current_sheet_id)
          continue;
        if (++shown > 12) {
          ImGui::TextDisabled("Additional traced references omitted here.");
          break;
        }
        ImGui::Text(
            "Object $%03X: slot %d, tile $%03X, palette row %d, H:%d V:%d",
            use.object_id, use.slot, use.tile_word & 0x3FF,
            (use.tile_word >> 10) & 7, (use.tile_word >> 14) & 1,
            (use.tile_word >> 15) & 1);
      }
    }
    ImGui::EndTooltip();
  }
  DrawBitmapFit(room_preview_.mutable_bitmap(),
                outline_objects_ ? object_rects_ : std::vector<SDL_Rect>{},
                2.0f);
}

void UsagePreviewView::DrawSpriteContext(bool render_now, float delta) {
  if (spritesets_for_sheet_.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_PEST_CONTROL;
    empty.title = tr("No spritesets load this sheet");
    empty.detail = tr("No spriteset loads this sheet in slots 4-7.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  ImGui::TextWrapped(
      "%s",
      tr("Assembled OAM preview: vanilla sprite tables or a loaded .zsm pose "
         "(16x24 NPC frames, H/V flips, spriteset palette row). Not a flat "
         "8x8 sheet dump."));
  spriteset_choice_ = std::clamp(
      spriteset_choice_, 0, static_cast<int>(spritesets_for_sheet_.size()) - 1);
  const int spriteset = spritesets_for_sheet_[spriteset_choice_];
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Spriteset"), 10.0f));
  {
    gui::ScopedTabularFont tabular_font;
    if (ImGui::BeginCombo(tr("Spriteset"),
                          absl::StrFormat("$%02X", spriteset).c_str())) {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(spritesets_for_sheet_.size()));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          if (ImGui::Selectable(
                  absl::StrFormat("$%02X", spritesets_for_sheet_[i]).c_str(),
                  i == spriteset_choice_)) {
            spriteset_choice_ = i;
            configured_spriteset_ = -1;
          }
        }
      }
      ImGui::EndCombo();
    }
  }

  const bool spriteset_changed = configured_spriteset_ != spriteset;
  if (spriteset_changed || sprite_palette_revision_ != palette_revision_) {
    // Palette: the first dungeon room using this spriteset (header value +
    // 0x40), else the default sprite preview rows.
    int palette_room = -1;
    for (const auto& [room_id, info] : room_gfx_) {
      if (info.SpriteRow() == spriteset) {
        palette_room = room_id;
        break;
      }
    }
    const auto status = sprite_preview_.Configure(rom_, game_data_, spriteset,
                                                  palette_room, hack_name_);
    status_ = status.ok() ? std::string() : std::string(status.message());
    if (spriteset_changed) {
      if (zsm_.has_value()) {
        sprite_preview_.SetZsm(*zsm_, zsm_animation_);
      } else {
        sprite_preview_.SetVanillaSprite(
            static_cast<uint8_t>(vanilla_sprite_id_));
      }
    }
    sprite_palette_revision_ = palette_revision_;
    configured_spriteset_ = spriteset;
    render_now = true;
  }

  ImGui::SetNextItemWidth(
      ResponsiveLabeledItemWidth(tr("Vanilla sprite"), 7.5f));
  uint8_t sprite_id = static_cast<uint8_t>(vanilla_sprite_id_);
  constexpr uint8_t kStep = 1;
  if (ImGui::InputScalar(tr("Vanilla sprite"), ImGuiDataType_U8, &sprite_id,
                         &kStep, nullptr, "%02X",
                         ImGuiInputTextFlags_CharsHexadecimal)) {
    vanilla_sprite_id_ = sprite_id;
    zsm_.reset();
    zsm_loaded_path_.clear();
    sprite_preview_.SetVanillaSprite(static_cast<uint8_t>(vanilla_sprite_id_));
    render_now = true;
  }
  const std::string sprite_name =
      zelda3::ResolveSpriteName(static_cast<uint16_t>(vanilla_sprite_id_));
  SameLineIfFits(ImGui::CalcTextSize(sprite_name.c_str()).x);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", sprite_name.c_str());
  }

  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float load_w = ButtonWidth(tr("Load"));
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const bool load_same_line =
      avail_x - load_w - style.ItemSpacing.x >= em * 5.0f;
  ImGui::SetNextItemWidth(
      load_same_line ? std::max(1.0f, avail_x - load_w - style.ItemSpacing.x)
                     : -1.0f);
  ImGui::InputTextWithHint("##ZsmPath", tr(".zsm path"), zsm_path_,
                           sizeof(zsm_path_));
  if (load_same_line) {
    ImGui::SameLine();
  }
  const bool has_zsm_path = zsm_path_[0] != '\0';
  {
    gui::DisabledScope disabled_load(!has_zsm_path);
    if (ImGui::Button(tr("Load"))) {
      zsprite::ZSprite zsm;
      const auto status = zsm.Load(zsm_path_);
      if (status.ok()) {
        zsm_ = std::move(zsm);
        zsm_loaded_path_ = zsm_path_;
        zsm_animation_ = 0;
        sprite_preview_.SetZsm(*zsm_, zsm_animation_);
        status_.clear();
      } else {
        status_ = std::string(status.message());
      }
      render_now = true;
    }
  }
  if (!has_zsm_path) {
    gui::DisabledTooltip(tr("Disabled: enter a .zsm file path first."));
  }
  if (zsm_.has_value() && !zsm_->animations.empty()) {
    zsm_animation_ = std::clamp(zsm_animation_, 0,
                                static_cast<int>(zsm_->animations.size()) - 1);
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Animation"), 12.0f));
    if (ImGui::BeginCombo(
            tr("Animation"),
            zsm_->animations[zsm_animation_].frame_name.c_str())) {
      for (int i = 0; i < static_cast<int>(zsm_->animations.size()); ++i) {
        if (ImGui::Selectable(zsm_->animations[i].frame_name.c_str(),
                              i == zsm_animation_)) {
          zsm_animation_ = i;
          sprite_preview_.SetZsm(*zsm_, zsm_animation_);
          render_now = true;
        }
      }
      ImGui::EndCombo();
    }
    if (gui::SmallIconButton(playing_ ? ICON_MD_PAUSE "##ZsmPlayPause"
                                      : ICON_MD_PLAY_ARROW "##ZsmPlayPause")) {
      playing_ = !playing_;
    }
    ImGui::SetItemTooltip("%s", playing_ ? tr("Pause") : tr("Play"));
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::SmallIconButton(ICON_MD_SKIP_PREVIOUS "##ZsmPrevFrame")) {
      playing_ = false;
      sprite_preview_.SetFrame(sprite_preview_.frame() - 1);
      render_now = true;
    }
    ImGui::SetItemTooltip("%s", tr("Previous frame"));
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::SmallIconButton(ICON_MD_SKIP_NEXT "##ZsmNextFrame")) {
      playing_ = false;
      sprite_preview_.SetFrame(sprite_preview_.frame() + 1);
      render_now = true;
    }
    ImGui::SetItemTooltip("%s", tr("Next frame"));
    const std::string frame_est =
        absl::StrFormat("Frame %d / %d", sprite_preview_.frame(),
                        sprite_preview_.frame_count());
    SameLineIfFits(std::max(ImGui::CalcTextSize(frame_est.c_str()).x,
                            ImGui::CalcTextSize(tr("Frame %d / %d")).x));
    {
      gui::ScopedTabularFont tabular_font;
      ImGui::Text(tr("Frame %d / %d"), sprite_preview_.frame(),
                  sprite_preview_.frame_count());
    }
    // Game speed: frame_speed ticks at 60 per second. Frame changes render
    // immediately; the pixel data comes from the live Arena sheets, so edits
    // show up without restarting playback.
    if (playing_ && sprite_preview_.Advance(delta)) {
      render_now = true;
    }
  } else {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "%s", tr("Vanilla sprites have one catalog pose; load a .zsm to "
                 "play its animations."));
  }

  if (render_now || !sprite_bitmap_.is_active()) {
    ShowImage(sprite_bitmap_, sprite_preview_.RenderFrame(Snapshot()));
  }
  const auto& slots = sprite_preview_.slots();
  {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled(
        tr("OAM slots: %02X %02X %02X %02X | %02X %02X %02X %02X"), slots[0],
        slots[1], slots[2], slots[3], slots[4], slots[5], slots[6], slots[7]);
  }
  DrawBitmapFit(sprite_bitmap_, {}, 4.0f);
}

void UsagePreviewView::DrawTile16Context(bool render_now) {
  const uint16_t sheet = state_->current_sheet_id;
  auto* live = live_overworld_provider_ ? live_overworld_provider_() : nullptr;
  if (live && (!live->is_loaded() || live->rom() != rom_))
    live = nullptr;
  std::vector<int> choices;
  if (live) {
    for (const auto& map : live->overworld_maps()) {
      if (!map.is_built() || map.game_data() != game_data_)
        continue;
      for (int slot = 0; slot < 8; ++slot) {
        if (map.static_graphics(slot) == sheet) {
          choices.push_back(map.index());
          break;
        }
      }
    }
    const int current = live->current_map_id();
    const auto preferred = std::find(choices.begin(), choices.end(), current);
    if (preferred != choices.end())
      std::rotate(choices.begin(), preferred, preferred + 1);
  }
  if (!areas_.has_value() && choices.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_MAP;
    empty.title = tr("Overworld areas not loaded");
    empty.detail = tr("Open an overworld area or load ROM area assignments.");
    empty.action_label = tr("Load overworld areas");
    empty.compact = true;
    if (gui::DrawEmptyState(empty)) {
      areas_ = zelda3::CollectOverworldAreaGfx(*rom_, game_data_);
      last_sheet_ = 0xFFFF;
    }
    return;
  }
  if (!areas_ && !choices.empty() &&
      ImGui::SmallButton(tr("Load other ROM areas"))) {
    areas_ = zelda3::CollectOverworldAreaGfx(*rom_, game_data_);
  }
  if (areas_) {
    for (const auto& [area, info] : *areas_) {
      if (std::find(info.static_graphics.begin(),
                    info.static_graphics.begin() + 8,
                    sheet) != info.static_graphics.begin() + 8 &&
          std::find(choices.begin(), choices.end(), area) == choices.end()) {
        choices.push_back(area);
      }
    }
  }
  if (choices != areas_for_sheet_) {
    const int previous =
        area_choice_ >= 0 &&
                area_choice_ < static_cast<int>(areas_for_sheet_.size())
            ? areas_for_sheet_[area_choice_]
            : -1;
    areas_for_sheet_ = std::move(choices);
    const auto selected =
        std::find(areas_for_sheet_.begin(), areas_for_sheet_.end(), previous);
    area_choice_ = selected == areas_for_sheet_.end()
                       ? 0
                       : static_cast<int>(selected - areas_for_sheet_.begin());
    render_now = true;
  }
  if (areas_for_sheet_.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_GRID_OFF;
    empty.title = tr("No overworld area loads this sheet");
    empty.detail =
        tr("Select an overworld graphics sheet ($00-$7F) to inspect "
           "Tile16 references.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  area_choice_ = std::clamp(area_choice_, 0,
                            static_cast<int>(areas_for_sheet_.size()) - 1);
  const int area = areas_for_sheet_[area_choice_];
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Area"), 10.0f));
  {
    gui::ScopedTabularFont tabular_font;
    if (ImGui::BeginCombo(tr("Area"), absl::StrFormat("$%02X", area).c_str())) {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(areas_for_sheet_.size()));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          if (ImGui::Selectable(
                  absl::StrFormat("$%02X", areas_for_sheet_[i]).c_str(),
                  i == area_choice_)) {
            area_choice_ = i;
            render_now = true;
          }
        }
      }
      ImGui::EndCombo();
    }
  }
  ImGui::Checkbox(tr("Follow selection"), &follow_selection_);
  HOVER_HINT("Use the 8x8 tile at the pixel editor's selection origin.");
  if (!follow_selection_ || !state_->selection.is_active) {
    const float em = EmSize();
    SameLineIfFits(LabeledControlWidth(tr("8x8 tile"), em * 6.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("8x8 tile"), 6.5f));
    if (ImGui::InputInt(tr("8x8 tile"), &tile_index_)) {
      tile_index_ = std::clamp(tile_index_, 0, 63);
      render_now = true;
    }
  }
  const int tile_index = SelectedTileIndex();

  const auto* live_map = live ? live->overworld_map(area) : nullptr;
  if (live_map &&
      (!live_map->is_built() || live_map->game_data() != game_data_))
    live_map = nullptr;
  if (live_map) {
    uint64_t hash = kFnvOffset;
    auto add = [&](uint64_t value) {
      hash = (hash ^ value) * kFnvPrime;
    };
    add(area);
    for (const auto& tile : live->tiles16())
      for (const auto& quadrant : tile.tiles_info)
        add(gfx::TileInfoToWord(quadrant));
    for (const auto id : live_map->tileset_key()) {
      add(id);
      add(game_data_->sheet_store.Revision(id));
    }
    for (const auto& color : live_map->current_palette())
      add(color.snes());
    if (!tile16_uses_live_source_ || tile16_preview_.area() != area ||
        live_tile16_hash_ != hash) {
      const auto status = tile16_preview_.ConfigureFromLive(
          *live_map, live->tiles16(), game_data_);
      status_ = status.ok() ? std::string() : std::string(status.message());
      if (!status.ok())
        return;
      tile16_uses_live_source_ = true;
      live_tile16_hash_ = hash;
      render_now = true;
    }
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", tr("Live overworld: unsaved Tile16 definitions"));
  } else {
    if (tile16_uses_live_source_ || tile16_preview_.area() != area) {
      const auto status = tile16_preview_.Configure(rom_, game_data_, area);
      status_ = status.ok() ? std::string() : std::string(status.message());
      if (!status.ok())
        return;
      tile16_uses_live_source_ = false;
      render_now = true;
    }
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s",
                        tr("ROM definitions: open this area for live edits"));
  }
  const auto tile16s = tile16_preview_.Tile16sUsingTile(sheet, tile_index);
  if (tile16s != tile16s_) {
    tile16s_ = tile16s;
    render_now = true;
  }
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::Text(tr("8x8 tile $%02X: %zu tile16s"), tile_index, tile16s_.size());
  }
  if (tile16s_.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_GRID_OFF;
    empty.title = tr("Unused 8x8 tile in this area");
    empty.detail =
        tr("No Tile16 in this overworld area references the selected tile.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  if (render_now || !tile16_bitmap_.is_active()) {
    tile16_highlights_.clear();
    ShowImage(tile16_bitmap_,
              tile16_preview_.Render(Snapshot(), tile16s_, sheet, tile_index,
                                     &tile16_highlights_));
  }
  DrawBitmapFit(tile16_bitmap_, tile16_highlights_, 4.0f);
}

void UsagePreviewView::ApplyAssembledPreset(int cols, int rows) {
  assembled_cols_ = std::clamp(cols, 1, 8);
  assembled_rows_ = std::clamp(rows, 1, 8);
  active_pose_index_ = -1;
  const int base_tile = state_ != nullptr ? SelectedTileIndex() : 0;
  AutoPopulateFromTileAnchor(base_tile % 16, base_tile / 16);
}

void UsagePreviewView::AutoPopulateFromTileAnchor(int anchor_tx,
                                                  int anchor_ty) {
  const int cols = std::clamp(assembled_cols_, 1, 8);
  const int rows = std::clamp(assembled_rows_, 1, 8);
  const int max_tx = std::max(0, 16 - cols);
  const int max_ty = std::max(0, 4 - rows);
  const int start_tx = std::clamp(anchor_tx, 0, max_tx);
  const int start_ty = std::clamp(anchor_ty, 0, max_ty);
  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      const size_t idx = static_cast<size_t>(r * cols + c);
      if (idx < metatile_slots_.size()) {
        metatile_slots_[idx] = {(start_ty + r) * 16 + (start_tx + c), false,
                                false, -1};
      }
    }
  }
  metatile_hash_ = 0;
}

void UsagePreviewView::MirrorAssembledX() {
  const int cols = std::clamp(assembled_cols_, 1, 8);
  const int rows = std::clamp(assembled_rows_, 1, 8);
  active_pose_index_ = -1;
  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols / 2; ++c) {
      const auto& src = metatile_slots_[static_cast<size_t>(r * cols + c)];
      metatile_slots_[static_cast<size_t>(r * cols + (cols - 1 - c))] = {
          src.tile, !src.h_flip, src.v_flip, src.page};
    }
  }
  metatile_hash_ = 0;
}

void UsagePreviewView::ApplyPoseFrame(const core::CustomGfxPreviewPose& pose,
                                      size_t frame_index) {
  if (pose.frames.empty()) {
    return;
  }
  active_pose_frame_ = frame_index % pose.frames.size();
  assembled_cols_ = std::clamp(pose.width_tiles, 1, 8);
  assembled_rows_ = std::clamp(pose.height_tiles, 1, 8);
  const auto& frame = pose.frames[active_pose_frame_];
  const size_t slot_count =
      static_cast<size_t>(assembled_cols_ * assembled_rows_);
  for (size_t i = 0; i < slot_count && i < metatile_slots_.size(); ++i) {
    if (i < frame.tiles.size()) {
      const auto& cell = frame.tiles[i];
      metatile_slots_[i] = {cell.tile, cell.h_flip, cell.v_flip, cell.page};
    } else {
      metatile_slots_[i] = {-1, false, false, -1};
    }
  }
  metatile_hash_ = 0;
}

void UsagePreviewView::StepPoseFrame(const core::CustomGfxPreviewPose& pose,
                                     int delta) {
  if (pose.frames.empty()) {
    return;
  }
  const int n = static_cast<int>(pose.frames.size());
  int next = (static_cast<int>(active_pose_frame_) + delta) % n;
  if (next < 0) {
    next += n;
  }
  pose_elapsed_ms_ = 0.0;
  ApplyPoseFrame(pose, static_cast<size_t>(next));
}

void UsagePreviewView::AdvancePosePlayback(
    const core::CustomGfxPreviewPose& pose, float delta_ms) {
  if (!pose_playing_ || pose.frames.size() <= 1 || delta_ms <= 0.0f) {
    return;
  }
  pose_elapsed_ms_ += static_cast<double>(delta_ms);
  const size_t current = active_pose_frame_ % pose.frames.size();
  const int duration = std::max(16, pose.frames[current].frame_ms);
  if (pose_elapsed_ms_ >= static_cast<double>(duration)) {
    pose_elapsed_ms_ =
        std::fmod(pose_elapsed_ms_, static_cast<double>(duration));
    ApplyPoseFrame(pose, (current + 1) % pose.frames.size());
  }
}

void UsagePreviewView::SyncAssembledFromContext(
    const std::optional<ActiveCustomAssetInfo>& custom_asset) {
  const uint64_t source_key =
      (state_ != nullptr && state_->active_scratch_asset_id.has_value())
          ? (0x8000000000000000ULL | *state_->active_scratch_asset_id)
          : (state_ != nullptr ? static_cast<uint64_t>(state_->current_sheet_id)
                               : 0ULL);

  uint64_t selection_hash = kFnvOffset;
  int anchor_tx = 0;
  int anchor_ty = 0;
  if (state_ != nullptr) {
    const auto& sel = state_->selection;
    selection_hash =
        (selection_hash ^ (sel.is_active ? 1ULL : 0ULL)) * kFnvPrime;
    selection_hash =
        (selection_hash ^ static_cast<uint64_t>(sel.x / 8)) * kFnvPrime;
    selection_hash =
        (selection_hash ^ static_cast<uint64_t>(sel.y / 8)) * kFnvPrime;
    selection_hash =
        (selection_hash ^ static_cast<uint64_t>(sel.width)) * kFnvPrime;
    selection_hash =
        (selection_hash ^ static_cast<uint64_t>(sel.height)) * kFnvPrime;
    const bool hl_active =
        state_->tile_highlight.active &&
        !state_->active_scratch_asset_id.has_value() &&
        state_->tile_highlight.sheet_id == state_->current_sheet_id;
    selection_hash = (selection_hash ^ (hl_active ? 1ULL : 0ULL)) * kFnvPrime;
    selection_hash = (selection_hash ^ static_cast<uint64_t>(
                                           state_->tile_highlight.tile_index)) *
                     kFnvPrime;

    if (sel.is_active) {
      anchor_tx = std::clamp(sel.x / 8, 0, 15);
      anchor_ty = std::clamp(sel.y / 8, 0, 3);
    } else if (hl_active) {
      const int idx = std::clamp(
          static_cast<int>(state_->tile_highlight.tile_index), 0, 63);
      anchor_tx = idx % 16;
      anchor_ty = idx / 16;
    } else {
      const int idx = std::clamp(tile_index_, 0, 63);
      anchor_tx = idx % 16;
      anchor_ty = idx / 16;
    }
  }

  if (!assembled_source_initialized_ ||
      source_key != last_assembled_source_key_) {
    assembled_source_initialized_ = true;
    last_assembled_source_key_ = source_key;
    last_assembled_selection_hash_ = selection_hash;
    if (custom_asset.has_value() &&
        !custom_asset->asset.preview_poses.empty()) {
      active_pose_index_ = 0;
      active_pose_frame_ = 0;
      pose_elapsed_ms_ = 0.0;
      pose_playing_ = true;
      ApplyPoseFrame(custom_asset->asset.preview_poses[0], 0);
    } else {
      active_pose_index_ = -1;
      AutoPopulateFromTileAnchor(anchor_tx, anchor_ty);
    }
    return;
  }

  if (active_pose_index_ < 0 && auto_follow_selection_ &&
      selection_hash != last_assembled_selection_hash_) {
    last_assembled_selection_hash_ = selection_hash;
    AutoPopulateFromTileAnchor(anchor_tx, anchor_ty);
  }
}

usage_preview::PreviewImage UsagePreviewView::BuildAssembledPreviewImage(
    const GraphicsScratchAsset* scratch,
    const std::optional<ActiveCustomAssetInfo>& custom_asset,
    uint64_t* out_hash) const {
  const auto to_colors = [](const std::array<uint16_t, 16>& words) {
    std::array<SDL_Color, 16> colors{};
    for (size_t i = 0; i < colors.size(); ++i) {
      const uint16_t c = words[i];
      colors[i] = {static_cast<Uint8>((c & 31) * 255 / 31),
                   static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
                   static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
                   static_cast<Uint8>(i == 0 ? 0 : 255)};
    }
    return colors;
  };
  usage_preview::PreviewImage img;
  const int cols = std::clamp(assembled_cols_, 1, 8);
  const int rows = std::clamp(assembled_rows_, 1, 8);
  const int out_w = cols * 8;
  const int out_h = rows * 8;

  std::vector<uint8_t> src_pixels;
  std::array<SDL_Color, 16> pal{};
  for (int i = 0; i < 16; ++i) {
    const Uint8 g = static_cast<Uint8>(i * 17);
    pal[i] = {g, g, g, static_cast<Uint8>(i == 0 ? 0 : 255)};
  }

  if (scratch != nullptr) {
    src_pixels = scratch->pixels;
    pal = to_colors(scratch->palette);
  } else if (state_ != nullptr) {
    const auto& sheets = gfx::Arena::Get().gfx_sheets();
    if (state_->current_sheet_id >= sheets.size() ||
        !sheets[state_->current_sheet_id].is_active()) {
      return img;
    }
    const auto& sheet_bmp = sheets[state_->current_sheet_id];
    src_pixels = sheet_bmp.vector();
    if (const auto* target = state_->SourceTarget()) {
      for (size_t i = 0; i < target->palette.size() && i < 16; ++i) {
        const auto rgb = target->palette[i].rgb();
        pal[i] = {static_cast<Uint8>(rgb.x), static_cast<Uint8>(rgb.y),
                  static_cast<Uint8>(rgb.z),
                  static_cast<Uint8>(i == 0 ? 0 : 255)};
      }
    } else if (const auto* surf_pal =
                   platform::GetSurfacePalette(sheet_bmp.surface())) {
      for (int i = 0; i < surf_pal->ncolors && i < 16; ++i) {
        pal[i] = surf_pal->colors[i];
        pal[i].a = static_cast<Uint8>(i == 0 ? 0 : 255);
      }
    }
  }
  if (src_pixels.size() < 128u * 32u) {
    return img;
  }

  uint64_t hash = kFnvOffset;
  hash = (hash ^ static_cast<uint64_t>(cols)) * kFnvPrime;
  hash = (hash ^ static_cast<uint64_t>(rows)) * kFnvPrime;
  const size_t slot_count = static_cast<size_t>(cols * rows);
  for (size_t q = 0; q < slot_count && q < metatile_slots_.size(); ++q) {
    const auto& slot = metatile_slots_[q];
    hash = (hash ^ static_cast<uint64_t>(slot.tile + 1)) * kFnvPrime;
    hash = (hash ^ static_cast<uint64_t>(slot.h_flip ? 1 : 0)) * kFnvPrime;
    hash = (hash ^ static_cast<uint64_t>(slot.v_flip ? 2 : 0)) * kFnvPrime;
    hash = (hash ^ static_cast<uint64_t>(slot.page + 1)) * kFnvPrime;
  }
  for (const auto& c : pal) {
    hash = (hash ^ c.r ^ (static_cast<uint64_t>(c.g) << 8) ^
            (static_cast<uint64_t>(c.b) << 16)) *
           kFnvPrime;
  }

  img.width = out_w;
  img.height = out_h;
  img.format = usage_preview::PreviewImage::Format::kRgba;
  img.pixels.assign(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4,
                    0);

  // Pixels and colors behind a slot. The active page when `page` is -1.
  using PageSource =
      std::pair<const std::vector<uint8_t>*, std::array<SDL_Color, 16>>;
  const auto page_source = [&](int page) -> PageSource {
    if (page < 0 || !custom_asset.has_value() ||
        static_cast<size_t>(page) == custom_asset->page_index) {
      return {&src_pixels, pal};
    }
    const size_t index = static_cast<size_t>(page);
    if (scratch != nullptr && scratch_view_ != nullptr) {
      // An open page shows its unsaved pixels, not the file on disk.
      const auto* open_page =
          scratch_view_->FindCustomSheetPage(custom_asset->asset.id, index);
      if (open_page != nullptr && open_page->pixels.size() >= 128u * 32u) {
        return {&open_page->pixels, to_colors(open_page->palette)};
      }
    }
    if (custom_preview_cache_ != nullptr &&
        index < custom_asset->asset.pages.size()) {
      const auto* cached = custom_preview_cache_->GetOrLoad(
          custom_asset->manifest, custom_asset->asset, index);
      if (cached != nullptr && cached->loaded && cached->bitmap.is_active() &&
          cached->bitmap.vector().size() >= 128u * 32u) {
        return {&cached->bitmap.vector(), to_colors(cached->palette)};
      }
    }
    return {&src_pixels, pal};
  };

  if (ShownPieceFrame(custom_asset) != nullptr) {
    const auto figure = ShownFigure(custom_asset);
    for (size_t i = figure.pieces.size(); i-- > 0;) {
      const auto& piece = figure.pieces[i];
      auto [pixels, colors] = page_source(piece.page);
      const int page = piece.page < 0 ? figure.active_page : piece.page;
      if (const auto* words = PiecePalette(custom_asset, page, piece.palette)) {
        colors = to_colors(*words);
      }
      for (int y = piece.y; y < std::min(out_h, piece.y + piece.size); ++y) {
        for (int x = piece.x; x < std::min(out_w, piece.x + piece.size); ++x) {
          const auto source = assembled_paint::PiecePixelAt(figure, i, x, y);
          if (!source.has_value()) {
            continue;
          }
          const uint8_t index =
              (*pixels)[static_cast<size_t>(source->y) * 128 + source->x] &
              0x0F;
          if (index == 0) {
            continue;
          }
          const size_t out = (static_cast<size_t>(y) * out_w + x) * 4;
          img.pixels[out + 0] = colors[index].r;
          img.pixels[out + 1] = colors[index].g;
          img.pixels[out + 2] = colors[index].b;
          img.pixels[out + 3] = 255;
        }
      }
    }
    for (const uint8_t byte : img.pixels) {
      hash = (hash ^ byte) * kFnvPrime;
    }
    if (out_hash != nullptr) {
      *out_hash = hash;
    }
    return img;
  }

  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      const size_t q = static_cast<size_t>(r * cols + c);
      if (q >= metatile_slots_.size()) {
        continue;
      }
      const auto& slot = metatile_slots_[q];
      if (slot.tile < 0 || slot.tile > 63) {
        continue;
      }
      const auto [cell_pixels, cell_pal] = page_source(slot.page);
      const int tile_x = (slot.tile % 16) * 8;
      const int tile_y = (slot.tile / 16) * 8;
      const int dst_ox = c * 8;
      const int dst_oy = r * 8;
      for (int py = 0; py < 8; ++py) {
        const int sy = tile_y + (slot.v_flip ? (7 - py) : py);
        for (int px = 0; px < 8; ++px) {
          const int sx = tile_x + (slot.h_flip ? (7 - px) : px);
          const uint8_t idx = (*cell_pixels)[sy * 128 + sx] & 0x0F;
          hash = (hash ^ idx) * kFnvPrime;
          const SDL_Color col = cell_pal[idx];
          const size_t out =
              (static_cast<size_t>(dst_oy + py) * static_cast<size_t>(out_w) +
               static_cast<size_t>(dst_ox + px)) *
              4;
          img.pixels[out + 0] = col.r;
          img.pixels[out + 1] = col.g;
          img.pixels[out + 2] = col.b;
          img.pixels[out + 3] = col.a;
        }
      }
    }
  }
  if (out_hash != nullptr) {
    *out_hash = hash;
  }
  return img;
}

void UsagePreviewView::DrawMetatileAssembler() {
  const GraphicsScratchAsset* scratch = nullptr;
  if (state_ != nullptr && state_->active_scratch_asset_id.has_value() &&
      scratch_asset_provider_) {
    scratch = scratch_asset_provider_(*state_->active_scratch_asset_id);
  }
  std::optional<ActiveCustomAssetInfo> custom_asset;
  if (scratch != nullptr && active_custom_asset_provider_) {
    custom_asset = active_custom_asset_provider_();
  }

  SyncAssembledFromContext(custom_asset);

  if (custom_asset.has_value()) {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled("Live %dx%d from Custom: %s · Page %zu/%zu (%dbpp)",
                        assembled_cols_ * 8, assembled_rows_ * 8,
                        custom_asset->asset.label.c_str(),
                        custom_asset->page_index + 1,
                        std::max<size_t>(1, custom_asset->asset.pages.size()),
                        custom_asset->asset.bpp);
  } else if (scratch != nullptr) {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled("Live %dx%d from %dbpp Scratch: %s",
                        assembled_cols_ * 8, assembled_rows_ * 8, scratch->bpp,
                        scratch->name.c_str());
  } else if (state_ != nullptr) {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled("Live %dx%d from ROM Sheet $%02X", assembled_cols_ * 8,
                        assembled_rows_ * 8, state_->current_sheet_id);
  }

  // Optional manifest preview_poses selector + Play/Pause/Step playback.
  if (custom_asset.has_value() && !custom_asset->asset.preview_poses.empty()) {
    const auto& poses = custom_asset->asset.preview_poses;
    if (active_pose_index_ >= static_cast<int>(poses.size())) {
      active_pose_index_ = 0;
      active_pose_frame_ = 0;
    }
    const char* current_pose_label =
        active_pose_index_ >= 0
            ? poses[static_cast<size_t>(active_pose_index_)].name.c_str()
            : tr("Manual Grid");
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("##AssembledPose", 9.0f));
    if (ImGui::BeginCombo("##AssembledPose", current_pose_label)) {
      if (ImGui::Selectable(tr("Manual Grid"), active_pose_index_ < 0)) {
        const auto* piece_frame = ShownPieceFrame(custom_asset);
        const bool no_grid =
            piece_frame != nullptr && piece_frame->tiles.empty();
        active_pose_index_ = -1;
        if (no_grid) {
          const int base_tile = SelectedTileIndex();
          AutoPopulateFromTileAnchor(base_tile % 16, base_tile / 16);
        }
        metatile_hash_ = 0;
      }
      for (size_t i = 0; i < poses.size(); ++i) {
        const bool selected = (active_pose_index_ == static_cast<int>(i));
        if (ImGui::Selectable(poses[i].name.c_str(), selected)) {
          active_pose_index_ = static_cast<int>(i);
          pose_elapsed_ms_ = 0.0;
          ApplyPoseFrame(poses[i], 0);
        }
      }
      ImGui::EndCombo();
    }
    gui::AutoRegisterLastItem("combo", "Assembled pose");

    if (active_pose_index_ >= 0) {
      const auto& pose = poses[static_cast<size_t>(active_pose_index_)];
      AdvancePosePlayback(pose, ImGui::GetIO().DeltaTime * 1000.0f);
      const char* play_label =
          pose_playing_ ? ICON_MD_PAUSE " Pause" : ICON_MD_PLAY_ARROW " Play";
      SameLineIfFits(ButtonWidth(play_label));
      if (ImGui::SmallButton(play_label)) {
        pose_playing_ = !pose_playing_;
      }
      gui::AutoRegisterLastItem("button", "Pose play pause");
      SameLineIfFits(ImGui::GetFrameHeight());
      if (gui::SmallIconButton(ICON_MD_SKIP_PREVIOUS "##PrevPoseFrame")) {
        pose_playing_ = false;
        StepPoseFrame(pose, -1);
      }
      gui::AutoRegisterLastItem("button", "Previous pose frame");
      SameLineIfFits(ImGui::GetFrameHeight());
      if (gui::SmallIconButton(ICON_MD_SKIP_NEXT "##NextPoseFrame")) {
        pose_playing_ = false;
        StepPoseFrame(pose, +1);
      }
      gui::AutoRegisterLastItem("button", "Next pose frame");
      const size_t fidx =
          pose.frames.empty() ? 0 : (active_pose_frame_ % pose.frames.size());
      const std::string frame_lbl =
          absl::StrFormat("F%zu/%zu", fidx + 1, pose.frames.size());
      SameLineIfFits(ImGui::CalcTextSize(frame_lbl.c_str()).x);
      {
        gui::ScopedTabularFont tabular_font;
        ImGui::TextDisabled("%s", frame_lbl.c_str());
      }
    }
  }

  // 1-click multi-size sprite/metatile presets.
  struct PresetDef {
    const char* label;
    const char* widget_name;
    int cols;
    int rows;
  };
  const PresetDef presets[] = {
      {"16x16", "Assembled preset 2x2", 2, 2},
      {"16x24", "Assembled preset 2x3", 2, 3},
      {"24x32", "Assembled preset 3x4", 3, 4},
      {"32x32", "Assembled preset 4x4", 4, 4},
  };
  for (size_t i = 0; i < std::size(presets); ++i) {
    const auto& p = presets[i];
    if (i > 0) {
      SameLineIfFits(ButtonWidth(p.label));
    }
    const bool active_preset = active_pose_index_ < 0 &&
                               assembled_cols_ == p.cols &&
                               assembled_rows_ == p.rows;
    std::optional<gui::StyleColorGuard> sel_guard;
    if (active_preset) {
      sel_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (ImGui::SmallButton(p.label)) {
      ApplyAssembledPreset(p.cols, p.rows);
    }
    gui::AutoRegisterLastItem("button", p.widget_name);
    HOVER_HINT(absl::StrFormat("Set assembled grid to %dx%d tiles (%s px)",
                               p.cols, p.rows, p.label)
                   .c_str());
  }

  // Action row: Grab / Auto-follow / Mirror X / Seams.
  if (ImGui::SmallButton("Grab")) {
    active_pose_index_ = -1;
    const int base_tile = state_ != nullptr ? SelectedTileIndex() : 0;
    AutoPopulateFromTileAnchor(base_tile % 16, base_tile / 16);
  }
  gui::AutoRegisterLastItem("button", "Grab assembled block");
  HOVER_HINT("Populate grid from the selected tile");
  SameLineIfFits(CheckboxWidth("Follow"));
  if (ImGui::Checkbox("Follow", &auto_follow_selection_)) {
    if (auto_follow_selection_) {
      active_pose_index_ = -1;
      const int base_tile = state_ != nullptr ? SelectedTileIndex() : 0;
      AutoPopulateFromTileAnchor(base_tile % 16, base_tile / 16);
    }
  }
  HOVER_HINT("Automatically update grid when selecting tiles on the canvas");
  SameLineIfFits(ButtonWidth("Mirror X"));
  const bool has_pieces = ShownPieceFrame(custom_asset) != nullptr;
  {
    gui::DisabledScope disabled_mirror(has_pieces);
    if (ImGui::SmallButton("Mirror X")) {
      MirrorAssembledX();
    }
  }
  gui::AutoRegisterLastItem("button", "Mirror assembled X");
  if (!has_pieces) {
    HOVER_HINT("Mirror left columns horizontally onto right columns");
  } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("This pose is made of pieces, not a grid."));
  }
  SameLineIfFits(CheckboxWidth("Seams"));
  ImGui::Checkbox("Seams", &metatile_show_seams_);

  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Zoom##Assembled", 7.5f));
  ImGui::SliderFloat("Zoom##Assembled", &metatile_zoom_, 3.0f, 12.0f, "%.0fx");

  const int cols = std::clamp(assembled_cols_, 1, 8);
  const int rows = std::clamp(assembled_rows_, 1, 8);
  if (!has_pieces && ImGui::CollapsingHeader(tr("Tile Slots"))) {
    const float em = EmSize();
    const float slot_input_w =
        std::min(ImGui::GetContentRegionAvail().x, em * 3.0f);
    const float slot_w =
        slot_input_w + CheckboxWidth("H") + CheckboxWidth("V") + 4.0f;
    for (int r = 0; r < rows; ++r) {
      for (int c = 0; c < cols; ++c) {
        const int idx = r * cols + c;
        if (idx >= static_cast<int>(metatile_slots_.size())) {
          break;
        }
        gui::IdScope slot_scope(idx);
        if (c > 0) {
          SameLineIfFits(slot_w);
        }
        ImGui::BeginGroup();
        ImGui::SetNextItemWidth(slot_input_w);
        if (ImGui::InputInt("##T", &metatile_slots_[idx].tile, 0, 0)) {
          metatile_slots_[idx].tile =
              std::clamp(metatile_slots_[idx].tile, -1, 63);
          active_pose_index_ = -1;
          metatile_hash_ = 0;
        }
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::Checkbox("H", &metatile_slots_[idx].h_flip)) {
          active_pose_index_ = -1;
          metatile_hash_ = 0;
        }
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::Checkbox("V", &metatile_slots_[idx].v_flip)) {
          active_pose_index_ = -1;
          metatile_hash_ = 0;
        }
        ImGui::EndGroup();
      }
    }
  }

  uint64_t hash = 0;
  const auto img = BuildAssembledPreviewImage(scratch, custom_asset, &hash);
  if (img.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("Select an active sheet to preview assembled tiles.");
    return;
  }
  if (hash != metatile_hash_ || !metatile_bitmap_.is_active() ||
      metatile_bitmap_.width() != img.width ||
      metatile_bitmap_.height() != img.height) {
    metatile_hash_ = hash;
    ShowImage(metatile_bitmap_, img);
  }
  if (!metatile_bitmap_.is_active()) {
    return;
  }

  const float max_draw_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float effective_zoom = std::min(
      metatile_zoom_,
      std::max(1.0f, max_draw_w / static_cast<float>(std::max(1, img.width))));
  const float draw_w = static_cast<float>(img.width) * effective_zoom;
  const float draw_h = static_cast<float>(img.height) * effective_zoom;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 check_light =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 check_dark = ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(theme.background));
  const ImU32 border_col =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  ImVec4 seam_vec = gui::ConvertColorToImVec4(theme.text_primary);
  seam_vec.w = 0.45f;
  const ImU32 seam_col = ImGui::ColorConvertFloat4ToU32(seam_vec);

  // Checkerboard backdrop for transparent index 0.
  const float cell = std::max(4.0f, effective_zoom);
  for (float y = 0; y < draw_h; y += cell) {
    for (float x = 0; x < draw_w; x += cell) {
      const bool light =
          ((static_cast<int>(x / cell) + static_cast<int>(y / cell)) % 2) == 0;
      dl->AddRectFilled(ImVec2(origin.x + x, origin.y + y),
                        ImVec2(origin.x + std::min(x + cell, draw_w),
                               origin.y + std::min(y + cell, draw_h)),
                        light ? check_light : check_dark);
    }
  }
  if (metatile_bitmap_.texture()) {
    gui::ScopedNearestSampling nearest_sampling(dl);
    dl->AddImage((ImTextureID)(intptr_t)metatile_bitmap_.texture(), origin,
                 ImVec2(origin.x + draw_w, origin.y + draw_h), ImVec2(0, 0),
                 ImVec2(1, 1));
  }
  if (const auto* piece_frame = ShownPieceFrame(custom_asset);
      metatile_show_seams_ && piece_frame != nullptr) {
    for (const auto& piece : piece_frame->pieces) {
      const ImVec2 min(origin.x + static_cast<float>(piece.x) * effective_zoom,
                       origin.y + static_cast<float>(piece.y) * effective_zoom);
      const float side = static_cast<float>(piece.size) * effective_zoom;
      dl->AddRect(min, ImVec2(min.x + side, min.y + side), seam_col);
    }
  } else if (metatile_show_seams_) {
    const float tile_px = 8.0f * effective_zoom;
    for (int c = 1; c < cols; ++c) {
      const float sx = origin.x + static_cast<float>(c) * tile_px;
      dl->AddLine(ImVec2(sx, origin.y), ImVec2(sx, origin.y + draw_h), seam_col,
                  1.0f);
    }
    for (int r = 1; r < rows; ++r) {
      const float sy = origin.y + static_cast<float>(r) * tile_px;
      dl->AddLine(ImVec2(origin.x, sy), ImVec2(origin.x + draw_w, sy), seam_col,
                  1.0f);
    }
  }
  dl->AddRect(origin, ImVec2(origin.x + draw_w, origin.y + draw_h), border_col,
              0.0f, 1.0f);
  if (scratch != nullptr && scratch_view_ != nullptr) {
    ImGui::InvisibleButton(
        "##AssembledPixels", ImVec2(draw_w, draw_h),
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    gui::AutoRegisterLastItem("canvas", "AssembledPixels");
    HandleAssembledPaint(*state_->active_scratch_asset_id, custom_asset, origin,
                         effective_zoom);
    return;
  }
  ImGui::Dummy(ImVec2(draw_w, draw_h));
  if (scratch == nullptr) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "%s", tr("Read-only: ROM sheet. Paint it in the Pixel Editor."));
  }
}

assembled_paint::Figure UsagePreviewView::ShownFigure(
    const std::optional<ActiveCustomAssetInfo>& custom_asset) const {
  assembled_paint::Figure figure;
  figure.cols = std::clamp(assembled_cols_, 1, 8);
  figure.rows = std::clamp(assembled_rows_, 1, 8);
  if (custom_asset.has_value()) {
    figure.active_page = static_cast<int>(custom_asset->page_index);
    figure.page_count = static_cast<int>(custom_asset->asset.pages.size());
  }
  const size_t count = std::min(metatile_slots_.size(),
                                static_cast<size_t>(figure.cols * figure.rows));
  figure.cells.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const auto& slot = metatile_slots_[i];
    figure.cells.push_back({slot.tile, slot.h_flip, slot.v_flip, slot.page});
  }
  if (const auto* frame = ShownPieceFrame(custom_asset)) {
    figure.pieces = frame->pieces;
    // Name the page's own palette, so equal palettes compare equal.
    for (auto& piece : figure.pieces) {
      if (piece.palette.empty()) {
        piece.palette =
            PagePaletteKey(custom_asset->asset,
                           piece.page < 0 ? figure.active_page : piece.page);
      }
    }
  }
  return figure;
}

const core::CustomGfxPreviewFrame* UsagePreviewView::ShownPieceFrame(
    const std::optional<ActiveCustomAssetInfo>& custom_asset) const {
  if (!custom_asset.has_value() || active_pose_index_ < 0) {
    return nullptr;
  }
  const auto& poses = custom_asset->asset.preview_poses;
  const size_t index = static_cast<size_t>(active_pose_index_);
  if (index >= poses.size() ||
      active_pose_frame_ >= poses[index].frames.size()) {
    return nullptr;
  }
  const auto& frame = poses[index].frames[active_pose_frame_];
  return frame.pieces.empty() ? nullptr : &frame;
}

const std::array<uint16_t, 16>* UsagePreviewView::PiecePalette(
    const std::optional<ActiveCustomAssetInfo>& custom_asset, int page,
    const std::string& key) const {
  if (!custom_asset.has_value()) {
    return nullptr;
  }
  const auto& asset = custom_asset->asset;
  if (key == PagePaletteKey(asset, page) && scratch_view_ != nullptr &&
      state_->active_scratch_asset_id.has_value()) {
    const auto* document = scratch_view_->AssetById(
        PageDocument(*state_->active_scratch_asset_id, custom_asset, page));
    if (document != nullptr) {
      return &document->palette;  // Includes unsaved palette edits.
    }
  }
  return custom_preview_cache_ != nullptr
             ? custom_preview_cache_->GetOrLoadPalette(custom_asset->manifest,
                                                       asset, key)
             : nullptr;
}

int UsagePreviewView::SourceColorIndex(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset,
    const assembled_paint::SourcePixel& pixel) const {
  const size_t offset = static_cast<size_t>(pixel.y) * 128 + pixel.x;
  if (const auto* asset = scratch_view_->AssetById(
          PageDocument(active_id, custom_asset, pixel.page))) {
    return offset < asset->pixels.size() ? asset->pixels[offset] : -1;
  }
  const auto* page =
      custom_preview_cache_ != nullptr && custom_asset.has_value()
          ? custom_preview_cache_->Find(custom_asset->asset.id,
                                        static_cast<size_t>(pixel.page))
          : nullptr;
  if (page == nullptr || !page->loaded ||
      offset >= page->bitmap.vector().size()) {
    return -1;
  }
  return page->bitmap.vector()[offset] & 0x0F;
}

std::optional<assembled_paint::SourcePixel> UsagePreviewView::StrokePixelAt(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset,
    const assembled_paint::Figure& figure, int x, int y) {
  const auto [it, inserted] =
      assembled_stroke_pixels_.try_emplace({x, y}, std::nullopt);
  if (inserted) {
    it->second = assembled_paint::StrokePixel(
        figure, x, y, assembled_palette_,
        [&](const assembled_paint::SourcePixel& pixel) {
          return std::max(0, SourceColorIndex(active_id, custom_asset, pixel));
        });
  }
  return it->second;
}

uint64_t UsagePreviewView::PageDocument(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset, int page) const {
  if (!custom_asset.has_value() ||
      page == static_cast<int>(custom_asset->page_index)) {
    return active_id;
  }
  const auto* asset = scratch_view_->FindCustomSheetPage(
      custom_asset->asset.id, static_cast<size_t>(page));
  return asset != nullptr ? asset->id : 0;
}

void UsagePreviewView::FinishReleasedPaint() {
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    assembled_wait_for_release_ = false;
    EndAssembledPaint();
  } else if (assembled_painting_ &&
             (state_ == nullptr ||
              state_->active_scratch_asset_id != assembled_paint_source_)) {
    EndAssembledPaint();
    assembled_wait_for_release_ = true;
  }
}

void UsagePreviewView::EndAssembledPaint() {
  if (!assembled_painting_) {
    return;
  }
  assembled_painting_ = false;
  if (scratch_view_ == nullptr || !scratch_view_->HasActiveStroke()) {
    return;
  }
  scratch_view_->EndExternalStroke();
  if (!scratch_view_->last_error().empty()) {
    assembled_paint_error_ = scratch_view_->last_error();
  }
}

bool UsagePreviewView::BeginAssembledPaint(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset,
    const assembled_paint::Figure& figure) {
  assembled_paint_error_.clear();
  pose_playing_ = false;
  // A drag can cross onto another page. Open those pages before the stroke,
  // because opening one is its own Undo step.
  if (custom_asset.has_value()) {
    for (const int page : assembled_paint::PagesUsed(figure)) {
      if (PageDocument(active_id, custom_asset, page) != 0) {
        continue;
      }
      const auto status = scratch_view_->OpenCustomSheetPage(
          custom_asset->manifest, custom_asset->asset,
          static_cast<size_t>(page));
      if (!status.ok()) {
        assembled_paint_error_ = std::string(status.message());
      }
    }
  }
  const auto status = scratch_view_->BeginExternalStroke(active_id);
  if (!status.ok()) {
    assembled_paint_error_ = std::string(status.message());
    return false;
  }
  assembled_painting_ = true;
  assembled_paint_source_ = active_id;
  assembled_stroke_pixels_.clear();
  return true;
}

void UsagePreviewView::PaintAssembledLine(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset,
    const assembled_paint::Figure& figure, int x, int y) {
  const int color = state_->current_tool == PixelTool::kEraser
                        ? 0
                        : state_->current_color_index;
  const int steps = std::max(std::abs(x - assembled_last_x_),
                             std::abs(y - assembled_last_y_));
  for (int i = 0; i <= steps; ++i) {
    const float t = steps == 0 ? 1.0f : static_cast<float>(i) / steps;
    const int px = static_cast<int>(
        std::lround(assembled_last_x_ + t * (x - assembled_last_x_)));
    const int py = static_cast<int>(
        std::lround(assembled_last_y_ + t * (y - assembled_last_y_)));
    const auto pixel = StrokePixelAt(active_id, custom_asset, figure, px, py);
    if (!pixel.has_value()) {
      continue;
    }
    const uint64_t document =
        PageDocument(active_id, custom_asset, pixel->page);
    if (document == 0) {
      if (assembled_paint_error_.empty()) {
        assembled_paint_error_ =
            absl::StrFormat("Page %d could not be opened", pixel->page + 1);
      }
      continue;
    }
    const auto status = scratch_view_->WriteExternalStrokePixel(
        document, pixel->x, pixel->y, color);
    if (!status.ok()) {
      assembled_paint_error_ = std::string(status.message());
    }
  }
  assembled_last_x_ = x;
  assembled_last_y_ = y;
}

void UsagePreviewView::DrawPieceColors(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset,
    const assembled_paint::Figure& figure) {
  const auto shown = std::find_if(
      figure.pieces.begin(), figure.pieces.end(),
      [&](const auto& piece) { return piece.palette == assembled_palette_; });
  const auto& piece =
      shown != figure.pieces.end() ? *shown : figure.pieces.front();
  assembled_palette_ = piece.palette;
  const auto* colors = PiecePalette(
      custom_asset, piece.page < 0 ? figure.active_page : piece.page,
      piece.palette);
  if (colors == nullptr) {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::StyleColorGuard color_guard(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::Text(tr("Palette %s could not be read."), piece.palette.c_str());
    return;
  }
  ImGui::Text(tr("Colors: %s palette"), piece.palette.c_str());
  const float side = std::min(ImGui::GetFrameHeight(),
                              ImGui::GetContentRegionAvail().x / 16.0f);
  gui::StyleVarGuard spacing(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 4.0f));
  for (int i = 0; i < 16; ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    gui::IdScope id(i);
    const bool allowed = scratch_view_->IsColorAllowedForAsset(active_id, i);
    {
      gui::DisabledScope disabled_color(!allowed);
      if (ImGui::ColorButton(
              "##PieceColor",
              gui::ConvertSnesColorToImVec4(
                  gfx::SnesColor((*colors)[static_cast<size_t>(i)])),
              ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
              ImVec2(side, side))) {
        state_->current_color_index = static_cast<uint8_t>(i);
      }
    }
    gui::AutoRegisterLastItem("color", absl::StrFormat("Piece color %d", i));
    if (state_->current_color_index == i) {
      ImGui::GetWindowDrawList()->AddRect(
          ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
          ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (!allowed) {
        ImGui::SetTooltip(tr("Color %d is locked in this sheet."), i);
      } else if (i == 0) {
        ImGui::SetTooltip("%s", tr("Color 0 (transparent)"));
      } else {
        ImGui::SetTooltip(tr("Color %d"), i);
      }
    }
  }
}

void UsagePreviewView::HandleAssembledPaint(
    uint64_t active_id,
    const std::optional<ActiveCustomAssetInfo>& custom_asset, ImVec2 origin,
    float zoom) {
  const auto figure = ShownFigure(custom_asset);
  const bool hovered = ImGui::IsItemHovered();
  const bool picking = state_->current_tool == PixelTool::kEyedropper;
  const ImVec2 mouse = ImGui::GetMousePos();
  const bool mouse_valid = ImGui::IsMousePosValid(&mouse);
  const int x = mouse_valid
                    ? static_cast<int>(std::floor((mouse.x - origin.x) / zoom))
                    : -1;
  const int y = mouse_valid
                    ? static_cast<int>(std::floor((mouse.y - origin.y) / zoom))
                    : -1;
  std::optional<assembled_paint::SourcePixel> pixel;
  if (hovered && assembled_painting_) {
    pixel = StrokePixelAt(active_id, custom_asset, figure, x, y);
  } else if (hovered) {
    pixel = assembled_paint::PickPixel(
        figure, x, y, [&](const assembled_paint::SourcePixel& source) {
          return std::max(0, SourceColorIndex(active_id, custom_asset, source));
        });
  }
  const auto use_piece_palette = [&] {
    if (pixel.has_value() && !figure.pieces.empty()) {
      assembled_palette_ = figure.pieces[pixel->cell].palette;
    }
  };

  // Another command can end the stroke while the button is still down.
  if (assembled_painting_ && !scratch_view_->HasActiveStroke()) {
    assembled_painting_ = false;
    assembled_wait_for_release_ = true;
  }
  const bool right_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
  if (assembled_painting_ &&
      (right_clicked || (!ImGui::GetIO().WantTextInput &&
                         ImGui::IsKeyPressed(ImGuiKey_Escape)))) {
    scratch_view_->CancelActiveStroke();
    assembled_painting_ = false;
    assembled_wait_for_release_ = true;
  } else if (hovered &&
             (right_clicked ||
              (picking && ImGui::IsMouseClicked(ImGuiMouseButton_Left)))) {
    const int index = pixel.has_value()
                          ? SourceColorIndex(active_id, custom_asset, *pixel)
                          : -1;
    if (index >= 0) {
      if (scratch_view_->IsColorAllowedForAsset(active_id, index)) {
        state_->current_color_index = static_cast<uint8_t>(index);
        use_piece_palette();
        assembled_paint_error_.clear();
      } else {
        assembled_paint_error_ =
            absl::StrFormat("Palette index %d is locked by guardrail", index);
      }
    }
  } else if (hovered && !picking && !assembled_painting_ &&
             !assembled_wait_for_release_ && pixel.has_value() &&
             ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    assembled_last_x_ = x;
    assembled_last_y_ = y;
    use_piece_palette();
    if (BeginAssembledPaint(active_id, custom_asset, figure)) {
      PaintAssembledLine(active_id, custom_asset, figure, x, y);
    }
  } else if (assembled_painting_ && mouse_valid &&
             ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
             (x != assembled_last_x_ || y != assembled_last_y_)) {
    PaintAssembledLine(active_id, custom_asset, figure, x, y);
  }

  std::string other_uses;
  if (pixel.has_value()) {
    static const std::vector<core::CustomGfxPreviewPose> kNoPoses;
    other_uses = assembled_paint::DescribeOtherUses(
        custom_asset.has_value() ? custom_asset->asset.preview_poses : kNoPoses,
        figure, *pixel, active_pose_index_, active_pose_frame_);
    auto* dl = ImGui::GetWindowDrawList();
    const ImU32 cursor_col = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 shared_col =
        ImGui::ColorConvertFloat4ToU32(gui::GetWarningColor());
    for (const auto& spot :
         assembled_paint::SpotsUsingTile(figure, pixel->page, pixel->tile)) {
      if (spot.cell == pixel->cell) {
        continue;
      }
      const float tile_px = 8.0f * zoom;
      const ImVec2 min(origin.x + static_cast<float>(spot.x) * zoom,
                       origin.y + static_cast<float>(spot.y) * zoom);
      dl->AddRect(min, ImVec2(min.x + tile_px, min.y + tile_px), shared_col,
                  0.0f, 2.0f);
    }
    const ImVec2 min(origin.x + static_cast<float>(x) * zoom,
                     origin.y + static_cast<float>(y) * zoom);
    dl->AddRect(min, ImVec2(min.x + zoom, min.y + zoom), cursor_col);
  }

  if (!figure.pieces.empty()) {
    DrawPieceColors(active_id, custom_asset, figure);
  }

  // Two reserved lines, so the image never moves under the pencil.
  const bool erasing = state_->current_tool == PixelTool::kEraser;
  const int color = erasing ? 0 : state_->current_color_index;
  const auto* asset = scratch_view_->AssetById(active_id);
  const std::array<uint16_t, 16>* colors =
      asset != nullptr ? &asset->palette : nullptr;
  std::string palette;
  if (!figure.pieces.empty()) {
    // The color this paint would show on the piece under the pointer.
    palette = pixel.has_value() ? figure.pieces[pixel->cell].palette
                                : assembled_palette_;
    colors = PiecePalette(custom_asset,
                          pixel.has_value() ? pixel->page : figure.active_page,
                          palette);
  }
  if (colors != nullptr && color < static_cast<int>(colors->size())) {
    const float side = ImGui::GetTextLineHeight();
    ImGui::ColorButton(
        "##AssembledColor",
        gui::ConvertSnesColorToImVec4(gfx::SnesColor((*colors)[color])),
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
        ImVec2(side, side));
    ImGui::SameLine();
  }
  {
    gui::ScopedTabularFont tabular_font;
    const char* tool = picking   ? tr("Eyedropper")
                       : erasing ? tr("Eraser")
                                 : tr("Pencil");
    if (pixel.has_value() && !palette.empty()) {
      ImGui::Text(tr("%s, color %d | Tile %d, %s palette"), tool, color,
                  pixel->tile, palette.c_str());
    } else if (pixel.has_value()) {
      ImGui::Text(tr("%s, color %d | Tile %d"), tool, color, pixel->tile);
    } else {
      ImGui::Text(tr("%s, color %d"), tool, color);
    }
  }
  const float message_y = ImGui::GetCursorPosY();
  {
    gui::TextWrapScope wrap_scope(0.0f);
    if (!assembled_paint_error_.empty()) {
      gui::StyleColorGuard color_guard(ImGuiCol_Text, gui::GetErrorColor());
      ImGui::TextUnformatted(assembled_paint_error_.c_str());
    } else if (pixel.has_value() &&
               !scratch_view_->CanEditPixel(
                   PageDocument(active_id, custom_asset, pixel->page), pixel->x,
                   pixel->y) &&
               PageDocument(active_id, custom_asset, pixel->page) != 0) {
      ImGui::TextDisabled("%s", tr("This tile is locked in this sheet."));
    } else if (!other_uses.empty()) {
      gui::StyleColorGuard color_guard(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::Text(tr("Also used by: %s"), other_uses.c_str());
    } else {
      ImGui::TextDisabled("%s",
                          tr("Drag to paint. Right-click picks a color."));
    }
  }
  const float reserved =
      message_y + 2.0f * ImGui::GetTextLineHeightWithSpacing();
  if (ImGui::GetCursorPosY() < reserved) {
    ImGui::Dummy(ImVec2(1.0f, reserved - ImGui::GetCursorPosY()));
  }
}

}  // namespace yaze::editor
