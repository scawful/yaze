#include "app/editor/graphics/pixel_editor_panel.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/sheet_image_import.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/platform/sdl_compat.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {
namespace {
constexpr char kDonorStampPayload[] = "YAZE_DONOR_STAMP";
constexpr int kWidth = 128;
constexpr int kHeight = 32;

// Artwork uses the source palette even when the editor theme changes.
ImU32 DonorInk(int red, int green, int blue, int alpha) {
  return IM_COL32(red, green, blue, alpha);  // yaze-lint: allow-color
}

std::string SheetName(int sheet) {
  return absl::StrFormat("ROM sheet $%02X", sheet);
}
}  // namespace

void PixelEditorPanel::SetRom(Rom* rom) {
  if (rom_ != rom) {
    donor_ = {};
    if (state_->current_tool == PixelTool::kStamp)
      state_->SetTool(PixelTool::kPencil);
  }
  rom_ = rom;
}

void PixelEditorPanel::UseImportedDonor(const ImportedSheetImage& image) {
  if (image.width <= 0 || image.height <= 0 || image.max_index > 15 ||
      image.indices.size() != static_cast<size_t>(image.width) * image.height)
    return;
  donor_ = {};
  donor_.open = donor_.use_image = true;
  donor_.image = std::make_shared<ImportedSheetImage>(image);
  donor_.x1 = std::min(image.width, 8) - 1;
  donor_.y1 = std::min(image.height, 8) - 1;
  if (state_->current_tool == PixelTool::kStamp)
    state_->SetTool(PixelTool::kPencil);
}

absl::Status PixelEditorPanel::CaptureDonorStamp() {
  const auto* asset = donor_.scratch && scratch_view_
                          ? scratch_view_->AssetById(*donor_.scratch)
                          : nullptr;
  absl::Span<const uint8_t> pixels;
  const auto* image = donor_.use_image ? donor_.image.get() : nullptr;
  const int width = image ? image->width : kWidth;
  const int height = image ? image->height : kHeight;
  if (image) {
    pixels = image->indices;
  } else if (asset) {
    pixels = asset->pixels;
  } else if (!donor_.scratch && state_->game_data && donor_.sheet >= 0 &&
             state_->game_data->sheet_store.HasSheet(donor_.sheet)) {
    pixels = state_->game_data->sheet_store.Sheet(donor_.sheet);
  }
  const int x = std::min(donor_.x0, donor_.x1);
  const int y = std::min(donor_.y0, donor_.y1);
  const int right = std::max(donor_.x0, donor_.x1);
  const int bottom = std::max(donor_.y0, donor_.y1);
  if (pixels.size() != static_cast<size_t>(width) * height || x < 0 || y < 0 ||
      right >= width || bottom >= height)
    return absl::FailedPreconditionError(
        "Choose a rectangle on a loaded donor sheet.");
  if (asset && !asset->ContainsPixel(right, bottom))
    return absl::OutOfRangeError(
        "The selection extends past the donor's last tile.");
  PixelSelection stamp;
  stamp.width = right - x + 1;
  stamp.height = bottom - y + 1;
  if (stamp.width > kWidth || stamp.height > kHeight)
    return absl::OutOfRangeError(
        "Select a rectangle up to 128 x 32 pixels for one sheet page.");
  stamp.pixel_data.reserve(stamp.width * stamp.height);
  for (int row = y; row <= bottom; ++row) {
    const auto start = pixels.begin() + row * width + x;
    stamp.pixel_data.insert(stamp.pixel_data.end(), start, start + stamp.width);
  }
  donor_.stamp = std::move(stamp);
  return absl::OkStatus();
}

absl::Status PixelEditorPanel::CheckStampPlacement(const PixelSelection& stamp,
                                                   int x, int y,
                                                   bool skip_zero) const {
  const int w = stamp.width;
  const int h = stamp.height;
  if (w <= 0 || h <= 0 || w > kWidth || h > kHeight ||
      stamp.pixel_data.size() != static_cast<size_t>(w * h))
    return absl::InvalidArgumentError("Select the source pixels first.");
  const auto* asset = ActiveScratchAsset();
  if (!asset &&
      (!ActiveSheetStore(*state_) ||
       !state_->game_data->sheet_store.HasSheet(state_->current_sheet_id) ||
       zelda3::GetGfxSheetStorageKind(state_->current_sheet_id) ==
           zelda3::GfxSheetStorageKind::kCompressed2bpp))
    return absl::FailedPreconditionError(
        "Open a writable ROM sheet or project asset.");
  if (x < 0 || y < 0 || x + w > kWidth || y + h > kHeight ||
      (asset && !asset->ContainsPixel(x + w - 1, y + h - 1)))
    return absl::OutOfRangeError(
        "Move the rectangle inside the destination artwork.");
  std::array<bool, 16> used{};
  for (uint8_t pixel : stamp.pixel_data) {
    if (pixel >= used.size() ||
        (!used[pixel] && !IsColorAllowed(pixel) && !(skip_zero && pixel == 0)))
      return absl::InvalidArgumentError(
          absl::StrFormat("Color %d is unavailable on this sheet. Remap the "
                          "selection in Image Import.",
                          pixel));
    used[pixel] = true;
  }
  return absl::OkStatus();
}

void PixelEditorPanel::PaintDonorStamp(int x, int y) {
  if (donor_.tile_grid) {
    x = x / 8 * 8;
    y = y / 8 * 8;
  }
  const auto& stamp = donor_.stamp;
  if (const auto valid = CheckStampPlacement(stamp, x, y, donor_.skip_zero);
      !valid.ok()) {
    donor_.feedback = std::string(valid.message());
    return;
  }
  if (!HasActiveStroke())
    return;
  bool changed = false;
  for (int dy = 0; dy < stamp.height; ++dy) {
    for (int dx = 0; dx < stamp.width; ++dx) {
      const uint8_t index = stamp.pixel_data[dy * stamp.width + dx];
      if (!donor_.skip_zero || index != 0)
        changed |= WriteActivePixel(x + dx, y + dy, index);
    }
  }
  ShowStrokeChanges(changed);
  donor_.feedback.clear();
}

void PixelEditorPanel::DrawDonorControls() {
  if (ImGui::Button(donor_.open ? "Close donor sheet"
                                : "Stamp from sheet...")) {
    donor_.open = !donor_.open;
    if (donor_.open && donor_.sheet < 0 && !donor_.scratch &&
        !donor_.use_image) {
      donor_.sheet = state_->current_sheet_id;
      donor_.scratch = state_->active_scratch_asset_id;
    }
    if (!donor_.open && state_->current_tool == PixelTool::kStamp)
      state_->SetTool(PixelTool::kPencil);
  }
  gui::AutoRegisterLastItem("button", "Stamp from sheet");
  if (toggle_panel_) {
    ImGui::SameLine();
    if (ImGui::Button("Import image...") &&
        (!panel_visible_ || !panel_visible_("graphics.image_import")))
      toggle_panel_("graphics.image_import");
    gui::AutoRegisterLastItem("button", "Import image");
  }
  if (donor_.open)
    DrawDonorPicker();
}

void PixelEditorPanel::DrawDonorPicker() {
  const auto* store =
      state_->game_data ? &state_->game_data->sheet_store : nullptr;
  const auto* asset = donor_.scratch && scratch_view_
                          ? scratch_view_->AssetById(*donor_.scratch)
                          : nullptr;
  auto select = [&](int sheet, const GraphicsScratchAsset* new_asset) {
    donor_.use_image = false;
    donor_.sheet = sheet;
    donor_.scratch = new_asset ? std::optional(new_asset->id) : std::nullopt;
    asset = new_asset;
    donor_.x0 = donor_.y0 = 0;
    donor_.x1 = donor_.y1 = 7;
    donor_.feedback.clear();
    donor_.stamp.Clear();
    if (state_->current_tool == PixelTool::kStamp)
      state_->SetTool(PixelTool::kPencil);
  };
  const auto name = donor_.use_image ? "Imported image"
                    : asset          ? asset->name
                    : donor_.scratch ? "Missing donor"
                                     : SheetName(donor_.sheet);
  ImGui::SetNextItemWidth(
      std::min(280.f, ImGui::GetContentRegionAvail().x * .65f));
  if (ImGui::BeginCombo("Donor sheet", name.c_str())) {
    if (donor_.image && ImGui::Selectable("Imported image", donor_.use_image)) {
      select(-1, nullptr);
      donor_.use_image = true;
      donor_.x1 = std::min(donor_.image->width, 8) - 1;
      donor_.y1 = std::min(donor_.image->height, 8) - 1;
    }
    if (scratch_view_) {
      for (const auto& source : scratch_view_->library().assets) {
        gui::IdScope id(&source);
        if (ImGui::Selectable(source.name.c_str(), donor_.scratch == source.id))
          select(-1, &source);
      }
    }
    if (store) {
      for (int i = 0; i < zelda3::GraphicsSheetStore::kSheetCount; ++i) {
        if (store->HasSheet(i) &&
            ImGui::Selectable(SheetName(i).c_str(),
                              !donor_.scratch && donor_.sheet == i))
          select(i, nullptr);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  ImGui::Checkbox("8px grid", &donor_.tile_grid);

  const auto* image = donor_.use_image ? donor_.image.get() : nullptr;
  const int width = image ? image->width : kWidth;
  const int height = image ? image->height : kHeight;
  absl::Span<const uint8_t> pixels;
  if (image)
    pixels = image->indices;
  else if (asset)
    pixels = asset->pixels;
  else if (!donor_.scratch && store && donor_.sheet >= 0 &&
           store->HasSheet(donor_.sheet))
    pixels = store->Sheet(donor_.sheet);
  if (pixels.size() != static_cast<size_t>(width) * height) {
    ImGui::TextDisabled("Choose a loaded donor sheet.");
    return;
  }
  const float scale = std::clamp(
      std::floor(ImGui::GetContentRegionAvail().x / width), 1.f, 3.f);
  const float viewport_height = std::min(
      height * scale + ImGui::GetStyle().ScrollbarSize + 2,
      std::max(48.f, std::min(160.f, ImGui::GetContentRegionAvail().y * .3f)));
  ImGui::BeginChild("Donor pixel selection", ImVec2(0, viewport_height),
                    ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##DonorPixels",
                         ImVec2(width * scale, height * scale));
  auto* draw = ImGui::GetWindowDrawList();
  const SDL_Palette* palette = nullptr;
  auto& arena = gfx::Arena::Get();
  if (!image && !asset && donor_.sheet >= 0 &&
      static_cast<size_t>(donor_.sheet) < arena.gfx_sheets().size() &&
      state_->game_data && arena.gfx_sheets_owner() == state_->game_data) {
    palette =
        platform::GetSurfacePalette(arena.gfx_sheets()[donor_.sheet].surface());
  }
  std::array<ImU32, 16> colors;
  for (int i = 0; i < 16; ++i) {
    if (image && static_cast<size_t>(i) < image->palette.size()) {
      const auto& c = image->palette[i];
      colors[i] = DonorInk(c[0], c[1], c[2], i == 0 ? 0 : c[3]);
    } else if (asset) {
      const auto rgb = gfx::SnesColor(asset->palette[i]).rgb();
      colors[i] =
          DonorInk(int(rgb.x), int(rgb.y), int(rgb.z), i == 0 ? 0 : 255);
    } else if (palette && i < palette->ncolors) {
      const auto& c = palette->colors[i];
      colors[i] = DonorInk(c.r, c.g, c.b, i == 0 ? 0 : 255);
    } else {
      colors[i] = DonorInk(i * 17, i * 17, i * 17, i == 0 ? 0 : 255);
    }
  }
  const auto point = [&](int x, int y) {
    return ImVec2(origin.x + x * scale, origin.y + y * scale);
  };
  // A large imported donor is scrollable. Submit runs only in its visible rectangle.
  const auto clip_min = draw->GetClipRectMin();
  const auto clip_max = draw->GetClipRectMax();
  const int left = std::clamp(int((clip_min.x - origin.x) / scale), 0, width);
  const int right =
      std::clamp(int(std::ceil((clip_max.x - origin.x) / scale)), 0, width);
  const int top = std::clamp(int((clip_min.y - origin.y) / scale), 0, height);
  const int bottom =
      std::clamp(int(std::ceil((clip_max.y - origin.y) / scale)), 0, height);
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right;) {
      const uint8_t color = pixels[static_cast<size_t>(y) * width + x];
      int end = x + 1;
      while (end < right &&
             pixels[static_cast<size_t>(y) * width + end] == color)
        ++end;
      if (color < colors.size())
        draw->AddRectFilled(point(x, y), point(end, y + 1), colors[color]);
      x = end;
    }
  }
  if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    if (ImGui::IsItemActivated() && state_->current_tool == PixelTool::kStamp)
      state_->SetTool(PixelTool::kPencil);
    const auto now = ImGui::GetMousePos();
    const auto start = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left];
    const int grid = donor_.tile_grid ? 8 : 1;
    const auto grid_coord = [grid, scale](float p, int limit) {
      return std::clamp(int(p / scale), 0, limit - 1) / grid * grid;
    };
    const int x = grid_coord(now.x - origin.x, width);
    const int y = grid_coord(now.y - origin.y, height);
    const int ax = grid_coord(start.x - origin.x, width);
    const int ay = grid_coord(start.y - origin.y, height);
    donor_.x0 = std::min(x, ax);
    donor_.y0 = std::min(y, ay);
    donor_.x1 = std::min(width - 1, std::max(x, ax) + grid - 1);
    donor_.y1 = std::min(height - 1, std::max(y, ay) + grid - 1);
  }
  draw->AddRect(point(donor_.x0, donor_.y0),
                point(donor_.x1 + 1, donor_.y1 + 1),
                ImGui::GetColorU32(ImGuiCol_CheckMark), 0, 2.f);
  ImGui::EndChild();
  gui::GfxSheetDragPayload sheet{};
  if (gui::AcceptGfxSheetDrop(&sheet) && sheet.owner == state_->game_data &&
      store && store->HasSheet(sheet.sheet_id))
    select(sheet.sheet_id, nullptr);
  ImGui::SmallButton("Drag selection to canvas");
  if (ImGui::BeginDragDropSource()) {
    const auto status = CaptureDonorStamp();
    if (status.ok()) {
      gui::GfxSubsetDragPayload payload;
      payload.source_sheet_id =
          (donor_.scratch || donor_.use_image) ? -1 : donor_.sheet;
      payload.x = std::min(donor_.x0, donor_.x1);
      payload.y = std::min(donor_.y0, donor_.y1);
      payload.width = donor_.stamp.width;
      payload.height = donor_.stamp.height;
      if (const auto* scratch = (donor_.scratch && scratch_view_)
                                    ? scratch_view_->AssetById(*donor_.scratch)
                                    : nullptr) {
        payload.bpp = scratch->bpp;
      } else if (donor_.use_image && donor_.image) {
        payload.bpp = donor_.image->max_index > 7 ? 4 : 3;
      } else {
        payload.bpp = 3;
      }
      payload.skip_zero = donor_.skip_zero;
      const size_t n =
          std::min(donor_.stamp.pixel_data.size(), sizeof(payload.pixels));
      std::copy_n(donor_.stamp.pixel_data.data(), n, payload.pixels);
      ImGui::SetDragDropPayload(gui::kDragPayloadGfxSubset, &payload,
                                sizeof(payload));
      ImGui::Text("%d x %d pixels (%dbpp)", donor_.stamp.width,
                  donor_.stamp.height, payload.bpp);
    } else {
      ImGui::TextUnformatted(status.message().data());
    }
    ImGui::EndDragDropSource();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(state_->current_tool == PixelTool::kStamp
                             ? "Stop stamping"
                             : "Paint with selection")) {
    if (state_->current_tool == PixelTool::kStamp) {
      state_->SetTool(PixelTool::kPencil);
    } else {
      const auto status = CaptureDonorStamp();
      if (status.ok())
        state_->SetTool(PixelTool::kStamp);
      donor_.feedback = status.ok() ? "" : std::string(status.message());
    }
  }
  if (ImGui::SmallButton("Whole sheet")) {
    donor_.x0 = donor_.y0 = 0;
    donor_.x1 = width - 1;
    donor_.y1 = height - 1;
    if (state_->current_tool == PixelTool::kStamp)
      state_->SetTool(PixelTool::kPencil);
  }
  ImGui::SameLine();
  ImGui::Checkbox("Skip transparent pixels", &donor_.skip_zero);
  if (!donor_.feedback.empty())
    ImGui::TextWrapped("%s", donor_.feedback.c_str());
}

void PixelEditorPanel::AcceptDonorStamp() {
  if (!ImGui::BeginDragDropTarget())
    return;
  const auto* payload = ImGui::AcceptDragDropPayload(kDonorStampPayload);
  if (payload && payload->DataSize == sizeof(this) &&
      *static_cast<const PixelEditorPanel* const*>(payload->Data) == this) {
    const auto at = ScreenToPixel(ImGui::GetMousePos());
    const int grid = donor_.tile_grid ? 8 : 1;
    const int x = static_cast<int>(std::floor(at.x / grid)) * grid;
    const int y = static_cast<int>(std::floor(at.y / grid)) * grid;
    const auto valid =
        CheckStampPlacement(donor_.stamp, x, y, donor_.skip_zero);
    if (!valid.ok() || state_->selection.is_floating) {
      donor_.feedback =
          !valid.ok() ? std::string(valid.message())
                      : "Place or cancel the current floating selection first.";
    } else {
      auto& selection = state_->selection;
      selection = donor_.stamp;
      paste_skip_color0_ = donor_.skip_zero;
      selection.x = x;
      selection.y = y;
      selection.is_active = selection.is_floating = true;
      donor_.feedback.clear();
      clipboard_status_ =
          "Move the stamp, press Enter to place it, or Esc to cancel.";
      clipboard_status_is_error_ = false;
    }
  }
  ImGui::EndDragDropTarget();
}
}  // namespace yaze::editor
