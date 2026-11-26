#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/registry/undo_action.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

constexpr const char* kPatternRoles[] = {"transition", "corner",   "edge",
                                         "island",     "landmark", "custom"};
constexpr const char* kTileLabelCategories[] = {"transition", "sand",  "grass",
                                                "water",      "cliff", "path",
                                                "structure",  "custom"};

void CopyTextBuf(const std::string& src, char* dst, size_t dst_size) {
  if (dst_size == 0) {
    return;
  }
  const size_t n = std::min(src.size(), dst_size - 1);
  std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

int FindComboIndex(const char* const* items, int count,
                   const std::string& value) {
  for (int i = 0; i < count; ++i) {
    if (value == items[i]) {
      return i;
    }
  }
  return count - 1;
}

ImU32 ColorForPatternRole(const std::string& role, bool selected) {
  const uint8_t a = selected ? 250 : 210;
  if (role == "corner") {
    return IM_COL32(36, 224, 240, a);
  }
  if (role == "edge") {
    return IM_COL32(72, 224, 118, a);
  }
  if (role == "transition") {
    return IM_COL32(255, 206, 56, a);
  }
  if (role == "island" || role == "landmark") {
    return IM_COL32(236, 108, 245, a);
  }
  return IM_COL32(118, 178, 255, a);
}

// Per-editor transient widget state for pattern/Tile16 labeling & Pattern Book
// export so OverworldEditor's header stays untouched.
struct ScratchLabelUiState {
  bool show_labels = true;
  bool force_open_drawer = false;
  int active_tab = 0;

  uint64_t synced_page_id = 0;
  uint64_t selected_pattern_id = 0;
  std::array<char, 128> pattern_name{};
  int pattern_role_idx = 0;
  std::array<char, 256> pattern_tags{};
  std::array<char, 512> pattern_notes{};

  int synced_tile_id = -1;
  std::array<char, 128> tile_name{};
  int tile_cat_idx = 0;
  std::array<char, 256> tile_tags{};
  std::array<char, 512> tile_notes{};
  std::array<char, 128> tile_filter{};

  std::array<char, 256> page_tags{};
  std::array<char, 512> page_notes{};

  std::string bound_project_dir;
  std::array<char, 512> export_path{};
  std::string export_status;
  bool export_status_is_error = false;
};

ScratchLabelUiState& LabelUiStateFor(const OverworldEditor* editor) {
  static std::unordered_map<const OverworldEditor*, ScratchLabelUiState> states;
  return states[editor];
}

std::string DefaultPatternBookPath(const project::YazeProject* project) {
  if (project == nullptr || !project->project_opened()) {
    return {};
  }
  if (!project->code_folder.empty()) {
    return (std::filesystem::path(project->code_folder) / "Data" / "overworld" /
            "scratch_patterns.json")
        .string();
  }
  if (!project->filepath.empty()) {
    return (std::filesystem::path(project->filepath).parent_path() /
            "scratch_patterns.json")
        .string();
  }
  return {};
}

absl::StatusOr<std::filesystem::path> GetScratchPadPath() {
  ASSIGN_OR_RETURN(auto config_dir, util::PlatformPaths::GetConfigDirectory());
  return config_dir / "ScratchPad.dat";
}

// DrawBitmap offsets are screen pixels; scrolling is already in screen space.
// Canvas's old drawn_tile_position is owned by its bitmap painter, which this
// Tile16 workspace does not invoke.
ImVec2 ScratchMousePosition(const gui::Canvas& canvas) {
  const float scale = std::max(0.01f, canvas.GetGlobalScale());
  const auto mouse = ImGui::GetIO().MousePos;
  const auto origin = canvas.zero_point();
  const auto scroll = canvas.scrolling();
  return ImVec2((mouse.x - origin.x - scroll.x - 2) / scale,
                (mouse.y - origin.y - scroll.y - 2) / scale);
}

uint64_t ScratchPreviewRevision(const ScratchPage& page, gfx::Tilemap& atlas,
                                bool loaded) {
  uint64_t hash = 1469598103934665603ULL;
  const auto add = [&hash](uint64_t value) {
    hash = (hash ^ value) * 1099511628211ULL;
  };
  add(loaded);
  add(atlas.atlas.width());
  add(atlas.atlas.height());
  for (size_t i = 0; i < atlas.atlas.palette().size(); ++i)
    add(atlas.atlas.palette()[i].snes());
  if (loaded && page.in_use) {
    std::set<int> ids;
    for (int y = 0; y < page.height; ++y)
      for (int x = 0; x < page.width; ++x)
        ids.insert(page.tile_data[x][y]);
    for (const int id : ids) {
      add(id);
      for (const auto pixel : gfx::GetTilemapData(atlas, id))
        add(pixel);
    }
  }
  return hash;
}

class ScratchWorkspaceUndoAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(const ScratchWorkspaceState&)>;
  ScratchWorkspaceUndoAction(ScratchWorkspaceState before,
                             ScratchWorkspaceState after, Apply apply,
                             std::string description)
      : before_(std::move(before)),
        after_(std::move(after)),
        apply_(std::move(apply)),
        description_(std::move(description)) {}

  absl::Status Undo() override { return apply_(before_); }
  absl::Status Redo() override { return apply_(after_); }
  std::string Description() const override { return description_; }
  size_t MemoryUsage() const override {
    return sizeof(*this) +
           (before_.pages.size() + after_.pages.size()) * sizeof(ScratchPage);
  }

 private:
  ScratchWorkspaceState before_;
  ScratchWorkspaceState after_;
  Apply apply_;
  std::string description_;
};

}  // namespace

absl::Status OverworldEditor::LoadScratchPad() {
  if (scratch_initialized_)
    return RebuildScratchBitmapFromTileData();
  const auto path = GetScratchPadPath();
  if (!path.ok()) {
    scratch_load_status_ = path.status();
    return scratch_load_status_;
  }
  scratch_load_status_ = scratch_workspace_.Load(*path);
  if (!scratch_load_status_.ok())
    return scratch_load_status_;
  scratch_initialized_ = true;
  scratch_path_ = *path;
  scratch_save_status_ = absl::OkStatus();
  scratch_space_dirty_ = false;
  scratch_edit_before_.reset();
  return RebuildScratchBitmapFromTileData();
}

absl::Status OverworldEditor::SaveScratchPad() {
  if (scratch_path_.empty())
    return absl::FailedPreconditionError("Scratch workspace is not loaded");
  return scratch_workspace_.Save(scratch_path_);
}

absl::Status OverworldEditor::FlushScratchPadIfDirty() {
  if (!scratch_space_dirty_)
    return absl::OkStatus();
  scratch_save_status_ = SaveScratchPad();
  RETURN_IF_ERROR(scratch_save_status_);
  scratch_space_dirty_ = false;
  return absl::OkStatus();
}

void OverworldEditor::MarkScratchSpaceDirty() {
  scratch_space_dirty_ = true;
  scratch_save_status_ = absl::OkStatus();
}

void OverworldEditor::BeginScratchEdit() {
  if (!scratch_edit_before_) {
    FinalizePaintOperation();
    scratch_edit_before_ = scratch_workspace_.state();
  }
}

void OverworldEditor::FinishScratchEdit(const std::string& description) {
  scratch_paint_gesture_owned_ = false;
  if (!scratch_edit_before_)
    return;
  if (!(*scratch_edit_before_ == scratch_workspace_.state())) {
    MarkScratchSpaceDirty();
    undo_manager_.Push(std::make_unique<ScratchWorkspaceUndoAction>(
        std::move(*scratch_edit_before_), scratch_workspace_.state(),
        [this](const ScratchWorkspaceState& state) {
          return RestoreScratchState(state);
        },
        description));
  }
  scratch_edit_before_.reset();
}

absl::Status OverworldEditor::RestoreScratchState(
    const ScratchWorkspaceState& state) {
  scratch_workspace_.Restore(state);
  MarkScratchSpaceDirty();
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  // Keep the Undo operation usable after a save failure; dirty state protects
  // the recoverable snapshot and normal Save retries persistence.
  (void)FlushScratchPadIfDirty();
  return absl::OkStatus();
}

absl::Status OverworldEditor::RebuildScratchBitmapFromTileData() {
  const auto& page = scratch_workspace_.current();
  const int width = page.width * 16;
  const int height = page.height * 16;
  std::vector<uint8_t> pixels(width * height, 0);
  if (map_blockset_loaded_ && page.in_use) {
    for (int ty = 0; ty < page.height; ++ty) {
      for (int tx = 0; tx < page.width; ++tx) {
        const auto tile =
            gfx::GetTilemapData(tile16_blockset_, page.tile_data[tx][ty]);
        if (tile.size() != 16 * 16)
          continue;
        for (int y = 0; y < 16; ++y)
          for (int x = 0; x < 16; ++x)
            pixels[(ty * 16 + y) * width + tx * 16 + x] = tile[y * 16 + x];
      }
    }
  }
  scratch_bitmap_.Create(width, height, 8, pixels);
  // The Tile16 atlas already carries the currently selected area's palette.
  // Watch its actual colors, since in-place palette/Tile16 edits do not create
  // a new Bitmap resource generation.
  scratch_bitmap_.SetPalette(tile16_blockset_.atlas.palette());
  if (all_gfx_loaded_) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &scratch_bitmap_);
  }
  scratch_preview_map_ = current_map_;
  scratch_preview_revision_ =
      ScratchPreviewRevision(page, tile16_blockset_, map_blockset_loaded_);
  return absl::OkStatus();
}

absl::Status OverworldEditor::DrawScratchSpace() {
  using namespace ImGui;
  if (is_lyra_preview()) {
    TextDisabled("Lyra preview: scratch editing unavailable");
    return absl::OkStatus();
  }
  if (!scratch_load_status_.ok()) {
    TextWrapped("Scratch workspace retained on disk: %s",
                std::string(scratch_load_status_.message()).c_str());
    if (Button(tr("Retry loading scratch workspace")))
      return LoadScratchPad();
    return absl::OkStatus();
  }

  const auto report = [this](absl::Status status) {
    scratch_action_status_ = std::move(status);
  };

  // Escape clears any active scratch selection or tool brush
  if (IsKeyPressed(ImGuiKey_Escape)) {
    if (scratch_select_active_ || selection_brush() != nullptr) {
      scratch_select_active_ = false;
      ClearSelectionBrush();
    }
  }

  const auto& pages = scratch_workspace_.state().pages;
  const auto& page = scratch_workspace_.current();
  int current_page_idx = 0;
  for (size_t i = 0; i < pages.size(); ++i) {
    if (pages[i].id == scratch_workspace_.state().selected_id) {
      current_page_idx = static_cast<int>(i);
      break;
    }
  }

  // --- Responsive Compact Toolbar Header ---
  const ImGuiStyle& style = GetStyle();
  const float avail_toolbar = GetContentRegionAvail().x;
  const float icon_btn_w =
      std::max(GetFrameHeight(),
               CalcTextSize(ICON_MD_ADD).x + style.FramePadding.x * 2.0f);
  const float scale_ctrl_w =
      CalcTextSize(tr("Scale")).x + style.ItemSpacing.x + gui::ScaledPx(80.0f);
  const float full_controls_w =
      7.0f * icon_btn_w + scale_ctrl_w + 8.0f * style.ItemSpacing.x;
  const bool single_row_toolbar =
      avail_toolbar >= full_controls_w + gui::ScaledPx(110.0f);
  const float row1_controls_w =
      single_row_toolbar ? full_controls_w
                         : (3.0f * icon_btn_w + 3.0f * style.ItemSpacing.x);
  auto wrap_same_line = [&](float next_item_w) {
    SameLine();
    if (GetContentRegionAvail().x < next_item_w) {
      NewLine();
    }
  };

  {
    gui::DisabledScope disabled(current_page_idx <= 0);
    if (Button(ICON_MD_CHEVRON_LEFT "##ScratchPrev")) {
      FinishScratchEdit("Switch scratch layout");
      scratch_workspace_.Select(pages[current_page_idx - 1].id);
      MarkScratchSpaceDirty();
      report(RebuildScratchBitmapFromTileData());
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip("Previous layout");
  }

  SameLine();

  SetNextItemWidth(std::clamp(avail_toolbar - row1_controls_w,
                              gui::ScaledPx(80.0f), avail_toolbar));
  if (BeginCombo("##ScratchLayout", page.name.c_str())) {
    for (const auto& p : pages) {
      gui::IdScope page_scope(std::to_string(p.id).c_str());
      if (Selectable(p.name.c_str(),
                     p.id == scratch_workspace_.state().selected_id)) {
        FinishScratchEdit("Switch scratch layout");
        scratch_workspace_.Select(p.id);
        MarkScratchSpaceDirty();
        report(RebuildScratchBitmapFromTileData());
      }
    }
    EndCombo();
  }

  SameLine();

  {
    gui::DisabledScope disabled(current_page_idx >=
                                static_cast<int>(pages.size()) - 1);
    if (Button(ICON_MD_CHEVRON_RIGHT "##ScratchNext")) {
      FinishScratchEdit("Switch scratch layout");
      scratch_workspace_.Select(pages[current_page_idx + 1].id);
      MarkScratchSpaceDirty();
      report(RebuildScratchBitmapFromTileData());
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip("Next layout");
  }

  SameLine();

  {
    gui::DisabledScope disabled(pages.size() >= ScratchWorkspace::kMaxPages);
    if (Button(ICON_MD_ADD "##ScratchNew")) {
      BeginScratchEdit();
      const auto status = scratch_workspace_.AddPage();
      FinishScratchEdit("New scratch layout");
      report(status.ok() ? RebuildScratchBitmapFromTileData() : status);
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip("New layout");
  }

  if (single_row_toolbar) {
    SameLine();
  }

  const auto* active_brush = selection_brush();
  const bool can_capture = (active_brush && active_brush->valid());
  {
    gui::DisabledScope disabled(pages.size() >= ScratchWorkspace::kMaxPages ||
                                !can_capture);
    if (Button(ICON_MD_FILE_DOWNLOAD "##ScratchCapture")) {
      report(SaveCurrentSelectionToScratch());
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip("Capture selection from map to scratch");
  }

  wrap_same_line(icon_btn_w);

  const bool can_save_preset = scratch_select_active_ || page.in_use;
  {
    gui::DisabledScope disabled(!can_save_preset);
    if (Button(ICON_MD_BOOKMARK_ADD "##ScratchSavePreset")) {
      RequestSavePresetFromScratch();
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    SetTooltip(can_save_preset
                   ? "Save scratch selection or layout as a shape preset"
                   : "Draw or select a region in scratch first");
  }

  wrap_same_line(icon_btn_w);

  auto& label_ui = LabelUiStateFor(this);
  {
    std::optional<gui::StyleColorGuard> active_guard;
    if (label_ui.show_labels) {
      active_guard.emplace(
          ImGuiCol_Button,
          static_cast<ImVec4>(
              gui::ThemeManager::Get().GetCurrentTheme().accent));
    }
    if (Button(ICON_MD_LABEL "##ScratchToggleLabels")) {
      label_ui.show_labels = !label_ui.show_labels;
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip(label_ui.show_labels ? "Hide pattern & Tile16 labels on canvas"
                                    : "Show pattern & Tile16 labels on canvas");
  }

  wrap_same_line(scale_ctrl_w);

  DrawSheetScaleControl("##ScratchScale", &scratch_scale_mode_);

  wrap_same_line(icon_btn_w);

  if (Button(ICON_MD_MORE_VERT "##ScratchMore")) {
    OpenPopup("ScratchMoreMenu");
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip("Layout options");
  }

  if (BeginPopup("ScratchMoreMenu")) {
    if (BeginMenu("Rename layout")) {
      if (scratch_name_id_ != page.id || !IsAnyItemActive()) {
        scratch_name_buffer_.fill('\0');
        std::memcpy(
            scratch_name_buffer_.data(), page.name.data(),
            std::min(scratch_name_buffer_.size() - 1, page.name.size()));
        scratch_name_id_ = page.id;
      }
      SetNextItemWidth(gui::ScaledPx(140.0f));
      if (InputText("##ScratchRenameInput", scratch_name_buffer_.data(),
                    scratch_name_buffer_.size(),
                    ImGuiInputTextFlags_EnterReturnsTrue)) {
        BeginScratchEdit();
        report(scratch_workspace_.Rename(scratch_name_buffer_.data()));
        FinishScratchEdit("Rename scratch layout");
        CloseCurrentPopup();
      }
      EndMenu();
    }

    if (BeginMenu("Resize layout")) {
      if (scratch_resize_id_ != page.id || !IsAnyItemActive()) {
        scratch_resize_dimensions_[0] = page.width;
        scratch_resize_dimensions_[1] = page.height;
        scratch_resize_id_ = page.id;
      }
      SetNextItemWidth(gui::ScaledPx(120.0f));
      const bool enter_pressed = InputInt2(
          "Tiles (W x H)##ScratchResize", scratch_resize_dimensions_.data(),
          ImGuiInputTextFlags_EnterReturnsTrue);
      SameLine();
      const bool apply_clicked = Button("Apply##ScratchResize");
      if (enter_pressed || apply_clicked) {
        BeginScratchEdit();
        const auto resize = scratch_workspace_.Resize(
            scratch_resize_dimensions_[0], scratch_resize_dimensions_[1]);
        FinishScratchEdit("Resize scratch layout");
        if (resize.ok())
          report(RebuildScratchBitmapFromTileData());
        else
          report(resize);
        CloseCurrentPopup();
      }
      EndMenu();
    }

    if (MenuItem("Duplicate layout", nullptr, false,
                 pages.size() < ScratchWorkspace::kMaxPages)) {
      BeginScratchEdit();
      const auto status = scratch_workspace_.AddPage(true);
      FinishScratchEdit("Duplicate scratch layout");
      report(status.ok() ? RebuildScratchBitmapFromTileData() : status);
    }

    if (MenuItem("Clear layout")) {
      report(ClearScratchSpace());
    }

    if (MenuItem("Delete layout", nullptr, false, pages.size() > 1)) {
      BeginScratchEdit();
      const auto status = scratch_workspace_.DeletePage();
      FinishScratchEdit("Delete scratch layout");
      report(status.ok() ? RebuildScratchBitmapFromTileData() : status);
    }

    Separator();

    if (MenuItem("Copy layout as brush", nullptr, false, page.in_use)) {
      report(LoadScratchToSelection());
    }

    if (MenuItem("Save as shape preset...", nullptr, false,
                 scratch_select_active_ || page.in_use)) {
      RequestSavePresetFromScratch();
    }

    if (MenuItem("Shape Presets...")) {
      OpenShapePresetsWindow();
    }

    if (MenuItem("Refresh preview")) {
      report(RebuildScratchBitmapFromTileData());
    }

    EndPopup();
  }

  if (!scratch_bitmap_.is_active() || scratch_preview_map_ != current_map_ ||
      scratch_preview_revision_ !=
          ScratchPreviewRevision(page, tile16_blockset_, map_blockset_loaded_))
    report(RebuildScratchBitmapFromTileData());

  const float available_width = GetContentRegionAvail().x;
  const gui::AdaptiveSheetLayout scratch_layout =
      gui::ResolveAdaptiveSheetLayout(available_width, page.width * 16,
                                      page.height * 16, scratch_scale_mode_,
                                      0.5f, 4.0f, 24.0f);
  scratch_canvas_.SetGlobalScale(scratch_layout.display_scale);

  gui::CanvasFrameOptions options;
  options.canvas_size = ImVec2(page.width * 16 + 4, page.height * 16 + 4);
  options.draw_grid = false;
  options.draw_context_menu = false;
  options.draw_overlay = false;
  options.render_popups = false;
  options.use_child_window = false;

  const float scroll_child_h = std::max(
      gui::ScaledPx(150.0f),
      GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 1.5f);
  BeginChild("##ScratchSpaceScrollRegion", ImVec2(0.0f, scroll_child_h),
             ImGuiChildFlags_Borders,
             ImGuiWindowFlags_AlwaysVerticalScrollbar |
                 ImGuiWindowFlags_HorizontalScrollbar);
  auto canvas = gui::BeginCanvas(scratch_canvas_, options);
  scratch_canvas_.DrawBitmap(scratch_bitmap_, 2, 2, canvas.scale);

  const ImVec2 origin = scratch_canvas_.zero_point();
  const ImVec2 scroll = scratch_canvas_.scrolling();
  const float scale = canvas.scale;
  const float cell_size = 16.0f * scale;
  const ImVec2 grid_min(origin.x + scroll.x + 2.0f, origin.y + scroll.y + 2.0f);
  const ImVec2 grid_max(grid_min.x + page.width * cell_size,
                        grid_min.y + page.height * cell_size);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // Draw grid lines
  if (map_blockset_loaded_) {
    const ImU32 grid_color = ImGui::GetColorU32(
        static_cast<ImVec4>(theme.editor_grid.WithAlpha(45.0f / 255.0f)));
    for (int col = 0; col <= page.width; ++col) {
      const float x = grid_min.x + col * cell_size;
      canvas.draw_list->AddLineV(x, grid_min.y, grid_max.y, grid_color);
    }
    for (int row = 0; row <= page.height; ++row) {
      const float y = grid_min.y + row * cell_size;
      canvas.draw_list->AddLineH(grid_min.x, grid_max.x, y, grid_color);
    }
    canvas.draw_list->AddRect(grid_min, grid_max,
                              ImGui::GetColorU32(static_cast<ImVec4>(
                                  theme.border.WithAlpha(60.0f / 255.0f))));
  }

  // Draw Tile16 label badges and named pattern sub-region overlays on canvas.
  if (map_blockset_loaded_ && label_ui.show_labels) {
    if (page.in_use && !scratch_workspace_.state().tile_labels.empty()) {
      const ImU32 badge_col = IM_COL32(255, 214, 64, 225);
      const float tri = std::max(3.5f, 4.0f * scale);
      for (int ty = 0; ty < page.height; ++ty) {
        for (int tx = 0; tx < page.width; ++tx) {
          if (scratch_workspace_.FindTileLabel(page.tile_data[tx][ty]) !=
              nullptr) {
            const float cx = grid_min.x + (tx + 1) * cell_size;
            const float cy = grid_min.y + ty * cell_size;
            canvas.draw_list->AddTriangleFilled(
                ImVec2(cx - tri, cy + 1.0f), ImVec2(cx - 1.0f, cy + 1.0f),
                ImVec2(cx - 1.0f, cy + tri), badge_col);
          }
        }
      }
    }
    for (const auto& pat : page.patterns) {
      const bool is_selected = (pat.id == label_ui.selected_pattern_id);
      const float px0 = grid_min.x + pat.x * cell_size;
      const float py0 = grid_min.y + pat.y * cell_size;
      const float px1 = grid_min.x + (pat.x + pat.width) * cell_size;
      const float py1 = grid_min.y + (pat.y + pat.height) * cell_size;
      const ImU32 border = ColorForPatternRole(pat.role, is_selected);
      if (is_selected) {
        canvas.draw_list->AddRectFilled(ImVec2(px0, py0), ImVec2(px1, py1),
                                        IM_COL32(255, 255, 255, 36));
      }
      canvas.draw_list->AddRect(ImVec2(px0, py0), ImVec2(px1, py1), border,
                                0.0f, is_selected ? 2.5f : 1.75f);
      const ImVec2 label_sz = ImGui::CalcTextSize(pat.name.c_str());
      const ImVec2 pill_min(px0 + 1.0f, py0 + 1.0f);
      const ImVec2 pill_max(px0 + label_sz.x + 7.0f, py0 + label_sz.y + 3.0f);
      canvas.draw_list->AddRectFilled(pill_min, pill_max,
                                      IM_COL32(18, 22, 30, 210), 2.0f);
      canvas.draw_list->AddText(ImVec2(px0 + 4.0f, py0 + 2.0f), border,
                                pat.name.c_str());
    }
  }

  // Render existing selection rectangle if active
  if (scratch_select_active_) {
    const float x0 = grid_min.x + scratch_select_min_.x * cell_size;
    const float y0 = grid_min.y + scratch_select_min_.y * cell_size;
    const float x1 = grid_min.x + (scratch_select_max_.x + 1.0f) * cell_size;
    const float y1 = grid_min.y + (scratch_select_max_.y + 1.0f) * cell_size;
    canvas.draw_list->AddRectFilled(
        ImVec2(x0, y0), ImVec2(x1, y1),
        ImGui::GetColorU32(static_cast<ImVec4>(
            theme.editor_selection.WithAlpha(50.0f / 255.0f))));
    canvas.draw_list->AddRect(
        ImVec2(x0, y0), ImVec2(x1, y1),
        ImGui::GetColorU32(
            static_cast<ImVec4>(theme.text_primary.WithAlpha(220.0f / 255.0f))),
        0.0f, 2.0f);
  }

  if (scratch_selecting_ || (canvas.hovered && map_blockset_loaded_)) {
    const auto cursor = ScratchMousePosition(scratch_canvas_);
    const int x = static_cast<int>(std::floor(cursor.x / 16.0f));
    const int y = static_cast<int>(std::floor(cursor.y / 16.0f));

    // Right mouse drag-selection (Tile16 Select Rect)
    if (canvas.hovered && map_blockset_loaded_ &&
        IsMouseClicked(ImGuiMouseButton_Right) && x >= 0 && y >= 0 &&
        x < page.width && y < page.height) {
      scratch_selecting_ = true;
      scratch_drag_start_ = ImVec2(x, y);
      scratch_select_min_ = scratch_drag_start_;
      scratch_select_max_ = scratch_drag_start_;
    }

    if (scratch_selecting_ && IsMouseDragging(ImGuiMouseButton_Right)) {
      int cur_x = std::clamp(x, 0, page.width - 1);
      int cur_y = std::clamp(y, 0, page.height - 1);
      int min_x = std::min(static_cast<int>(scratch_drag_start_.x), cur_x);
      int min_y = std::min(static_cast<int>(scratch_drag_start_.y), cur_y);
      int max_x = std::max(static_cast<int>(scratch_drag_start_.x), cur_x);
      int max_y = std::max(static_cast<int>(scratch_drag_start_.y), cur_y);
      scratch_select_min_ = ImVec2(min_x, min_y);
      scratch_select_max_ = ImVec2(max_x, max_y);

      // Draw active dragging rect
      const float x0 = grid_min.x + min_x * cell_size;
      const float y0 = grid_min.y + min_y * cell_size;
      const float x1 = grid_min.x + (max_x + 1.0f) * cell_size;
      const float y1 = grid_min.y + (max_y + 1.0f) * cell_size;
      canvas.draw_list->AddRectFilled(
          ImVec2(x0, y0), ImVec2(x1, y1),
          ImGui::GetColorU32(
              static_cast<ImVec4>(theme.info.WithAlpha(70.0f / 255.0f))));
      canvas.draw_list->AddRect(
          ImVec2(x0, y0), ImVec2(x1, y1),
          ImGui::GetColorU32(static_cast<ImVec4>(theme.text_primary)), 0.0f,
          2.0f);
    }

    if (scratch_selecting_ && !IsMouseDown(ImGuiMouseButton_Right)) {
      scratch_selecting_ = false;
      int start_x = static_cast<int>(scratch_drag_start_.x);
      int start_y = static_cast<int>(scratch_drag_start_.y);
      int end_x = std::clamp(x, 0, page.width - 1);
      int end_y = std::clamp(y, 0, page.height - 1);

      if (start_x == end_x && start_y == end_y) {
        // Single right click: sample Tile16
        RequestTile16Selection(page.tile_data[start_x][start_y]);
        scratch_select_active_ = false;
      } else {
        int min_x = std::min(start_x, end_x);
        int max_x = std::max(start_x, end_x);
        int min_y = std::min(start_y, end_y);
        int max_y = std::max(start_y, end_y);
        TileBrush brush;
        brush.width = max_x - min_x + 1;
        brush.height = max_y - min_y + 1;
        brush.tile_ids.reserve(brush.width * brush.height);
        for (int row = min_y; row <= max_y; ++row) {
          for (int col = min_x; col <= max_x; ++col) {
            brush.tile_ids.push_back(page.tile_data[col][row]);
          }
        }
        SetSelectionBrush(std::move(brush));
        scratch_select_active_ = true;
        scratch_select_min_ = ImVec2(min_x, min_y);
        scratch_select_max_ = ImVec2(max_x, max_y);
      }
    }

    if (canvas.hovered && map_blockset_loaded_) {
      // Brush stamp or single-tile paint
      if (x >= 0 && y >= 0 && x < page.width && y < page.height) {
        if (active_brush && active_brush->valid()) {
          // Draw brush ghost preview with atlas textures
          const float bx0 = grid_min.x + x * cell_size;
          const float by0 = grid_min.y + y * cell_size;
          const float bx1 = grid_min.x + (x + active_brush->width) * cell_size;
          const float by1 = grid_min.y + (y + active_brush->height) * cell_size;

          if (tile16_blockset_.atlas.is_active()) {
            const int cols = std::max(1, tile16_blockset_.atlas.width() / 16);
            const float atlas_w =
                static_cast<float>(tile16_blockset_.atlas.width());
            const float atlas_h =
                static_cast<float>(tile16_blockset_.atlas.height());
            if (atlas_w > 0.0f && atlas_h > 0.0f) {
              const ImU32 preview_tint = ImGui::GetColorU32(static_cast<ImVec4>(
                  gui::Color{1.0f, 1.0f, 1.0f, 170.0f / 255.0f}));
              for (int by = 0; by < active_brush->height; ++by) {
                for (int bx = 0; bx < active_brush->width; ++bx) {
                  if (x + bx < 0 || x + bx >= page.width || y + by < 0 ||
                      y + by >= page.height)
                    continue;
                  const int brush_idx = by * active_brush->width + bx;
                  if (brush_idx >=
                      static_cast<int>(active_brush->tile_ids.size()))
                    continue;
                  const int tile_id = active_brush->tile_ids[brush_idx];
                  const float tx0 = grid_min.x + (x + bx) * cell_size;
                  const float ty0 = grid_min.y + (y + by) * cell_size;
                  if (TileBrush::IsTransparent(tile_id)) {
                    canvas.draw_list->AddRect(
                        ImVec2(tx0, ty0),
                        ImVec2(tx0 + cell_size, ty0 + cell_size),
                        ImGui::GetColorU32(static_cast<ImVec4>(
                            theme.selection_primary.WithAlpha(90.0f /
                                                              255.0f))));
                    continue;
                  }
                  const int tile_col = tile_id % cols;
                  const int tile_row = tile_id / cols;
                  const float uv0_x = (tile_col * 16.0f) / atlas_w;
                  const float uv0_y = (tile_row * 16.0f) / atlas_h;
                  const float uv1_x = ((tile_col + 1) * 16.0f) / atlas_w;
                  const float uv1_y = ((tile_row + 1) * 16.0f) / atlas_h;
                  canvas.draw_list->AddImage(
                      (ImTextureID)(intptr_t)tile16_blockset_.atlas.texture(),
                      ImVec2(tx0, ty0),
                      ImVec2(tx0 + cell_size, ty0 + cell_size),
                      ImVec2(uv0_x, uv0_y), ImVec2(uv1_x, uv1_y), preview_tint);
                }
              }
            }
          }
          canvas.draw_list->AddRect(
              ImVec2(bx0, by0), ImVec2(bx1, by1),
              ImGui::GetColorU32(static_cast<ImVec4>(
                  theme.selection_primary.WithAlpha(220.0f / 255.0f))),
              0.0f, 2.0f);

          if (IsMouseClicked(ImGuiMouseButton_Left)) {
            BeginScratchEdit();
            const auto status = scratch_workspace_.Stamp(*active_brush, x, y);
            FinishScratchEdit("Stamp scratch layout");
            if (!status.ok())
              report(status);
            else
              report(RebuildScratchBitmapFromTileData());
          }
        } else {
          // Hover cursor box on single tile
          const float hx0 = grid_min.x + x * cell_size;
          const float hy0 = grid_min.y + y * cell_size;
          canvas.draw_list->AddRect(
              ImVec2(hx0, hy0), ImVec2(hx0 + cell_size, hy0 + cell_size),
              ImGui::GetColorU32(static_cast<ImVec4>(
                  theme.editor_cursor.WithAlpha(180.0f / 255.0f))),
              0.0f, 1.5f);

          if (IsMouseClicked(ImGuiMouseButton_Left)) {
            BeginScratchEdit();
            scratch_paint_gesture_owned_ = true;
          }
          if (scratch_paint_gesture_owned_ &&
              IsMouseDown(ImGuiMouseButton_Left))
            DrawScratchSpaceEdits();
        }

        // Hover to View tooltip: show tile info, Tile16 label, patterns, usage, preview
        if (!scratch_selecting_ && !IsMouseDown(ImGuiMouseButton_Left) &&
            !IsMouseDown(ImGuiMouseButton_Right) && page.in_use) {
          const int tile_id = page.tile_data[x][y];
          if (ImGui::BeginTooltip()) {
            ImGui::Text(tr("Tile %d (0x%03X)"), tile_id, tile_id);
            if (const auto* lbl = scratch_workspace_.FindTileLabel(tile_id);
                lbl != nullptr) {
              ImGui::TextColored(
                  static_cast<ImVec4>(theme.accent), "%s%s", lbl->name.c_str(),
                  lbl->category.empty()
                      ? ""
                      : absl::StrFormat(" [%s]", lbl->category.c_str())
                            .c_str());
              if (!lbl->notes.empty()) {
                ImGui::PushTextWrapPos(gui::ScaledPx(280.0f));
                ImGui::TextUnformatted(lbl->notes.c_str());
                ImGui::PopTextWrapPos();
              }
            }
            const auto pat_hits = scratch_workspace_.PatternsAtCell(x, y);
            for (const auto* pat : pat_hits) {
              ImGui::TextColored(
                  static_cast<ImVec4>(theme.warning), "Pattern: %s (%s)",
                  pat->name.c_str(),
                  pat->role.empty() ? "pattern" : pat->role.c_str());
              if (!pat->notes.empty()) {
                ImGui::PushTextWrapPos(gui::ScaledPx(280.0f));
                ImGui::TextDisabled("%s", pat->notes.c_str());
                ImGui::PopTextWrapPos();
              }
            }
            ImGui::TextDisabled("Scratch: (%d, %d)", x, y);
            const int usage = GetTile16UsageCount(tile_id);
            if (usage > 0) {
              ImGui::Text(tr("Placed %d times (%s)"), usage,
                          GetTile16ScopeLabel().c_str());
            }
            if (tile16_blockset_.atlas.is_active()) {
              const int cols = std::max(1, tile16_blockset_.atlas.width() / 16);
              const int tile_col = tile_id % cols;
              const int tile_row = tile_id / cols;
              const float atlas_w =
                  static_cast<float>(tile16_blockset_.atlas.width());
              const float atlas_h =
                  static_cast<float>(tile16_blockset_.atlas.height());
              if (atlas_w > 0 && atlas_h > 0) {
                const float uv0_x = (tile_col * 16.0f) / atlas_w;
                const float uv0_y = (tile_row * 16.0f) / atlas_h;
                const float uv1_x = ((tile_col + 1) * 16.0f) / atlas_w;
                const float uv1_y = ((tile_row + 1) * 16.0f) / atlas_h;
                ImGui::Image(
                    (ImTextureID)(intptr_t)tile16_blockset_.atlas.texture(),
                    gui::ScaledSize(64.0f, 64.0f), ImVec2(uv0_x, uv0_y),
                    ImVec2(uv1_x, uv1_y));
              }
            }
            ImGui::EndTooltip();
          }
        }
      }
    }
  }
  gui::EndCanvas(scratch_canvas_, canvas, options);
  EndChild();
  if (!IsMouseDown(ImGuiMouseButton_Left)) {
    FinishScratchEdit("Paint scratch layout");
    if (scratch_save_status_.ok())
      (void)FlushScratchPadIfDirty();
  }
  if (!scratch_action_status_.ok())
    TextWrapped("Scratch action: %s",
                std::string(scratch_action_status_.message()).c_str());
  if (!scratch_save_status_.ok()) {
    TextWrapped("Unsaved scratch layouts: %s",
                std::string(scratch_save_status_.message()).c_str());
    if (Button(tr("Retry scratch save")))
      (void)FlushScratchPadIfDirty();
  }

  // --- Collapsible Patterns, Tile16 Labels & Agent Pattern Book Drawer ---
  if (label_ui.synced_page_id != page.id) {
    label_ui.synced_page_id = page.id;
    label_ui.selected_pattern_id = 0;
    CopyTextBuf(ScratchWorkspace::JoinTagsCsv(page.tags),
                label_ui.page_tags.data(), label_ui.page_tags.size());
    CopyTextBuf(page.notes, label_ui.page_notes.data(),
                label_ui.page_notes.size());
  }
  if (label_ui.synced_tile_id != current_tile16_) {
    label_ui.synced_tile_id = current_tile16_;
    if (const auto* lbl = scratch_workspace_.FindTileLabel(current_tile16_);
        lbl != nullptr) {
      CopyTextBuf(lbl->name, label_ui.tile_name.data(),
                  label_ui.tile_name.size());
      label_ui.tile_cat_idx =
          FindComboIndex(kTileLabelCategories, 8, lbl->category);
      CopyTextBuf(ScratchWorkspace::JoinTagsCsv(lbl->tags),
                  label_ui.tile_tags.data(), label_ui.tile_tags.size());
      CopyTextBuf(lbl->notes, label_ui.tile_notes.data(),
                  label_ui.tile_notes.size());
    } else {
      label_ui.tile_name[0] = '\0';
      label_ui.tile_cat_idx = 0;
      label_ui.tile_tags[0] = '\0';
      label_ui.tile_notes[0] = '\0';
    }
  }
  {
    const std::string default_book =
        DefaultPatternBookPath(dependencies_.project);
    if (default_book != label_ui.bound_project_dir) {
      label_ui.bound_project_dir = default_book;
      if (!default_book.empty()) {
        CopyTextBuf(default_book, label_ui.export_path.data(),
                    label_ui.export_path.size());
      }
    }
  }

  const std::string drawer_title = absl::StrFormat(
      ICON_MD_BOOKMARKS
      " Patterns (%zu) & Tile16 Labels (%zu)###ScratchPatternBookDrawer",
      page.patterns.size(), scratch_workspace_.state().tile_labels.size());
  if (label_ui.force_open_drawer) {
    SetNextItemOpen(true, ImGuiCond_Always);
    label_ui.force_open_drawer = false;
  }
  if (CollapsingHeader(drawer_title.c_str())) {
    if (BeginTabBar("##ScratchMetaTabs")) {
      // --- Tab 1: Sub-region Pattern Labels ---
      if (BeginTabItem("Patterns")) {
        const int rx = scratch_select_active_
                           ? static_cast<int>(scratch_select_min_.x)
                           : 0;
        const int ry = scratch_select_active_
                           ? static_cast<int>(scratch_select_min_.y)
                           : 0;
        const int rw = scratch_select_active_
                           ? static_cast<int>(scratch_select_max_.x -
                                              scratch_select_min_.x) +
                                 1
                           : page.width;
        const int rh = scratch_select_active_
                           ? static_cast<int>(scratch_select_max_.y -
                                              scratch_select_min_.y) +
                                 1
                           : page.height;
        TextDisabled(scratch_select_active_
                         ? "Target rect: selection (%d,%d) %dx%d"
                         : "Target rect: full layout (0,0) %dx%d (right-drag "
                           "to select sub-region)",
                     scratch_select_active_ ? rx : rw,
                     scratch_select_active_ ? ry : rh, rw, rh);

        const float role_w = gui::ScaledPx(105.0f);
        const float pat_name_w = std::max(
            gui::ScaledPx(110.0f),
            std::min(gui::ScaledPx(160.0f),
                     GetContentRegionAvail().x - role_w - style.ItemSpacing.x));
        SetNextItemWidth(pat_name_w);
        InputTextWithHint("##PatName", "Pattern name (e.g. sand_grass_nw)",
                          label_ui.pattern_name.data(),
                          label_ui.pattern_name.size());
        SameLine();
        SetNextItemWidth(std::max(role_w, GetContentRegionAvail().x));
        Combo("##PatRole", &label_ui.pattern_role_idx, kPatternRoles, 6);

        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PatTags", "Tags (csv, e.g. lyra_sea, shoreline)",
                          label_ui.pattern_tags.data(),
                          label_ui.pattern_tags.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint(
            "##PatNotes", "Placement / corner spacing rules for agents & team",
            label_ui.pattern_notes.data(), label_ui.pattern_notes.size());

        const bool editing_existing =
            (label_ui.selected_pattern_id != 0 &&
             scratch_workspace_.FindPattern(label_ui.selected_pattern_id) !=
                 nullptr);
        if (Button(editing_existing ? ICON_MD_SAVE " Update Pattern"
                                    : ICON_MD_ADD_BOX " Label Pattern")) {
          ScratchPatternAnnotation pat;
          pat.id = label_ui.selected_pattern_id;
          pat.name = label_ui.pattern_name.data();
          pat.role = kPatternRoles[std::clamp(label_ui.pattern_role_idx, 0, 5)];
          pat.tags =
              ScratchWorkspace::ParseTagsCsv(label_ui.pattern_tags.data());
          pat.notes = label_ui.pattern_notes.data();
          if (editing_existing && !scratch_select_active_) {
            const auto* prev =
                scratch_workspace_.FindPattern(label_ui.selected_pattern_id);
            pat.x = prev->x;
            pat.y = prev->y;
            pat.width = prev->width;
            pat.height = prev->height;
          } else {
            pat.x = rx;
            pat.y = ry;
            pat.width = rw;
            pat.height = rh;
          }
          BeginScratchEdit();
          absl::Status st;
          if (editing_existing) {
            st = scratch_workspace_.UpdatePattern(pat);
          } else {
            auto added = scratch_workspace_.AddPattern(std::move(pat));
            st = added.status();
            if (added.ok()) {
              label_ui.selected_pattern_id = *added;
            }
          }
          FinishScratchEdit(editing_existing ? "Update scratch pattern label"
                                             : "Add scratch pattern label");
          report(st);
          if (st.ok()) {
            (void)FlushScratchPadIfDirty();
          }
        }
        if (editing_existing) {
          SameLine();
          if (Button("New...")) {
            label_ui.selected_pattern_id = 0;
            label_ui.pattern_name[0] = '\0';
            label_ui.pattern_tags[0] = '\0';
            label_ui.pattern_notes[0] = '\0';
          }
        }

        if (!page.patterns.empty()) {
          Separator();
          if (BeginChild("##ScratchPatList",
                         ImVec2(0.0f, gui::ScaledPx(110.0f)),
                         ImGuiChildFlags_Borders)) {
            uint64_t pending_delete = 0;
            for (const auto& pat : page.patterns) {
              gui::IdScope pid(static_cast<int>(pat.id));
              const bool sel = (pat.id == label_ui.selected_pattern_id);
              const std::string lbl = absl::StrFormat(
                  "%s [%s] (%dx%d @ %d,%d)", pat.name.c_str(),
                  pat.role.empty() ? "pattern" : pat.role.c_str(), pat.width,
                  pat.height, pat.x, pat.y);
              if (Selectable(lbl.c_str(), sel,
                             ImGuiSelectableFlags_AllowOverlap)) {
                label_ui.selected_pattern_id = pat.id;
                CopyTextBuf(pat.name, label_ui.pattern_name.data(),
                            label_ui.pattern_name.size());
                label_ui.pattern_role_idx =
                    FindComboIndex(kPatternRoles, 6, pat.role);
                CopyTextBuf(ScratchWorkspace::JoinTagsCsv(pat.tags),
                            label_ui.pattern_tags.data(),
                            label_ui.pattern_tags.size());
                CopyTextBuf(pat.notes, label_ui.pattern_notes.data(),
                            label_ui.pattern_notes.size());
              }
              const float pat_actions_w =
                  CalcTextSize("Brush").x + style.FramePadding.x * 2.0f +
                  GetFrameHeight() + style.ItemSpacing.x * 2.0f;
              SameLine(std::max(gui::ScaledPx(140.0f),
                                GetContentRegionAvail().x - pat_actions_w));
              if (SmallButton("Brush")) {
                SetSelectionBrush(page.PatternAsBrush(pat));
                scratch_select_active_ = true;
                scratch_select_min_ = ImVec2(static_cast<float>(pat.x),
                                             static_cast<float>(pat.y));
                scratch_select_max_ =
                    ImVec2(static_cast<float>(pat.x + pat.width - 1),
                           static_cast<float>(pat.y + pat.height - 1));
              }
              SameLine();
              if (gui::CenteredIconButton(ICON_MD_DELETE "##DeletePattern",
                                          ImGui::GetFrameHeight())) {
                pending_delete = pat.id;
              }
            }
            if (pending_delete != 0) {
              BeginScratchEdit();
              const auto st = scratch_workspace_.RemovePattern(pending_delete);
              FinishScratchEdit("Remove scratch pattern label");
              if (label_ui.selected_pattern_id == pending_delete) {
                label_ui.selected_pattern_id = 0;
              }
              report(st);
              if (st.ok()) {
                (void)FlushScratchPadIfDirty();
              }
            }
            EndChild();
          }
        }
        EndTabItem();
      }

      // --- Tab 2: Labeled Tile16 Dictionary ---
      if (BeginTabItem("Tile16 Labels")) {
        Text("Active Tile16: $%03X (%d)", current_tile16_, current_tile16_);
        SameLine();
        TextDisabled("(right-click any scratch cell to pick)");

        const float cat_w = gui::ScaledPx(105.0f);
        const float tile_lbl_w = std::max(
            gui::ScaledPx(110.0f),
            std::min(gui::ScaledPx(150.0f),
                     GetContentRegionAvail().x - cat_w - style.ItemSpacing.x));
        SetNextItemWidth(tile_lbl_w);
        InputTextWithHint("##TileLblName", "Label (e.g. sand_grass_edge_n)",
                          label_ui.tile_name.data(), label_ui.tile_name.size());
        SameLine();
        SetNextItemWidth(std::max(cat_w, GetContentRegionAvail().x));
        Combo("##TileLblCat", &label_ui.tile_cat_idx, kTileLabelCategories, 8);

        SetNextItemWidth(-1.0f);
        InputTextWithHint("##TileLblTags", "Tags (csv)",
                          label_ui.tile_tags.data(), label_ui.tile_tags.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint(
            "##TileLblNotes", "Adjacency / collision / usage notes",
            label_ui.tile_notes.data(), label_ui.tile_notes.size());

        if (Button(ICON_MD_LABEL " Save Tile16 Label")) {
          ScratchTileLabel lbl;
          lbl.tile_id = current_tile16_;
          lbl.name = label_ui.tile_name.data();
          lbl.category =
              kTileLabelCategories[std::clamp(label_ui.tile_cat_idx, 0, 7)];
          lbl.tags = ScratchWorkspace::ParseTagsCsv(label_ui.tile_tags.data());
          lbl.notes = label_ui.tile_notes.data();
          lbl.source_map = current_map_;
          BeginScratchEdit();
          const auto st = scratch_workspace_.SetTileLabel(std::move(lbl));
          FinishScratchEdit("Label Tile16 in scratch dictionary");
          report(st);
          if (st.ok()) {
            (void)FlushScratchPadIfDirty();
          }
        }
        if (scratch_workspace_.FindTileLabel(current_tile16_) != nullptr) {
          SameLine();
          if (Button(ICON_MD_DELETE " Remove Label")) {
            BeginScratchEdit();
            scratch_workspace_.RemoveTileLabel(current_tile16_);
            FinishScratchEdit("Remove Tile16 label");
            label_ui.tile_name[0] = '\0';
            label_ui.tile_tags[0] = '\0';
            label_ui.tile_notes[0] = '\0';
            (void)FlushScratchPadIfDirty();
          }
        }

        if (!scratch_workspace_.state().tile_labels.empty()) {
          Separator();
          SetNextItemWidth(-1.0f);
          InputTextWithHint(
              "##TileLblFilter", ICON_MD_SEARCH " Filter labeled Tile16s...",
              label_ui.tile_filter.data(), label_ui.tile_filter.size());
          const std::string filt = absl::AsciiStrToLower(
              std::string_view(label_ui.tile_filter.data()));
          if (BeginChild("##ScratchTileLblList",
                         ImVec2(0.0f, gui::ScaledPx(100.0f)),
                         ImGuiChildFlags_Borders)) {
            for (const auto& [tid, lbl] :
                 scratch_workspace_.state().tile_labels) {
              const std::string row = absl::StrFormat(
                  "$%03X  %s  [%s]", tid, lbl.name.c_str(),
                  lbl.category.empty() ? "tile" : lbl.category.c_str());
              if (!filt.empty() &&
                  absl::AsciiStrToLower(row).find(filt) == std::string::npos) {
                continue;
              }
              if (Selectable(row.c_str(), tid == current_tile16_)) {
                RequestTile16Selection(tid);
              }
            }
            EndChild();
          }
        }
        EndTabItem();
      }

      // --- Tab 3: Page Notes & Project Pattern Book Export ---
      if (BeginTabItem("Pattern Book")) {
        TextDisabled("Layout metadata (%s):", page.name.c_str());
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PageTags", "Layout tags (csv)",
                          label_ui.page_tags.data(), label_ui.page_tags.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint(
            "##PageNotes", "Layout notes / design rules for agents & team",
            label_ui.page_notes.data(), label_ui.page_notes.size());
        if (Button(ICON_MD_CHECK " Apply Page Notes")) {
          BeginScratchEdit();
          const auto st = scratch_workspace_.SetPageMetadata(
              ScratchWorkspace::ParseTagsCsv(label_ui.page_tags.data()),
              label_ui.page_notes.data());
          FinishScratchEdit("Update scratch layout metadata");
          report(st);
          if (st.ok()) {
            (void)FlushScratchPadIfDirty();
          }
        }

        Separator();
        TextUnformatted("Agent-Readable Project Pattern Book JSON:");
        SetNextItemWidth(-1.0f);
        InputTextWithHint(
            "##PatternBookPath", "Path to scratch_patterns.json...",
            label_ui.export_path.data(), label_ui.export_path.size());
        if (Button(ICON_MD_FILE_UPLOAD " Export Pattern Book")) {
          const auto st = scratch_workspace_.ExportPatternBook(
              std::filesystem::path(label_ui.export_path.data()));
          if (st.ok()) {
            label_ui.export_status =
                absl::StrFormat("Exported %zu Tile16 labels & layouts to %s",
                                scratch_workspace_.state().tile_labels.size(),
                                label_ui.export_path.data());
            label_ui.export_status_is_error = false;
          } else {
            label_ui.export_status = std::string(st.message());
            label_ui.export_status_is_error = true;
          }
        }
        SameLine();
        if (Button(ICON_MD_FILE_DOWNLOAD " Import / Merge")) {
          BeginScratchEdit();
          const auto st = scratch_workspace_.ImportPatternBook(
              std::filesystem::path(label_ui.export_path.data()));
          FinishScratchEdit("Import pattern book into scratch workspace");
          if (st.ok()) {
            label_ui.export_status = "Merged pattern book into scratch space.";
            label_ui.export_status_is_error = false;
            label_ui.synced_page_id = 0;
            label_ui.synced_tile_id = -1;
            report(RebuildScratchBitmapFromTileData());
            (void)FlushScratchPadIfDirty();
          } else {
            label_ui.export_status = std::string(st.message());
            label_ui.export_status_is_error = true;
          }
        }
        if (!label_ui.export_status.empty()) {
          TextColored(label_ui.export_status_is_error
                          ? static_cast<ImVec4>(theme.error)
                          : static_cast<ImVec4>(theme.success),
                      "%s", label_ui.export_status.c_str());
        }
        EndTabItem();
      }
      EndTabBar();
    }
  }
  return absl::OkStatus();
}

void OverworldEditor::DrawScratchSpaceEdits() {
  const auto cursor = ScratchMousePosition(scratch_canvas_);
  const int x = static_cast<int>(std::floor(cursor.x / 16.0f));
  const int y = static_cast<int>(std::floor(cursor.y / 16.0f));
  auto& page = scratch_workspace_.current();
  if (x < 0 || y < 0 || x >= page.width || y >= page.height ||
      current_tile16_ < 0 || current_tile16_ > 0xFFFF)
    return;
  if (page.in_use && page.tile_data[x][y] == current_tile16_)
    return;
  if (scratch_workspace_.Stamp({1, 1, {current_tile16_}}, x, y).ok()) {
    MarkScratchSpaceDirty();
    UpdateScratchBitmapTile(x, y, current_tile16_);
  }
}

void OverworldEditor::DrawScratchSpacePattern() {
  if (!dependencies_.shared_clipboard ||
      !dependencies_.shared_clipboard->has_overworld_tile16)
    return;
  const auto& clipboard = *dependencies_.shared_clipboard;
  const auto cursor = ScratchMousePosition(scratch_canvas_);
  BeginScratchEdit();
  const auto status = scratch_workspace_.Stamp(
      {clipboard.overworld_width, clipboard.overworld_height,
       clipboard.overworld_tile16_ids},
      static_cast<int>(std::floor(cursor.x / 16.0f)),
      static_cast<int>(std::floor(cursor.y / 16.0f)));
  FinishScratchEdit("Stamp scratch layout");
  if (status.ok())
    (void)RebuildScratchBitmapFromTileData();
  else
    status_ = status;
}

void OverworldEditor::UpdateScratchBitmapTile(int tile_x, int tile_y,
                                              int tile_id) {
  const auto tile = gfx::GetTilemapData(tile16_blockset_, tile_id);
  if (tile.size() != 16 * 16)
    return;
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x)
      scratch_bitmap_.WriteToPixel(
          (tile_y * 16 + y) * scratch_bitmap_.width() + tile_x * 16 + x,
          tile[y * 16 + x]);
  scratch_bitmap_.set_modified(true);
  gfx::Arena::Get().QueueTextureCommand(gfx::Arena::TextureCommandType::UPDATE,
                                        &scratch_bitmap_);
}

absl::Status OverworldEditor::SaveCurrentSelectionToScratch() {
  const auto* brush =
      tile_painting_ ? tile_painting_->selection_brush() : nullptr;
  if (!brush)
    return absl::FailedPreconditionError("Select an overworld rectangle first");
  BeginScratchEdit();
  const auto status = scratch_workspace_.Capture(*brush, current_map_);
  FinishScratchEdit("Capture map selection in scratch layout");
  RETURN_IF_ERROR(status);
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  return FlushScratchPadIfDirty();
}

absl::Status OverworldEditor::LoadScratchToSelection() {
  const auto& page = scratch_workspace_.current();
  if (!page.in_use)
    return absl::FailedPreconditionError("Scratch layout is empty");
  const auto brush = page.AsBrush();
  if (overworld_.is_loaded() &&
      std::any_of(brush.tile_ids.begin(), brush.tile_ids.end(), [this](int id) {
        return !TileBrush::IsTransparent(id) &&
               id >= static_cast<int>(overworld_.tiles16().size());
      }))
    return absl::FailedPreconditionError(
        "Scratch layout references Tile16 IDs absent from this ROM");
  SetSelectionBrush(brush);
  return absl::OkStatus();
}

absl::Status OverworldEditor::ClearScratchSpace() {
  BeginScratchEdit();
  scratch_workspace_.Clear();
  FinishScratchEdit("Clear scratch layout");
  scratch_select_active_ = false;
  ClearSelectionBrush();
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  return FlushScratchPadIfDirty();
}

}  // namespace yaze::editor
