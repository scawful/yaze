#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"

#include <algorithm>
#include <filesystem>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_scratch_storage.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/macro.h"
#include "util/platform_paths.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {
namespace {

void DefaultPalette(GraphicsScratchAsset& asset) {
  for (int i = 0; i < 16; ++i) {
    const int level = i * 31 / ((1 << asset.bpp) - 1);
    asset.palette[i] = std::min(level, 31) * 0x421;
  }
}

}  // namespace

class GraphicsScratchView::LibraryEdit : public UndoAction {
 public:
  LibraryEdit(GraphicsScratchView* owner, GraphicsScratchLibrary before,
              GraphicsScratchLibrary after)
      : owner_(owner), before_(std::move(before)), after_(std::move(after)) {}
  absl::Status Undo() override { return Restore(before_); }
  absl::Status Redo() override { return Restore(after_); }
  std::string Description() const override {
    return "Edit graphics scratch asset";
  }
  size_t MemoryUsage() const override {
    return (before_.assets.size() + after_.assets.size()) * 4096;
  }

 private:
  absl::Status Restore(const GraphicsScratchLibrary& library) {
    // IDs are never reused, including after undoing a creation.
    const uint64_t next_id = owner_->library_.next_id;
    owner_->library_ = library;
    owner_->library_.next_id = std::max(next_id, library.next_id);
    owner_->RefreshPublishedBaselines();
    owner_->dirty_ = true;
    return absl::OkStatus();
  }
  GraphicsScratchView* owner_;
  GraphicsScratchLibrary before_;
  GraphicsScratchLibrary after_;
};

GraphicsScratchView::GraphicsScratchView(GraphicsEditorState* state,
                                         UndoManager* history,
                                         std::string library_path)
    : state_(state), history_(history), path_(std::move(library_path)) {
  Load();
}

GraphicsScratchView::~GraphicsScratchView() {
  gfx::Arena::Get().RetireBitmap(preview_bitmap_);
}

void GraphicsScratchView::SetAssociatedPreview(
    std::string label, ScratchPreviewCallback callback) {
  const auto* asset = Selected();
  preview_asset_id_ = asset ? asset->id : 0;
  preview_label_ = std::move(label);
  preview_callback_ = std::move(callback);
  preview_hash_.reset();
  preview_error_.clear();
  gfx::Arena::Get().RetireBitmap(preview_bitmap_);
}

void GraphicsScratchView::Load() {
  if (path_.empty()) {
    auto config = util::PlatformPaths::GetConfigDirectory();
    if (!config.ok()) {
      SetStatus(config.status());
      return;
    }
    path_ = (*config / "GraphicsScratch.json").string();
  }
  auto loaded = graphics_scratch_storage::LoadLibrary(path_);
  if (!loaded.ok()) {
    SetStatus(loaded.status());
    return;
  }
  library_ = std::move(loaded->library);
  existed_ = loaded->bytes.has_value();
  loaded_bytes_ = loaded->bytes.value_or("");
  load_ok_ = true;
  if (!library_.assets.empty())
    selected_id_ = library_.assets.front().id;
}

void GraphicsScratchView::SetStatus(absl::Status status) {
  error_ = status.ok() ? "" : status.ToString();
}

absl::Status GraphicsScratchView::Flush() {
  if (!dirty_)
    return absl::OkStatus();
  if (!load_ok_)
    return absl::FailedPreconditionError(
        "Existing scratch library was not loaded; it will not be replaced");
  if (stroke_)
    return absl::FailedPreconditionError(
        "Finish the graphics scratch stroke before saving");
  const auto expected =
      existed_ ? std::optional<std::string>(loaded_bytes_) : std::nullopt;
  ASSIGN_OR_RETURN(loaded_bytes_, graphics_scratch_storage::SaveLibrary(
                                      path_, library_, expected));
  existed_ = true;
  dirty_ = false;
  return absl::OkStatus();
}

GraphicsScratchAsset* GraphicsScratchView::Selected() {
  for (auto& asset : library_.assets)
    if (asset.id == selected_id_)
      return &asset;
  return nullptr;
}

const GraphicsScratchAsset* GraphicsScratchView::Selected() const {
  for (const auto& asset : library_.assets)
    if (asset.id == selected_id_)
      return &asset;
  return nullptr;
}

const GraphicsScratchView::CustomSheetBinding* GraphicsScratchView::BindingFor(
    uint64_t asset_id) const {
  const auto it = custom_bindings_.find(asset_id);
  return it == custom_bindings_.end() ? nullptr : &it->second;
}

const GraphicsScratchView::CustomSheetBinding*
GraphicsScratchView::SelectedBinding() const {
  const auto* asset = Selected();
  return asset ? BindingFor(asset->id) : nullptr;
}

bool GraphicsScratchView::IsColorAllowedForSelected(int index) const {
  const auto* asset = Selected();
  if (!asset) {
    return false;
  }
  if (index < 0 || index >= (1 << asset->bpp)) {
    return false;
  }
  const auto* binding = BindingFor(asset->id);
  if (!binding) {
    return true;
  }
  return core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, index);
}

void GraphicsScratchView::EnsureSelectedColorAllowed(
    const GraphicsScratchAsset& asset) {
  const int max_colors = 1 << asset.bpp;
  color_ = std::clamp(color_, 0, max_colors - 1);
  if (IsColorAllowedForSelected(color_)) {
    return;
  }
  for (int i = 1; i < max_colors; ++i) {
    if (IsColorAllowedForSelected(i)) {
      color_ = i;
      return;
    }
  }
  if (IsColorAllowedForSelected(0)) {
    color_ = 0;
  }
}

absl::Status GraphicsScratchView::PaintSelectedPixel(int x, int y,
                                                     int color_index) {
  auto* asset = Selected();
  if (!asset) {
    return absl::FailedPreconditionError("No scratch asset selected");
  }
  if (x < 0 || x >= 128 || y < 0 || y >= 32) {
    return absl::OutOfRangeError("Scratch pixel coordinate out of range");
  }
  if (color_index < 0 || color_index >= (1 << asset->bpp)) {
    return absl::InvalidArgumentError("Color index exceeds asset bit depth");
  }
  if (!IsColorAllowedForSelected(color_index)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Palette index %d is forbidden by this asset's "
                        "palette guardrail",
                        color_index));
  }
  auto& pixel = asset->pixels[static_cast<size_t>(y) * 128 + x];
  if (pixel == static_cast<uint8_t>(color_index)) {
    return absl::OkStatus();
  }
  auto before = library_;
  pixel = static_cast<uint8_t>(color_index);
  return Record(std::move(before));
}

absl::Status GraphicsScratchView::Record(GraphicsScratchLibrary before) {
  dirty_ = true;
  history_->Push(
      std::make_unique<LibraryEdit>(this, std::move(before), library_));
  const auto status = Flush();
  SetStatus(status);
  return status;
}

void GraphicsScratchView::FinishGesture() {
  if (!stroke_ || ImGui::IsMouseDown(ImGuiMouseButton_Left))
    return;
  auto before = std::move(*stroke_);
  stroke_.reset();
  Record(std::move(before));
}

absl::Status GraphicsScratchView::PrepareCommand() {
  FinishGesture();
  if (stroke_)
    return absl::FailedPreconditionError(
        "Finish the scratch stroke before changing assets");
  return absl::OkStatus();
}

void GraphicsScratchView::RefreshPublishedBaselines() {
  for (auto& asset : library_.assets) {
    const auto found = published_chunks_.find(
        {asset.source_path, asset.source_offset, asset.bpp});
    if (found != published_chunks_.end())
      asset.original_chunk = found->second;
  }
}

absl::Status GraphicsScratchView::CaptureSheet() {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  auto* store = ActiveSheetStore(*state_);
  if (!store)
    return absl::FailedPreconditionError(
        "Load graphics in this ROM session first");
  GraphicsScratchAsset asset;
  asset.name = asset_name_;
  asset.bpp = bpp_;
  const auto pixels = store->Sheet(state_->current_sheet_id);
  asset.pixels.assign(pixels.begin(), pixels.end());
  asset.source = "Sheet " + std::to_string(state_->current_sheet_id);
  DefaultPalette(asset);
  const auto& bitmap = gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
  if (const auto* target = state_->SourceTarget()) {
    for (size_t i = 0; i < target->palette.size() && i < 16; ++i)
      asset.palette[i] = target->palette[i].snes();
  } else if (const auto* colors =
                 platform::GetSurfacePalette(bitmap.surface())) {
    for (int i = 0; i < colors->ncolors && i < 8; ++i) {
      const auto& c = colors->colors[i];
      asset.palette[i] = (c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10);
    }
  }
  auto before = library_;
  auto status = library_.Add(std::move(asset));
  if (!status.ok())
    return status;
  selected_id_ = library_.assets.back().id;
  return Record(std::move(before));
}

absl::Status GraphicsScratchView::ImportBin(const std::string& path, int bpp,
                                            size_t offset,
                                            const gfx::SnesPalette& palette) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  ASSIGN_OR_RETURN(auto imported, graphics_scratch_storage::ImportBin(
                                      path, bpp, offset, asset_name_));
  auto* asset = &imported;
  DefaultPalette(*asset);
  for (size_t i = 0; i < palette.size() && i < 16; ++i)
    asset->palette[i] = palette[i].snes();
  auto before = library_;
  auto status = library_.Add(std::move(*asset));
  if (!status.ok())
    return status;
  selected_id_ = library_.assets.back().id;
  return Record(std::move(before));
}

absl::Status GraphicsScratchView::OpenCustomSheetPage(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    size_t page_index) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  if (page_index >= asset.pages.size())
    return absl::OutOfRangeError("Custom sheet page index out of range");
  const auto& page = asset.pages[page_index];
  ASSIGN_OR_RETURN(
      const auto bin_path,
      core::ResolveCustomGfxAssetPath(std::filesystem::path(manifest.code_root),
                                      asset.yaze_4bpp_bin));
  ASSIGN_OR_RETURN(const std::string sync_cmd,
                   core::BuildCustomGfxSyncCommand(manifest, asset));

  std::optional<std::array<uint16_t, 16>> loaded_palette;
  const bool has_palette_config =
      !asset.yaze_pal.empty() ||
      (!page.palette_key.empty() && page.palette_key != "primary" &&
       asset.companion_pals.contains(page.palette_key));
  if (has_palette_config) {
    ASSIGN_OR_RETURN(const auto pal_path,
                     core::ResolveCustomGfxPalettePath(manifest, asset, page));
    ASSIGN_OR_RETURN(loaded_palette, core::LoadBgr555PaletteFile(pal_path));
  }

  std::string display_name = absl::StrFormat("%s [%s]", asset.label, page.hex);
  if (display_name.size() > 256) {
    display_name.resize(256);
  }
  ASSIGN_OR_RETURN(auto imported,
                   graphics_scratch_storage::ImportBin(
                       bin_path.string(), asset.bpp,
                       static_cast<size_t>(page.offset), display_name));
  DefaultPalette(imported);
  if (loaded_palette) {
    imported.palette = *loaded_palette;
  }

  CustomSheetBinding binding;
  binding.asset_id = asset.id;
  binding.asset_label = asset.label;
  binding.page_label = page.label;
  binding.palette_label = asset.palette_label;
  binding.bin_path = imported.source_path;
  binding.page_offset = imported.source_offset;
  binding.allowed_index_mask = asset.allowed_index_mask;
  binding.sync_command = sync_cmd;
  binding.sync_working_dir = manifest.code_root;

  // Reuse an existing scratch entry when it already matches the same on-disk
  // chunk so browsing pages does not spam duplicate scratch entries.
  for (auto& existing : library_.assets) {
    if (existing.source_path == imported.source_path &&
        existing.source_offset == imported.source_offset &&
        existing.bpp == imported.bpp &&
        existing.original_chunk == imported.original_chunk) {
      selected_id_ = existing.id;
      custom_bindings_[existing.id] = std::move(binding);
      if (loaded_palette && existing.palette != *loaded_palette) {
        auto before = library_;
        existing.palette = *loaded_palette;
        RETURN_IF_ERROR(Record(std::move(before)));
      }
      EnsureSelectedColorAllowed(existing);
      return absl::OkStatus();
    }
  }

  auto before = library_;
  RETURN_IF_ERROR(library_.Add(std::move(imported)));
  selected_id_ = library_.assets.back().id;
  custom_bindings_[selected_id_] = std::move(binding);
  EnsureSelectedColorAllowed(library_.assets.back());
  return Record(std::move(before));
}

absl::Status GraphicsScratchView::SaveAndSyncSelected() {
  RETURN_IF_ERROR(PrepareCommand());
  const auto* asset = Selected();
  if (!asset) {
    return absl::FailedPreconditionError("Select a scratch asset first");
  }
  const auto* binding = BindingFor(asset->id);
  if (!binding) {
    return absl::FailedPreconditionError(
        "Selected scratch asset is not linked to a custom graphics manifest "
        "entry");
  }
  for (size_t i = 0; i < asset->pixels.size(); ++i) {
    if (!core::IsCustomGfxIndexAllowed(binding->allowed_index_mask,
                                       asset->pixels[i])) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Pixel (%zu, %zu) uses forbidden palette index %u; fix before "
          "syncing",
          i % 128, i / 128, static_cast<unsigned>(asset->pixels[i])));
    }
  }
  if (sync_task_.GetSnapshot().running) {
    return absl::FailedPreconditionError(
        "A repository sync command is already running");
  }
  const std::string bin_path = binding->bin_path;
  const std::string sync_cmd = binding->sync_command;
  const std::string sync_dir = binding->sync_working_dir;
  const std::string label = binding->asset_label;
  RETURN_IF_ERROR(ExportBin(bin_path));
  sync_asset_label_ = label;
  return sync_task_.Start(sync_cmd, sync_dir);
}

absl::Status GraphicsScratchView::ApplyToSheet() {
  RETURN_IF_ERROR(PrepareCommand());
  const auto* asset = Selected();
  auto* store = ActiveSheetStore(*state_);
  if (!asset || !store)
    return absl::FailedPreconditionError(
        "Select a scratch asset and load session graphics first");
  if (zelda3::GetGfxSheetStorageKind(state_->current_sheet_id) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp ||
      std::any_of(asset->pixels.begin(), asset->pixels.end(),
                  [](uint8_t pixel) { return pixel > 7; }))
    return absl::FailedPreconditionError(
        "This ROM writer supports writable 3bpp sheets and indices 0-7; keep "
        "other assets as BIN files");
  if (apply_validator_) {
    const auto status = apply_validator_(state_->current_sheet_id);
    if (!status.ok())
      return status;
  }
  const auto current = store->Sheet(state_->current_sheet_id);
  auto diff =
      MakeSheetPixelDiff(state_->current_sheet_id, current, asset->pixels);
  if (diff.empty())
    return absl::OkStatus();
  auto status =
      CommitSheetPixels(*state_, state_->current_sheet_id, asset->pixels);
  if (!status.ok())
    return status;
  history_->Push(std::make_unique<GraphicsPixelEditAction>(
      state_, std::move(diff), "Apply graphics scratch asset"));
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::ExportBin(const std::string& path) {
  RETURN_IF_ERROR(PrepareCommand());
  auto* asset = Selected();
  if (!asset)
    return absl::FailedPreconditionError("Select a scratch asset");
  ASSIGN_OR_RETURN(auto result, graphics_scratch_storage::ExportBin(
                                    *asset, path, path_, export_validator_));
  if (result.same_source) {
    published_chunks_[{asset->source_path, asset->source_offset, asset->bpp}] =
        std::move(result.published_chunk);
    RefreshPublishedBaselines();
    dirty_ = true;
    const auto saved = Flush();
    if (!saved.ok())
      return absl::Status(
          saved.code(),
          "BIN exported; updated scratch baseline remains unsaved: " +
              std::string(saved.message()));
  }
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::SwapColorIds(
    const std::vector<ScratchColorIdTarget>& targets,
    const ColorIdPermutation& permutation) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  ASSIGN_OR_RETURN(const auto plan, PlanScratchColorIdPermutation(
                                        library_, targets, permutation));
  if (plan.edit.ranges.empty())
    return absl::OkStatus();
  auto next = library_;
  RETURN_IF_ERROR(ApplyScratchColorIdPlan(next, plan));
  for (const auto& candidate : next.assets) {
    const auto* binding = BindingFor(candidate.id);
    if (!binding) {
      continue;
    }
    for (uint8_t pixel : candidate.pixels) {
      if (!core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, pixel)) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Color ID swap would write forbidden palette index %u into %s",
            static_cast<unsigned>(pixel), binding->asset_id));
      }
    }
  }
  auto before = std::move(library_);
  library_ = std::move(next);
  return Record(std::move(before));
}

void GraphicsScratchView::DrawColorIdSwap(
    const GraphicsScratchAsset& selected) {
  gui::AutoWidgetScope scratch_scope("Graphics/Scratch");
  // SwapColorIds replaces the library that owns `selected`.
  const uint64_t asset_id = selected.id;
  const int bpp = selected.bpp;
  const int last_id = (1 << bpp) - 1;
  ImGui::TextUnformatted("Swap color IDs");
  ImGui::SetNextItemWidth(120);
  ImGui::InputInt("From ID##scratch_swap", &swap_from_id_, 0, 0);
  gui::AutoRegisterLastItem("input", "Scratch swap from color ID");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(120);
  ImGui::InputInt("To ID##scratch_swap", &swap_to_id_, 0, 0);
  gui::AutoRegisterLastItem("input", "Scratch swap to color ID");
  swap_from_id_ = std::clamp(swap_from_id_, 1, last_id);
  swap_to_id_ = std::clamp(swap_to_id_, 1, last_id);
  ImGui::Checkbox("Every asset at this depth", &swap_all_at_depth_);
  gui::AutoRegisterLastItem("checkbox", "Scratch swap every asset at depth");
  ImGui::TextDisabled("ID 0 stays transparent; IDs 1-%d at %dbpp.", last_id,
                      bpp);
  {
    gui::DisabledScope disabled_swap(stroke_.has_value() ||
                                     swap_from_id_ == swap_to_id_);
    if (ImGui::Button("Swap color IDs##scratch")) {
      std::vector<ScratchColorIdTarget> targets;
      for (const auto& candidate : library_.assets) {
        if (candidate.id == asset_id ||
            (swap_all_at_depth_ && candidate.bpp == bpp)) {
          const auto whole = WholeScratchAssetSelection(candidate.id);
          targets.insert(targets.end(), whole.begin(), whole.end());
        }
      }
      const auto permutation = MakeColorIdSwap(bpp, swap_from_id_, swap_to_id_);
      SetStatus(permutation.ok() ? SwapColorIds(targets, *permutation)
                                 : permutation.status());
    }
    gui::AutoRegisterLastItem("button", "Scratch swap color IDs");
  }
}

void GraphicsScratchView::DrawCustomSheetControls(
    const GraphicsScratchAsset& asset) {
  const auto* binding = BindingFor(asset.id);
  const auto snapshot = sync_task_.GetSnapshot();
  if (!binding && !snapshot.started) {
    return;
  }
  ImGui::Separator();
  if (binding) {
    ImGui::TextColored(gui::GetInfoColor(), ICON_MD_PALETTE " Custom Sheet: %s",
                       binding->asset_label.c_str());
    if (!binding->page_label.empty()) {
      ImGui::TextDisabled("Page 0x%04llX: %s",
                          static_cast<unsigned long long>(binding->page_offset),
                          binding->page_label.c_str());
    }
    if (!binding->palette_label.empty()) {
      ImGui::TextDisabled("Palette: %s", binding->palette_label.c_str());
    }
    {
      gui::DisabledScope disabled_sync(stroke_.has_value() || snapshot.running);
      if (ImGui::Button(ICON_MD_SYNC " Save & Sync to Repo")) {
        SetStatus(SaveAndSyncSelected());
      }
      HOVER_HINT(
          "Atomically write this page back to its .bin file and run the "
          "configured repository sync command");
    }
    if (snapshot.running) {
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_STOP " Cancel Sync")) {
        sync_task_.Cancel();
      }
    }
  }
  if (snapshot.started) {
    if (snapshot.running) {
      ImGui::TextColored(gui::GetInfoColor(), "Syncing %s...",
                         sync_asset_label_.c_str());
    } else if (snapshot.finished && snapshot.status.ok() &&
               snapshot.exit_code == 0) {
      ImGui::TextColored(gui::GetSuccessColor(),
                         ICON_MD_CHECK_CIRCLE " Sync succeeded (%s, exit 0)",
                         sync_asset_label_.c_str());
    } else if (snapshot.finished) {
      const std::string err_msg(snapshot.status.message());
      ImGui::TextColored(
          gui::GetErrorColor(), ICON_MD_ERROR " Sync failed (%s, exit %d): %s",
          sync_asset_label_.c_str(), snapshot.exit_code, err_msg.c_str());
    }
    if (!snapshot.output.empty()) {
      if (ImGui::TreeNode("Sync Log")) {
        ImGui::BeginChild("##ScratchSyncLog", ImVec2(0, 120),
                          ImGuiChildFlags_Borders);
        ImGui::TextUnformatted(snapshot.output.c_str());
        ImGui::EndChild();
        ImGui::TreePop();
      }
    }
  }
}

void GraphicsScratchView::DrawPixels(GraphicsScratchAsset& asset) {
  gui::AutoWidgetScope scratch_scope("Graphics/Scratch");
  EnsureSelectedColorAllowed(asset);
  const auto* binding = BindingFor(asset.id);
  const int color_count = 1 << asset.bpp;
  const uint16_t depth_mask = core::CustomGfxFullIndexMask(asset.bpp);

  ImGui::SetNextItemWidth(160.0f);
  ImGui::SliderFloat("Zoom", &zoom_, 2, 8, "%.0fx");
  ImGui::SameLine();
  ImGui::Checkbox("8x8 Grid", &show_grid_8x8_);
  ImGui::SameLine();
  ImGui::Checkbox("16x16 Grid", &show_grid_16x16_);

  // Interactive SNES palette swatch strip with forbidden-index guardrail.
  if (binding && (binding->allowed_index_mask & depth_mask) != depth_mask) {
    const std::string summary =
        core::FormatAllowedIndexSummary(binding->allowed_index_mask, asset.bpp);
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_LOCK
                       " Allowed indices: %s (other indices locked)",
                       summary.c_str());
  }
  const float swatch_size = 22.0f;
  for (int i = 0; i < color_count; ++i) {
    if (i > 0) {
      ImGui::SameLine(0.0f, 3.0f);
    }
    const bool allowed = !binding || core::IsCustomGfxIndexAllowed(
                                         binding->allowed_index_mask, i);
    const uint16_t c = asset.palette[i];
    const float r = static_cast<float>(c & 31) / 31.0f;
    const float g = static_cast<float>((c >> 5) & 31) / 31.0f;
    const float b = static_cast<float>((c >> 10) & 31) / 31.0f;
    const ImVec4 swatch_col(r, g, b, allowed ? 1.0f : 0.35f);

    gui::IdScope swatch_id(i);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked =
        ImGui::InvisibleButton("##Swatch", ImVec2(swatch_size, swatch_size));
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 end(pos.x + swatch_size, pos.y + swatch_size);
    dl->AddRectFilled(pos, end, ImGui::ColorConvertFloat4ToU32(swatch_col),
                      2.0f);
    if (!allowed) {
      dl->AddLine(pos, end, IM_COL32(220, 50, 50, 230), 2.0f);
      dl->AddRect(pos, end, IM_COL32(180, 60, 60, 200), 2.0f);
    } else if (color_ == i) {
      dl->AddRect(pos, end, IM_COL32(255, 255, 255, 255), 2.0f, 2.5f);
    } else {
      dl->AddRect(pos, end, IM_COL32(90, 90, 90, 200), 2.0f);
    }
    const std::string idx_text = absl::StrFormat("%X", i);
    const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
    dl->AddText(
        ImVec2(pos.x + 6.0f, pos.y + 4.0f),
        luma > 0.55f ? IM_COL32(15, 15, 15, 235) : IM_COL32(245, 245, 245, 235),
        idx_text.c_str());
    if (clicked && allowed) {
      color_ = i;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text("Index %d (0x%X) | BGR555 $%04X", i, i, c);
      if (i == 0) {
        ImGui::TextDisabled("Transparent / backdrop");
      }
      if (!allowed) {
        ImGui::TextColored(gui::GetErrorColor(),
                           "Forbidden by palette guardrail (locked)");
      }
      ImGui::EndTooltip();
    }
  }

  ImGui::BeginChild("ScratchPixels", ImVec2(0, 32 * zoom_ + 24),
                    ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  const auto origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(
      "Pixels", ImVec2(128 * zoom_, 32 * zoom_),
      ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  gui::AutoRegisterLastItem("canvas", "ScratchPixels");
  auto* draw = ImGui::GetWindowDrawList();
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 128; ++x) {
      const uint16_t c = asset.palette[asset.pixels[y * 128 + x]];
      const auto color =
          IM_COL32((c & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                   ((c >> 10) & 31) * 255 / 31, 255);
      // Pixel cells must share hard edges at fractional zoom. ImGui 1.93
      // antialiases AddRectFilled when its bounds are fractional.
      draw->PrimReserve(6, 4);
      draw->PrimRect(
          ImVec2(origin.x + x * zoom_, origin.y + y * zoom_),
          ImVec2(origin.x + (x + 1) * zoom_, origin.y + (y + 1) * zoom_),
          color);
    }
  }
  if (show_grid_8x8_) {
    const ImU32 grid8_col = IM_COL32(255, 255, 255, 45);
    for (int x = 8; x < 128; x += 8) {
      if (show_grid_16x16_ && (x % 16 == 0)) {
        continue;
      }
      const float px = origin.x + x * zoom_;
      draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + 32 * zoom_),
                    grid8_col, 1.0f);
    }
    for (int y = 8; y < 32; y += 8) {
      if (show_grid_16x16_ && (y % 16 == 0)) {
        continue;
      }
      const float py = origin.y + y * zoom_;
      draw->AddLine(ImVec2(origin.x, py), ImVec2(origin.x + 128 * zoom_, py),
                    grid8_col, 1.0f);
    }
  }
  if (show_grid_16x16_) {
    const ImU32 grid16_col = IM_COL32(255, 255, 255, 115);
    for (int x = 16; x < 128; x += 16) {
      const float px = origin.x + x * zoom_;
      draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + 32 * zoom_),
                    grid16_col, 1.5f);
    }
    const float mid_y = origin.y + 16 * zoom_;
    draw->AddLine(ImVec2(origin.x, mid_y),
                  ImVec2(origin.x + 128 * zoom_, mid_y), grid16_col, 1.5f);
  }
  int hovered_x = -1;
  int hovered_y = -1;
  int hovered_idx = -1;
  if (ImGui::IsItemHovered()) {
    const auto mouse = ImGui::GetMousePos();
    const int x = static_cast<int>((mouse.x - origin.x) / zoom_);
    const int y = static_cast<int>((mouse.y - origin.y) / zoom_);
    if (x >= 0 && x < 128 && y >= 0 && y < 32) {
      hovered_x = x;
      hovered_y = y;
      auto& pixel = asset.pixels[y * 128 + x];
      hovered_idx = pixel;
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (!binding ||
            core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, pixel)) {
          color_ = pixel;
        } else {
          SetStatus(absl::FailedPreconditionError(
              absl::StrFormat("Palette index %u is locked by guardrail",
                              static_cast<unsigned>(pixel))));
        }
      }
      if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && pixel != color_) {
        if (!binding || core::IsCustomGfxIndexAllowed(
                            binding->allowed_index_mask, color_)) {
          if (!stroke_)
            stroke_ = library_;
          pixel = static_cast<uint8_t>(color_);
        } else {
          SetStatus(absl::FailedPreconditionError(absl::StrFormat(
              "Palette index %d is forbidden by guardrail", color_)));
        }
      }
    }
  }
  ImGui::EndChild();
  if (hovered_x >= 0) {
    const int tile_idx = (hovered_y / 8) * 16 + (hovered_x / 8);
    ImGui::TextDisabled("Cursor: (%d, %d) | Tile 0x%02X | Index %d (0x%X)",
                        hovered_x, hovered_y, tile_idx, hovered_idx,
                        hovered_idx);
  }
}

void GraphicsScratchView::DrawAssociatedPreview() {
  const auto* asset = Selected();
  if (!asset || asset->id != preview_asset_id_ || !preview_callback_)
    return;
  uint64_t hash = 1469598103934665603ULL;
  for (const auto pixel : asset->pixels)
    hash = (hash ^ pixel) * 1099511628211ULL;
  for (const auto color : asset->palette)
    hash = (hash ^ color) * 1099511628211ULL;
  if (!preview_hash_ || *preview_hash_ != hash) {
    preview_hash_ = hash;
    auto image = preview_callback_(*asset);
    if (!image.ok()) {
      preview_error_ = std::string(image.status().message());
    } else {
      const bool indexed =
          image->format == usage_preview::PreviewImage::Format::kIndexed;
      const size_t bytes_per_pixel = indexed ? 1 : 4;
      if (image->width <= 0 || image->height <= 0 || image->width > 1024 ||
          image->height > 1024 ||
          image->pixels.size() != static_cast<size_t>(image->width) *
                                      image->height * bytes_per_pixel) {
        preview_error_ = "Associated preview returned invalid image dimensions";
      } else {
        preview_error_.clear();
        const int depth = indexed ? 8 : 32;
        const bool create = !preview_bitmap_.is_active() ||
                            preview_bitmap_.width() != image->width ||
                            preview_bitmap_.height() != image->height ||
                            preview_bitmap_.depth() != depth;
        if (create)
          preview_bitmap_.Create(image->width, image->height, depth,
                                 image->pixels);
        else
          preview_bitmap_.set_data(image->pixels);
        if (indexed) {
          std::vector<SDL_Color> colors(image->colors.begin(),
                                        image->colors.end());
          if (image->index0_transparent)
            colors[0].a = 0;
          preview_bitmap_.SetPalette(colors);
        }
        preview_bitmap_.metadata().purpose =
            gfx::Bitmap::BitmapPurpose::kPreview;
        gfx::Arena::Get().QueueTextureCommand(
            create ? gfx::Arena::TextureCommandType::CREATE
                   : gfx::Arena::TextureCommandType::UPDATE,
            &preview_bitmap_);
      }
    }
  }
  ImGui::Separator();
  ImGui::TextWrapped("Associated sprite preview: %s", preview_label_.c_str());
  ImGui::TextDisabled(
      "Captured pose; scratch pixels update before BIN export.");
  if (!preview_error_.empty()) {
    ImGui::TextWrapped("Preview unavailable: %s", preview_error_.c_str());
    return;
  }
  if (!preview_bitmap_.is_active())
    return;
  const float scale = std::clamp(
      ImGui::GetContentRegionAvail().x / preview_bitmap_.width(), 0.25f, 2.0f);
  gui::CanvasFrameOptions options;
  options.canvas_size = ImVec2(preview_bitmap_.width() * scale + 4,
                               preview_bitmap_.height() * scale + 4);
  options.draw_grid = false;
  options.draw_context_menu = false;
  options.draw_overlay = false;
  options.render_popups = false;
  options.use_child_window = false;
  gui::BeginChildWithScrollbar("ScratchAssociatedPreview", options.canvas_size);
  auto canvas = gui::BeginCanvas(preview_canvas_, options);
  preview_canvas_.DrawBitmap(preview_bitmap_, 2, 2, scale);
  gui::EndCanvas(preview_canvas_, canvas, options);
  ImGui::EndChild();
}

void GraphicsScratchView::Draw(bool* p_open) {
  (void)p_open;
  FinishGesture();
  ImGui::TextWrapped(
      "Keep named sheets here until you choose their destination. Left drag "
      "paints; right click picks a color. Scratch assets retain their own "
      "pixels and palette.");
  ImGui::TextWrapped("Library: %s", path_.c_str());
  if (!error_.empty())
    ImGui::TextWrapped("%s", error_.c_str());
  {
    gui::DisabledScope disabled_library(!load_ok_ || stroke_.has_value());
    ImGui::InputText("Asset name", &asset_name_);
    ImGui::SliderInt("SNES bpp", &bpp_, 2, 4);
    if (ImGui::Button("New blank")) {
      auto before = library_;
      GraphicsScratchAsset asset;
      asset.name = asset_name_;
      asset.bpp = bpp_;
      DefaultPalette(asset);
      const auto status = library_.Add(std::move(asset));
      if (status.ok()) {
        selected_id_ = library_.assets.back().id;
        Record(std::move(before));
      } else {
        SetStatus(status);
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Keep current sheet"))
      SetStatus(CaptureSheet());
    ImGui::InputText("BIN path", &bin_path_);
    ImGui::InputInt("BIN byte offset", &bin_offset_);
    bin_offset_ = std::max(0, bin_offset_);
    if (ImGui::Button("Import 64 tiles from BIN")) {
      auto path = bin_path_;
      if (path.empty())
        path = util::FileDialogWrapper::ShowOpenFileDialog();
      if (!path.empty())
        SetStatus(ImportBin(path, bpp_, bin_offset_));
    }
    if (ImGui::BeginCombo("Saved assets", Selected() ? Selected()->name.c_str()
                                                     : "Choose asset")) {
      for (const auto& asset : library_.assets) {
        gui::IdScope asset_scope(static_cast<int>(asset.id));
        if (ImGui::Selectable(asset.name.c_str(), asset.id == selected_id_))
          selected_id_ = asset.id;
      }
      ImGui::EndCombo();
    }
  }
  auto* asset = Selected();
  if (!asset)
    return;
  ImGui::Text("%s (%d bpp) | %s", asset->name.c_str(), asset->bpp,
              asset->source.c_str());
  {
    gui::DisabledScope disabled_asset(stroke_.has_value());
    if (ImGui::Button("Rename to asset name")) {
      auto candidate = *asset;
      candidate.name = asset_name_;
      if (auto status = candidate.Validate(); status.ok()) {
        auto before = library_;
        asset->name = asset_name_;
        Record(std::move(before));
      } else {
        SetStatus(status);
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Duplicate")) {
      auto before = library_;
      auto copy = *asset;
      copy.name = asset_name_;
      const auto status = library_.Add(std::move(copy));
      if (status.ok()) {
        selected_id_ = library_.assets.back().id;
        Record(std::move(before));
      } else {
        SetStatus(status);
      }
    }
    // Add may reallocate the vector.
    asset = Selected();
    ImGui::SameLine();
    if (ImGui::Button("Remove asset")) {
      auto before = library_;
      const auto id = selected_id_;
      library_.assets.erase(
          std::remove_if(library_.assets.begin(), library_.assets.end(),
                         [id](const auto& entry) { return entry.id == id; }),
          library_.assets.end());
      selected_id_ = library_.assets.empty() ? 0 : library_.assets.front().id;
      Record(std::move(before));
      return;
    }
    if (ImGui::Button("Apply pixels to current sheet"))
      SetStatus(ApplyToSheet());
    ImGui::SameLine();
    if (ImGui::Button("Export BIN")) {
      const auto path =
          util::FileDialogWrapper::ShowSaveFileDialog(asset->name, "bin");
      if (!path.empty())
        SetStatus(ExportBin(path));
    }
    ImGui::SameLine();
    if (ImGui::Button("Save scratch library"))
      SetStatus(Flush());
  }
  DrawCustomSheetControls(*asset);
  DrawColorIdSwap(*asset);
  // Swapping replaces the library; reacquire the selection before painting.
  asset = Selected();
  if (!asset)
    return;
  DrawPixels(*asset);
  DrawAssociatedPreview();
}

}  // namespace yaze::editor
