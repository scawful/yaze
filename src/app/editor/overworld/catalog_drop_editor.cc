// OverworldEditor side of "drop catalog art on the map" (exact reuse only).
//
// Order of events (see catalog_drop_session.h for the pure rules):
//   1. AcceptCatalogArtDrop   ImGui receiver on the canvas item. Hover only
//                             records feedback; delivery records the payload
//                             and the PHYSICAL map under the cursor, then
//                             builds a read-only review. Nothing is written.
//   2. DrawCatalogDropFootprint / DrawCatalogDropWindow
//                             Destination footprint, scaled preview, counts,
//                             blocked reason, Place / Cancel.
//   3. CommitCatalogDrop      The only mutation. Re-resolves the art,
//                             recaptures the destination, re-plans, compares
//                             fingerprints, then applies one guarded
//                             all-or-none map transaction (one undo step).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/catalog_drag_crop.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/painter_catalogs.h"
#include "app/editor/graphics/painter_sheet_study.h"
#include "app/editor/overworld/plan_art_review.h"
#include "app/editor/overworld/plan_art_store.h"
#include "app/editor/overworld/plan_art_stroke.h"
#include "app/editor/overworld/scratch_graphics_return.h"
#include "app/editor/overworld/ui/navigation/oosv_panel.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui_internal.h"

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/catalog_drop_plan.h"
#include "app/editor/overworld/catalog_drop_session.h"
#include "app/editor/overworld/catalog_drop_state.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/painting/tile_painting_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas_types.h"
#include "app/gui/core/drag_drop.h"
#include "imgui/imgui.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {

namespace {

constexpr const char* kCatalogBrowserWindowId = "graphics.sheet_browser_v2";
constexpr const char* kCatalogDropWindowTitle =
    "Place catalog art###CatalogDropReview";

void DrawDropColors(const uint16_t* colors, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (i % 16)
      ImGui::SameLine(0, 1);
    const uint16_t c = colors[i];
    const ImVec4 rgb((c & 31) / 31.f, ((c >> 5) & 31) / 31.f,
                     ((c >> 10) & 31) / 31.f, 1);
    const float size = ImGui::GetFontSize();
    ImGui::PushID(static_cast<int>(i));
    ImGui::ColorButton(
        "##color", rgb,
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
        ImVec2(size, size));
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Index %d  $%04X", static_cast<int>(i), c);
    ImGui::PopID();
  }
}

void DrawDropMapping(const CatalogDropReview& review) {
  const auto& art = review.art;
  if (!art.page_ids.empty() && ImGui::TreeNode("Source sheets")) {
    if (art.source_cells.empty()) {
      ImGui::TextWrapped("%s · direct crop", art.page_ids.front().c_str());
    } else {
      if (ImGui::BeginChild("##source_sheets",
                            ImVec2(0, 6 * ImGui::GetFontSize()))) {
        for (const auto& cell : art.source_cells) {
          if (cell.page < 0 ||
              cell.page >= static_cast<int>(art.page_ids.size()))
            continue;
          ImGui::TextWrapped("(%d,%d) %s · page %d +%02X%s%s", cell.x * 8,
                             cell.y * 8, art.page_ids[cell.page].c_str(),
                             cell.page, cell.page_tile, cell.h ? " H" : "",
                             cell.v ? " V" : "");
        }
      }
      ImGui::EndChild();
    }
    ImGui::TreePop();
  }
  if (art.is_rgba) {
    ImGui::TextUnformatted("Source RGBA · no indexed palette");
  } else {
    ImGui::Text("Source %dbpp · index 0 transparent", art.bpp);
    ImGui::PushID("source");
    DrawDropColors(art.palette.data(), art.palette.size());
    ImGui::PopID();
  }
  const auto& stamp = review.plan.result.stamp;
  const auto& ctx = review.context;
  if (!stamp.valid() || !ImGui::TreeNode("Destination sheets and palettes"))
    return;
  if (ImGui::BeginChild("##mapping", ImVec2(0, 12 * ImGui::GetFontSize()))) {
    for (int y = 0; y < stamp.height; ++y) {
      for (int x = 0; x < stamp.width; ++x) {
        const int id = stamp.at(x, y);
        if (id < 0 || id >= static_cast<int>(ctx.definitions.size()))
          continue;
        ImGui::Text("(%d,%d) Tile16 $%03X", x, y, id);
        for (int q = 0; q < 4; ++q) {
          const auto& part = zelda3::Tile16QuadrantInfo(ctx.definitions[id], q);
          const int ch = part.id_, row = part.palette_;
          if (ch < 0 || ch >= static_cast<int>(ctx.character_sources.size()) ||
              row < 0 || row > 7)
            continue;
          ImGui::TextWrapped("Q%d $%03X · %s · P%d", q + 1, ch,
                             ctx.character_sources[ch].c_str(), row);
          ImGui::PushID((y * stamp.width + x) * 4 + q);
          DrawDropColors(ctx.palette.data() + row * 16, 16);
          ImGui::PopID();
        }
      }
    }
  }
  ImGui::EndChild();
  ImGui::TreePop();
}

CatalogDropServices MakeCatalogDropServices() {
  CatalogDropServices services;
  services.resolve_art = [](const gui::CatalogArtDragPayload& payload) {
    return ReadCatalogAssetForReview(payload.catalog_path, payload.source_id);
  };
  services.plan = [](const CatalogAssetPreview& art,
                     const ProjectGraphicsImportContext& context, int anchor_x,
                     int anchor_y) {
    return PlanCatalogDrop(art, context, anchor_x, anchor_y);
  };
  return services;
}

int ParentOf(const zelda3::OverworldMap& map, int map_id) {
  const int parent = map.parent();
  return parent == 0xFF ? map_id : parent;
}

std::string BaseName(const char* path) {
  const std::string text(path);
  const size_t slash = text.find_last_of("/\\");
  return slash == std::string::npos ? text : text.substr(slash + 1);
}

ImU32 Rgba(int r, int g, int b, int a) {
  // yaze-lint: allow-color: Source pixels.
  return IM_COL32(r, g, b, a);
}

}  // namespace

// --- State ------------------------------------------------------------------

bool CatalogDropEditorState::TextureReady() const {
  if (!review || !review->preview_valid || !preview || !preview->is_active() ||
      !preview->texture() || preview_key != review->fingerprint.plan ||
      preview->width() != review->preview_width ||
      preview->height() != review->preview_height)
    return false;
  const auto& arena = gfx::Arena::Get();
  using Cmd = gfx::Arena::TextureCommandType;
  return !arena.HasPendingTextureCommand(Cmd::CREATE, preview.get()) &&
         !arena.HasPendingTextureCommand(Cmd::UPDATE, preview.get()) &&
         !arena.HasPendingTextureCommand(Cmd::DESTROY, preview.get());
}

void CatalogDropEditorState::RetirePreview() {
  if (preview) {
    gfx::Arena::Get().RetireBitmap(*preview);
    preview.reset();
  }
  preview_key = 0;
  receipt = {};
}

// --- Destination facts and context ------------------------------------------

bool OverworldEditor::IsWorldOnScreen(int world) const {
  const OverworldCanvasLayout layout = GetCanvasLayout();
  if (layout.IsSplitView()) {
    return split_view_.FindPaneForWorld(world).has_value();
  }
  if (layout.IsUnified()) {
    return layout.IsWorldVisible(world);
  }
  return current_world_ == world;
}

CatalogDropDestinationFacts OverworldEditor::CatalogDropFactsFor(int map_id) {
  CatalogDropDestinationFacts facts;
  facts.lyra_preview = is_lyra_preview();
  facts.project_terrain = IsProjectTerrainMap(map_id);
  const bool in_model =
      map_id >= 0 && map_id < overworld_.materialized_map_count();
  const zelda3::OverworldMap* map =
      in_model ? overworld_.overworld_map(map_id) : nullptr;
  facts.map_present =
      overworld_.is_loaded() && map != nullptr && tile_painting_ != nullptr;
  if (map != nullptr) {
    facts.map_built = map->is_built();
    facts.graphics_loaded = map->game_data() != nullptr &&
                            map->current_graphics().size() >= 65536 &&
                            map->current_palette().size() >= 128;
    facts.graphics_display_override = map->HasGraphicsDisplayOverride();
    const int parent = ParentOf(*map, map_id);
    facts.unpublished_graphics_draft =
        HasUnpublishedProjectGraphics() || map->HasGraphicsPreview() ||
        overworld_.graphics_preview().contains(map_id) ||
        overworld_.graphics_preview().contains(parent);
  }
  facts.world_displayed =
      IsWorldOnScreen(OverworldCanvasLayout::ClampedWorldForMap(map_id));
  return facts;
}

absl::StatusOr<ProjectGraphicsImportContext>
OverworldEditor::BuildCatalogDropContext(int map_id) {
  if (map_id < 0 || map_id >= overworld_.materialized_map_count()) {
    return absl::OutOfRangeError("The drop is not on a ROM overworld map.");
  }
  const zelda3::OverworldMap* map = overworld_.overworld_map(map_id);
  if (map == nullptr) {
    return absl::NotFoundError("The destination map is not loaded.");
  }
  const int parent = ParentOf(*map, map_id);
  const zelda3::OverworldMap* parent_map = overworld_.overworld_map(parent);
  if (parent_map == nullptr) {
    return absl::NotFoundError("The destination area is not loaded.");
  }
  int width = 32;
  int height = 32;
  switch (parent_map->area_size()) {
    case zelda3::AreaSizeEnum::LargeArea:
      width = 64;
      height = 64;
      break;
    case zelda3::AreaSizeEnum::WideArea:
      width = 64;
      break;
    case zelda3::AreaSizeEnum::TallArea:
      height = 64;
      break;
    default:
      break;
  }
  const int origin_x = (parent % 8) * 32;
  const int origin_y = ((parent % 64) / 8) * 32;
  const auto& blockset = overworld_.GetMapTiles(parent / 64);
  if (static_cast<int>(blockset.size()) < origin_x + width) {
    return absl::OutOfRangeError("The area exceeds the loaded world grid.");
  }
  std::vector<uint16_t> grid(static_cast<size_t>(width) * height, 0);
  for (int x = 0; x < width; ++x) {
    const auto& column = blockset[origin_x + x];
    if (static_cast<int>(column.size()) < origin_y + height) {
      return absl::OutOfRangeError("The area exceeds the loaded world grid.");
    }
    for (int y = 0; y < height; ++y) {
      grid[static_cast<size_t>(y) * width + x] = column[origin_y + y];
    }
  }
  const std::vector<gfx::Tile16> definitions = overworld_.Tiles16ForMap(map_id);
  auto context = CaptureProjectGraphicsImportContext(*map, definitions, grid,
                                                     width, height);
  if (!context.ok())
    return context.status();
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  for (int i = 0; i < static_cast<int>(context->characters.size()); ++i) {
    const auto src = map->GraphicsSourceForCharacter(i);
    auto& label = context->character_sources.emplace_back();
    if (src.kind == Kind::kGraphicsPreview) {
      label = "Resident 4bpp";
    } else if (src.sheet < 0) {
      label = "No sheet";
    } else {
      label = absl::StrFormat(
          "%s$%02X +%02X",
          src.kind == Kind::kAnimatedSheet ? "Animated " : "Sheet ", src.sheet,
          i % 64);
      if (src.sheet < static_cast<int>(zelda3::kGfxSheetCount)) {
        label += zelda3::GetGfxSheetStorageKind(src.sheet) ==
                         zelda3::GfxSheetStorageKind::kCompressed2bpp
                     ? " 2bpp"
                     : " 3bpp";
      } else {
        label += " (depth unknown)";
      }
      if (src.sheet_override)
        label += " edited";
      if (src.high_palette_half)
        label += " high";
    }
  }
  return context;
}

// Provisional art has its own transaction boundary and history. It never
// allocates characters, mutates the tile grid or claims a collision type.
struct CatalogSketch {
  using Item = plan_art::Placement;
  struct PixelRun {
    int x, y, end;
    ImU32 color;
  };
  struct Sprite {
    std::string digest;
    int depth = 0;
    std::vector<PixelRun> runs;
    std::vector<int> mask;

    bool CoversPixel(int x, int y) const {
      // Both source formats emit non-overlapping runs in scanline order.
      const auto it = std::lower_bound(
          runs.begin(), runs.end(), y,
          [](const PixelRun& run, int row) { return run.y < row; });
      for (auto run = it; run != runs.end() && run->y == y; ++run) {
        if (x < run->x)
          break;
        if (x < run->end)
          return (run->color >> IM_COL32_A_SHIFT & 255) != 0;
      }
      return false;
    }
  };
  struct Change {
    std::optional<Item> before, after;
    std::vector<Item> stroke{};
    std::optional<size_t> paint_index = std::nullopt;
  };
  std::optional<plan_art::Stroke> brush;
  // Keep a failed batch separate from published placements and Undo. It
  // belongs to this project/ROM only, including across a Plan Art toggle.
  CatalogDropEditorState::DraftKey draft_key;
  // A changed binding keeps its copy accessible at the logical key. It
  // cannot authorize a write until the original source is restored.
  std::optional<plan_art::Surface> surface;
  std::optional<std::string> unsaved_stroke;
  int brush_frame = -1;
  ImGuiID brush_pane = 0;
  ImVec2 brush_page_origin{};
  float brush_scale = 0.f;
  plan_art::Store store;
  std::optional<plan_art::Review> pending_review;
  std::filesystem::path root, queue;
  const project::YazeProject* project_identity = nullptr;
  const Rom* rom_identity = nullptr;
  std::vector<Change> history, redo;
  static std::string HoverKey(const gui::CatalogArtDragPayload& art) {
    return absl::StrFormat("%d:%s/%s/%d/%d/%d/%d/%d",
                           std::strlen(art.catalog_path), art.catalog_path,
                           art.source_id, art.x, art.y, art.width, art.height,
                           art.bpp);
  }
  std::string hover_study;
  const void* hover_browser = nullptr;  // Identity only, never dereferenced.
  std::optional<Sprite> hover_ghost;
  struct DropSite {
    ImGuiID pane;
    int page, column, row;
    float left, top, scale;
    bool operator==(const DropSite&) const = default;
  };
  DropSite hover_site{};
  int hover_frame = -1;
  std::optional<double> cancelled_surface_press;
  std::unordered_map<std::string, bool> trusted_studies;
  std::unordered_map<std::string, bool> trusted_catalogs;
  uint64_t catalog_generation = 0;
  std::unordered_map<std::string, Sprite> cache;
  // A crop is a tool until the first stroke. It has no saved layer or ID.
  std::optional<Item> picked_crop;
  const Item* PaintSource() const {
    return repeat && picked_crop ? &*picked_crop : Selected();
  }
  std::string selected, notice;
  std::shared_ptr<CatalogTileBrowserState> catalog;
  bool paused_for_terrain = false;
  bool enabled = false, visible = true, repeat = false, move = false;
  bool ready = false;

  // Called on a new holder after the active host and its resources resolve.
  // A missing binding is only for the original playable-map canvas.
  void BindRecovery(const CatalogDropEditorState& state,
                    CatalogDropEditorState::DraftKey key,
                    const std::optional<plan_art::Surface>& destination) {
    surface = destination;
    key.back() = surface ? surface->Key() : std::string{};
    draft_key = std::move(key);
    const auto copy = state.stroke_copies.find(draft_key);
    if (copy != state.stroke_copies.end())
      unsaved_stroke = copy->second;
  }

  // A new queue can start empty. A missing file on the same open
  // document must never turn a saved drawing into a writable blank plan.
  absl::Status ReadSavedPlan(bool resume = false) {
    plan_art::Store current;
    if (draft_key.back() != (surface ? surface->Key() : std::string{}))
      return absl::AbortedError("Drawing destination changed. Keep the draft.");
    auto status = surface ? current.LoadSurface(root, queue, *surface)
                          : current.Load(root, queue);
    if (!status.ok())
      return status;
    // Returning from a sibling document restores the draft but starts
    // with an empty Store. Its base revision still identifies a saved plan.
    if (current.revision() == 0 && unsaved_stroke) {
      const auto draft = nlohmann::json::parse(*unsaved_stroke, nullptr, false);
      if (!draft.is_object() || !draft.contains("base_revision") ||
          draft.at("base_revision") != 0)
        return absl::NotFoundError(
            "Saved plan missing. Copy the draft, restore the file and reload.");
    }
    if (current.revision() == 0 && store.revision() != 0)
      return absl::NotFoundError(
          "Plan file missing. Restore it and reload. Local edits kept.");
    // Toggling the tool is reversible in the same open document. Explicit
    // reload, recovery and a changed file always start a new history.
    if (!resume || !ready || unsaved_stroke ||
        !store.SameSavedDocument(current)) {
      history.clear();
      redo.clear();
    }
    store = std::move(current);
    // A restored catalog may have the same path and timestamp. Recheck
    // assemblies once per successful reload, never on each canvas frame.
    if (!store.placements().empty())
      InvalidateCatalogArtPayloadCache();
    return absl::OkStatus();
  }

  const Item* Selected(size_t* number = nullptr) const {
    const auto& rows = store.placements();
    for (size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].id != selected)
        continue;
      if (number)
        *number = i + 1;
      return &rows[i];
    }
    return nullptr;
  }
  // The selected stamp is already in the saved artwork. Use the same
  // rule for hover, held samples and release so its alpha is applied once.
  static bool RepeatsAnchor(const Item& p, int page, int x, int y,
                            const zelda3::OverworldBlockset& grid) {
    if (p.map_id != page || p.x != x || p.y != y || p.state != "pending" ||
        p.mask.size() != p.before.size() ||
        p.before.size() != static_cast<size_t>(p.width * p.height))
      return false;
    for (int dy = 0; dy < p.height; ++dy) {
      for (int dx = 0; dx < p.width; ++dx) {
        const size_t gx = page % 8 * 32 + x + dx;
        const size_t gy = page % 64 / 8 * 32 + y + dy;
        if (gx >= grid.size() || gy >= grid[gx].size() ||
            (p.mask[dy * p.width + dx] &&
             grid[gx][gy] != p.before[dy * p.width + dx]))
          return false;
      }
    }
    return true;
  }
  gui::CatalogArtDragPayload Payload(const Item& p) const {
    gui::CatalogArtDragPayload a{};
    const auto path = (root / p.catalog_path).string();
    if (path.size() >= sizeof(a.catalog_path) ||
        p.asset_id.size() >= sizeof(a.source_id))
      return a;
    std::memcpy(a.catalog_path, path.c_str(), path.size() + 1);
    std::memcpy(a.source_id, p.asset_id.c_str(), p.asset_id.size() + 1);
    a.x = p.src_x;
    a.y = p.src_y;
    a.width = p.src_w;
    a.height = p.src_h;
    a.bpp = p.bpp;
    return a;
  }
  absl::StatusOr<Sprite> Resolve(
      const Item& p, bool fresh = false,
      const gui::CatalogArtDragPayload* drag = nullptr) const {
    const auto a = Payload(p);
    std::error_code ec;
    const auto file = std::filesystem::canonical(a.catalog_path, ec);
    if (ec)
      return absl::NotFoundError("Missing catalog. Plan retained.");
    if (p.asset_id.starts_with(kStudyPrefix)) {
      if (!trusted_studies.count(file.string()) || p.bpp != 32)
        return absl::FailedPreconditionError(
            "Reconnect the original study shelf.");
      auto study = LoadSheetStudy(file);
      if (!study.ok())
        return study.status();
      if (!MatchesStudyWindow(*study, p.asset_id, p.src_x, p.src_y, p.src_w,
                              p.src_h) ||
          (!p.asset_sha256.empty() && p.asset_sha256 != study->source_sha256))
        return absl::FailedPreconditionError(
            "Reference changed. Plan retained.");
      Sprite ghost;
      ghost.depth = 32;
      ghost.digest = study->source_sha256;
      ghost.mask.assign(p.width * p.height, 0);
      const auto& image = study->image;
      for (int y = 0; y < p.src_h; ++y) {
        for (int x = 0; x < p.src_w; ++x) {
          const size_t at = (p.src_y + y) * image.width + p.src_x + x;
          const auto* c = image.indexed
                              ? image.palette[image.indices[at]].data()
                              : image.rgba.data() + at * 4;
          // Index zero is a real color unless the PNG explicitly says
          // otherwise.
          if (!c[3])
            continue;
          // yaze-lint: allow-color: Source pixels.
          const auto color = IM_COL32(c[0], c[1], c[2], c[3] * 3 / 4);
          ghost.mask[y / 16 * p.width + x / 16] = 1;
          if (!ghost.runs.empty() && ghost.runs.back().y == y &&
              ghost.runs.back().end == x && ghost.runs.back().color == color)
            ++ghost.runs.back().end;
          else
            ghost.runs.push_back({x, y, x + 1, color});
        }
      }
      if (ghost.runs.empty() || (!p.mask.empty() && ghost.mask != p.mask))
        return absl::FailedPreconditionError("Check the study footprint.");
      return ghost;
    }
    const bool from_browser = drag && drag->browser_state;
    if (!from_browser && !trusted_catalogs.count(file.string()))
      return absl::FailedPreconditionError(
          "Open the original file in Art Catalog to restore the preview.");
    auto original = from_browser ? LoadedCatalogDragPreview(*drag)
                    : fresh
                        ? ReadCatalogAssetForReview(a.catalog_path, a.source_id)
                        : ResolveCatalogArtPayload(a);
    if (!original.ok())
      return original.status();
    auto art = CropCatalogAssetToPayload(*original, a);
    if (!art.ok())
      return art.status();
    if (art->width != p.src_w || art->height != p.src_h)
      return absl::InvalidArgumentError("Catalog crop size changed");
    auto digest = plan_art::CropDigest(*art);
    if (!digest.ok())
      return digest.status();
    Sprite sprite;
    sprite.depth = art->is_rgba ? 32 : art->bpp;
    sprite.mask.assign(p.width * p.height, 0);
    const auto& pixels = art->is_rgba ? art->rgba_pixels : art->indexed_pixels;
    sprite.digest = std::move(*digest);
    if (!p.asset_sha256.empty() && sprite.digest != p.asset_sha256)
      return absl::FailedPreconditionError(
          "Source changed. Original plan retained.");
    for (int y = 0; y < p.src_h; ++y) {
      for (int x = 0; x < p.src_w; ++x) {
        const size_t i = y * p.src_w + x;
        ImU32 color;
        if (art->is_rgba) {
          const auto* c = &pixels[i * 4];
          if (!c[3])
            continue;
          // yaze-lint: allow-color: Source pixels.
          color = IM_COL32(c[0], c[1], c[2], c[3] * 3 / 4);
        } else {
          const auto index = pixels[i];
          if (!index)
            continue;
          if (index >= art->palette.size())
            return absl::InvalidArgumentError("Missing source palette color");
          const auto c = art->palette[index];
          // yaze-lint: allow-color: Source pixels.
          color = IM_COL32((c & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                           ((c >> 10) & 31) * 255 / 31, 192);
        }
        sprite.mask[y / 16 * p.width + x / 16] = 1;
        if (!sprite.runs.empty() && sprite.runs.back().y == y &&
            sprite.runs.back().end == x && sprite.runs.back().color == color)
          ++sprite.runs.back().end;
        else
          sprite.runs.push_back({x, y, x + 1, color});
      }
    }
    if (sprite.runs.empty())
      return absl::InvalidArgumentError("Empty crop");
    if (!p.mask.empty() && p.mask != sprite.mask)
      return absl::FailedPreconditionError(
          "Saved footprint differs from the art. Plan retained.");
    return sprite;
  }
  // Reopening a catalog evicts its previews before canvas input. Resolve
  // once on demand, whichever pane receives the first click or draw.
  const Sprite& Preview(const Item& item) {
    auto [it, inserted] = cache.try_emplace(item.id);
    if (inserted) {
      auto sprite = Resolve(item);
      if (sprite.ok())
        it->second = std::move(*sprite);
      else
        notice = std::string(sprite.status().message());
    }
    return it->second;
  }

  // No edit commands can run against an inspected document. Confirmation
  // must be consumed in the same frame on the actual rendered plane.
  struct SourceReview {
    plan_art::Store previous;
    plan_art::Surface target;
    std::vector<std::shared_ptr<const Sprite>> images;
    int drawn = -1;
    bool original = false;
  };
  std::optional<SourceReview> source_review;
  bool changed_on_open = false;
  int request_preview = -1, request_save = -1;
  std::string source_problem;

  void DrawSourceRecovery(const plan_art::Surface& target) {
    brush.reset();
    cancelled_surface_press =
        ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left];
    hover_frame = -1;
    hover_ghost.reset();
    repeat = move = false;
    if (source_review && source_review->target != target)
      source_review.reset();
    ImGui::TextWrapped(
        "Drawing paused. Restore the original source or preview the saved "
        "drawing over this version.");
    if (unsaved_stroke) {
      ImGui::TextWrapped("Keep the unsaved edit before leaving.");
      if (ImGui::Button("Copy unsaved edit"))
        ImGui::SetClipboardText(unsaved_stroke->c_str());
      return;
    }
    ImGui::BeginDisabled(ImGui::GetDragDropPayload() != nullptr);
    if (!source_review) {
      if (ImGui::Button("Preview saved drawing"))
        request_preview = ImGui::GetFrameCount();
      gui::AutoRegisterLastItem("button", "Preview saved drawing");
    } else {
      auto& review = *source_review;
      ImGui::TextWrapped(
          "Save a new revision here. Keep the original file beside it. "
          "This clears sketch Undo and Redo.");
      ImGui::Checkbox("Original map", &review.original);
      ImGui::BeginDisabled(review.original ||
                           review.drawn != ImGui::GetFrameCount() - 1);
      if (ImGui::Button("Save on this source"))
        request_save = ImGui::GetFrameCount();
      gui::AutoRegisterLastItem("button", "Save on this source");
      ImGui::EndDisabled();
      if (ImGui::Button("Cancel preview"))
        source_review.reset();
    }
    ImGui::EndDisabled();
    if (!source_problem.empty())
      ImGui::TextWrapped("%s", source_problem.c_str());
  }

  absl::Status ReviewSource(const plan_art::SurfacePlane& plane, bool save) {
    if (!save) {
      SourceReview proposed{plan_art::Store{}, plane.target, {}};
      auto status = proposed.previous.InspectPreviousSurface(root, queue,
                                                           plane.target);
      if (!status.ok())
        return status;
      if (ready && !store.SameSavedDocument(proposed.previous))
        return absl::AbortedError("Drawing changed on disk. Reopen it first.");
      status = proposed.previous.CheckRefresh(plane);
      if (!status.ok())
        return status;
      source_review = std::move(proposed);
    }
    if (!source_review || source_review->target != plane.target)
      return absl::AbortedError("Source changed. Preview again.");
    auto& review = *source_review;
    // An opened catalog can restore missing art, but the plan itself
    // cannot authorize opening arbitrary paths.
    uint64_t generation = 0;
    for (const auto& [path, canonical] : CatalogOpensSince(generation)) {
      for (const auto& row : review.previous.placements())
        if (row.catalog_path == path && !row.asset_id.starts_with(kStudyPrefix))
          trusted_catalogs[canonical] = true;
    }
    // Brush strokes can contain hundreds of identical crops. Re-read
    // each distinct crop once per click, including the confirmation.
    std::unordered_map<std::string, std::shared_ptr<const Sprite>> unique;
    for (const auto& row : review.previous.placements()) {
      const auto key = nlohmann::json::array(
          {row.catalog_path, row.asset_id, row.asset_sha256, row.src_x,
           row.src_y, row.src_w, row.src_h, row.bpp, row.mask}).dump();
      auto& sprite = unique[key];
      if (!sprite) {
        auto resolved = Resolve(row, true);
        if (!resolved.ok())
          return resolved.status();
        sprite = std::make_shared<Sprite>(std::move(*resolved));
      }
      if (!save)
        review.images.push_back(sprite);
    }
    if (!save)
      return absl::OkStatus();
    auto status = review.previous.ConfirmRefresh(plane, review.target);
    if (!status.ok())
      return status;
    store = std::move(review.previous);
    surface = plane.target;
    source_review.reset();
    history.clear();
    redo.clear();
    cache.clear();
    selected.clear();
    InvalidateCatalogArtPayloadCache();
    ready = visible = true;
    changed_on_open = false;
    notice = "Drawing saved. Original kept beside the new revision.";
    return absl::OkStatus();
  }

  // Work on a copy so a failed compare-and-save cannot advance local history.
  enum class Step { kNew, kUndo, kRedo };
  absl::Status Edit(
      Change change, Step step = Step::kNew,
      const std::optional<plan_art::Surface>& destination = std::nullopt) {
    if (!store.BoundTo(surface) ||
        draft_key.back() != (surface ? surface->Key() : std::string{}))
      return absl::AbortedError("Drawing destination changed. Keep the draft.");
    std::optional<Sprite> replay;
    // Reinstating a removed or moved crop needs the same fresh source
    // check as Redo. Undoing a drop only removes it and needs no source.
    // A grouped stroke repeats one crop. Identify that crop even when
    // Undo left no selected layer for the Details panel to describe.
    const Item* restore = nullptr;
    if (change.after && step != Step::kNew)
      restore = &*change.after;
    else if (step == Step::kRedo && !change.stroke.empty())
      restore = &change.stroke.front();
    if (restore) {
      auto resolved = Resolve(*restore, /*fresh=*/true);
      if (!resolved.ok()) {
        return absl::Status(
            resolved.status().code(),
            absl::StrFormat("%s kept. Restore the original art and retry.\n"
                            "%s\nCrop (%d,%d)  /  %d x %d px\n%s\n%s",
                            step == Step::kUndo ? "Undo" : "Redo",
                            resolved.status().message(), restore->src_x,
                            restore->src_y, restore->src_w, restore->src_h,
                            restore->asset_id, restore->catalog_path));
      }
      replay = std::move(*resolved);
    }
    auto next = store;
    if (!change.stroke.empty()) {
      for (auto& stamp : change.stroke) {
        if (step == Step::kUndo) {
          auto removed = next.RemoveSnapshot(stamp);
          if (!removed.ok())
            return removed;
        } else {
          auto id = next.Add(stamp);
          if (!id.ok())
            return id.status();
          stamp.id = *id;
        }
      }
    } else if (!change.after) {
      const auto& rows = store.placements();
      const auto it = std::find_if(
          rows.begin(), rows.end(),
          [&](const Item& p) { return p.id == change.before->id; });
      if (it == rows.end())
        return absl::NotFoundError("Unknown Plan Art ID");
      change.paint_index = static_cast<size_t>(it - rows.begin());
      auto s = next.RemoveSnapshot(*change.before);
      if (!s.ok())
        return s;
    } else if (!change.before) {
      auto id = next.Add(*change.after, change.paint_index);
      if (!id.ok())
        return id.status();
      change.after->id = *id;
    } else {
      auto s = next.UpdateSnapshot(*change.before, *change.after);
      if (!s.ok())
        return s;
    }
    // Use the caller's freshly resolved destination. Missing resolution
    // on a surface deliberately reaches the normal copy-only recovery path.
    auto saved = destination ? next.SaveSurface(store.revision(), *destination)
                             : next.Save(store.revision());
    if (!saved.ok()) {
      if (step == Step::kNew && !change.stroke.empty() && !unsaved_stroke) {
        nlohmann::json draft = {
            {"base_revision", store.revision()},
            {"source_placement_id", selected},
            {"unconfirmed_stamps", nlohmann::json::array()}};
        for (const auto& p : change.stroke)
          draft["unconfirmed_stamps"].push_back(plan_art::detail::Encode(p));
        unsaved_stroke = draft.dump(2);
      } else if (step == Step::kNew && change.after && !unsaved_stroke) {
        // A move updates an existing ID. Never represent it as a brush
        // batch or assume that an unconfirmed publication needs replay.
        nlohmann::json draft = {
            {"schema", "yaze.plan_art.unconfirmed_edit.v1"},
            {"operation", change.before ? "move" : "drop"},
            {"base_revision", store.revision()},
            {"proposed", plan_art::detail::Encode(*change.after)}};
        if (change.before)
          draft["previous"] = plan_art::detail::Encode(*change.before);
        unsaved_stroke = draft.dump(2);
      }
      if (unsaved_stroke)
        repeat = move = false;
      return saved;
    }
    if (change.before)
      cache.erase(change.before->id);
    if (replay) {
      if (change.after)
        cache[change.after->id] = std::move(*replay);
      for (const auto& stamp : change.stroke)
        cache[stamp.id] = *replay;
    }
    picked_crop.reset();
    store = std::move(next);
    selected = change.after ? change.after->id : "";
    if (!change.stroke.empty()) {
      if (step == Step::kUndo) {
        for (const auto& stamp : change.stroke)
          cache.erase(stamp.id);
      } else {
        selected = change.stroke.back().id;
      }
    }
    brush.reset();
    if (step == Step::kUndo) {
      redo.push_back(history.back());
      history.pop_back();
    } else {
      if (step == Step::kRedo)
        redo.pop_back();
      else
        redo.clear();
      history.push_back(std::move(change));
    }
    move = false;
    if (selected.empty())
      repeat = false;
    notice = absl::StrFormat("Plan saved · revision %d", store.revision());
    return absl::OkStatus();
  }
};

struct CatalogDropEditorState::PausedHistory {
  const project::YazeProject* project_identity;
  const Rom* rom_identity;
  std::optional<plan_art::Surface> surface;
  plan_art::Store store;
  std::vector<CatalogSketch::Change> history, redo;
};

void CatalogDropEditorState::PauseSketch() {
  if (!sketch)
    return;
  if (sketch->pending_review)
    Clear();
  auto previous = std::move(sketch);
  paused_history.erase(previous->draft_key);
  if (!previous->ready || previous->unsaved_stroke ||
      (previous->history.empty() && previous->redo.empty()))
    return;
  paused_history.emplace(
      previous->draft_key,
      std::make_shared<PausedHistory>(PausedHistory{
          previous->project_identity, previous->rom_identity, previous->surface,
          std::move(previous->store), std::move(previous->history),
          std::move(previous->redo)}));
}

void CatalogDropEditorState::ResumeHistory() {
  if (!sketch || sketch->unsaved_stroke)
    return;
  auto saved = paused_history.extract(sketch->draft_key);
  if (saved.empty())
    return;
  auto& previous = *saved.mapped();
  if (previous.project_identity != sketch->project_identity ||
      previous.rom_identity != sketch->rom_identity ||
      previous.surface != sketch->surface)
    return;
  // ReadSavedPlan(true) still requires the exact path, revision and bytes.
  // Nothing becomes actionable until the new read succeeds.
  sketch->store = std::move(previous.store);
  sketch->history = std::move(previous.history);
  sketch->redo = std::move(previous.redo);
  sketch->ready = true;
}

void CatalogDropEditorState::BindPlanReview(plan_art::Review pending) {
  if (!sketch)
    return Clear();
  sketch->pending_review = std::move(pending);
}

void CatalogDropEditorState::Clear() {
  // A placement review ends on Cancel, close, replacement or commit.
  // Leave the drawing, history and recovery copies with the document.
  if (sketch)
    sketch->pending_review.reset();
  RetirePreview();
  active = false;
  focus_requested = false;
  window_pos = ImVec2(0.0f, 0.0f);
  payload = gui::CatalogArtDragPayload();
  target = CatalogDropTarget();
  review.reset();
  refusal.clear();
  outcome.clear();
  outcome_is_error = false;
  hover = Hover();
}

// Overworld single, unified and split canvases have no fixed viewport_size.
// BeginCanvas returns logical content dimensions and a scrolled screen origin.
// Match the scaled InvisibleButton, then clip to the visible child window.
static ImRect CatalogViewport(const gui::CanvasRuntime& canvas) {
  const auto lo = canvas.canvas_p0;
  ImRect bounds(lo, ImVec2(lo.x + canvas.canvas_sz.x * canvas.scale,
                           lo.y + canvas.canvas_sz.y * canvas.scale));
  if (const auto* draw = canvas.draw_list)
    bounds.ClipWith(ImRect(draw->GetClipRectMin(), draw->GetClipRectMax()));
  return bounds;
}

bool OverworldEditor::ScratchTerrainBlocked() const {
  if (!PlanningArt())
    return false;
  const auto& sketch = *catalog_drop_.sketch;
  return catalog_drop_.active || sketch.pending_review || sketch.brush ||
         (ImGui::GetCurrentContext() && ImGui::GetDragDropPayload());
}

bool OverworldEditor::ScratchTerrainPausedPlan() const {
  return catalog_drop_.sketch && catalog_drop_.sketch->paused_for_terrain;
}

void OverworldEditor::LeavePlanArt(bool paused_for_terrain) {
  if (PlanningArt() && ImGui::GetCurrentContext() &&
      ImGui::GetDragDropPayload()) {
    catalog_drop_.drawing_press =
        ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left];
  }
  auto& holder = catalog_drop_.sketch;
  if (!holder)
    return;
  // Keep the same document, history, catalog state and recovery copies.
  // Leaving Plan Art hands canvas input back to terrain only.
  if (holder->pending_review)
    catalog_drop_.Clear();
  holder->enabled = false;
  holder->paused_for_terrain = paused_for_terrain;
  holder->brush.reset();
  holder->picked_crop.reset();
  holder->repeat = holder->move = false;
  holder->hover_frame = -1;
  holder->hover_ghost.reset();
  holder->hover_study.clear();
  holder->hover_browser = nullptr;
}

void OverworldEditor::OnPlanArtWindowOpened() {
  if (is_lyra_preview() || PlanningArt())
    return;
  DrawScratchPlan(PlanUi::kOpenWindow);
}

void OverworldEditor::OnPlanArtWindowClosed() {
  LeavePlanArt(/*paused_for_terrain=*/false);
}

void OverworldEditor::ActivateScratchTerrain() {
  if (!PlanningArt() || subscreen_workspace_ || ScratchTerrainBlocked())
    return;
  // Keep the same document, history and recovery copy. A successful
  // terrain pick changes input ownership only. Never re-arm the brush here.
  LeavePlanArt(/*paused_for_terrain=*/true);
  SetEditingMode(EditingMode::DRAW_TILE);
}

bool OverworldEditor::PlanningArt() const {
  return catalog_drop_.sketch && catalog_drop_.sketch->enabled;
}

// Edit menu, keyboard and sketch buttons share one document and one stack.
// Even an empty or temporarily unavailable sketch owns the commands.
bool OverworldEditor::SketchHistoryAvailable(
    bool redo, const plan_art::Surface* target) const {
  if (!PlanningArt())
    return false;
  const auto& s = *catalog_drop_.sketch;
  if (target ? (!s.surface || *s.surface != *target) : s.surface.has_value())
    return false;
  if (!s.ready || !s.visible || s.unsaved_stroke || s.brush ||
      catalog_drop_.active || s.pending_review ||
      (ImGui::GetCurrentContext() && ImGui::GetDragDropPayload()) ||
      (redo ? s.redo : s.history).empty())
    return false;
  // A shortcut may arrive before DrawArtPlanTools observes a rebind.
  const auto* project = TerrainProject();
  if (!project || project != s.project_identity || rom_ != s.rom_identity ||
      project->filepath.empty())
    return false;
  return s.draft_key ==
         CatalogDropEditorState::DraftKey{
             project->filepath, core::ProposalQueueDirectory(*project).string(),
             project->rom_filename, rom_ ? rom_->filename() : std::string{},
             target ? target->Key() : std::string{}};
}

bool OverworldEditor::CanUndo() const {
  if (!PlanningArt() && MinishActive())
    return minish_ && minish_->CanUndo();
  if (PlanningArt() && MinishActive()) {
    const auto& source = catalog_drop_.sketch->surface;
    if (!source || source->kind != plan_art::Surface::Kind::kMinish ||
        !minish_ || !minish_->page() || minish_->map_id() != source->page ||
        minish_painting_)
      return false;
    // Availability only. Undo and Redo re-resolve pixels and cells.
    return SketchHistoryAvailable(false, &*source);
  }
  if (subscreen_workspace_) {
    if (!PlanningArt())
      return false;
    const auto& source = catalog_drop_.sketch->surface;
    return source && (source->kind == plan_art::Surface::Kind::kRelocated ||
                      source->kind == plan_art::Surface::Kind::kLegacy) &&
           source->page == current_map_ && SketchHistoryAvailable(false, &*source);
  }
  return PlanningArt() ? SketchHistoryAvailable(false) : Editor::CanUndo();
}

bool OverworldEditor::CanRedo() const {
  if (!PlanningArt() && MinishActive())
    return minish_ && minish_->CanRedo();
  if (PlanningArt() && MinishActive()) {
    const auto& source = catalog_drop_.sketch->surface;
    if (!source || source->kind != plan_art::Surface::Kind::kMinish ||
        !minish_ || !minish_->page() || minish_->map_id() != source->page ||
        minish_painting_)
      return false;
    // Availability only. Undo and Redo re-resolve pixels and cells.
    return SketchHistoryAvailable(true, &*source);
  }
  if (subscreen_workspace_) {
    if (!PlanningArt())
      return false;
    const auto& source = catalog_drop_.sketch->surface;
    return source && (source->kind == plan_art::Surface::Kind::kRelocated ||
                      source->kind == plan_art::Surface::Kind::kLegacy) &&
           source->page == current_map_ && SketchHistoryAvailable(true, &*source);
  }
  return PlanningArt() ? SketchHistoryAvailable(true) : Editor::CanRedo();
}

std::string OverworldEditor::GetUndoDescription() const {
  if (PlanningArt())
    return CanUndo() ? "sketch edit" : "";
  if (MinishActive())
    return minish_ ? minish_->GetUndoDescription() : "";
  return Editor::GetUndoDescription();
}

std::string OverworldEditor::GetRedoDescription() const {
  if (PlanningArt())
    return CanRedo() ? "sketch edit" : "";
  if (MinishActive())
    return minish_ ? minish_->GetRedoDescription() : "";
  return Editor::GetRedoDescription();
}

absl::Status OverworldEditor::StepSketchHistory(
    bool redo, const plan_art::Surface* target) {
  if (!SketchHistoryAvailable(redo, target))
    return absl::FailedPreconditionError(
        "Sketch history unavailable. The map is unchanged.");
  auto& s = *catalog_drop_.sketch;
  auto change = redo ? s.redo.back() : s.history.back();
  if (!redo)
    std::swap(change.before, change.after);
  auto status =
      s.Edit(std::move(change),
             redo ? CatalogSketch::Step::kRedo : CatalogSketch::Step::kUndo,
             target ? std::optional{*target} : std::nullopt);
  s.repeat = false;
  // Shortcut callbacks do not display returned errors.
  if (!status.ok())
    s.notice = std::string(status.message());
  return status;
}

absl::Status OverworldEditor::SketchAt(const gui::CatalogArtDragPayload& a,
                                       const OverworldContextTarget& target,
                                       bool moving) {
  auto& s = *catalog_drop_.sketch;
  if (s.surface)
    return absl::FailedPreconditionError(
        "Return to the drawing's source canvas.");
  if (s.unsaved_stroke)
    return absl::FailedPreconditionError("Review the unsaved edit first.");
  if (!s.ready || !target.valid(DisplayedMapCount()) ||
      target.map_id >= overworld_.materialized_map_count() ||
      IsProjectTerrainMap(target.map_id))
    return absl::FailedPreconditionError("Choose a physical Tile16 page");
  CatalogSketch::Item p;
  const auto* previous = s.PaintSource();
  if (moving && !previous)
    return absl::FailedPreconditionError("Select a sketch");
  if (moving && previous->state != "pending")
    return absl::FailedPreconditionError(
        "Keep this review. Use Brush to sketch a new placement.");
  if (moving)
    p = *previous;
  else if (s.repeat && previous)
    p.asset_sha256 = previous->asset_sha256;
  p.asset_id = a.source_id;
  p.catalog_path = a.catalog_path;
  p.src_x = a.x;
  p.src_y = a.y;
  p.src_w = a.width;
  p.src_h = a.height;
  p.bpp = a.bpp;
  p.map_id = target.map_id;
  p.x = static_cast<int>(target.world_position.x) / 16 % 32;
  p.y = static_cast<int>(target.world_position.y) / 16 % 32;
  if (a.width <= 0 || a.height <= 0 || a.width > 512 || a.height > 512)
    return absl::InvalidArgumentError("Choose a crop up to 512 by 512 pixels");
  p.width = (a.width + 15) / 16;
  p.height = (a.height + 15) / 16;
  if (p.x + p.width > 32 || p.y + p.height > 32)
    return absl::OutOfRangeError("Keep the sketch inside one physical page");
  // The source can change while the pointer is down, even if the catalog
  // timestamp stays the same. Bind a new drop to its actual hover preview.
  const bool previewed = !moving && !s.repeat && s.hover_ghost &&
                         s.hover_study == CatalogSketch::HoverKey(a);
  auto sprite = s.Resolve(p, /*fresh=*/true);
  if (!sprite.ok())
    return sprite.status();
  if (previewed && sprite->digest != s.hover_ghost->digest)
    return absl::FailedPreconditionError(
        "Art changed during the drag. Reload the catalog and drag again.");
  p.bpp = sprite->depth;
  p.asset_sha256 = sprite->digest;
  p.mask = sprite->mask;
  p.before.clear();
  p.state = "pending";
  p.reason.clear();
  p.palette = -1;
  p.sheets.clear();
  if (const auto* map = overworld_.overworld_map(p.map_id);
      map && map->is_built()) {
    p.palette = map->render_main_palette();
    for (int slot = 0; slot < 16; ++slot) {
      if (map->GraphicsSlotHasSource(slot))
        p.sheets.push_back(map->static_graphics(slot));
    }
  }
  const auto& grid = overworld_.GetMapTiles(target.world);
  const auto capture = [&](CatalogSketch::Item& stamp) -> absl::Status {
    for (int y = 0; y < stamp.height; ++y) {
      for (int x = 0; x < stamp.width; ++x) {
        const int gx = stamp.map_id % 8 * 32 + stamp.x + x;
        const int gy = stamp.map_id % 64 / 8 * 32 + stamp.y + y;
        if (gx >= static_cast<int>(grid.size()) ||
            gy >= static_cast<int>(grid[gx].size()))
          return absl::OutOfRangeError("Page is not loaded");
        stamp.before.push_back(grid[gx][gy]);
      }
    }
    return absl::OkStatus();
  };
  if (s.brush && !moving && s.repeat && previous) {
    CatalogSketch::Change batch;
    for (auto [left, top] : s.brush->stamps()) {
      if (CatalogSketch::RepeatsAnchor(*previous, p.map_id, left, top, grid))
        continue;
      auto stamp = p;
      stamp.x = left;
      stamp.y = top;
      auto captured = capture(stamp);
      if (!captured.ok())
        return captured;
      batch.stroke.push_back(std::move(stamp));
    }
    if (batch.stroke.empty())
      return absl::OkStatus();
    const auto count = batch.stroke.size();
    auto result = s.Edit(std::move(batch));
    if (!result.ok() && s.unsaved_stroke)
      catalog_drop_.stroke_copies.try_emplace(s.draft_key, *s.unsaved_stroke);
    if (result.ok()) {
      for (const auto& stamp : s.history.back().stroke)
        s.cache[stamp.id] = *sprite;
      s.notice = absl::StrFormat(
          "Saved %d stamps for agents · Undo removes this stroke", count);
    }
    return result;
  }
  auto captured = capture(p);
  if (!captured.ok())
    return captured;
  // Clicking the unchanged Move anchor must not consume Undo or publish
  // a revision. Still report a concurrent edit to the saved drawing.
  if (moving) {
    // Compare only the covered cells for a same-site move. Keep the full
    // fresh capture in p if any other property requires an actual edit.
    if (CatalogSketch::RepeatsAnchor(*previous, p.map_id, p.x, p.y, grid)) {
      auto same_site = p;
      same_site.before = previous->before;
      if (same_site == *previous)
        return s.store.CheckSaved(s.store.revision());
    }
  }
  CatalogSketch::Change change;
  if (moving)
    change.before = *previous;
  change.after = p;
  auto status = s.Edit(std::move(change));
  if (!status.ok() && s.unsaved_stroke)
    catalog_drop_.stroke_copies.try_emplace(s.draft_key, *s.unsaved_stroke);
  if (status.ok()) {
    s.cache[s.selected] = std::move(*sprite);
    s.visible = true;
    s.repeat = !moving;
  }
  return status;
}

bool OverworldEditor::DrawScratchCatalog() {
  const auto& s = catalog_drop_.sketch;
  auto* project = TerrainProject();
  if (!s || !s->enabled || !project || s->project_identity != project ||
      s->rom_identity != rom_ ||
      s->draft_key != CatalogDropEditorState::DraftKey{
                          project->filepath,
                          core::ProposalQueueDirectory(*project).string(),
                          project->rom_filename,
                          rom_ ? rom_->filename() : std::string{},
                          s->surface ? s->surface->Key() : std::string{}})
    return false;
  const std::string binding =
      project->art_catalog_file.empty()
          ? std::string()
          : project->GetAbsolutePath(project->art_catalog_file);
  if (!s->catalog || s->catalog->project_art_catalog_path != binding) {
    s->catalog = std::make_shared<CatalogTileBrowserState>();
    s->catalog->project_art_catalog_path = binding;
  }
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Art Catalog");
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (manager && s->catalog->asset_preview) {
    const auto session = dependencies_.session_id;
    const std::weak_ptr<void> life = s;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
            ImGui::CalcTextSize("Open in Graphics").x +
            2 * ImGui::GetStyle().FramePadding.x <=
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
      ImGui::SameLine();
    if (ImGui::SmallButton("Open in Graphics")) {
      std::weak_ptr<CatalogTileBrowserState> from = s->catalog;
      manager->QueueDeferredAction([this, manager, life, session, from] {
        if (life.expired() || from.expired() ||
            manager->GetCurrentSessionId() != session)
          return;
        auto* set = manager->GetCurrentEditorSet();
        auto* graphics = set ? set->GetGraphicsEditor() : nullptr;
        const auto current = [this, manager, life, session, from, graphics] {
          if (life.expired() || from.expired() ||
              manager->GetCurrentSessionId() != session)
            return false;
          auto* editors = manager->GetCurrentEditorSet();
          return editors && editors->GetOverworldEditor() == this &&
                 editors->GetGraphicsEditor() == graphics &&
                 catalog_drop_.sketch == life.lock() &&
                 catalog_drop_.sketch->catalog == from.lock() &&
                 catalog_drop_.sketch->enabled;
        };
        if (!current())
          return;
        auto& windows = manager->window_manager();
        auto visit = std::make_shared<ScratchGraphicsReturn>(
            windows, session, graphics && graphics->HasPendingGraphicsChanges(),
            OverworldPanelIds::kPlanArt);
        if (!graphics ||
            !manager->EnsureEditorAssetsLoaded(EditorType::kGraphics).ok()) {
          if (auto source = from.lock())
            source->status = "Graphics editor unavailable.";
          return;
        }
        auto& state = graphics->mutable_state();
        state.open_plan_art = [from](CatalogTileBrowserState& to) {
          if (auto source = from.lock())
            OpenPlanningSelection(*source, to);
        };
        state.back_to_overworld = [manager, current, graphics, visit] {
          manager->QueueDeferredAction([manager, current, graphics, visit] {
            auto& wm = manager->window_manager();
            if (!current() || wm.GetActiveCategory() != "Graphics")
              return;
            const bool dirty = graphics->HasPendingGraphicsChanges();
            manager->SwitchToEditor(EditorType::kOverworld, true);
            if (!current() || wm.GetActiveCategory() != "Overworld")
              return;
            visit->Release(wm, dirty || graphics->HasPendingGraphicsChanges());
            graphics->mutable_state().back_to_overworld = {};
            // EditorActivator queues layout work on the same FIFO. Select
            // Plan Art after that work, without touching the brush or plan.
            manager->QueueDeferredAction([manager, current, visit] {
              if (current())
                visit->FocusScratch(manager->window_manager());
            });
          });
        };
        manager->SwitchToEditor(EditorType::kGraphics, true);
        manager->QueueDeferredAction([manager, current, visit] {
          if (current())
            visit->AfterLayout(manager->window_manager());
        });
        windows.OpenWindow(session, "graphics.sheet_browser_v2");
        const auto name = windows.GetWorkspaceWindowName(
            session, "graphics.sheet_browser_v2");
        if (!name.empty() && ImGui::GetCurrentContext())
          ImGui::SetWindowFocus(name.c_str());
      });
    }
  }
  // Keep the Plan Art header reachable even while the crop is scrolled.
  if (ImGui::BeginChild("##PlanningCatalogBody", ImVec2(0, 0))) {
    gui::CatalogArtDragPayload pick{};
    const bool paint =
        !s->surface && s->ready && !s->unsaved_stroke && !s->pending_review;
    DrawPlanningCatalog(*s->catalog, paint ? &pick : nullptr);
    if (pick.browser_state || pick.source_id[0] != '\0') {
      pick.catalog_path[sizeof(pick.catalog_path) - 1] = '\0';
      pick.source_id[sizeof(pick.source_id) - 1] = '\0';
      s->brush.reset();
      s->repeat = s->move = false;
      s->picked_crop.reset();
      s->selected.clear();
      s->cache.erase("");
      auto arm = [&]() -> absl::Status {
        CatalogSketch::Item p;
        p.asset_id = pick.source_id;
        p.catalog_path = pick.catalog_path;
        const bool is_study = p.asset_id.starts_with(kStudyPrefix);
        const int max_size = is_study ? 256 : 512;
        if (pick.width <= 0 || pick.height <= 0 || pick.width > max_size ||
            pick.height > max_size)
          return absl::InvalidArgumentError("Select a crop that fits one map.");
        if (is_study && pick.bpp != 32)
          return absl::InvalidArgumentError("Check the reference study depth.");
        p.src_x = pick.x;
        p.src_y = pick.y;
        p.src_w = pick.width;
        p.src_h = pick.height;
        p.width = (pick.width + 15) / 16;
        p.height = (pick.height + 15) / 16;
        p.bpp = pick.bpp;
        auto sprite =
            s->Resolve(p, /*fresh=*/is_study, is_study ? nullptr : &pick);
        if (!sprite.ok())
          return sprite.status();
        std::error_code ec;
        const auto file = std::filesystem::canonical(p.catalog_path, ec);
        if (ec)
          return absl::NotFoundError("Reopen the catalog to paint.");
        if (!is_study)
          s->trusted_catalogs[file.string()] = true;
        p.bpp = sprite->depth;
        p.mask = sprite->mask;
        p.asset_sha256 = sprite->digest;
        s->cache[p.id] = std::move(*sprite);
        s->picked_crop = std::move(p);
        s->visible = s->repeat = true;
        return absl::OkStatus();
      };
      auto result = arm();
      s->catalog->status = result.ok() ? "" : std::string(result.message());
      s->notice = result.ok()
                      ? "Left-click or drag on the map to stamp. Right-click "
                        "an overlay to pick. Esc clears."
                      : s->catalog->status;
    }
  }
  ImGui::EndChild();
  return true;
}

std::optional<OverworldEditor::PlanUi> OverworldEditor::DrawArtPlanMenu() {
  const bool toggle = ImGui::MenuItem("Plan Art", nullptr, PlanningArt());
  gui::AutoRegisterLastItem("menuitem", "Plan Art");
  if (toggle)
    return PlanUi::kToggle;
  return std::nullopt;
}

void OverworldEditor::DrawPlanArtWindow(bool* p_open) {
  (void)p_open;
  gui::AutoWidgetScope plan_art_scope("Overworld/PlanArt");
  if (is_lyra_preview()) {
    ImGui::TextDisabled("Read-only preview: Plan Art unavailable.");
    return;
  }
  const auto* project = TerrainProject();
  if (!project || project->filepath.empty()) {
    ImGui::TextWrapped("Open or save a project before starting Plan Art.");
    return;
  }
  const auto& style = ImGui::GetStyle();
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  if (PlanningArt()) {
    if (ImGui::Button("Return to Terrain")) {
      LeavePlanArt(/*paused_for_terrain=*/true);
    }
    gui::AutoRegisterLastItem("button", "Return to Terrain");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Return canvas input to terrain editing. Saved sketches, drafts "
          "and sketch history are preserved.");
    }
    const char* status = "Plan Art active";
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x +
            ImGui::CalcTextSize(status).x <=
        right) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
    }
    ImGui::TextDisabled("%s", status);
  } else {
    if (ImGui::Button("Resume Plan Art")) {
      DrawScratchPlan(PlanUi::kToggle);
    }
    gui::AutoRegisterLastItem("button", "Resume Plan Art");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Resume Plan Art on the canvas with your saved plan, drafts and "
          "sketch history.");
    }
    const char* status = ScratchTerrainPausedPlan()
                             ? "Terrain active · Plan Art paused"
                             : "Terrain active";
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x +
            ImGui::CalcTextSize(status).x <=
        right) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
    }
    ImGui::TextDisabled("%s", status);
  }
  ImGui::Separator();

  DrawScratchPlan(PlanUi::kWindow);
  const bool surface_blocked =
      (canvas_renderer_ && canvas_renderer_->player_overlap_enabled()) ||
      minish_painting_ ||
      (subscreen_workspace_ && subscreen_workspace_->PaintingTerrain());
  if (PlanningArt() && !surface_blocked) {
    ImGui::Separator();
    (void)DrawScratchCatalog();
  }
}

void OverworldEditor::DrawScratchPlan(PlanUi ui) {
  if (ui == PlanUi::kToggle && PlanningArt()) {
    if (ScratchTerrainBlocked()) {
      if (dependencies_.toast_manager)
        dependencies_.toast_manager->Show(
            "Finish or cancel the gesture or review first.", ToastType::kWarning);
      return;
    }
    LeavePlanArt(/*paused_for_terrain=*/false);
    if (auto* wm = dependencies_.window_manager) {
      wm->CloseWindow(wm->GetActiveSessionId(), OverworldPanelIds::kPlanArt);
    }
    return;
  }
  const bool requested = ui == PlanUi::kToggle || ui == PlanUi::kOpenWindow;
  const auto refuse = [&](const std::string& message) {
    if (requested) {
      if (dependencies_.toast_manager)
        dependencies_.toast_manager->Show(message, ToastType::kWarning);
    } else {
      ImGui::TextWrapped("%s", message.c_str());
    }
  };
  if (requested) {
    const auto* project = TerrainProject();
    if (!project || project->filepath.empty()) {
      refuse("Open or save a project before starting Plan Art.");
      return;
    }
  }
  if (MinishActive() || subscreen_workspace_) {
    plan_art::SurfacePlane plane{};
    const auto status =
        MinishActive() ? ResolveMinishPlan(plane) : ResolveSubscreenPlan(plane);
    if (!status.ok() || minish_painting_ ||
        (subscreen_workspace_ && subscreen_workspace_->PaintingTerrain())) {
      if (!requested && PlanningArt() && ImGui::Button("Leave Plan Art"))
        ResetSurfaceSketch();
      if (requested || PlanningArt())
        refuse(status.ok() ? "Finish terrain painting first."
                           : status.ToString());
      return;
    }
    DrawArtPlanTools(&plane.target, ui);
    return;
  }
  if (canvas_renderer_ && canvas_renderer_->player_overlap_enabled()) {
    refuse("Leave Player Overlap first.");
    return;
  }
  DrawArtPlanTools(nullptr, ui);
}

void OverworldEditor::DrawArtPlanTools(const plan_art::Surface* target,
                                       PlanUi ui) {
  const bool controls = ui == PlanUi::kWindow;
  auto& holder = catalog_drop_.sketch;
  // Record before resolving the new holder. Switching off Plan Art during
  // this drag must not offer the underlying map as a new destination.
  if (PlanningArt() && ImGui::GetCurrentContext() &&
      ImGui::GetDragDropPayload())
    catalog_drop_.drawing_press =
        ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left];
  auto* project = TerrainProject();
  if (!project || project->filepath.empty() || (target && !target->Valid())) {
    if (holder && holder->pending_review)
      catalog_drop_.Clear();
    holder.reset();
    catalog_drop_.paused_history.clear();
    if (controls && target)
      ImGui::TextWrapped("Plan Art needs a project and a resolved source.");
    return;
  }
  const auto destination = target ? std::optional{*target} : std::nullopt;
  if (controls && target) {
    if (target->kind == plan_art::Surface::Kind::kMinish) {
      ImGui::TextWrapped("Minish $%02X · Project drawing", target->page);
    } else {
      ImGui::TextWrapped(
          "Host $%02X · %s $%02X · %s%s", target->page,
          target->kind == plan_art::Surface::Kind::kLegacy ? "Shared screen"
                                                           : "Overlay",
          target->source, target->background ? "Background" : "Foreground",
          target->weather ? " · Weather" : "");
    }
  }
  const auto root = std::filesystem::path(project->filepath).parent_path();
  const auto queue = core::ProposalQueueDirectory(*project);
  const CatalogDropEditorState::DraftKey draft_key{
      project->filepath, queue.string(), project->rom_filename,
      rom_ ? rom_->filename() : std::string{},
      target ? target->Key() : std::string{}};
  // New pixels on the same logical page must not silently turn a drawing
  // gesture into terrain input. Leave the saved plan and its history intact
  // in case the user restores the original source in Graphics.
  if (target && PlanningArt() && holder->surface &&
      holder->draft_key == draft_key && holder->surface != destination &&
      holder->root == root && holder->queue == queue &&
      holder->project_identity == project && holder->rom_identity == rom_) {
    if (!controls)
      return;
    holder->DrawSourceRecovery(*target);
    if (ImGui::Button("Leave Plan Art"))
      holder.reset();
    return;
  }
  if (holder &&
      (holder->draft_key != draft_key || holder->surface != destination ||
       holder->root != root || holder->queue != queue ||
       holder->project_identity != project || holder->rom_identity != rom_)) {
    const bool same_session = holder->project_identity == project &&
                              holder->rom_identity == rom_ &&
                              holder->root == root && holder->queue == queue &&
                              std::equal(draft_key.begin(), draft_key.end() - 1,
                                         holder->draft_key.begin());
    catalog_drop_.PauseSketch();
    if (!same_session)
      catalog_drop_.paused_history.clear();
  }
  if (holder && !holder->changed_on_open) {
    holder->source_review.reset();
    holder->source_problem.clear();
  }
  if (ui == PlanUi::kCanvasSync && !PlanningArt())
    return;
  // Escape first disarms a placement. The stroke renderer owns Escape
  // during an in-flight gesture. An idle Escape returns to the prior tool.
  if (ui == PlanUi::kCanvasSync && PlanningArt() &&
      ImGui::GetCurrentContext() && !ImGui::GetIO().WantTextInput &&
      !ImGui::IsAnyItemActive() &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ScratchTerrainBlocked()) {
    if (holder->move || holder->repeat) {
      holder->move = holder->repeat = false;
      holder->picked_crop.reset();
    } else {
      LeavePlanArt(/*paused_for_terrain=*/true);
    }
    return;
  }
  bool on = PlanningArt();
  const bool changed = ui == PlanUi::kToggle;
  const bool open_window = ui == PlanUi::kOpenWindow;
  if (changed)
    on = !on;
  if (open_window)
    on = true;
  if (changed && !on) {
    LeavePlanArt(/*paused_for_terrain=*/false);
    if (auto* wm = dependencies_.window_manager) {
      wm->CloseWindow(wm->GetActiveSessionId(), OverworldPanelIds::kPlanArt);
    }
    return;
  }
  if ((changed || open_window) && on && !PlanningArt()) {
    if (!holder) {
      holder = std::make_shared<CatalogSketch>();
      holder->project_identity = project;
      holder->rom_identity = rom_;
      holder->root = root;
      holder->queue = queue;
      holder->BindRecovery(catalog_drop_, draft_key, destination);
      catalog_drop_.ResumeHistory();
    }
    holder->source_review.reset();
    holder->source_problem.clear();
    if (holder->pending_review) {
      catalog_drop_.Clear();
    }
    holder->trusted_catalogs.clear();
    holder->catalog_generation = 0;
    holder->trusted_studies.clear();
    for (const auto& shelf : LocalPainterCatalogs()) {
      std::error_code ec;
      const auto path = std::filesystem::canonical(shelf.path, ec);
      if (!ec)
        holder->trusted_catalogs[path.string()] = true;
      const auto ref = shelf.path.parent_path() / "Garden-study.json";
      const auto study = std::filesystem::canonical(ref, ec);
      if (!ec && study.parent_path() == path.parent_path())
        holder->trusted_studies[study.string()] = true;
    }
    if (!project->art_catalog_file.empty()) {
      std::error_code ec;
      const auto configured = std::filesystem::canonical(
          project->GetAbsolutePath(project->art_catalog_file), ec);
      if (!ec) {
        holder->trusted_catalogs[configured.string()] = true;
        if (configured.filename() == "01.catalog.json") {
          const auto ref = configured.parent_path() / "Garden-study.json";
          if (std::filesystem::is_regular_file(ref, ec) && !ec &&
              !std::filesystem::is_symlink(ref, ec) && !ec)
            holder->trusted_studies[ref.string()] = true;
        }
      }
    }
    const bool had_history = !holder->history.empty() || !holder->redo.empty();
    auto loaded = holder->ReadSavedPlan(/*resume=*/true);
    holder->changed_on_open = target && !loaded.ok() &&
                              loaded.code() == absl::StatusCode::kAborted;
    holder->ready = loaded.ok();
    holder->notice = loaded.ok() ? "Right-click to pick. Left-click to stamp. Plans save separately."
                                 : std::string(loaded.message());
    if (loaded.ok()) {
      holder->cache.clear();
      if (holder->unsaved_stroke)
        holder->notice = "Local copy kept.";
      else if (had_history)
        holder->notice = holder->history.empty() && holder->redo.empty()
                             ? "Plan reloaded. Sketch history cleared."
                             : "Plan resumed. Sketch history kept.";
      holder->selected.clear();
    }
    holder->visible = true;
    holder->paused_for_terrain = false;
    holder->enabled = true;
    holder->brush.reset();
    holder->picked_crop.reset();
    holder->repeat = holder->move = false;
  }
  if (!on) {
    if (controls && catalog_drop_.stroke_copies.contains(draft_key))
      ImGui::TextWrapped("Resume Plan Art to recover an unsaved edit.");
    return;
  }
  auto& s = *holder;
  if (changed) {
    auto* wm = dependencies_.window_manager;
    if (!wm || !wm->OpenWindow(wm->GetActiveSessionId(),
                               OverworldPanelIds::kPlanArt)) {
      LeavePlanArt(/*paused_for_terrain=*/true);
      if (dependencies_.toast_manager)
        dependencies_.toast_manager->Show(
            "Plan Art could not open. Terrain editing is still active.",
            ToastType::kWarning);
      return;
    }
    wm->MarkWindowRecentlyUsed(OverworldPanelIds::kPlanArt);
    const auto title = wm->GetWorkspaceWindowName(
        wm->GetActiveSessionId(), OverworldPanelIds::kPlanArt);
    if (!title.empty() && ImGui::GetCurrentContext() &&
        ImGui::FindWindowByName(title.c_str()))
      ImGui::SetWindowFocus(title.c_str());
  }
  if (target && s.changed_on_open && !s.unsaved_stroke) {
    if (controls)
      s.DrawSourceRecovery(*target);
    return;
  }
  // Reconnect only an exact shelf that was opened in the browser. The plan
  // cannot nominate another path. Recheck saved crops as they come into view.
  if (s.ready && !s.unsaved_stroke && !s.brush &&
      (!ImGui::GetCurrentContext() || !ImGui::GetDragDropPayload())) {
    for (const auto& [path, canonical] :
         CatalogOpensSince(s.catalog_generation)) {
      bool matched = false;
      for (const auto& p : s.store.placements()) {
        if (p.catalog_path != path || p.asset_id.starts_with(kStudyPrefix))
          continue;
        matched = true;
        s.cache.erase(p.id);
      }
      if (matched) {
        s.trusted_catalogs[canonical] = true;
        s.notice =
            "Catalog reopened. Checking saved art as it comes into view.";
      }
    }
  }
  if (!controls)
    return;
  // Use the remaining pane width and active font, including DPI scaling.
  // Never shrink a hit target just to keep another action on this line.
  const auto& style = ImGui::GetStyle();
  const float pane_width = ImGui::GetContentRegionAvail().x;
  const float right = ImGui::GetCursorScreenPos().x + pane_width;
  const auto beside = [&](const char* label, bool checkbox = false) {
    const float chrome =
        checkbox ? ImGui::GetFrameHeight() + style.ItemInnerSpacing.x
                 : 2 * style.FramePadding.x;
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x +
            ImGui::CalcTextSize(label).x + chrome <=
        right)
      ImGui::SameLine();
  };
  const auto reload_plan = [&]() {
    auto loaded = s.ReadSavedPlan();
    if (loaded.ok()) {
      catalog_drop_.stroke_copies.erase(s.draft_key);
      s.unsaved_stroke.reset();
      s.ready = true;
      s.picked_crop.reset();
      s.repeat = s.move = false;
      s.brush.reset();
      s.hover_browser = nullptr;
      s.hover_study.clear();
      s.hover_ghost.reset();
      s.selected.clear();
      s.cache.clear();
      s.notice =
          absl::StrFormat("Plan reloaded · revision %d", s.store.revision());
      return true;
    }
    s.ready = false;
    s.repeat = s.move = false;
    s.notice = std::string(loaded.message());
    return false;
  };
  auto report = [&](absl::Status status) {
    if (!status.ok())
      s.notice = std::string(status.message());
  };
  // Number the current paint order, never the persistent placement ID.
  const auto describe = [](const CatalogSketch::Item& p, size_t number) {
    ImGui::Text("Layer %zu  /  $%02X (%d,%d)", number, p.map_id, p.x, p.y);
    ImGui::Text("Crop (%d,%d)  /  %d x %d px", p.src_x, p.src_y, p.src_w,
                p.src_h);
    if (p.asset_id.starts_with(kStudyPrefix))
      ImGui::TextUnformatted("Exterior reference");
    else
      ImGui::TextUnformatted(p.asset_id.c_str());
  };
  if (s.ready || s.unsaved_stroke || s.store.revision() != 0) {
    ImGui::BeginDisabled(!s.ready || s.unsaved_stroke.has_value());
    beside("Original map", true);
    bool original = !s.visible;
    if (ImGui::Checkbox("Original map", &original)) {
      s.visible = !original;
      s.brush.reset();
    }
    gui::AutoRegisterLastItem("checkbox", "Original map");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Hide the sketch to inspect the map. Uncheck to resume drawing.");
    beside("Undo sketch");
    ImGui::BeginDisabled(original);
    ImGui::BeginDisabled(target ? !SketchHistoryAvailable(false, target)
                                : !CanUndo());
    if (ImGui::Button("Undo sketch")) {
      report(target ? StepSketchHistory(false, target) : Undo());
    }
    gui::AutoRegisterLastItem("button", "Undo sketch");
    ImGui::EndDisabled();
    beside("Redo sketch");
    ImGui::BeginDisabled(target ? !SketchHistoryAvailable(true, target)
                                : !CanRedo());
    if (ImGui::Button("Redo sketch")) {
      report(target ? StepSketchHistory(true, target) : Redo());
    }
    gui::AutoRegisterLastItem("button", "Redo sketch");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(original);
    size_t number = 0;
    const auto* item = s.Selected(&number);
    ImGui::SetNextItemWidth(
        std::max(1.f, std::min(pane_width, 15.f * ImGui::GetFontSize())));
    const auto label = [](const CatalogSketch::Item& p) {
      return p.asset_id.starts_with(kStudyPrefix)
                 ? absl::StrFormat("Reference (%d,%d) %dx%d", p.src_x, p.src_y,
                                   p.src_w, p.src_h)
                 : p.asset_id;
    };
    const auto preview =
        item ? absl::StrFormat("#%zu $%02X (%d,%d) · %dx%d px", number,
                               item->map_id, item->x, item->y, item->src_w,
                               item->src_h)
             : std::string("Select sketch");
    const auto hint = [&](const CatalogSketch::Item& p, size_t index) {
      if (!ImGui::GetIO().KeyAlt || !ImGui::IsItemHovered() ||
          !ImGui::BeginTooltip())
        return;
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() +
                             24 * ImGui::GetFontSize());
      describe(p, index);
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    };
    // Scrolling through long source names must not resize the popup.
    // Leave the height automatic for short lists and the normal eight rows.
    ImGui::SetNextWindowSize(
        {std::min(pane_width, 36.f * ImGui::GetFontSize()), 0.f});
    if (ImGui::BeginCombo("##planned", preview.c_str())) {
      const auto& layers = s.store.placements();
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(layers.size()));
      if (item)
        clipper.IncludeItemByIndex(static_cast<int>(number - 1));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const auto& p = layers[i];
          const size_t index = static_cast<size_t>(i) + 1;
          const bool selected = item == &p;
          ImGui::PushID(i);
          auto row = absl::StrFormat(
              "#%zu $%02X (%d,%d) · crop %d,%d · %dx%d · %s", index, p.map_id,
              p.x, p.y, p.src_x, p.src_y, p.src_w, p.src_h, label(p));
          // The clipper expects a single line. Details retains the source ID.
          std::replace(row.begin(), row.end(), '\n', ' ');
          std::replace(row.begin(), row.end(), '\r', ' ');
          if (ImGui::Selectable(row.c_str(), selected)) {
            s.selected = p.id;
            s.repeat = s.move = false;
          }
          if (selected)
            ImGui::SetItemDefaultFocus();
          hint(p, index);
          ImGui::PopID();
        }
      }
      ImGui::EndCombo();
    } else if (item) {
      hint(*item, number);
    }
    // Reserve the same actions before the first drop and after removal.
    // A change in selection must never move the map under a held pointer.
    const auto* p = s.Selected();
    ImGui::BeginDisabled(!p);
    beside("Brush", true);
    if (ImGui::Checkbox("Brush", &s.repeat))
      s.move = false;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Drag to sketch. Release to save one stroke. Esc cancels.");
    beside("Move", true);
    const bool reviewed = p && p->state != "pending";
    ImGui::BeginDisabled(reviewed);
    if (ImGui::Checkbox("Move", &s.move))
      s.repeat = false;
    ImGui::EndDisabled();
    const bool visual_only = s.surface.has_value() || reviewed ||
                             (p && p->asset_id.starts_with(kStudyPrefix));
    beside("Review placement");
    ImGui::BeginDisabled(visual_only);
    const bool review = ImGui::Button("Review placement");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Review changes to the map before choosing Place. Use Original map "
          "to compare.");
    beside("Remove");
    const bool remove = ImGui::Button("Remove");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    const auto start_review = [&]() {
      s.move = s.repeat = false;
      const auto saved = s.store.CheckSaved(s.store.revision());
      if (!saved.ok()) {
        report(saved);
        return;
      }
      auto sprite = s.Resolve(*p, /*fresh=*/true);
      if (!sprite.ok())
        report(sprite.status());
      else if (p->map_id >= overworld_.materialized_map_count() ||
               IsProjectTerrainMap(p->map_id)) {
        s.notice = "Destination page unavailable";
      } else {
        const auto& grid = overworld_.GetMapTiles(p->map_id / 64);
        int conflicts = 0;
        for (int i = 0; i < p->width * p->height; ++i) {
          if (!p->mask.empty() && !p->mask[i])
            continue;
          const int x = p->map_id % 8 * 32 + p->x + i % p->width;
          const int y = p->map_id % 64 / 8 * 32 + p->y + i / p->width;
          if (x >= static_cast<int>(grid.size()) ||
              y >= static_cast<int>(grid[x].size()) ||
              grid[x][y] != p->before[i])
            ++conflicts;
        }
        if (conflicts) {
          s.notice = absl::StrFormat(
              "%d changed cells · plan and map preserved", conflicts);
          return;
        }
        OverworldContextTarget map_target;
        map_target.map_id = p->map_id;
        const auto* map = overworld_.overworld_map(p->map_id);
        if (!map) {
          s.notice = "Physical page unavailable";
          return;
        }
        map_target.parent_map_id = ParentOf(*map, p->map_id);
        map_target.world = p->map_id / 64;
        map_target.game_state = game_state_;
        map_target.world_position =
            ImVec2((p->map_id % 8 * 32 + p->x) * 16,
                   (p->map_id % 64 / 8 * 32 + p->y) * 16);
        BeginCatalogDrop(s.Payload(*p), map_target);
        if (catalog_drop_.review) {
          plan_art::Review pending{*p, s.store.revision()};
          auto match = pending.CheckCrop(catalog_drop_.review->art);
          if (!match.ok()) {
            catalog_drop_.review.reset();
            catalog_drop_.RetirePreview();
            catalog_drop_.refusal = std::string(match.message());
            s.cache.erase(p->id);
          } else {
            catalog_drop_.BindPlanReview(std::move(pending));
          }
        }
      }
    };
    if (p && review)
      start_review();
    if (p && remove)
      report(
          s.Edit({*p, std::nullopt}, CatalogSketch::Step::kNew, destination));
    ImGui::EndDisabled();
  }
  // Reacquire after edits. A review reason can be several paragraphs long.
  std::string message = s.notice;
  if (const auto* selected = s.Selected();
      selected && selected->state != "pending") {
    message =
        absl::StrFormat("%s · %s\nUse Brush to sketch a new placement.\n%s",
                        selected->state, selected->reason, s.notice);
  }
  // A failed save replaces the status line. Measure both states before
  // drawing either so recovery never pushes the map down a row.
  const auto fits_recovery = [&](const char* copy) {
    return ImGui::CalcTextSize(copy).x + ImGui::CalcTextSize("Recovery...").x +
               4 * style.FramePadding.x + style.ItemSpacing.x <=
           pane_width;
  };
  const char* copy_label =
      fits_recovery("Copy unsaved edit") ? "Copy unsaved edit" : "Copy draft";
  const bool single_row = fits_recovery(copy_label);
  if (!s.ready && !s.unsaved_stroke && s.store.revision() != 0)
    message = "View only. Restore the plan and reload in Details.\n" + s.notice;
  if (s.unsaved_stroke) {
    if (ImGui::Button(copy_label))
      ImGui::SetClipboardText(s.unsaved_stroke->c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Copy the unsaved edit before closing the editor.");
    if (single_row)
      ImGui::SameLine();
    if (ImGui::Button("Recovery..."))
      ImGui::OpenPopup("Plan details");
  } else {
    if (ImGui::Button("Details"))
      ImGui::OpenPopup("Plan details");
    if (single_row)
      ImGui::SameLine();
    const auto pos = ImGui::GetCursorScreenPos();
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
    ImGui::Dummy({width, ImGui::GetFrameHeight()});
    const auto end = message.find_first_of("\r\n");
    ImGui::RenderTextEllipsis(
        ImGui::GetWindowDrawList(), {pos.x, pos.y + style.FramePadding.y},
        ImGui::GetItemRectMax(), pos.x + width, message.data(),
        message.data() + std::min(end, message.size()), nullptr);
  }
  const float em = ImGui::GetFontSize();
  ImGui::SetNextWindowSizeConstraints({0, 0}, {36 * em, 16 * em});
  if (ImGui::BeginPopup("Plan details")) {
    ImGui::BeginDisabled(!s.ready || s.unsaved_stroke ||
                         s.store.placements().empty());
    if (ImGui::Button("Copy agent brief")) {
      auto saved = s.store.SavedDigest(s.store.revision());
      if (saved.ok()) {
        auto text = absl::StrFormat(
            "Review my saved Plan Art at %s, revision %d (%d placements). "
            "Verify the plan file SHA-256 matches %s before review. "
            "Keep my originals. Check source hashes, masks, overlapping layers "
            "and current map cells. Preserve blocked and resolved sketches. "
            "Preview the result and report palette, graphics, shared tiles "
            "and collision impact. Wait for approval before applying changes.",
            s.store.path().string(), s.store.revision(),
            s.store.placements().size(), *saved);
        auto copy = [&]() -> absl::Status {
          if (s.surface) {
            plan_art::SurfacePlane current{};
            const bool minish =
                s.surface->kind == plan_art::Surface::Kind::kMinish;
            auto resolved = minish ? ResolveMinishPlan(current)
                                   : ResolveSubscreenPlan(current);
            if (!resolved.ok())
              return resolved;
            auto receipt = s.store.SurfaceBrief(current);
            if (!receipt.ok())
              return receipt.status();
            text += minish
                ? absl::StrFormat(" Minish project page $%02X.", s.surface->page)
                : absl::StrFormat(" Host $%02X, %s $%02X, %s, %s.",
                                  s.surface->page,
                                  s.surface->kind == plan_art::Surface::Kind::kLegacy
                                      ? "shared screen" : "overlay",
                                  s.surface->source,
                                  s.surface->background ? "background" : "foreground",
                                  s.surface->weather ? "weather" : "normal");
            text += " Review as a separate drawing. Never apply to the playable "
                    "host. Recheck the current source in Yaze.\n";
            text += *receipt;
          }
          ImGui::SetClipboardText(text.c_str());
          s.notice = "Plan location, revision and checksum copied. Nothing sent.";
          return absl::OkStatus();
        };
        report(copy());
      } else {
        report(saved.status());
      }
    }
    ImGui::EndDisabled();
    if (s.unsaved_stroke && s.ready)
      ImGui::Text("Last loaded revision %llu",
                  static_cast<unsigned long long>(s.store.revision()));
    else if (s.ready)
      ImGui::Text("%zu planned", s.store.placements().size());
    else
      ImGui::TextUnformatted("Saved plan unavailable");
    if (s.unsaved_stroke) {
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 30 * em);
      ImGui::TextUnformatted(
          "Save unconfirmed. Drawing paused. The sketch is hidden. "
          "Copy this edit before closing. Check the saved plan first. "
          "A successful reload discards this local copy and clears sketch "
          "history.");
      ImGui::PopTextWrapPos();
    } else {
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 30 * em);
      ImGui::TextUnformatted(
          "Reload reads the saved plan and clears sketch selection, Undo "
          "and Redo. The map stays unchanged.");
      ImGui::PopTextWrapPos();
    }
    ImGui::BeginDisabled(catalog_drop_.active || s.pending_review.has_value() ||
                         s.brush.has_value() || ImGui::GetDragDropPayload());
    if (ImGui::Button(s.unsaved_stroke ? "Discard copy and reload plan"
                                       : "Reload saved plan")) {
      if (reload_plan())
        ImGui::CloseCurrentPopup();
      message = s.notice;
    }
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 30 * em);
    ImGui::TextUnformatted(message.c_str());
    size_t selected_number = 0;
    if (const auto* layer = s.Selected(&selected_number)) {
      ImGui::Separator();
      describe(*layer, selected_number);
      ImGui::TextWrapped(
          "Higher numbers are painted on top. Hold Alt over "
          "a layer to see its source.");
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
  }
}

void OverworldEditor::DrawArtPlanCanvas(const gui::CanvasRuntime& canvas,
                                        const OverworldCanvasLayout& layout,
                                        int world) {
  auto& s = *catalog_drop_.sketch;
  if (tile_painting_)
    tile_painting_->SuspendCanvasGestures();
  if (s.surface || s.unsaved_stroke)
    return;
  if ((!s.ready && s.store.revision() == 0) || catalog_drop_.active) {
    s.brush.reset();
    DrawCatalogDropFootprint(canvas, layout, world);
    return;
  }
  if (!ImGui::GetDragDropPayload()) {
    s.hover_study.clear();
    s.hover_browser = nullptr;
    s.hover_ghost.reset();
  }
  // IsItemHovered() may be false while the catalog source owns ActiveId.
  // Only handle drag payloads here. Painting still requires normal hover.
  if (s.ready && s.visible && canvas.draw_list && ImGui::GetDragDropPayload())
    AcceptCatalogArtDrop(canvas, layout);
  if (!s.visible || !canvas.draw_list) {
    s.brush.reset();
    return;
  }
  const auto target = ResolveOverworldContextTarget(
      layout, world, game_state_, ImGui::GetMousePos(), canvas.canvas_p0,
      canvas.scrolling, canvas.scale, DisplayedMapCount());
  // Both split panes render every frame. Only the pane where the mouse
  // went down may sample, release or cancel the in-flight stroke.
  const ImGuiID pane = ImGui::GetID("##PlanArtCanvas");
  // Track the visible page, including child scrolling and unified layout.
  // A stationary pointer must not paint a line when the map moves under it.
  const auto page_origin = [&](int page) {
    const auto at = layout.MapOrigin(page);
    return ImVec2(
        canvas.canvas_p0.x + canvas.scrolling.x + at.x * canvas.scale,
        canvas.canvas_p0.y + canvas.scrolling.y + at.y * canvas.scale);
  };
  const auto find_overlay_at =
      [&](const OverworldContextTarget& at) -> const CatalogSketch::Item* {
    const int px = static_cast<int>(at.world_position.x) % 512;
    const int py = static_cast<int>(at.world_position.y) % 512;
    const int x = px / 16, y = py / 16;
    const CatalogSketch::Item* fallback = nullptr;
    const auto& layers = s.store.placements();
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
      const auto& p = *it;
      if (at.map_id != p.map_id || x < p.x || x >= p.x + p.width || y < p.y ||
          y >= p.y + p.height ||
          (!p.mask.empty() && !p.mask[(y - p.y) * p.width + x - p.x]))
        continue;
      // Keep the old cell target in empty space. When two stamps overlap,
      // prefer visible ink. Missing sources retain their recovery target.
      if (!fallback)
        fallback = &p;
      const auto& sprite = s.Preview(p);
      if (sprite.runs.empty() ||
          sprite.CoversPixel(px - 16 * p.x, py - 16 * p.y)) {
        return &p;
      }
    }
    return fallback;
  };
  if (s.brush && ImGui::GetFrameCount() > s.brush_frame + 1)
    s.brush.reset();
  if (canvas.hovered && !s.brush && s.repeat &&
      ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    s.repeat = false;
    s.picked_crop.reset();
  }
  if (s.ready && canvas.hovered && target && !s.brush &&
      !ImGui::GetDragDropPayload() &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    if (const auto* hit = find_overlay_at(*target)) {
      s.picked_crop.reset();
      s.cache.erase("");
      s.selected = hit->id;
      s.move = false;
      const bool resolved = !s.Preview(*hit).runs.empty();
      s.repeat = resolved;
      s.notice =
          resolved
              ? "Picked overlay as brush. Left-click or drag to stamp."
              : "Preview unavailable. Restore the matching source before "
                "drawing.";
    }
  }
  if (s.ready && canvas.hovered && target && !ImGui::GetDragDropPayload() &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    // An unresolved stamp still has a selectable footprint, but cannot
    // preview a brush or move. Keep selection and history for reconnection.
    const auto* selected = s.PaintSource();
    if ((s.repeat || s.move) && selected && s.Preview(*selected).runs.empty()) {
      s.notice =
          "Preview unavailable. Restore the matching source before drawing.";
    } else if (s.repeat && !s.move && s.PaintSource()) {
      const auto& p = *s.PaintSource();
      s.brush.emplace(target->map_id,
                      static_cast<int>(target->world_position.x) / 16 % 32,
                      static_cast<int>(target->world_position.y) / 16 % 32,
                      p.width, p.height);
      s.brush_frame = ImGui::GetFrameCount();
      s.brush_pane = pane;
      s.brush_page_origin = page_origin(target->map_id);
      s.brush_scale = canvas.scale;
    } else if (s.move && s.PaintSource()) {
      auto status = SketchAt(s.Payload(*s.PaintSource()), *target, s.move);
      if (!status.ok())
        s.notice = std::string(status.message());
    } else {
      const auto* hit = find_overlay_at(*target);
      s.selected = hit ? hit->id : "";
    }
  }
  if (s.brush && s.brush_pane == pane) {
    const int frame = ImGui::GetFrameCount();
    const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const auto current_origin = page_origin(s.brush->page());
    if (canvas.scale != s.brush_scale ||
        current_origin.x != s.brush_page_origin.x ||
        current_origin.y != s.brush_page_origin.y) {
      s.brush.reset();
      s.notice = "View changed. Stroke cancelled. Drag again to sketch.";
    } else if (!s.repeat || !s.PaintSource() || !canvas.hovered || !target ||
               ImGui::GetDragDropPayload() ||
               ImGui::IsKeyPressed(ImGuiKey_Escape) ||
               frame > s.brush_frame + 1 || ImGui::GetIO().AppFocusLost ||
               (!released && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) ||
               !target->valid(DisplayedMapCount()) ||
               target->map_id >= overworld_.materialized_map_count() ||
               IsProjectTerrainMap(target->map_id) ||
               !s.brush->Sample(
                   target->map_id,
                   static_cast<int>(target->world_position.x) / 16 % 32,
                   static_cast<int>(target->world_position.y) / 16 % 32)) {
      s.brush.reset();
      s.notice = "Stroke cancelled. Stay on one physical page.";
    } else if (released) {
      auto anchor = *target;
      const auto [x, y] = s.brush->stamps().front();
      anchor.world_position.x = (anchor.map_id % 8 * 32 + x) * 16;
      anchor.world_position.y = (anchor.map_id % 64 / 8 * 32 + y) * 16;
      auto result = SketchAt(s.Payload(*s.PaintSource()), anchor, false);
      s.brush.reset();
      if (!result.ok())
        s.notice = std::string(result.message());
    } else {
      s.brush_frame = frame;
    }
  }
  auto* draw = canvas.draw_list;
  const auto lo = canvas.canvas_p0;
  const auto viewport = CatalogViewport(canvas);
  if (viewport.GetWidth() <= 0 || viewport.GetHeight() <= 0)
    return;
  draw->PushClipRect(viewport.Min, viewport.Max, true);
  const float z = canvas.scale;
  for (const auto& p : s.store.placements()) {
    const int w = p.map_id / 64;
    const bool in_pane =
        layout.IsWorldVisible(w) && (layout.IsUnified() || world == w);
    if (!in_pane && p.id != s.selected)
      continue;
    const auto origin = layout.MapOrigin(p.map_id);
    const ImVec2 a(lo.x + canvas.scrolling.x + (origin.x + p.x * 16) * z,
                   lo.y + canvas.scrolling.y + (origin.y + p.y * 16) * z);
    const ImVec2 b(a.x + p.src_w * z, a.y + p.src_h * z);
    const bool clipped = !in_pane || !viewport.Overlaps(ImRect(a, b));
    if (clipped && p.id != s.selected)
      continue;
    const auto& preview = s.Preview(p);
    if (clipped)
      continue;
    if (preview.runs.empty()) {
      // yaze-lint: allow-color: Preview contrast over game art.
      draw->AddRect(a, b, IM_COL32(255, 100, 70, 255));
      draw->AddText(a, IM_COL32_WHITE, "Check source");
      continue;
    }
    for (const auto& run : preview.runs)
      draw->AddRectFilled(ImVec2(a.x + run.x * z, a.y + run.y * z),
                          ImVec2(a.x + run.end * z, a.y + (run.y + 1) * z),
                          run.color);
    if (p.id == s.selected)
      // yaze-lint: allow-color: Preview contrast over game art.
      draw->AddRect(a, b, IM_COL32(255, 214, 60, 255));
  }
  if (s.brush && s.brush_pane == pane) {
    if (const auto* seed = s.PaintSource()) {
      if (auto cached = s.cache.find(seed->id); cached != s.cache.end()) {
        const auto origin = layout.MapOrigin(s.brush->page());
        const auto& grid = overworld_.GetMapTiles(s.brush->page() / 64);
        for (auto [x, y] : s.brush->stamps()) {
          if (CatalogSketch::RepeatsAnchor(*seed, s.brush->page(), x, y, grid))
            continue;
          const ImVec2 at(lo.x + canvas.scrolling.x + (origin.x + 16 * x) * z,
                          lo.y + canvas.scrolling.y + (origin.y + 16 * y) * z);
          for (const auto& run : cached->second.runs)
            draw->AddRectFilled(
                ImVec2(at.x + run.x * z, at.y + run.y * z),
                ImVec2(at.x + run.end * z, at.y + (run.y + 1) * z), run.color);
        }
      }
    }
  } else if (!s.brush && canvas.hovered && target && (s.move || s.repeat) &&
             s.PaintSource() && !ImGui::GetDragDropPayload()) {
    const auto& p = *s.PaintSource();
    if (!p.id.empty() && s.cache.find(p.id) == s.cache.end())
      (void)s.Preview(p);
    const auto it = s.cache.find(p.id);
    if (it != s.cache.end()) {
      const auto block = layout.BlockOrigin(target->world);
      const int x = static_cast<int>(target->world_position.x) / 16;
      const int y = static_cast<int>(target->world_position.y) / 16;
      const ImVec2 at(lo.x + canvas.scrolling.x + (block.x + 16 * x) * z,
                      lo.y + canvas.scrolling.y + (block.y + 16 * y) * z);
      const bool fits = !it->second.runs.empty() && x % 32 + p.width <= 32 &&
                        y % 32 + p.height <= 32 &&
                        target->map_id < overworld_.materialized_map_count() &&
                        !IsProjectTerrainMap(target->map_id);
      if (fits && !CatalogSketch::RepeatsAnchor(
                      p, target->map_id, x % 32, y % 32,
                      overworld_.GetMapTiles(target->world))) {
        for (const auto& run : it->second.runs)
          draw->AddRectFilled(
              ImVec2(at.x + run.x * z, at.y + run.y * z),
              ImVec2(at.x + run.end * z, at.y + (run.y + 1) * z), run.color);
      }
      draw->AddRect(
          at, ImVec2(at.x + p.src_w * z, at.y + p.src_h * z),
          // yaze-lint: allow-color: Preview contrast over game art.
          fits ? IM_COL32(128, 255, 203, 255) : IM_COL32(255, 80, 80, 255));
    }
  }
  draw->PopClipRect();
}

// Page-local adapter. It has no terrain writer or world-coordinate conversion.
void OverworldEditor::DrawSurfacePlanCanvas(
    const gui::CanvasRuntime& canvas, const plan_art::SurfacePlane& snap) {
  if (tile_painting_) tile_painting_->SuspendCanvasGestures();
  if (!PlanningArt() || !canvas.draw_list || canvas.scale <= 0) return;
  auto& s = *catalog_drop_.sketch;
  const auto& dest = snap.target;
  auto* project = TerrainProject();
  if (!project || project != s.project_identity || rom_ != s.rom_identity ||
      s.draft_key !=
          CatalogDropEditorState::DraftKey{
              project->filepath,
              core::ProposalQueueDirectory(*project).string(),
              project->rom_filename, rom_ ? rom_->filename() : std::string{},
              dest.Key()} ||
      !snap.Ready() || s.unsaved_stroke || catalog_drop_.active) {
    s.brush.reset();
    s.hover_frame = -1;
    s.hover_ghost.reset();
    return;
  }
  const bool recovering = s.changed_on_open || s.surface != dest;
  if (!recovering && (!s.ready || !s.visible ||
                      !s.store.BoundTo(s.surface))) {
    s.brush.reset();
    s.hover_frame = -1;
    s.hover_ghost.reset();
    return;
  }
  const float z = canvas.scale;
  const ImVec2 origin(canvas.canvas_p0.x + canvas.scrolling.x,
                      canvas.canvas_p0.y + canvas.scrolling.y);
  const auto at = [&](int x, int y) {
    return ImVec2(origin.x + x * z, origin.y + y * z);
  };
  auto* draw = canvas.draw_list;
  ImRect clip(origin, at(512, 512));
  clip.ClipWith(CatalogViewport(canvas));
  if (clip.GetWidth() <= 0 || clip.GetHeight() <= 0) {
    s.brush.reset();
    return;
  }
  const auto mouse = ImGui::GetMousePos();
  const bool inside = clip.Contains(mouse) && !ImGui::GetIO().AppFocusLost &&
                      !ImGui::IsKeyPressed(ImGuiKey_Escape);
  const int px = inside ? int((mouse.x - origin.x) / z) : -1;
  const int py = inside ? int((mouse.y - origin.y) / z) : -1;
  const int x = inside ? px / 16 : -1, y = inside ? py / 16 : -1;
  const int frame = ImGui::GetFrameCount();
  const auto pane = ImGui::GetID("##SurfaceDrawing");
  const bool hovered = inside && canvas.hovered;
  const auto* drag = ImGui::GetDragDropPayload();
  draw->PushClipRect(clip.Min, clip.Max, true);
  const auto ink = [&](const CatalogSketch::Sprite& image, int left, int top,
                       bool paint) {
    bool visible = false;
    for (const auto& run : image.runs) {
      const auto a = at(left * 16 + run.x, top * 16 + run.y);
      const auto b = at(left * 16 + run.end, top * 16 + run.y + 1);
      if (!clip.Overlaps(ImRect(a, b)) || !(run.color & IM_COL32_A_MASK))
        continue;
      visible = true;
      if (paint) draw->AddRectFilled(a, b, run.color);
    }
    return visible;
  };
  const auto report = [&](const absl::Status& result) {
    if (!result.ok()) s.notice = std::string(result.message());
  };
  if (recovering) {
    const bool save = s.request_save == frame;
    if ((save || s.request_preview == frame) && !drag &&
        !ImGui::GetIO().AppFocusLost) {
      s.source_problem.clear();
      const auto status = s.ReviewSource(snap, save);
      if (!status.ok()) {
        s.source_problem = std::string(status.message());
        s.source_review.reset();
      }
    }
    if (s.source_review && s.source_review->target == dest &&
        !s.source_review->original) {
      auto& review = *s.source_review;
      const auto& rows = review.previous.placements();
      for (size_t i = 0; i < rows.size(); ++i)
        ink(*review.images[i], rows[i].x, rows[i].y, true);
      review.drawn = frame;
    }
    draw->PopClipRect();
    return;
  }
  auto publish = [&](CatalogSketch::Change change,
                     const CatalogSketch::Sprite& image) {
    auto result = s.Edit(std::move(change), CatalogSketch::Step::kNew, dest);
    if (!result.ok() && s.unsaved_stroke)
      catalog_drop_.stroke_copies.try_emplace(s.draft_key, *s.unsaved_stroke);
    if (result.ok()) {
      if (!s.history.back().stroke.empty()) {
        for (const auto& stamp : s.history.back().stroke)
          s.cache[stamp.id] = image;
      } else {
        s.cache[s.selected] = image;
      }
      s.visible = true;
    }
    report(result);
    return result.ok();
  };
  for (const auto& p : s.store.placements()) {
    const auto a = at(p.x * 16, p.y * 16);
    const auto b = at(p.x * 16 + p.src_w, p.y * 16 + p.src_h);
    if (!clip.Overlaps(ImRect(a, b))) continue;
    const auto& image = s.Preview(p);
    ink(image, p.x, p.y, true);
    if (image.runs.empty())
      draw->AddText(a, ImGui::GetColorU32(ImGuiCol_Text), "Check source");
    if (s.selected == p.id || image.runs.empty())
      draw->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_PlotHistogram));
  }
  if (!drag) {
    s.hover_ghost.reset();
    s.hover_study.clear();
    s.hover_browser = nullptr;
    s.hover_frame = -1;
  } else {
    s.brush.reset();
    if (inside && s.cancelled_surface_press !=
                      ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left] &&
        ImGui::IsWindowHovered(
            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::BeginDragDropTargetCustom(clip, pane)) {
      const bool study = drag->IsDataType(kStudyWindowDrag);
      const auto* raw = ImGui::AcceptDragDropPayload(
          study ? kStudyWindowDrag : gui::kDragPayloadCatalogArt,
          ImGuiDragDropFlags_AcceptBeforeDelivery |
              ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
      if (raw && raw->DataSize ==
                     static_cast<int>(sizeof(gui::CatalogArtDragPayload))) {
        gui::CatalogArtDragPayload a;
        std::memcpy(&a, raw->Data, sizeof(a));
        a.source_id[sizeof(a.source_id) - 1] = 0;
        a.catalog_path[sizeof(a.catalog_path) - 1] = 0;
        const auto key = CatalogSketch::HoverKey(a);
        const auto corner = at(x * 16, y * 16);
        const CatalogSketch::DropSite site{pane,     dest.page, x, y,
                                           corner.x, corner.y,  z};
        const int max_size = study ? 256 : 512;
        if (a.width <= 0 || a.height <= 0 || a.width > max_size ||
            a.height > max_size || a.width + x * 16 > 512 ||
            a.height + y * 16 > 512 ||
            study != std::string_view(a.source_id).starts_with(kStudyPrefix)) {
          s.hover_ghost.reset();
          s.notice = "Keep the entire crop on this page.";
        } else {
          CatalogSketch::Item p;
          p.surface = dest;
          p.map_id = dest.page;
          p.catalog_path = a.catalog_path;
          p.asset_id = a.source_id;
          p.src_x = a.x;
          p.src_y = a.y;
          p.src_w = a.width;
          p.src_h = a.height;
          p.width = (a.width + 15) / 16;
          p.height = (a.height + 15) / 16;
          p.bpp = a.bpp;
          p.x = x;
          p.y = y;
          const bool same =
              key == s.hover_study && s.hover_browser == a.browser_state;
          if (!raw->IsDelivery()) {
            if (!same || !s.hover_ghost) {
              s.hover_study = key;
              s.hover_browser = a.browser_state;
              s.hover_ghost.reset();
              auto preview = s.Resolve(p, true, &a);
              if (preview.ok())
                s.hover_ghost = std::move(*preview);
              else
                report(preview.status());
            }
            if (s.hover_ghost && ink(*s.hover_ghost, x, y, true)) {
              s.hover_frame = frame;
              s.hover_site = site;
            }
          } else if (!same || !s.hover_ghost || s.hover_frame != frame - 1 ||
                     s.hover_site != site ||
                     !ink(*s.hover_ghost, x, y, false)) {
            s.notice =
                "Hold the crop over this page until its preview appears.";
          } else {
            std::error_code ec;
            const auto path = std::filesystem::canonical(a.catalog_path, ec);
            const bool connect =
                !study && !ec && !s.trusted_catalogs.count(path.string());
            if (connect) s.trusted_catalogs[path.string()] = true;
            p.asset_sha256 = s.hover_ghost->digest;
            auto fresh = s.Resolve(p, true);
            auto captured = snap.Capture(*s.surface, p);
            bool done = false;
            if (!fresh.ok())
              report(fresh.status());
            else if (fresh->digest != s.hover_ghost->digest)
              s.notice = "Art changed. Reopen the source before dropping.";
            else if (!captured.ok())
              report(captured);
            else {
              p.bpp = fresh->depth;
              p.mask = fresh->mask;
              CatalogSketch::Change change;
              change.after = p;
              done = publish(std::move(change), *fresh);
              if (done) s.repeat = true;
            }
            if (!done && connect) s.trusted_catalogs.erase(path.string());
          }
        }
      }
      ImGui::EndDragDropTarget();
    }
  }
  if (!drag && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
      !s.repeat && !s.move) {
    s.selected.clear();
    const auto& layers = s.store.placements();
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
      const auto& p = *it;
      if (x < p.x || y < p.y || x >= p.x + p.width || y >= p.y + p.height ||
          !p.mask[(y - p.y) * p.width + x - p.x])
        continue;
      const auto& image = s.Preview(p);
      if (image.runs.empty() ||
          image.CoversPixel(px - p.x * 16, py - p.y * 16)) {
        s.selected = p.id;
        break;
      }
    }
  }
  if (!drag && (s.move || s.repeat) && s.Selected() &&
      (!s.move || s.Selected()->state == "pending")) {
    const auto seed = *s.Selected();
    const auto& image = s.Preview(seed);
    const bool fits = hovered && x + seed.width <= 32 && y + seed.height <= 32;
    if (fits && !s.brush && !image.runs.empty()) {
      const bool visible = ink(image, x, y, true);
      if (visible && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        s.brush.emplace(dest.page, x, y, seed.width, seed.height);
        s.brush_page_origin = origin;
        s.brush_scale = z;
        s.brush_frame = frame;
        s.brush_pane = pane;
      }
    }
    if (s.brush) {
      const bool up = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
      if (!hovered || image.runs.empty() || frame > s.brush_frame + 1 ||
          s.brush_pane != pane || s.brush_scale != z ||
          s.brush_page_origin.x != origin.x ||
          s.brush_page_origin.y != origin.y || ImGui::GetIO().AppFocusLost ||
          ImGui::IsKeyPressed(ImGuiKey_Escape) ||
          (!up && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) ||
          (s.move ? !fits : !s.brush->Sample(dest.page, x, y))) {
        s.brush.reset();
        s.notice = "Drawing gesture cancelled.";
      } else {
        s.brush_frame = frame;
        CatalogSketch::Change change;
        bool complete = true;
        const auto stamp = [&](int left, int top) {
          if (seed.x == left && seed.y == top) return;
          auto p = seed;
          p.x = left;
          p.y = top;
          const bool visible = ink(image, left, top, true);
          if (!visible && s.move) {
            complete = false;
            s.notice = "Move cancelled. Keep artwork visible.";
            return;
          }
          if (!up) return;
          const auto status = snap.Capture(*s.surface, p);
          if (!status.ok()) {
            complete = false;
            report(status);
            return;
          }
          if (s.move) {
            change.before = seed;
            change.after = p;
          } else {
            p.state = "pending";
            p.reason.clear();
            p.id.clear();
            change.stroke.push_back(std::move(p));
          }
        };
        if (s.move)
          stamp(x, y);
        else
          for (auto [left, top] : s.brush->stamps()) stamp(left, top);
        if (up) {
          s.brush.reset();
          if (complete && (change.after || !change.stroke.empty())) {
            auto fresh = s.Resolve(seed, true);
            if (!fresh.ok())
              report(fresh.status());
            else
              publish(std::move(change), *fresh);
          }
        }
      }
    }
  } else {
    s.brush.reset();
  }
  draw->PopClipRect();
}

// --- Receiver -----------------------------------------------------------------

void OverworldEditor::AcceptCatalogArtDrop(
    const gui::CanvasRuntime& canvas, const OverworldCanvasLayout& layout) {
  if (!PlanningArt() && ImGui::GetDragDropPayload() &&
      catalog_drop_.drawing_press ==
          ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left])
    return;
  if (PlanningArt() && catalog_drop_.sketch->surface)
    return;
  // A split pane or its overlays can submit another item after the canvas.
  // Attach Plan Art to the clipped viewport, independent of the last item.
  if (PlanningArt()) {
    const auto viewport = CatalogViewport(canvas);
    if (viewport.GetWidth() <= 0 || viewport.GetHeight() <= 0 ||
        !ImGui::IsWindowHovered(
            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        !ImGui::BeginDragDropTargetCustom(viewport,
                                          ImGui::GetID("##PlanArtDrop")))
      return;
  } else if (!ImGui::BeginDragDropTarget()) {
    return;
  }
  const auto* drag = ImGui::GetDragDropPayload();
  const bool reference =
      PlanningArt() && drag && drag->IsDataType(kStudyWindowDrag);
  const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
      reference ? kStudyWindowDrag : gui::kDragPayloadCatalogArt,
      ImGuiDragDropFlags_AcceptBeforeDelivery |
          ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
  if (payload != nullptr &&
      payload->DataSize ==
          static_cast<int>(sizeof(gui::CatalogArtDragPayload))) {
    gui::CatalogArtDragPayload art;
    std::memcpy(&art, payload->Data, sizeof(art));
    art.catalog_path[sizeof(art.catalog_path) - 1] = '\0';
    art.source_id[sizeof(art.source_id) - 1] = '\0';

    // The physical map under the cursor, not the selected or pinned map.
    const auto target = ResolveOverworldContextTarget(
        layout, current_world_, game_state_, ImGui::GetMousePos(),
        canvas.canvas_p0, canvas.scrolling, canvas.scale, DisplayedMapCount());
    // Record the snapped destination as well as the art. A split-pane
    // switch, scroll or zoom between preview and release can move the drop.
    const auto drop_site = [&]() {
      const int x = static_cast<int>(target->world_position.x) / 16;
      const int y = static_cast<int>(target->world_position.y) / 16;
      const auto block = layout.BlockOrigin(target->world);
      const auto lo = canvas.canvas_p0;
      return CatalogSketch::DropSite{
          ImGui::GetID("##PlanArtDrop"),
          target->map_id,
          x,
          y,
          lo.x + canvas.scrolling.x + (block.x + 16 * x) * canvas.scale,
          lo.y + canvas.scrolling.y + (block.y + 16 * y) * canvas.scale,
          canvas.scale};
    };
    // A transparent corner can be the only part inside the pane. Check
    // actual ink both on hover and on release, since the clip can change
    // without moving the snapped cell. The outline isn't part of the art.
    const auto ink_visible = [&](const CatalogSketch::Sprite& sprite,
                                 const CatalogSketch::DropSite& site) {
      const auto clip = CatalogViewport(canvas);
      const float z = site.scale;
      for (const auto& run : sprite.runs) {
        if (site.top + run.y * z >= clip.Max.y)
          break;
        if (site.top + (run.y + 1) * z > clip.Min.y &&
            site.left + run.x * z < clip.Max.x &&
            site.left + run.end * z > clip.Min.x &&
            (run.color & IM_COL32_A_MASK) != 0)
          return true;
      }
      return false;
    };
    if (PlanningArt() && !payload->IsDelivery() && target && canvas.draw_list) {
      auto& s = *catalog_drop_.sketch;
      const auto site = drop_site();
      const int x = site.column, y = site.row;
      const int limit = reference ? 256 : 512;
      const bool size_ok = art.width > 0 && art.height > 0 &&
                           art.width <= limit && art.height <= limit;
      const bool fits = size_ok && x >= 0 && y >= 0 &&
                        (x % 32) * 16 + art.width <= 512 &&
                        (y % 32) * 16 + art.height <= 512 &&
                        target->map_id < overworld_.materialized_map_count() &&
                        !IsProjectTerrainMap(target->map_id);
      if (size_ok &&
          reference ==
              std::string_view(art.source_id).starts_with(kStudyPrefix)) {
        const auto key = CatalogSketch::HoverKey(art);
        if (s.hover_study != key || s.hover_browser != art.browser_state) {
          s.hover_study = key;
          s.hover_browser = art.browser_state;
          s.hover_ghost.reset();
          CatalogSketch::Item p;
          p.asset_id = art.source_id;
          p.catalog_path = art.catalog_path;
          p.bpp = art.bpp;
          p.src_x = art.x;
          p.src_y = art.y;
          p.src_w = art.width;
          p.src_h = art.height;
          p.width = (art.width + 15) / 16;
          p.height = (art.height + 15) / 16;
          // Once per new drag, then reuse the same ghost on each frame.
          auto resolved = s.Resolve(p, /*fresh=*/true, &art);
          if (resolved.ok())
            s.hover_ghost = std::move(*resolved);
          else
            s.notice = std::string(resolved.status().message());
        }
        const float z = site.scale;
        const ImVec2 a(site.left, site.top);
        auto* draw = canvas.draw_list;
        const auto viewport = CatalogViewport(canvas);
        draw->PushClipRect(viewport.Min, viewport.Max, true);
        const bool visible =
            fits && s.hover_ghost && ink_visible(*s.hover_ghost, site);
        if (visible) {
          s.hover_site = site;
          s.hover_frame = ImGui::GetFrameCount();
          for (const auto& r : s.hover_ghost->runs)
            draw->AddRectFilled(ImVec2(a.x + r.x * z, a.y + r.y * z),
                                ImVec2(a.x + r.end * z, a.y + (r.y + 1) * z),
                                r.color);
        }
        draw->AddRect(a, ImVec2(a.x + art.width * z, a.y + art.height * z),
                      // yaze-lint: allow-color: Preview contrast over game art.
                      visible ? IM_COL32_WHITE : IM_COL32(255, 80, 70, 255));
        draw->PopClipRect();
      }
    }
    if (PlanningArt()) {
      if (payload->IsDelivery()) {
        auto& s = *catalog_drop_.sketch;
        if (!target)
          s.notice = "Drop inside a physical page";
        else {
          std::error_code ec;
          auto file = std::filesystem::canonical(art.catalog_path, ec);
          if (reference !=
              std::string_view(art.source_id).starts_with(kStudyPrefix)) {
            s.notice = "Wrong reference source type";
            ImGui::EndDragDropTarget();
            return;
          }
          const bool connected = !ec && s.trusted_catalogs.count(file.string());
          const bool same_preview =
              s.hover_browser == art.browser_state &&
              s.hover_study == CatalogSketch::HoverKey(art);
          if (!s.hover_ghost || !same_preview) {
            if (!same_preview || s.notice.empty())
              s.notice = "Reopen the source in Art Catalog and drag again.";
            ImGui::EndDragDropTarget();
            return;
          }
          const auto site = drop_site();
          if (!ink_visible(*s.hover_ghost, site)) {
            s.notice = "Drop cancelled. Drag the artwork farther into view.";
            ImGui::EndDragDropTarget();
            return;
          }
          if (s.hover_frame != ImGui::GetFrameCount() - 1 ||
              s.hover_site != site) {
            s.notice =
                "Drop cancelled. Hold over the destination until the "
                "preview appears, then release.";
            ImGui::EndDragDropTarget();
            return;
          }
          const bool connecting = !reference && !ec && !connected;
          if (connecting)
            s.trusted_catalogs[file.string()] = true;
          // A fresh catalog drop must not inherit the prior crop digest.
          // Edit clears Move on success. Keep the previous tool on refusal.
          const bool was_brushing = std::exchange(s.repeat, false);
          auto result = SketchAt(art, *target, false);
          if (!result.ok()) {
            if (connecting)
              s.trusted_catalogs.erase(file.string());
            if (!s.unsaved_stroke)
              s.repeat = was_brushing;
            s.notice = std::string(result.message());
            if (was_brushing || s.move)
              s.notice += " Previous selection kept.";
          }
        }
      }
    } else if (payload->IsDelivery()) {
      if (target) {
        BeginCatalogDrop(art, *target);
      } else {
        catalog_drop_.Clear();
        catalog_drop_.active = true;
        catalog_drop_.focus_requested = true;
        catalog_drop_.payload = art;
        const ImVec2 mouse = ImGui::GetMousePos();
        catalog_drop_.window_pos = ImVec2(mouse.x + 24.0f, mouse.y + 24.0f);
        catalog_drop_.refusal =
            "Drop the art on a map: the cursor is not over an overworld map.";
      }
    } else if (target) {
      auto& hover = catalog_drop_.hover;
      hover.valid = true;
      hover.frame = ImGui::GetFrameCount();
      hover.target.map_id = target->map_id;
      hover.target.parent_map_id = target->parent_map_id;
      hover.target.world = target->world;
      hover.target.tile_x =
          static_cast<int>(std::floor(target->world_position.x / 16.0f));
      hover.target.tile_y =
          static_cast<int>(std::floor(target->world_position.y / 16.0f));
      hover.art_width = art.width;
      hover.art_height = art.height;
      const auto refused =
          CatalogDropDestinationRefusal(CatalogDropFactsFor(target->map_id));
      hover.refusal = refused ? *refused : std::string();
    }
  }
  ImGui::EndDragDropTarget();
}

void OverworldEditor::BeginCatalogDrop(
    const gui::CatalogArtDragPayload& payload,
    const OverworldContextTarget& target) {
  auto& st = catalog_drop_;
  st.Clear();
  st.active = true;
  st.focus_requested = true;
  st.payload = payload;
  const ImVec2 mouse = ImGui::GetMousePos();
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  st.window_pos = ImVec2(
      std::clamp(mouse.x + 24.0f, 0.0f, std::max(0.0f, display.x - 380.0f)),
      std::clamp(mouse.y + 24.0f, 0.0f, std::max(0.0f, display.y - 420.0f)));

  st.target.map_id = target.map_id;
  st.target.world = target.world;
  st.target.parent_map_id = target.parent_map_id;
  st.target.tile_x =
      static_cast<int>(std::floor(target.world_position.x / 16.0f));
  st.target.tile_y =
      static_cast<int>(std::floor(target.world_position.y / 16.0f));
  if (target.map_id >= 0 &&
      target.map_id < overworld_.materialized_map_count()) {
    if (const auto* map = overworld_.overworld_map(target.map_id)) {
      st.target.parent_map_id = ParentOf(*map, target.map_id);
    }
  }

  // Destination fidelity first: anything the planner cannot see is refused
  // visibly instead of placing something the game would render differently.
  if (const auto refused = CatalogDropDestinationRefusal(
          CatalogDropFactsFor(st.target.map_id))) {
    st.refusal = *refused;
    return;
  }
  auto context = BuildCatalogDropContext(st.target.map_id);
  if (!context.ok()) {
    st.refusal = std::string(context.status().message());
    return;
  }
  auto review = BuildCatalogDropReview(payload, st.target, std::move(*context),
                                       MakeCatalogDropServices());
  if (!review.ok()) {
    st.refusal = std::string(review.status().message());
    return;
  }
  if (!review->blocked) {
    auto status = CheckCatalogDropPages(*review);
    if (!status.ok()) {
      st.refusal = std::string(status.message());
      return;
    }
  }
  st.review = std::move(*review);
}

// --- Footprint overlay ------------------------------------------------------

void OverworldEditor::DrawCatalogDropFootprint(
    const gui::CanvasRuntime& canvas, const OverworldCanvasLayout& layout,
    int displayed_world) {
  auto& st = catalog_drop_;
  if (canvas.draw_list == nullptr || canvas.scale <= 0.0f) {
    return;
  }
  struct Box {
    int world = 0;
    int cell_x = 0;
    int cell_y = 0;
    int cells_w = 1;
    int cells_h = 1;
    ImU32 fill = 0;
    ImU32 line = 0;
    std::string label;
  };
  std::vector<Box> boxes;
  const auto cells_for = [](int pixels) {
    return std::max(1, (std::max(pixels, 1) + 15) / 16);
  };

  const int frame = ImGui::GetFrameCount();
  if (st.hover.valid && frame - st.hover.frame <= 1 && !st.active) {
    Box box;
    box.world = st.hover.target.world;
    box.cell_x = st.hover.target.tile_x;
    box.cell_y = st.hover.target.tile_y;
    box.cells_w = cells_for(st.hover.art_width);
    box.cells_h = cells_for(st.hover.art_height);
    const bool refused = !st.hover.refusal.empty();
    box.fill = refused ? Rgba(220, 70, 60, 50) : Rgba(240, 210, 70, 50);
    box.line = refused ? Rgba(220, 70, 60, 230) : Rgba(240, 210, 70, 230);
    box.label = refused ? st.hover.refusal : "Release to review placement";
    boxes.push_back(std::move(box));
  }
  if (st.active) {
    Box box;
    if (st.review) {
      const auto& g = st.review->geometry;
      box.world = g.world;
      box.cell_x = g.origin_x + g.anchor_x;
      box.cell_y = g.origin_y + g.anchor_y;
      box.cells_w = g.cells_w;
      box.cells_h = g.cells_h;
      const bool ok = !st.review->blocked.has_value();
      box.fill = ok ? Rgba(70, 200, 100, 60) : Rgba(220, 70, 60, 60);
      box.line = ok ? Rgba(70, 200, 100, 240) : Rgba(220, 70, 60, 240);
      box.label = ok ? "Reviewing: not placed yet" : "Blocked";
    } else {
      box.world = st.target.world;
      box.cell_x = st.target.tile_x;
      box.cell_y = st.target.tile_y;
      box.cells_w = cells_for(st.payload.width);
      box.cells_h = cells_for(st.payload.height);
      box.fill = Rgba(220, 70, 60, 60);
      box.line = Rgba(220, 70, 60, 240);
      box.label = "Refused";
    }
    boxes.push_back(std::move(box));
  }
  if (boxes.empty()) {
    return;
  }

  ImDrawList* draw = canvas.draw_list;
  const auto viewport = CatalogViewport(canvas);
  if (viewport.GetWidth() <= 0 || viewport.GetHeight() <= 0)
    return;
  draw->PushClipRect(viewport.Min, viewport.Max, true);
  for (const Box& box : boxes) {
    if (!layout.IsWorldVisible(box.world)) {
      continue;
    }
    if (!layout.IsUnified() && box.world != displayed_world) {
      continue;
    }
    const ImVec2 block = layout.BlockOrigin(box.world);
    const float x0 = canvas.canvas_p0.x + canvas.scrolling.x +
                     (block.x + box.cell_x * 16.0f) * canvas.scale;
    const float y0 = canvas.canvas_p0.y + canvas.scrolling.y +
                     (block.y + box.cell_y * 16.0f) * canvas.scale;
    const float x1 = x0 + box.cells_w * 16.0f * canvas.scale;
    const float y1 = y0 + box.cells_h * 16.0f * canvas.scale;
    draw->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), box.fill);
    draw->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), box.line, 0.0f, 2.0f);
    if (!box.label.empty()) {
      const float text_y =
          std::max(y0 - ImGui::GetFontSize() - 2.0f, canvas.canvas_p0.y + 2.0f);
      draw->AddText(ImVec2(x0 + 2.0f, text_y), box.line, box.label.c_str());
    }
  }
  draw->PopClipRect();
}

// --- Preview ----------------------------------------------------------------

void OverworldEditor::PrepareCatalogDropPreview() {
  auto& st = catalog_drop_;
  if (!st.review || !st.review->preview_valid || st.review->plan.rgba.empty()) {
    if (st.preview) {
      st.RetirePreview();
    }
    return;
  }
  const uint64_t key = st.review->fingerprint.plan;
  if (st.preview && st.preview_key == key) {
    return;
  }
  st.RetirePreview();
  const int width = st.review->preview_width;
  const int height = st.review->preview_height;
  if (width <= 0 || height <= 0) {
    return;
  }
  st.preview = std::make_unique<gfx::Bitmap>();
  std::vector<uint8_t> pixels = st.review->plan.rgba;
  st.preview->Create(width, height, 32, pixels);
  st.preview->metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  gfx::Arena::Get().QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE,
                                        st.preview.get());
  st.preview_key = key;
}

// --- Review window ----------------------------------------------------------

void OverworldEditor::DrawCatalogDropWindow() {
  auto& st = catalog_drop_;
  if (!st.active) {
    return;
  }
  PrepareCatalogDropPreview();

  bool place = false;
  bool cancel = false;
  bool show_catalog = false;
  bool open = true;

  const float em = ImGui::GetFontSize();
  if (st.focus_requested) {
    ImGui::SetNextWindowFocus();
    st.focus_requested = false;
  }
  ImGui::SetNextWindowPos(st.window_pos, ImGuiCond_Appearing);
  const ImGuiWindowFlags flags =
      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
  if (ImGui::Begin(kCatalogDropWindowTitle, &open, flags)) {
    ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 26.0f * em);
    const auto& payload = st.payload;
    ImGui::TextUnformatted("Catalog art");
    ImGui::TextWrapped("%s  (%d,%d %dx%d, %dbpp)", payload.source_id, payload.x,
                       payload.y, payload.width, payload.height, payload.bpp);
    ImGui::TextDisabled("%s", BaseName(payload.catalog_path).c_str());
    ImGui::Separator();

    const auto& target = st.target;
    if (target.map_id >= 0) {
      ImGui::TextWrapped(
          "Destination: map $%02X (area $%02X), Tile16 cell "
          "(%d, %d)",
          target.map_id, target.parent_map_id, target.tile_x, target.tile_y);
    }

    if (!st.refusal.empty()) {
      // yaze-lint: allow-color: Theme color.
      ImGui::PushStyleColor(ImGuiCol_Text, gui::GetErrorColor());
      ImGui::TextWrapped("Cannot place: %s", st.refusal.c_str());
      ImGui::PopStyleColor();
    } else if (st.review) {
      const CatalogDropReview& review = *st.review;
      const auto& g = review.geometry;
      ImGui::TextWrapped("Anchor (%d, %d) in area, %dx%d Tile16 cells",
                         g.anchor_x, g.anchor_y, g.cells_w, g.cells_h);

      DrawDropMapping(review);

      // Destination preview: the planner's reconstructed destination pixels.
      if (st.TextureReady()) {
        const float longest = static_cast<float>(
            std::max(review.preview_width, review.preview_height));
        const auto work = ImGui::GetWindowViewport()->WorkSize;
        const float limit = std::max(
            1.0f, std::min({20.0f * em, work.x * 0.80f, work.y * 0.55f}));
        float scale = std::min(6.0f, limit / std::max(longest, 1.0f));
        if (scale >= 1.0f) {
          scale = std::floor(scale);
        }
        const ImVec2 size(review.preview_width * scale,
                          review.preview_height * scale);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin,
                            ImVec2(origin.x + size.x, origin.y + size.y),
                            Rgba(24, 24, 28, 255));
        const int vertices = draw->VtxBuffer.Size;
        ImGui::Image((ImTextureID)(intptr_t)st.preview->texture(), size);
        const bool shown = ImGui::IsItemVisible() &&
                           draw->VtxBuffer.Size > vertices &&
                           CatalogPreviewReceipt::FullyShown(
                               ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                               draw->GetClipRectMin(), draw->GetClipRectMax());
        st.receipt.Observe(review, shown, ImGui::GetFrameCount(),
                           st.preview->texture(), st.preview->generation());
        const float cell = 16.0f * scale;
        if (cell >= 6.0f) {
          for (int x = 1; x < g.cells_w; ++x) {
            draw->AddLine(ImVec2(origin.x + x * cell, origin.y),
                          ImVec2(origin.x + x * cell, origin.y + size.y),
                          Rgba(255, 255, 255, 60));
          }
          for (int y = 1; y < g.cells_h; ++y) {
            draw->AddLine(ImVec2(origin.x, origin.y + y * cell),
                          ImVec2(origin.x + size.x, origin.y + y * cell),
                          Rgba(255, 255, 255, 60));
          }
        }
        draw->AddRect(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                      Rgba(255, 255, 255, 120));
        ImGui::TextDisabled("Preview %dx%d px at %.2gx", review.preview_width,
                            review.preview_height, scale);
      } else if (review.preview_valid) {
        st.receipt = {};
        ImGui::TextDisabled("Preview is loading...");
      } else {
        ImGui::TextDisabled("No destination preview for this plan.");
      }

      ImGui::TextWrapped("%s", CatalogDropCountsLine(review.plan).c_str());
      if (const auto stencil = BuildCatalogDropStencil(review); stencil.ok()) {
        const auto changed = std::count_if(
            stencil->begin(), stencil->end(), [](const CatalogDropCell& entry) {
              return entry.cell.expected != entry.cell.proposed;
            });
        ImGui::TextWrapped(
            "%d of %zu covered cells will change. Transparent "
            "cells stay untouched.",
            static_cast<int>(changed), stencil->size());
        if (ImGui::TreeNode("Tile16 changes by map")) {
          if (ImGui::BeginChild("##changes", ImVec2(0, 7 * em))) {
            for (const auto& entry : *stencil) {
              const auto& cell = entry.cell;
              if (cell.expected == cell.proposed)
                continue;
              ImGui::Text("Map $%02X (%d,%d)  $%03X -> $%03X", entry.map_id,
                          cell.x, cell.y, cell.expected, cell.proposed);
            }
            if (!changed)
              ImGui::TextDisabled("All covered cells match.");
          }
          ImGui::EndChild();
          ImGui::TreePop();
        }
      }
      if (review.blocked) {
        // yaze-lint: allow-color: Theme color.
        ImGui::PushStyleColor(ImGuiCol_Text, gui::GetErrorColor());
        ImGui::TextWrapped("Blocked: %s", review.blocked->c_str());
        ImGui::PopStyleColor();
      } else {
        // yaze-lint: allow-color: Theme color.
        ImGui::PushStyleColor(ImGuiCol_Text, gui::GetSuccessColor());
        ImGui::TextWrapped(
            "Exact reuse: no new graphics, Tile16 definitions "
            "or palette changes.");
        ImGui::PopStyleColor();
        if (st.TextureReady() && !st.receipt.shown)
          ImGui::TextWrapped(
              "Bring the full destination preview into view to enable Place.");
        else
          ImGui::TextWrapped("Place changes the map in one undo step.");
      }
    }

    if (!st.outcome.empty()) {
      ImGui::Separator();
      if (st.outcome_is_error) {
        // yaze-lint: allow-color: Theme color.
        ImGui::PushStyleColor(ImGuiCol_Text, gui::GetErrorColor());
      }
      ImGui::TextWrapped("%s", st.outcome.c_str());
      if (st.outcome_is_error) {
        ImGui::PopStyleColor();
      }
    }
    ImGui::PopTextWrapPos();

    ImGui::Separator();
    const bool can_place = st.CanPlace(ImGui::GetFrameCount());
    ImGui::BeginDisabled(!can_place);
    if (ImGui::Button("Place")) {
      place = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(st.review.has_value() ? "Cancel" : "Close")) {
      cancel = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Show catalog")) {
      show_catalog = true;
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      cancel = true;
    }
  }
  ImGui::End();

  if (show_catalog) {
    ShowCatalogBesideMap();
  }
  if (!open) {
    cancel = true;
  }
  if (place) {
    (void)CommitCatalogDrop();  // Outcome and toast are recorded inside.
  } else if (cancel) {
    CancelCatalogDrop();
  }
}

// --- Commit -----------------------------------------------------------------

absl::Status OverworldEditor::CheckCatalogDropPages(
    const CatalogDropReview& review) {
  const auto& target = review.target;
  const auto* anchor = overworld_.overworld_map(target.map_id);
  if (!anchor || ParentOf(*anchor, target.map_id) != target.parent_map_id)
    return absl::FailedPreconditionError(
        "Destination area changed. Drop again.");
  auto cells = BuildCatalogDropStencil(review);
  if (!cells.ok())
    return cells.status();
  std::map<int, ProjectGraphicsImportContext> pages;
  for (const auto& entry : *cells) {
    const int id = entry.map_id;
    if (id == target.map_id)
      continue;
    if (!pages.contains(id)) {
      if (auto why = CatalogDropDestinationRefusal(CatalogDropFactsFor(id)))
        return absl::FailedPreconditionError(
            absl::StrFormat("Map $%02X: %s", id, *why));
      const auto* map = overworld_.overworld_map(id);
      if (!map || ParentOf(*map, id) != target.parent_map_id)
        return absl::FailedPreconditionError("Keep the crop inside one area.");
      auto page = BuildCatalogDropContext(id);
      if (!page.ok())
        return page.status();
      pages.emplace(id, std::move(*page));
    }
    const auto& page = pages.at(id);
    for (int tile : {entry.cell.expected, entry.cell.proposed}) {
      if (!CatalogTileMatchesPage(review.context, page, tile))
        return absl::FailedPreconditionError(absl::StrFormat(
            "Tile16 $%03X differs on map $%02X. Drop each page separately.",
            tile, id));
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::CommitCatalogDrop() {
  auto& st = catalog_drop_;
  if (!st.active || !st.review) {
    return absl::FailedPreconditionError(
        "There is no reviewed catalog drop to place.");
  }
  if (st.review->blocked) {
    return absl::FailedPreconditionError(*st.review->blocked);
  }
  const auto fail = [&](absl::Status status) {
    st.outcome = std::string(status.message());
    st.outcome_is_error = true;
    st.review.reset();  // The user must drop again for a fresh review.
    st.RetirePreview();
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(st.outcome, ToastType::kError);
    }
    return status;
  };

  // Everything below is recomputed from live data; the reviewed copy is only
  // what the user saw and is compared against.
  if (!ImGui::GetCurrentContext() || !st.CanPlace(ImGui::GetFrameCount())) {
    return absl::FailedPreconditionError(
        "View the destination preview before placing this artwork.");
  }
  const CatalogDropReview reviewed = *st.review;
  if (const auto refused = CatalogDropDestinationRefusal(
          CatalogDropFactsFor(reviewed.target.map_id))) {
    return fail(absl::FailedPreconditionError(*refused));
  }
  if (!tile_painting_) {
    return fail(absl::FailedPreconditionError(
        "The overworld painting service is not available."));
  }
  auto context = BuildCatalogDropContext(reviewed.target.map_id);
  if (!context.ok()) {
    return fail(context.status());
  }
  auto fresh = RecheckCatalogDropReview(reviewed, std::move(*context),
                                        MakeCatalogDropServices());
  if (!fresh.ok()) {
    return fail(fresh.status());
  }
  auto pages = CheckCatalogDropPages(*fresh);
  if (!pages.ok())
    return fail(pages);
  auto stencil = BuildCatalogDropStencil(*fresh);
  if (!stencil.ok()) {
    return fail(stencil.status());
  }

  std::vector<GuardedMapCell> cells;
  cells.reserve(stencil->size());
  for (const CatalogDropCell& cell : *stencil) {
    cells.push_back(GuardedMapCell{cell.map_id, cell.cell});
  }
  if (st.sketch && st.sketch->pending_review) {
    const auto& sketch = *st.sketch;
    const auto* project = TerrainProject();
    if (!project || project != sketch.project_identity ||
        rom_ != sketch.rom_identity ||
        std::filesystem::path(project->filepath).parent_path() != sketch.root ||
        core::ProposalQueueDirectory(*project) != sketch.queue)
      return fail(
          absl::AbortedError("Project changed. Compare the plan again."));
    auto source = sketch.pending_review->CheckCrop(fresh->art);
    if (!source.ok())
      return fail(source);
    auto valid = sketch.pending_review->Check(sketch.store, *stencil);
    if (!valid.ok())
      return fail(valid);
  }
  // The existing guarded transaction: every cell's live Tile16 must still be
  // the reviewed one, all cells apply or none do, one undo step, ROM dirty.
  // It refuses project terrain and cross-world stencils on its own.
  const absl::StatusOr<int> changed =
      tile_painting_->ApplyGuardedMapCells(cells);
  if (!changed.ok()) {
    return fail(changed.status());
  }

  const std::string message =
      *changed > 0
          ? absl::StrFormat(
                "Placed catalog art: %d Tile16 cell(s) on map $%02X. Undo "
                "reverts it.",
                *changed, reviewed.target.map_id)
          : std::string("No cell changed: the map already shows this art.");
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        message, *changed > 0 ? ToastType::kSuccess : ToastType::kInfo);
  }
  st.Clear();
  return absl::OkStatus();
}

void OverworldEditor::CancelCatalogDrop() {
  catalog_drop_.Clear();
}

// --- Catalog visibility -----------------------------------------------------

void OverworldEditor::ShowCatalogBesideMap() {
  auto* manager = dependencies_.window_manager;
  if (manager == nullptr) {
    return;
  }
  const size_t session = manager->GetActiveSessionId();
  if (!manager->IsWindowOpen(session, kCatalogBrowserWindowId)) {
    // Floating, so the drag source stays visible next to the canvas; a docked
    // tab would hide it behind the Overworld tab.
    if (!manager->OpenWindowFloating(session, kCatalogBrowserWindowId)) {
      manager->OpenWindow(session, kCatalogBrowserWindowId);
    }
  } else {
    manager->OpenWindow(session, kCatalogBrowserWindowId);
  }
}

}  // namespace yaze::editor
