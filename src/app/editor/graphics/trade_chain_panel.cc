#include "app/editor/graphics/trade_chain_panel.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/hex.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

std::string ReadWholeFileIfExists(const fs::path& path, bool* exists_out) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    if (exists_out != nullptr) {
      *exists_out = false;
    }
    return {};
  }
  if (exists_out != nullptr) {
    *exists_out = true;
  }
  std::ifstream input(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(input), {}};
}

bool ParseIntOrHex(const std::string& raw, int* out) {
  if (out == nullptr) {
    return false;
  }
  std::string trimmed = raw;
  while (!trimmed.empty() &&
         (trimmed.front() == ' ' || trimmed.front() == '\t')) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() &&
         (trimmed.back() == ' ' || trimmed.back() == '\t')) {
    trimmed.pop_back();
  }
  if (trimmed.empty()) {
    return false;
  }
  if (trimmed.front() == '$') {
    return util::ParseHexString(trimmed, out);
  }
  if (trimmed.size() >= 2 && trimmed[0] == '0' &&
      (trimmed[1] == 'x' || trimmed[1] == 'X')) {
    return util::ParseHexString(trimmed, out);
  }
  errno = 0;
  char* end = nullptr;
  const long val = std::strtol(trimmed.c_str(), &end, 10);
  if (end == trimmed.c_str() || *end != '\0' || errno == ERANGE) {
    return false;
  }
  *out = static_cast<int>(val);
  return true;
}

bool ParseUint32HexOrDec(const std::string& raw, uint32_t* out) {
  if (out == nullptr) {
    return false;
  }
  std::string trimmed = raw;
  while (!trimmed.empty() &&
         (trimmed.front() == ' ' || trimmed.front() == '\t')) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() &&
         (trimmed.back() == ' ' || trimmed.back() == '\t')) {
    trimmed.pop_back();
  }
  if (trimmed.empty()) {
    return false;
  }
  if (trimmed.front() == '$' || (trimmed.size() >= 2 && trimmed[0] == '0' &&
                                 (trimmed[1] == 'x' || trimmed[1] == 'X'))) {
    return util::ParseHexString(trimmed, out);
  }
  errno = 0;
  char* end = nullptr;
  const unsigned long val = std::strtoul(trimmed.c_str(), &end, 10);
  if (end == trimmed.c_str() || *end != '\0' || errno == ERANGE) {
    return false;
  }
  *out = static_cast<uint32_t>(val);
  return true;
}

bool ParseTileIdList(const std::string& text, std::vector<int>* out,
                     std::string* error_out) {
  if (out == nullptr) {
    return false;
  }
  std::vector<int> parsed;
  std::string token;
  auto flush_token = [&]() -> bool {
    if (token.empty()) {
      return true;
    }
    int tile_id = 0;
    if (!ParseIntOrHex(token, &tile_id)) {
      if (error_out) {
        *error_out = absl::StrFormat("Invalid icon tile '%s'", token);
      }
      return false;
    }
    if (tile_id < 0 || tile_id > core::TradeChainManifest::kMaxIconTileId) {
      if (error_out) {
        *error_out =
            absl::StrFormat("Icon tile %d out of range (0..%d)", tile_id,
                            core::TradeChainManifest::kMaxIconTileId);
      }
      return false;
    }
    parsed.push_back(tile_id);
    token.clear();
    return true;
  };

  for (char ch : text) {
    if (ch == ',' || ch == ' ' || ch == '\t' || ch == ';') {
      if (!flush_token()) {
        return false;
      }
    } else {
      token.push_back(ch);
    }
  }
  if (!flush_token()) {
    return false;
  }
  if (parsed.size() > core::TradeChainManifest::kMaxIconTileCount) {
    if (error_out) {
      *error_out =
          absl::StrFormat("Too many icon tiles (%zu > %zu)", parsed.size(),
                          core::TradeChainManifest::kMaxIconTileCount);
    }
    return false;
  }
  *out = std::move(parsed);
  return true;
}

std::string FormatTileIdList(const std::vector<int>& tiles) {
  std::vector<std::string> parts;
  parts.reserve(tiles.size());
  for (int tile_id : tiles) {
    if (tile_id > 63) {
      parts.push_back(absl::StrFormat("0x%X", tile_id));
    } else {
      parts.push_back(std::to_string(tile_id));
    }
  }
  return absl::StrJoin(parts, ", ");
}

ImU32 ThemeColorU32(const gui::Color& color) {
  return ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(color));
}

ImU32 Fallback2BppShade(int color_index, int palette_bank) {
  // Derive deterministic 4-color shades from the active theme/palette bank
  // without raw color literal macros.
  const float hue = static_cast<float>((palette_bank * 45) % 360);
  const float sat = palette_bank == 0 ? 0.05f : 0.45f;
  const float lum =
      color_index == 1 ? 0.28f : (color_index == 2 ? 0.56f : 0.86f);
  const gui::Color c = gui::Color::FromHSL(hue, sat, lum, 1.0f);
  return ThemeColorU32(c);
}

void DrawTileGridFromIndexedPixels(
    ImDrawList* draw, const std::vector<uint8_t>& sheet_pixels, int sheet_width,
    int sheet_height, const std::vector<int>& tiles,
    const std::function<ImU32(uint8_t)>& color_for_idx, ImVec2 min,
    ImVec2 max) {
  if (!draw || sheet_pixels.empty() || sheet_width <= 0 || sheet_height <= 0 ||
      tiles.empty()) {
    return;
  }
  const int tiles_per_row = std::max(1, sheet_width / 8);
  const int tile_rows_in_sheet = std::max(1, sheet_height / 8);
  const int total_tiles_in_sheet = tiles_per_row * tile_rows_in_sheet;
  const int cols = tiles.size() == 1 ? 1 : (tiles.size() <= 4 ? 2 : 4);
  const int rows =
      std::max(1, static_cast<int>((tiles.size() + cols - 1) / cols));
  const float cell_w = (max.x - min.x) / static_cast<float>(cols);
  const float cell_h = (max.y - min.y) / static_cast<float>(rows);

  for (size_t idx = 0; idx < tiles.size(); ++idx) {
    const int tile_id = tiles[idx];
    if (tile_id < 0 || tile_id >= total_tiles_in_sheet) {
      continue;
    }
    const int dst_c = static_cast<int>(idx) % cols;
    const int dst_r = static_cast<int>(idx) / cols;
    const int src_tx = (tile_id % tiles_per_row) * 8;
    const int src_ty = (tile_id / tiles_per_row) * 8;
    const float ox = min.x + static_cast<float>(dst_c) * cell_w;
    const float oy = min.y + static_cast<float>(dst_r) * cell_h;
    const float px_w = cell_w / 8.0f;
    const float px_h = cell_h / 8.0f;
    for (int py = 0; py < 8; ++py) {
      const size_t row_off =
          static_cast<size_t>(src_ty + py) * static_cast<size_t>(sheet_width);
      for (int px = 0; px < 8; ++px) {
        const size_t p_off = row_off + static_cast<size_t>(src_tx + px);
        if (p_off >= sheet_pixels.size()) {
          continue;
        }
        const uint8_t color_idx = sheet_pixels[p_off];
        if (color_idx == 0) {
          continue;
        }
        draw->AddRectFilled(ImVec2(ox + static_cast<float>(px) * px_w,
                                   oy + static_cast<float>(py) * px_h),
                            ImVec2(ox + static_cast<float>(px + 1) * px_w,
                                   oy + static_cast<float>(py + 1) * px_h),
                            color_for_idx(color_idx));
      }
    }
  }
}

}  // namespace

TradeChainPanel::~TradeChainPanel() = default;

void TradeChainPanel::SetProjectGetter(ProjectGetter getter) {
  project_getter_ = std::move(getter);
  loaded_project_key_.clear();
}

void TradeChainPanel::SetCustomGfxManifest(
    std::optional<core::CustomGfxManifest> manifest) {
  custom_manifest_ = std::move(manifest);
  explicit_custom_manifest_ = custom_manifest_.has_value();
}

CustomGfxPreviewCache& TradeChainPanel::PreviewCache() {
  if (external_preview_cache_ != nullptr) {
    return *external_preview_cache_;
  }
  if (!owned_preview_cache_) {
    owned_preview_cache_ = std::make_unique<CustomGfxPreviewCache>();
  }
  return *owned_preview_cache_;
}

void TradeChainPanel::RefreshCustomManifestFromProject() {
  if (explicit_custom_manifest_) {
    return;
  }
  custom_manifest_.reset();
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project == nullptr || project->code_folder.empty()) {
    return;
  }
  auto loaded = core::CustomGfxManifest::Load(*project);
  if (loaded.ok()) {
    custom_manifest_ = std::move(*loaded);
  }
}

void TradeChainPanel::EnsureProjectContextLoaded() {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  const std::string desired_key =
      project != nullptr ? (project->filepath + "|" + project->code_folder +
                            "|" + project->graphics_sheets.custom_gfx_manifest)
                         : std::string();
  if (desired_key == loaded_project_key_) {
    return;
  }
  loaded_project_key_ = desired_key;
  RefreshCustomManifestFromProject();

  if (dirty_ || project == nullptr || project->code_folder.empty()) {
    return;
  }

  auto resolved = core::TradeChainManifest::ResolveManifestPath(*project);
  if (resolved.ok()) {
    (void)LoadFromFile(*resolved,
                       project->GetAbsolutePath(project->code_folder));
  } else {
    auto def_path = core::TradeChainManifest::DefaultManifestPath(*project);
    if (def_path.ok()) {
      manifest_path_ = *def_path;
      code_root_ = project->GetAbsolutePath(project->code_folder);
    }
  }
}

absl::Status TradeChainPanel::LoadFromFile(const fs::path& manifest_path,
                                           const fs::path& code_root) {
  const fs::path effective_root =
      code_root.empty() ? manifest_path.parent_path() : code_root;
  auto loaded =
      core::TradeChainManifest::LoadFromFile(manifest_path, effective_root);
  if (!loaded.ok()) {
    SetStatus(std::string(loaded.status().message()), true);
    return loaded.status();
  }
  bool existed = false;
  loaded_bytes_ = ReadWholeFileIfExists(manifest_path, &existed);
  if (!existed) {
    loaded_bytes_.reset();
  }
  manifest_ = std::move(*loaded);
  manifest_path_ = manifest_path;
  code_root_ = effective_root;
  raw_2bpp_cache_.clear();
  dirty_ = false;
  selected_chain_index_ = 0;
  selected_step_index_ = 0;
  ClampSelection();
  SyncInspectorBuffers(/*force=*/true);
  SetStatus(
      absl::StrFormat("Loaded %zu chain(s) from %s", manifest_->chains.size(),
                      manifest_path_.filename().string()),
      false);
  return absl::OkStatus();
}

void TradeChainPanel::SetManifest(core::TradeChainManifest manifest,
                                  const fs::path& manifest_path,
                                  const fs::path& code_root) {
  manifest_ = std::move(manifest);
  if (!manifest_path.empty()) {
    manifest_path_ = manifest_path;
    manifest_->manifest_path = manifest_path.string();
  } else if (!manifest_->manifest_path.empty()) {
    manifest_path_ = fs::path(manifest_->manifest_path);
  }
  if (!code_root.empty()) {
    code_root_ = code_root;
    manifest_->code_root = code_root.string();
  } else if (!manifest_->code_root.empty()) {
    code_root_ = fs::path(manifest_->code_root);
  }
  bool existed = false;
  if (!manifest_path_.empty()) {
    const std::string disk = ReadWholeFileIfExists(manifest_path_, &existed);
    loaded_bytes_ = existed ? std::optional<std::string>(disk) : std::nullopt;
  } else {
    loaded_bytes_.reset();
  }
  raw_2bpp_cache_.clear();
  dirty_ = false;
  selected_chain_index_ = 0;
  selected_step_index_ = 0;
  ClampSelection();
  SyncInspectorBuffers(/*force=*/true);
}

absl::Status TradeChainPanel::ReloadManifest() {
  if (manifest_path_.empty()) {
    const auto err = absl::FailedPreconditionError(
        "No trade chain manifest path configured to reload");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  return LoadFromFile(manifest_path_, code_root_);
}

absl::Status TradeChainPanel::CreateNewManifest(const fs::path& manifest_path,
                                                const fs::path& code_root) {
  const fs::path effective_root =
      code_root.empty() ? manifest_path.parent_path() : code_root;
  core::TradeChainManifest fresh;
  fresh.schema_version = core::TradeChainManifest::kSchemaVersion;
  fresh.manifest_path = manifest_path.string();
  fresh.code_root = effective_root.string();

  core::TradeChainDefinition chain;
  chain.id = "chain_alpha";
  chain.title = "Chain Alpha";
  chain.save_address = 0x7EF400;
  chain.max_steps = 8;
  chain.steps.push_back(core::TradeChainStep{
      .step_index = 1,
      .label = "step_01",
      .icon_tiles = {0, 1, 16, 17},
      .icon_palette = 0,
      .giver_sprite_id = -1,
      .giver_subtype = 0,
      .location_kind = core::TradeLocationKind::kOverworld,
      .location_id = 0,
      .dialogue_id = 0,
      .reward_item_id = -1,
  });
  fresh.chains.push_back(std::move(chain));

  SetManifest(std::move(fresh), manifest_path, effective_root);
  dirty_ = true;
  SetStatus("Created new trade chain manifest (unsaved)", false);
  return absl::OkStatus();
}

absl::Status TradeChainPanel::SaveManifest() {
  if (!manifest_.has_value()) {
    const auto err =
        absl::FailedPreconditionError("No trade chain manifest to save");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  if (manifest_path_.empty()) {
    const auto err = absl::FailedPreconditionError(
        "Specify a manifest file path before saving");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  if (!field_parse_error_.empty()) {
    const auto err = absl::InvalidArgumentError(field_parse_error_);
    SetStatus(field_parse_error_, true);
    return err;
  }

  manifest_->manifest_path = manifest_path_.string();
  if (!code_root_.empty()) {
    manifest_->code_root = code_root_.string();
  }
  const absl::Status status =
      manifest_->SaveToFile(manifest_path_, loaded_bytes_);
  if (!status.ok()) {
    SetStatus(std::string(status.message()), true);
    return status;
  }
  bool existed = false;
  const std::string saved_bytes =
      ReadWholeFileIfExists(manifest_path_, &existed);
  if (existed) {
    loaded_bytes_ = saved_bytes;
  }
  dirty_ = false;
  SetStatus("Saved trade chain manifest atomically.", false);
  return absl::OkStatus();
}

absl::Status TradeChainPanel::SaveAndSync() {
  if (dirty_ || !loaded_bytes_.has_value()) {
    RETURN_IF_ERROR(SaveManifest());
  } else if (manifest_.has_value()) {
    // Re-validate before syncing linked custom graphics.
    const absl::Status valid = manifest_->Validate();
    if (!valid.ok()) {
      SetStatus(std::string(valid.message()), true);
      return valid;
    }
  }

  std::string target_asset_id;
  if (const auto* step = SelectedStep()) {
    if (!step->icon_asset_id.empty()) {
      target_asset_id = step->icon_asset_id;
    } else if (!step->giver_asset_id.empty()) {
      target_asset_id = step->giver_asset_id;
    }
  }

  const bool should_sync =
      sync_asset_cb_ &&
      (has_pending_sync_asset_cb_ ? has_pending_sync_asset_cb_(target_asset_id)
                                  : !target_asset_id.empty());
  if (should_sync) {
    const absl::Status sync_st = sync_asset_cb_(target_asset_id);
    if (!sync_st.ok()) {
      SetStatus(std::string(sync_st.message()), true);
      return sync_st;
    }
    SetStatus("Manifest saved atomically; syncing custom graphics...", false);
    return absl::OkStatus();
  }

  SetStatus("Manifest saved atomically (graphics in sync).", false);
  return absl::OkStatus();
}

void TradeChainPanel::NotifyCustomSheetSynced(const std::string& asset_id,
                                              size_t page_index) {
  PreviewCache().InvalidatePage(asset_id, page_index);
  raw_2bpp_cache_.clear();
  SetStatus(absl::StrFormat("Synced asset %s (page %zu)", asset_id, page_index),
            false);
}

const core::TradeChainDefinition* TradeChainPanel::SelectedChain() const {
  if (!manifest_.has_value() ||
      selected_chain_index_ >= manifest_->chains.size()) {
    return nullptr;
  }
  return &manifest_->chains[selected_chain_index_];
}

core::TradeChainDefinition* TradeChainPanel::SelectedChain() {
  if (!manifest_.has_value() ||
      selected_chain_index_ >= manifest_->chains.size()) {
    return nullptr;
  }
  return &manifest_->chains[selected_chain_index_];
}

const core::TradeChainStep* TradeChainPanel::SelectedStep() const {
  const auto* chain = SelectedChain();
  if (chain == nullptr || selected_step_index_ >= chain->steps.size()) {
    return nullptr;
  }
  return &chain->steps[selected_step_index_];
}

core::TradeChainStep* TradeChainPanel::SelectedStep() {
  auto* chain = SelectedChain();
  if (chain == nullptr || selected_step_index_ >= chain->steps.size()) {
    return nullptr;
  }
  return &chain->steps[selected_step_index_];
}

void TradeChainPanel::ClampSelection() {
  if (!manifest_.has_value() || manifest_->chains.empty()) {
    selected_chain_index_ = 0;
    selected_step_index_ = 0;
    return;
  }
  if (selected_chain_index_ >= manifest_->chains.size()) {
    selected_chain_index_ = manifest_->chains.size() - 1;
  }
  const auto& steps = manifest_->chains[selected_chain_index_].steps;
  if (steps.empty()) {
    selected_step_index_ = 0;
  } else if (selected_step_index_ >= steps.size()) {
    selected_step_index_ = steps.size() - 1;
  }
}

void TradeChainPanel::SetStatus(std::string message, bool is_error) {
  status_message_ = std::move(message);
  status_is_error_ = is_error;
}

std::string TradeChainPanel::MakeUniqueChainId() const {
  int suffix = 1;
  while (true) {
    const std::string candidate = absl::StrFormat("chain_%02d", suffix++);
    const bool exists =
        manifest_.has_value() &&
        std::any_of(manifest_->chains.begin(), manifest_->chains.end(),
                    [&](const core::TradeChainDefinition& c) {
                      return c.id == candidate;
                    });
    if (!exists) {
      return candidate;
    }
  }
}

bool TradeChainPanel::AddChain(const std::string& id,
                               const std::string& title) {
  if (!manifest_.has_value()) {
    manifest_.emplace();
    manifest_->schema_version = core::TradeChainManifest::kSchemaVersion;
  }
  const std::string resolved_id = id.empty() ? MakeUniqueChainId() : id;
  if (!core::IsSafeTradeChainId(resolved_id)) {
    SetStatus("Invalid chain ID: " + resolved_id, true);
    return false;
  }
  for (const auto& existing : manifest_->chains) {
    if (existing.id == resolved_id) {
      SetStatus("Duplicate chain ID: " + resolved_id, true);
      return false;
    }
  }
  core::TradeChainDefinition chain;
  chain.id = resolved_id;
  chain.title = title.empty() ? resolved_id : title;
  chain.save_address = 0x7EF400;
  chain.max_steps = 8;
  chain.steps.push_back(core::TradeChainStep{
      .step_index = 1,
      .label = "step_01",
  });
  manifest_->chains.push_back(std::move(chain));
  selected_chain_index_ = manifest_->chains.size() - 1;
  selected_step_index_ = 0;
  dirty_ = true;
  ++inspector_sync_generation_;
  SyncInspectorBuffers(/*force=*/true);
  return true;
}

bool TradeChainPanel::SelectChain(size_t index) {
  if (!manifest_.has_value() || index >= manifest_->chains.size()) {
    return false;
  }
  selected_chain_index_ = index;
  selected_step_index_ = 0;
  ClampSelection();
  SyncInspectorBuffers(/*force=*/true);
  return true;
}

bool TradeChainPanel::SelectStep(size_t index) {
  const auto* chain = SelectedChain();
  if (chain == nullptr || index >= chain->steps.size()) {
    return false;
  }
  selected_step_index_ = index;
  SyncInspectorBuffers(/*force=*/true);
  return true;
}

bool TradeChainPanel::AddStep() {
  auto* chain = SelectedChain();
  if (chain == nullptr) {
    return false;
  }
  if (static_cast<int>(chain->steps.size()) >= chain->max_steps) {
    SetStatus(absl::StrFormat("Cannot exceed max_steps (%d)", chain->max_steps),
              true);
    return false;
  }
  int next_index = 1;
  if (!chain->steps.empty()) {
    next_index = chain->steps.back().step_index + 1;
    if (next_index > chain->max_steps) {
      // Compact existing indices if sparse slots pushed the tail past max_steps.
      core::ReindexTradeChainSteps(chain, 1);
      next_index = static_cast<int>(chain->steps.size()) + 1;
    }
  }
  core::TradeChainStep step;
  step.step_index = next_index;
  step.label = absl::StrFormat("step_%02d", next_index);
  chain->steps.push_back(std::move(step));
  selected_step_index_ = chain->steps.size() - 1;
  dirty_ = true;
  ++inspector_sync_generation_;
  SyncInspectorBuffers(/*force=*/true);
  return true;
}

bool TradeChainPanel::RemoveSelectedStep() {
  auto* chain = SelectedChain();
  if (chain == nullptr || selected_step_index_ >= chain->steps.size()) {
    return false;
  }
  chain->steps.erase(chain->steps.begin() +
                     static_cast<ptrdiff_t>(selected_step_index_));
  ClampSelection();
  dirty_ = true;
  ++inspector_sync_generation_;
  SyncInspectorBuffers(/*force=*/true);
  return true;
}

bool TradeChainPanel::MoveSelectedStep(int delta) {
  auto* chain = SelectedChain();
  if (chain == nullptr || selected_step_index_ >= chain->steps.size()) {
    return false;
  }
  const int target = static_cast<int>(selected_step_index_) + delta;
  if (target < 0 || target >= static_cast<int>(chain->steps.size())) {
    return false;
  }
  if (!core::SwapTradeChainSteps(chain, selected_step_index_,
                                 static_cast<size_t>(target))) {
    return false;
  }
  selected_step_index_ = static_cast<size_t>(target);
  dirty_ = true;
  ++inspector_sync_generation_;
  SyncInspectorBuffers(/*force=*/true);
  return true;
}

absl::Status TradeChainPanel::EditSelectedIconInPixelEditor() {
  const auto* step = SelectedStep();
  if (step == nullptr) {
    const auto err = absl::FailedPreconditionError("Select a trade step first");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  if (!open_icon_cb_) {
    const auto err =
        absl::FailedPreconditionError("Pixel Editor callback is unavailable");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  size_t page_index = 0;
  if (!step->icon_tiles.empty() && step->icon_tiles[0] >= 64) {
    page_index = static_cast<size_t>(step->icon_tiles[0] / 64);
  }
  const absl::Status status =
      open_icon_cb_(step->icon_asset_id, step->icon_source, page_index);
  if (!status.ok()) {
    SetStatus(std::string(status.message()), true);
    return status;
  }
  SetStatus("Opened step icon in Pixel Editor.", false);
  return absl::OkStatus();
}

absl::Status TradeChainPanel::PreviewSelectedSprite() {
  const auto* step = SelectedStep();
  if (step == nullptr) {
    const auto err = absl::FailedPreconditionError("Select a trade step first");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  if (!preview_sprite_cb_) {
    const auto err =
        absl::FailedPreconditionError("Sprite preview callback is unavailable");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  const absl::Status status = preview_sprite_cb_(
      step->giver_sprite_id, step->giver_subtype, step->giver_asset_id);
  if (!status.ok()) {
    SetStatus(std::string(status.message()), true);
    return status;
  }
  SetStatus("Focused sprite preview in Assembled view.", false);
  return absl::OkStatus();
}

absl::Status TradeChainPanel::JumpToSelectedLocation() {
  const auto* step = SelectedStep();
  if (step == nullptr) {
    const auto err = absl::FailedPreconditionError("Select a trade step first");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  if (!location_jump_cb_) {
    const auto err =
        absl::FailedPreconditionError("Location jump callback is unavailable");
    SetStatus(std::string(err.message()), true);
    return err;
  }
  const absl::Status status =
      location_jump_cb_(step->location_kind, step->location_id);
  if (!status.ok()) {
    SetStatus(std::string(status.message()), true);
    return status;
  }
  SetStatus(
      absl::StrFormat("Jumped to %s 0x%X.",
                      core::TradeLocationKindToString(step->location_kind),
                      step->location_id),
      false);
  return absl::OkStatus();
}

void TradeChainPanel::SyncInspectorBuffers(bool force) {
  if (!force && buffered_chain_index_ == selected_chain_index_ &&
      buffered_step_index_ == selected_step_index_ &&
      buffered_generation_ == inspector_sync_generation_) {
    return;
  }
  buffered_chain_index_ = selected_chain_index_;
  buffered_step_index_ = selected_step_index_;
  buffered_generation_ = inspector_sync_generation_;
  field_parse_error_.clear();

  if (const auto* chain = SelectedChain()) {
    save_address_buf_ = absl::StrFormat("0x%06X", chain->save_address);
  } else {
    save_address_buf_.clear();
  }

  if (const auto* step = SelectedStep()) {
    icon_tiles_buf_ = FormatTileIdList(step->icon_tiles);
    giver_sprite_buf_ = step->giver_sprite_id < 0
                            ? "-1"
                            : absl::StrFormat("0x%02X", step->giver_sprite_id);
    giver_subtype_buf_ = absl::StrFormat("0x%02X", step->giver_subtype);
    location_id_buf_ =
        step->location_kind == core::TradeLocationKind::kOverworld
            ? absl::StrFormat("0x%02X", step->location_id)
            : absl::StrFormat("0x%03X", step->location_id);
    dialogue_id_buf_ = step->dialogue_id < 0
                           ? "-1"
                           : absl::StrFormat("0x%04X", step->dialogue_id);
    reward_item_buf_ = step->reward_item_id < 0
                           ? "-1"
                           : absl::StrFormat("0x%02X", step->reward_item_id);
  } else {
    icon_tiles_buf_.clear();
    giver_sprite_buf_.clear();
    giver_subtype_buf_.clear();
    location_id_buf_.clear();
    dialogue_id_buf_.clear();
    reward_item_buf_.clear();
  }
}

const TradeChainPanel::Raw2BppPreview* TradeChainPanel::GetOrLoadRaw2BppPreview(
    const std::string& icon_source) {
  if (icon_source.empty()) {
    return nullptr;
  }
  if (auto it = raw_2bpp_cache_.find(icon_source);
      it != raw_2bpp_cache_.end()) {
    return &it->second;
  }
  Raw2BppPreview entry;
  const fs::path root =
      code_root_.empty() ? manifest_path_.parent_path() : code_root_;
  auto resolved = core::ResolveTradeChainAssetPath(root, icon_source);
  if (!resolved.ok()) {
    entry.failed = true;
    return &raw_2bpp_cache_.emplace(icon_source, std::move(entry))
                .first->second;
  }
  std::error_code ec;
  if (!fs::is_regular_file(*resolved, ec) || ec) {
    entry.failed = true;
    return &raw_2bpp_cache_.emplace(icon_source, std::move(entry))
                .first->second;
  }
  std::ifstream input(*resolved, std::ios::binary);
  std::vector<uint8_t> raw_bytes(std::istreambuf_iterator<char>(input), {});
  // Pad short 2BPP icon clips up to a clean 16-byte tile multiple and keep
  // row width at 16 tiles (128px) when >= 16 tiles, else 1 tile row.
  const size_t tile_count = raw_bytes.size() / 16;
  if (tile_count == 0) {
    entry.failed = true;
    return &raw_2bpp_cache_.emplace(icon_source, std::move(entry))
                .first->second;
  }
  raw_bytes.resize(tile_count * 16);
  const int tiles_per_row =
      tile_count >= 16 ? 16 : static_cast<int>(tile_count);
  auto decoded = zelda3::DecodePlanarSnesGraphics(raw_bytes, 2, tiles_per_row);
  if (!decoded.ok()) {
    entry.failed = true;
    return &raw_2bpp_cache_.emplace(icon_source, std::move(entry))
                .first->second;
  }
  entry.pixels = std::move(decoded->pixels);
  entry.width = decoded->width;
  entry.height = decoded->height;
  entry.loaded = true;
  return &raw_2bpp_cache_.emplace(icon_source, std::move(entry)).first->second;
}

void TradeChainPanel::DrawStepThumbnail(ImDrawList* draw,
                                        const core::TradeChainStep& step,
                                        ImVec2 min, ImVec2 max) {
  DrawCheckerboardBackdrop(draw, min, max, 4.0f);
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // 1. CustomGfxManifest + CustomGfxPreviewCache path when icon_asset_id matches.
  if (!step.icon_asset_id.empty() && custom_manifest_.has_value()) {
    for (const auto& asset : custom_manifest_->assets) {
      if (asset.id == step.icon_asset_id) {
        if (step.icon_tiles.empty()) {
          const auto* preview =
              PreviewCache().GetOrLoad(*custom_manifest_, asset, 0);
          DrawCustomPageThumbnail(draw, preview, min, max, false);
          return;
        }
        const size_t page_idx =
            (step.icon_tiles[0] >= 64 &&
             static_cast<size_t>(step.icon_tiles[0] / 64) < asset.pages.size())
                ? static_cast<size_t>(step.icon_tiles[0] / 64)
                : 0;
        const auto* preview =
            PreviewCache().GetOrLoad(*custom_manifest_, asset, page_idx);
        if (preview != nullptr && preview->loaded && !preview->failed &&
            !preview->pixels.empty()) {
          std::vector<int> local_tiles;
          local_tiles.reserve(step.icon_tiles.size());
          for (int tile_id : step.icon_tiles) {
            local_tiles.push_back(tile_id % 64);
          }
          DrawTileGridFromIndexedPixels(
              draw, preview->pixels, preview->width, preview->height,
              local_tiles,
              [&](uint8_t color_idx) {
                return Bgr555ToImU32(preview->palette[color_idx & 0x0F], 255);
              },
              min, max);
          return;
        }
        break;
      }
    }
  }

  // 2. Direct .2bpp file fallback under code_root.
  if (!step.icon_source.empty()) {
    if (const auto* raw = GetOrLoadRaw2BppPreview(step.icon_source);
        raw != nullptr && raw->loaded && !raw->failed) {
      std::vector<int> tiles = step.icon_tiles;
      if (tiles.empty()) {
        const int max_tiles =
            std::min(4, (raw->width / 8) * std::max(1, raw->height / 8));
        for (int t = 0; t < max_tiles; ++t) {
          tiles.push_back(t);
        }
      }
      DrawTileGridFromIndexedPixels(
          draw, raw->pixels, raw->width, raw->height, tiles,
          [&](uint8_t color_idx) {
            return Fallback2BppShade(color_idx & 0x03, step.icon_palette);
          },
          min, max);
      return;
    }
  }

  // 3. Clean placeholder badge when no binary sheet exists yet.
  const std::string badge =
      step.icon_tiles.empty() ? absl::StrFormat("P%d", step.icon_palette)
                              : absl::StrFormat("#%X", step.icon_tiles.front());
  const ImVec2 sz = ImGui::CalcTextSize(badge.c_str());
  draw->AddText(ImVec2(min.x + (max.x - min.x - sz.x) * 0.5f,
                       min.y + (max.y - min.y - sz.y) * 0.5f),
                ThemeColorU32(theme.text_secondary), badge.c_str());
}

void TradeChainPanel::DrawHeaderToolbar() {
  if (ImGui::Button(ICON_MD_ADD " Chain##AddTradeChain")) {
    AddChain();
  }
  gui::AutoRegisterLastItem("button", "Add Trade Chain");
  HOVER_HINT("Add a new trade/item progression chain");

  ImGui::SameLine();
  {
    gui::DisabledScope dis(!manifest_.has_value() || manifest_path_.empty());
    if (ImGui::Button(ICON_MD_SAVE " Save Manifest##SaveTradeManifest")) {
      (void)SaveManifest();
    }
    gui::AutoRegisterLastItem("button", "Save Trade Manifest");
    HOVER_HINT("Validate and atomically save the trade chain manifest");
  }

  const auto sync_snap =
      sync_snapshot_getter_ ? sync_snapshot_getter_() : std::nullopt;
  const bool sync_running = sync_snap.has_value() && sync_snap->running;

  ImGui::SameLine();
  {
    gui::DisabledScope dis(!manifest_.has_value() || manifest_path_.empty() ||
                           sync_running);
    gui::StyleColorGuard primary_btn(ImGuiCol_Button, gui::GetPrimaryVec4());
    if (ImGui::Button(ICON_MD_SYNC " Save & Sync##SaveSyncTradeManifest")) {
      (void)SaveAndSync();
    }
    gui::AutoRegisterLastItem("button", "Save and Sync Trade Chain");
    HOVER_HINT("Atomically save the manifest and sync linked custom graphics");
  }

  if (sync_running && sync_cancel_cb_) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_STOP "##CancelTradeSync")) {
      sync_cancel_cb_();
    }
    HOVER_HINT("Cancel running graphics sync");
  }

  ImGui::SameLine();
  {
    gui::DisabledScope dis(manifest_path_.empty());
    if (ImGui::Button(ICON_MD_REFRESH " Reload##ReloadTradeManifest")) {
      (void)ReloadManifest();
    }
    gui::AutoRegisterLastItem("button", "Reload Trade Manifest");
  }

  if (dirty_) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), "* Unsaved");
  }

  if (!manifest_path_.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", manifest_path_.filename().string().c_str());
  }

  if (!manifest_.has_value() || manifest_->chains.empty()) {
    return;
  }

  const auto& active = manifest_->chains[selected_chain_index_];
  const std::string preview_label =
      absl::StrFormat("%s (%s)", active.title, active.id);
  {
    gui::ItemWidthScope width_scope(260.0f);
    if (ImGui::BeginCombo("Chain##TradeChainSelect", preview_label.c_str())) {
      for (size_t i = 0; i < manifest_->chains.size(); ++i) {
        const auto& c = manifest_->chains[i];
        const std::string label = absl::StrFormat("%s (%s)", c.title, c.id);
        const bool selected = (i == selected_chain_index_);
        if (ImGui::Selectable(label.c_str(), selected)) {
          SelectChain(i);
        }
      }
      ImGui::EndCombo();
    }
    gui::AutoRegisterLastItem("combo", "Trade Chain Selector");
  }

  if (sync_snap.has_value() && sync_snap->started) {
    ImGui::SameLine();
    if (sync_snap->running) {
      ImGui::TextColored(gui::GetInfoColor(), "Syncing...");
    } else if (sync_snap->finished) {
      if (sync_snap->status.ok() && sync_snap->exit_code == 0) {
        ImGui::TextColored(gui::GetSuccessColor(),
                           ICON_MD_CHECK_CIRCLE " Synced");
      } else {
        const std::string err =
            sync_error_getter_ ? sync_error_getter_() : sync_snap->output;
        ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR " Sync error");
        if (ImGui::IsItemHovered() && !err.empty()) {
          ImGui::SetTooltip("%s", err.c_str());
        }
      }
    }
  }
}

void TradeChainPanel::DrawChainMetadataRow(core::TradeChainDefinition& chain) {
  {
    gui::ItemWidthScope w(180.0f);
    if (ImGui::InputText("Title##ChainTitle", &chain.title)) {
      dirty_ = true;
    }
  }
  ImGui::SameLine();
  {
    gui::ItemWidthScope w(110.0f);
    if (ImGui::InputText("Save Addr##ChainAddr", &save_address_buf_)) {
      uint32_t parsed = 0;
      if (ParseUint32HexOrDec(save_address_buf_, &parsed) &&
          parsed <= core::TradeChainManifest::kMaxSaveAddress) {
        chain.save_address = parsed;
        field_parse_error_.clear();
        dirty_ = true;
      } else {
        field_parse_error_ = "Invalid save_address (expected 24-bit hex/int)";
      }
    }
  }
  ImGui::SameLine();
  {
    gui::ItemWidthScope w(90.0f);
    int max_steps = chain.max_steps;
    if (ImGui::InputInt("Max Steps##ChainMax", &max_steps, 1, 5)) {
      chain.max_steps =
          std::clamp(max_steps,
                     std::max(core::TradeChainManifest::kMinMaxSteps,
                              static_cast<int>(chain.steps.size())),
                     core::TradeChainManifest::kMaxMaxSteps);
      dirty_ = true;
    }
  }
}

void TradeChainPanel::DrawChainStrip(core::TradeChainDefinition& chain) {
  if (ImGui::Button(ICON_MD_ADD " Add Step##AddTradeStep")) {
    AddStep();
  }
  gui::AutoRegisterLastItem("button", "Add Trade Step");

  ImGui::SameLine();
  {
    gui::DisabledScope dis(chain.steps.empty() ||
                           selected_step_index_ >= chain.steps.size());
    if (ImGui::Button(ICON_MD_DELETE " Remove Step##RemoveTradeStep")) {
      RemoveSelectedStep();
    }
    gui::AutoRegisterLastItem("button", "Remove Trade Step");
  }

  ImGui::SameLine();
  {
    gui::DisabledScope dis(chain.steps.size() <= 1 ||
                           selected_step_index_ == 0);
    if (ImGui::Button(ICON_MD_ARROW_BACK " Move Up##MoveTradeStepUp")) {
      MoveSelectedStep(-1);
    }
    gui::AutoRegisterLastItem("button", "Move Step Up");
    HOVER_HINT("Move selected step earlier in the chain");
  }

  ImGui::SameLine();
  {
    gui::DisabledScope dis(chain.steps.size() <= 1 ||
                           selected_step_index_ + 1 >= chain.steps.size());
    if (ImGui::Button("Move Down " ICON_MD_ARROW_FORWARD
                      "##MoveTradeStepDown")) {
      MoveSelectedStep(1);
    }
    gui::AutoRegisterLastItem("button", "Move Step Down");
    HOVER_HINT("Move selected step later in the chain");
  }

  if (ImGui::BeginChild("##TradeChainStripScroll", ImVec2(0.0f, 114.0f),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    auto* dl = ImGui::GetWindowDrawList();
    const float card_w = 108.0f;
    const float card_h = 84.0f;

    if (chain.steps.empty()) {
      ImGui::TextDisabled("No steps in this chain. Click Add Step to begin.");
    }

    for (size_t i = 0; i < chain.steps.size(); ++i) {
      gui::IdScope step_scope(static_cast<int>(i));
      if (i > 0) {
        ImGui::SameLine();
      }
      const auto& step = chain.steps[i];
      const bool selected = (i == selected_step_index_);

      const ImVec2 origin = ImGui::GetCursorScreenPos();
      const ImVec2 card_max(origin.x + card_w, origin.y + card_h);
      if (ImGui::InvisibleButton("##StepCard", ImVec2(card_w, card_h))) {
        SelectStep(i);
      }
      gui::AutoRegisterLastItem("button", absl::StrFormat("Trade step %zu", i));

      const bool hovered = ImGui::IsItemHovered();
      const ImU32 bg_col = ThemeColorU32(
          selected ? theme.primary.WithAlpha(0.22f)
                   : (hovered ? theme.surface.Lighter(0.06f) : theme.surface));
      const ImU32 border_col =
          ThemeColorU32(selected ? theme.primary : theme.border);
      dl->AddRectFilled(origin, card_max, bg_col, 4.0f);
      dl->AddRect(origin, card_max, border_col, 4.0f, selected ? 2.0f : 1.0f);

      const std::string header = absl::StrFormat("Step %d", step.step_index);
      dl->AddText(ImVec2(origin.x + 6.0f, origin.y + 4.0f),
                  ThemeColorU32(theme.text_secondary), header.c_str());

      const float thumb_size = 32.0f;
      const ImVec2 thumb_min(origin.x + (card_w - thumb_size) * 0.5f,
                             origin.y + 22.0f);
      const ImVec2 thumb_max(thumb_min.x + thumb_size,
                             thumb_min.y + thumb_size);
      DrawStepThumbnail(dl, step, thumb_min, thumb_max);
      dl->AddRect(thumb_min, thumb_max, ThemeColorU32(theme.border));

      const std::string banner = core::FormatTradeChainMenuBanner(step.label);
      const ImVec2 banner_sz = ImGui::CalcTextSize(banner.c_str());
      const float text_x =
          origin.x + std::max(4.0f, (card_w - banner_sz.x) * 0.5f);
      dl->PushClipRect(ImVec2(origin.x + 3.0f, origin.y + 58.0f),
                       ImVec2(card_max.x - 3.0f, card_max.y - 2.0f), true);
      dl->AddText(ImVec2(text_x, origin.y + 60.0f),
                  ThemeColorU32(theme.text_primary), banner.c_str());
      dl->PopClipRect();

      // Connector arrow after each step.
      ImGui::SameLine();
      const ImVec2 arrow_pos = ImGui::GetCursorScreenPos();
      dl->AddText(ImVec2(arrow_pos.x, origin.y + card_h * 0.5f - 8.0f),
                  ThemeColorU32(theme.text_secondary), ICON_MD_ARROW_FORWARD);
      ImGui::Dummy(ImVec2(18.0f, card_h));
    }

    if (!chain.steps.empty()) {
      ImGui::SameLine();
      const auto& last = chain.steps.back();
      const ImVec2 origin = ImGui::GetCursorScreenPos();
      const ImVec2 reward_max(origin.x + 88.0f, origin.y + card_h);
      dl->AddRectFilled(origin, reward_max,
                        ThemeColorU32(theme.success.WithAlpha(0.16f)), 4.0f);
      dl->AddRect(origin, reward_max, ThemeColorU32(theme.success), 4.0f);
      dl->AddText(ImVec2(origin.x + 8.0f, origin.y + 10.0f),
                  ThemeColorU32(theme.success), "Reward");
      const std::string reward_text =
          last.reward_item_id >= 0
              ? absl::StrFormat("Item $%02X", last.reward_item_id)
              : "None";
      dl->AddText(ImVec2(origin.x + 8.0f, origin.y + 36.0f),
                  ThemeColorU32(theme.text_primary), reward_text.c_str());
      ImGui::Dummy(ImVec2(88.0f, card_h));
    }
  }
  ImGui::EndChild();
}

void TradeChainPanel::DrawStepInspector(core::TradeChainDefinition& chain,
                                        core::TradeChainStep& step) {
  SyncInspectorBuffers();

  if (ImGui::BeginChild("##TradeStepInspector", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders)) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

    if (ImGui::BeginTable("##TradeStepInspectorCols", 2,
                          ImGuiTableFlags_SizingStretchSame |
                              ImGuiTableFlags_BordersInnerV)) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);

      ImGui::TextDisabled("Step Identity & Menu Banner");
      {
        gui::ItemWidthScope w(100.0f);
        if (ImGui::InputInt("Step Index##StepIdx", &step.step_index, 1, 1)) {
          step.step_index = std::clamp(step.step_index, 0, chain.max_steps);
          dirty_ = true;
        }
      }
      if (ImGui::InputText("Label##StepLabel", &step.label)) {
        dirty_ = true;
      }

      // 14-char menu banner preview
      const std::string banner = core::FormatTradeChainMenuBanner(step.label);
      const size_t raw_len = step.label.size();
      const bool fits_banner =
          raw_len <= core::TradeChainManifest::kMenuBannerMaxChars;
      ImGui::TextDisabled("Menu Banner (14):");
      ImGui::SameLine();
      ImGui::TextColored(
          fits_banner ? gui::GetSuccessColor() : gui::GetWarningColor(),
          "[%-14s] (%zu/%zu)", banner.c_str(), raw_len,
          core::TradeChainManifest::kMenuBannerMaxChars);

      ImGui::Separator();
      ImGui::TextDisabled("2BPP Icon");

      // Large preview swatch beside icon controls
      const ImVec2 preview_origin = ImGui::GetCursorScreenPos();
      const float preview_sz = 48.0f;
      const ImVec2 preview_max(preview_origin.x + preview_sz,
                               preview_origin.y + preview_sz);
      DrawStepThumbnail(ImGui::GetWindowDrawList(), step, preview_origin,
                        preview_max);
      ImGui::GetWindowDrawList()->AddRect(preview_origin, preview_max,
                                          ThemeColorU32(theme.border));
      ImGui::Dummy(ImVec2(preview_sz, preview_sz));
      ImGui::SameLine();
      ImGui::BeginGroup();
      if (ImGui::Button(ICON_MD_BRUSH " Edit Icon in Pixel Editor")) {
        (void)EditSelectedIconInPixelEditor();
      }
      gui::AutoRegisterLastItem("button", "Edit Icon in Pixel Editor");
      HOVER_HINT("Open this step's 2BPP icon sheet in Pixel Editor");
      ImGui::EndGroup();

      if (ImGui::InputText("Icon Asset ID##IconAssetId", &step.icon_asset_id)) {
        dirty_ = true;
      }
      if (custom_manifest_.has_value() && !custom_manifest_->assets.empty()) {
        ImGui::SameLine();
        if (ImGui::BeginCombo("##PickIconAsset", "...")) {
          for (const auto& asset : custom_manifest_->assets) {
            const bool is_sel = (asset.id == step.icon_asset_id);
            if (ImGui::Selectable(asset.id.c_str(), is_sel)) {
              step.icon_asset_id = asset.id;
              dirty_ = true;
            }
          }
          ImGui::EndCombo();
        }
      }

      if (ImGui::InputText("Icon Source (.2bpp)##IconSrc", &step.icon_source)) {
        raw_2bpp_cache_.erase(step.icon_source);
        dirty_ = true;
      }

      if (ImGui::InputText("Icon Tiles##IconTiles", &icon_tiles_buf_)) {
        std::vector<int> parsed_tiles;
        std::string parse_err;
        if (ParseTileIdList(icon_tiles_buf_, &parsed_tiles, &parse_err)) {
          step.icon_tiles = std::move(parsed_tiles);
          field_parse_error_.clear();
          dirty_ = true;
        } else {
          field_parse_error_ = std::move(parse_err);
        }
      }

      if (ImGui::SliderInt("Icon Palette##IconPalette", &step.icon_palette, 0,
                           core::TradeChainManifest::kMaxIconPalette)) {
        dirty_ = true;
      }

      // Column 2: Giver sprite, location, dialogue, reward, notes.
      ImGui::TableSetColumnIndex(1);
      ImGui::TextDisabled("Giver Sprite & Location");

      {
        gui::ItemWidthScope w(120.0f);
        if (ImGui::InputText("Giver Sprite ID##GiverSprite",
                             &giver_sprite_buf_)) {
          int parsed = -1;
          if (ParseIntOrHex(giver_sprite_buf_, &parsed) && parsed >= -1 &&
              parsed <= core::TradeChainManifest::kMaxSpriteId) {
            step.giver_sprite_id = parsed;
            field_parse_error_.clear();
            dirty_ = true;
          } else {
            field_parse_error_ = "Giver sprite ID must be -1 or 0..0xFF";
          }
        }
      }
      ImGui::SameLine();
      {
        gui::ItemWidthScope w(90.0f);
        if (ImGui::InputText("Subtype##GiverSubtype", &giver_subtype_buf_)) {
          int parsed = 0;
          if (ParseIntOrHex(giver_subtype_buf_, &parsed) && parsed >= 0 &&
              parsed <= core::TradeChainManifest::kMaxSpriteSubtype) {
            step.giver_subtype = parsed;
            field_parse_error_.clear();
            dirty_ = true;
          } else {
            field_parse_error_ = "Giver subtype must be 0..0xFF";
          }
        }
      }

      if (ImGui::InputText("Giver Asset ID##GiverAsset",
                           &step.giver_asset_id)) {
        dirty_ = true;
      }
      if (custom_manifest_.has_value() && !custom_manifest_->assets.empty()) {
        ImGui::SameLine();
        if (ImGui::BeginCombo("##PickGiverAsset", "...")) {
          for (const auto& asset : custom_manifest_->assets) {
            const bool is_sel = (asset.id == step.giver_asset_id);
            if (ImGui::Selectable(asset.id.c_str(), is_sel)) {
              step.giver_asset_id = asset.id;
              dirty_ = true;
            }
          }
          ImGui::EndCombo();
        }
      }

      if (ImGui::Button(ICON_MD_PREVIEW " Preview Sprite")) {
        (void)PreviewSelectedSprite();
      }
      gui::AutoRegisterLastItem("button", "Preview Sprite");
      HOVER_HINT("Focus Usage Preview on the Assembled tab for this sprite");

      ImGui::Separator();
      const char* kind_items[] = {"Overworld", "Room"};
      int kind_idx =
          step.location_kind == core::TradeLocationKind::kOverworld ? 0 : 1;
      {
        gui::ItemWidthScope w(120.0f);
        if (ImGui::Combo("Location##LocKind", &kind_idx, kind_items, 2)) {
          step.location_kind = kind_idx == 0
                                   ? core::TradeLocationKind::kOverworld
                                   : core::TradeLocationKind::kRoom;
          const int max_loc =
              step.location_kind == core::TradeLocationKind::kOverworld
                  ? core::TradeChainManifest::kMaxOverworldMapId
                  : core::TradeChainManifest::kMaxRoomId;
          step.location_id = std::clamp(step.location_id, 0, max_loc);
          ++inspector_sync_generation_;
          dirty_ = true;
        }
      }
      ImGui::SameLine();
      {
        gui::ItemWidthScope w(90.0f);
        if (ImGui::InputText("ID##LocId", &location_id_buf_)) {
          int parsed = 0;
          const int max_loc =
              step.location_kind == core::TradeLocationKind::kOverworld
                  ? core::TradeChainManifest::kMaxOverworldMapId
                  : core::TradeChainManifest::kMaxRoomId;
          if (ParseIntOrHex(location_id_buf_, &parsed) && parsed >= 0 &&
              parsed <= max_loc) {
            step.location_id = parsed;
            field_parse_error_.clear();
            dirty_ = true;
          } else {
            field_parse_error_ =
                absl::StrFormat("Location ID out of range (0..0x%X)", max_loc);
          }
        }
      }
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_MY_LOCATION " Jump##JumpTradeLocation")) {
        (void)JumpToSelectedLocation();
      }
      gui::AutoRegisterLastItem("button", "Jump to Location");
      HOVER_HINT("Navigate directly to this Overworld map or Dungeon room");

      {
        gui::ItemWidthScope w(110.0f);
        if (ImGui::InputText("Dialogue ID##DialogueId", &dialogue_id_buf_)) {
          int parsed = 0;
          if (ParseIntOrHex(dialogue_id_buf_, &parsed) && parsed >= -1 &&
              parsed <= core::TradeChainManifest::kMaxDialogueId) {
            step.dialogue_id = parsed;
            field_parse_error_.clear();
            dirty_ = true;
          } else {
            field_parse_error_ = "Dialogue ID must be -1 or 0..0xFFFF";
          }
        }
      }
      ImGui::SameLine();
      {
        gui::ItemWidthScope w(110.0f);
        if (ImGui::InputText("Reward Item ID##RewardItemId",
                             &reward_item_buf_)) {
          int parsed = -1;
          if (ParseIntOrHex(reward_item_buf_, &parsed) && parsed >= -1 &&
              parsed <= core::TradeChainManifest::kMaxRewardItemId) {
            step.reward_item_id = parsed;
            field_parse_error_.clear();
            dirty_ = true;
          } else {
            field_parse_error_ = "Reward item ID must be -1 or 0..0xFF";
          }
        }
      }

      if (ImGui::InputTextMultiline("Notes##StepNotes", &step.notes,
                                    ImVec2(0.0f, 48.0f))) {
        dirty_ = true;
      }

      ImGui::EndTable();
    }
  }
  ImGui::EndChild();
}

void TradeChainPanel::Draw(bool* /*p_open*/) {
  gui::IdScope panel_scope("TradeChainPanel");
  EnsureProjectContextLoaded();
  PreviewCache().BeginFrame(12);

  DrawHeaderToolbar();

  if (!field_parse_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", field_parse_error_.c_str());
  } else if (!status_message_.empty()) {
    ImGui::TextColored(
        status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(), "%s",
        status_message_.c_str());
  }

  if (!manifest_.has_value()) {
    ImGui::Separator();
    ImGui::TextDisabled(
        "No trade chain manifest loaded (expected Data/trade_chains.json).");
    if (!manifest_path_.empty() &&
        ImGui::Button("Create Default Trade Chain Manifest")) {
      (void)CreateNewManifest(manifest_path_, code_root_);
    }
    return;
  }

  const absl::Status live_validation = manifest_->Validate();
  if (!live_validation.ok()) {
    ImGui::TextColored(gui::GetWarningColor(), "Validation: %s",
                       std::string(live_validation.message()).c_str());
  }

  if (manifest_->chains.empty()) {
    ImGui::Separator();
    ImGui::TextDisabled(
        "Manifest has no chains yet. Click + Chain to add one.");
    return;
  }

  ClampSelection();
  auto& chain = manifest_->chains[selected_chain_index_];
  DrawChainMetadataRow(chain);
  DrawChainStrip(chain);

  if (auto* step = SelectedStep()) {
    DrawStepInspector(chain, *step);
  }
}

}  // namespace yaze::editor
