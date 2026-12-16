#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <future>
#include <set>
#include <utility>
#include "cli/service/ai/subprocess_runner.h"
#include "util/macro.h"
#include "util/platform_paths.h"

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_rendering_helpers.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {
namespace editor {

namespace {
// Keep the close-up off the selected entry. On a narrow viewport let ImGui
// choose its normal clamped position near the pointer.
void PositionSheetTooltip() {
  const auto min = ImGui::GetItemRectMin();
  const auto max = ImGui::GetItemRectMax();
  const auto* viewport = ImGui::GetWindowViewport();
  const float left = min.x - viewport->WorkPos.x;
  const float right = viewport->WorkPos.x + viewport->WorkSize.x - max.x;
  if (std::max(left, right) < 22 * ImGui::GetFontSize())
    return;
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const bool up = min.y > viewport->GetWorkCenter().y;
  const float y = std::clamp(up ? max.y : min.y, viewport->WorkPos.y,
                             viewport->WorkPos.y + viewport->WorkSize.y);
  ImGui::SetNextWindowPos({right >= left ? max.x + gap : min.x - gap, y},
                          ImGuiCond_Always,
                          {right >= left ? 0.0f : 1.0f, up ? 1.0f : 0.0f});
}

struct ArtworkConflict {
  int writer;
  int reader;
  int slot;
  std::string writer_name;
  std::string reader_name;
  std::string tiles;
};

using ArtworkResult = absl::StatusOr<std::vector<ArtworkConflict>>;

ArtworkResult RunArtworkCheck(const nlohmann::json& request) {
  ASSIGN_OR_RETURN(auto script, util::PlatformPaths::FindAsset(
                                    "scripts/check_room_sprite_art.py"));
  cli::SubprocessOptions process;
#ifdef _WIN32
  ASSIGN_OR_RETURN(process.executable, cli::ResolveCliBinary("python"));
#else
  ASSIGN_OR_RETURN(process.executable, cli::ResolveCliBinary("python3"));
#endif
  process.args = {"-I", "-B", script.string()};
  process.stdin_data = request.dump();
  process.timeout = std::chrono::seconds(8);
  ASSIGN_OR_RETURN(auto result, cli::RunSubprocess(process));
  if (result.exit_code || result.output_truncated)
    return absl::FailedPreconditionError(result.stderr_output.empty()
                                             ? "Project checker failed"
                                             : result.stderr_output);
  std::vector<ArtworkConflict> conflicts;
  try {
    const auto rows = nlohmann::json::parse(result.stdout_output);
    if (!rows.is_array())
      return absl::DataLossError("Expected a list of artwork conflicts");
    for (const auto& row : rows) {
      ArtworkConflict c{row.at("writer"),      row.at("reader"),
                        row.at("slot"),        row.at("writer_name"),
                        row.at("reader_name"), {}};
      if (c.writer < 0 || c.writer > 255 || c.reader < 0 || c.reader > 255 ||
          c.slot < 0 || c.slot > 3)
        return absl::DataLossError("Invalid actor or graphics slot");
      for (int tile : row.at("tiles").get<std::vector<int>>()) {
        if (!c.tiles.empty())
          c.tiles += " ";
        c.tiles += absl::StrFormat("$%02X", tile);
      }
      conflicts.push_back(std::move(c));
    }
  } catch (const nlohmann::json::exception& e) {
    return absl::DataLossError(e.what());
  }
  return conflicts;
}
}  // namespace

struct SpriteEditorPanel::ArtworkCheck {
  std::string project_file;
  std::string source;
  bool available = false;
  bool enabled = false;
  std::future<ArtworkResult> pending;
  nlohmann::json submitted;
  std::optional<ArtworkResult> result;
};

SpriteEditorPanel::~SpriteEditorPanel() = default;

void SpriteEditorPanel::DrawArtworkCheck(const zelda3::Room& room) {
  if (!canvas_viewer_ || canvas_viewer_->current_room_id() != *current_room_id_)
    return;
  const auto* project = canvas_viewer_->project();
  const auto* data = canvas_viewer_->game_data();
  if (!project || !data || project->code_folder.empty())
    return;
  auto& check = *artwork_check_;
  const auto source = project->GetAbsolutePath(project->code_folder);
  if (check.project_file != project->filepath || check.source != source) {
    check.project_file = project->filepath;
    check.source = source;
    check.enabled = false;
    check.result.reset();
    check.submitted = nullptr;
    std::error_code ec;
    check.available = std::filesystem::is_regular_file(
        std::filesystem::path(source) /
            "Scripts/Build/check_sprite_sheet_compat.py",
        ec);
  }
  if (!check.available)
    return;
  if (!check.enabled) {
    check.enabled = ImGui::SmallButton("Check sprite artwork");
    gui::AutoRegisterLastItem("button", "check_sprite_artwork");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Run this project's sprite-sheet checker on current and proposed "
          "placements.");
    if (!check.enabled)
      return;
  }

  auto& interaction = canvas_viewer_->object_interaction();
  const auto& sprites = room.GetSprites();
  std::set<int> actors;
  for (const auto& sprite : sprites)
    if (!sprite.IsOverlord())
      actors.insert(sprite.id());
  int candidate = -1;
  bool prospective = false;
  if (interaction.IsSpritePlacementActive()) {
    candidate = interaction.entity_coordinator().sprite_handler().GetSpriteId();
    prospective = actors.insert(candidate).second;
  }
  auto entry = [&](size_t index) -> nlohmann::json {
    if (index >= data->spriteset_ids.size())
      return nullptr;
    return data->spriteset_ids[index];
  };
  nlohmann::json request = {{"source", source},
                            {"room", *current_room_id_},
                            {"header", room.spriteset()},
                            {"actors", actors},
                            {"raw", entry(room.spriteset())},
                            {"underworld", entry(room.spriteset() + 0x40)}};
  if (check.pending.valid() && check.pending.wait_for(std::chrono::seconds(
                                   0)) == std::future_status::ready)
    check.result = check.pending.get();
  if (request != check.submitted && !check.pending.valid()) {
    check.result.reset();
    check.submitted = request;
    check.pending = std::async(std::launch::async, RunArtworkCheck, request);
  }
  if (request != check.submitted || !check.result) {
    ImGui::TextDisabled("Checking sprite artwork...");
    return;
  }
  if (!check.result->ok()) {
    ImGui::TextWrapped("Sprite artwork check unavailable.");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", check.result->status().ToString().c_str());
    if (ImGui::SmallButton("Retry checker"))
      check.submitted = nullptr;
    return;
  }
  const auto& conflicts = check.result->value();
  if (conflicts.empty()) {
    ImGui::TextWrapped("No known sprite artwork overlaps.");
    return;
  }
  // Leave room for the sprite library when a room has many conflicts.
  const float height = std::min(ImGui::GetTextLineHeightWithSpacing() * 8,
                                ImGui::GetContentRegionAvail().y * 0.47f);
  if (ImGui::BeginChild("Artwork conflicts",
                        ImVec2(0, std::max(1.0f, height)))) {
    for (const auto& c : conflicts) {
      gui::IdScope pair_scope((c.writer << 12) | (c.reader << 4) | c.slot);
      const bool proposed =
          prospective && (c.writer == candidate || c.reader == candidate);
      const auto writer =
          c.writer_name.empty() ? SpriteName(c.writer) : c.writer_name;
      ImGui::TextWrapped("%s ($%02X) %s %s ($%02X)", writer.c_str(), c.writer,
                         proposed ? "would overwrite" : "overwrites",
                         c.reader_name.c_str(), c.reader);
      if (c.tiles.empty())
        ImGui::Text("Slot %d", c.slot);
      else
        ImGui::TextWrapped("Slot %d   CHR %s", c.slot, c.tiles.c_str());
      // For a proposed reader, show the writer already on the canvas too.
      for (size_t i = 0; i < sprites.size(); ++i) {
        const auto& sprite = sprites[i];
        if (sprite.IsOverlord() ||
            (sprite.id() != c.reader &&
             !(candidate == c.reader && sprite.id() == c.writer)))
          continue;
        gui::IdScope placement_scope(static_cast<int>(i));
        auto label = absl::StrFormat("Inspect $%02X (%d,%d)", sprite.id(),
                                     sprite.x(), sprite.y());
        bool inspect = ImGui::SmallButton(label.c_str());
        gui::AutoRegisterLastItem("button",
                                  absl::StrFormat("inspect_art_%zu", i));
        if (inspect) {
          interaction.CancelPlacement();
          interaction.SelectEntity(EntityType::Sprite, i);
          if (open_selection_inspector_callback_)
            open_selection_inspector_callback_();
        }
      }
    }
  }
  ImGui::EndChild();
}

SpriteEditorPanel::SpriteEditorPanel(int* current_room_id,
                                     DungeonRoomStore* rooms,
                                     DungeonCanvasViewer* canvas_viewer)
    : artwork_check_(std::make_unique<ArtworkCheck>()),
      current_room_id_(current_room_id),
      rooms_(rooms),
      canvas_viewer_(canvas_viewer) {}

std::string SpriteEditorPanel::GetId() const {
  return "dungeon.sprite_editor";
}

std::string SpriteEditorPanel::GetDisplayName() const {
  return "Sprite Editor";
}

std::string SpriteEditorPanel::GetIcon() const {
  return ICON_MD_PERSON;
}

std::string SpriteEditorPanel::GetEditorCategory() const {
  return "Dungeon";
}

int SpriteEditorPanel::GetPriority() const {
  return 65;
}

std::string SpriteEditorPanel::GetWorkflowGroup() const {
  return "Editors";
}

void SpriteEditorPanel::Draw(bool* /*p_open*/) {
  DrawContent(true);
}

void SpriteEditorPanel::DrawInWorkbench() {
  gui::AutoWidgetScope scope("Dungeon/SpriteEditor");
  if (!current_room_id_ || !rooms_ || *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()))
    return;
  if (canvas_viewer_ &&
      canvas_viewer_->object_interaction().IsSpritePlacementActive())
    DrawPlacementControls();
  DrawArtworkCheck((*rooms_)[*current_room_id_]);
  constexpr const char* categories[] = {"All sprites", "Used here"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories);
  workbench::DrawDungeonBrowserViewControls(browser_state_);
  auto& room = (*rooms_)[*current_room_id_];
  std::vector<std::pair<int, std::string>> entries;
  for (int id = 0; id < 256; ++id) {
    if (browser_state_.category == 1 &&
        std::none_of(room.GetSprites().begin(), room.GetSprites().end(),
                     [id](const auto& sprite) { return sprite.id() == id; }))
      continue;
    auto name = SpriteName(id);
    if (workbench::DungeonBrowserMatches(browser_state_.search, id, name))
      entries.emplace_back(id, std::move(name));
  }
  if (browser_state_.sort == 1)
    std::stable_sort(entries.begin(), entries.end(),
                     [](const auto& a, const auto& b) {
                       return workbench::DungeonBrowserFold(a.second) <
                              workbench::DungeonBrowserFold(b.second);
                     });
  const bool can_place =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->IsObjectInteractionEnabled() &&
      !canvas_viewer_->header_read_only();
  const auto colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  if (ImGui::BeginChild("##SpriteLibrary", ImVec2(0, 0),
                        ImGuiChildFlags_None)) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_icon_w =
        std::max(ImGui::GetFrameHeight() * 2.4f, ImGui::GetFontSize() * 4.2f);
    const int cols = std::max(
        1, static_cast<int>((avail_w + spacing) / (min_icon_w + spacing)));
    const float icon_w = std::max(
        1.0f, (avail_w - (cols - 1) * spacing) / static_cast<float>(cols));
    int col = 0;
    {
      gui::DisabledScope disabled_place(!can_place);
      for (const auto& [id, name] : entries) {
        gui::IdScope sprite_scope(id);
        auto draw_preview = [&, id = id](ImVec2 pos, ImVec2 size) {
          const auto& preview = GetOrCreateSpritePreview(id, room);
          return preview.Draw(ImGui::GetWindowDrawList(), pos,
                              ImVec2(pos.x + size.x, pos.y + size.y), colors);
        };
        bool picked = false;
        if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
          picked = workbench::DrawDungeonBrowserIcon(
              id, name, selected_sprite_id_ == id, icon_w, draw_preview,
              absl::StrFormat("%02X", id), false);
          ++col;
          if (col < cols) {
            ImGui::SameLine(0.0f, spacing);
          } else {
            col = 0;
          }
        } else {
          picked = workbench::DrawDungeonBrowserRow(
              id, name, selected_sprite_id_ == id, draw_preview,
              absl::StrFormat("%02X", id), false);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          const auto& preview = GetOrCreateSpritePreview(id, room);
          if (preview.sheet)
            preview.DrawSheetTooltip(name, id, colors);
          else
            ImGui::SetTooltip("%s ($%03X) - %02X", name.c_str(), id, id);
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("place_sprite_%02X", id));
        if (ImGui::BeginPopupContextItem("##SpriteLibCtx")) {
          if (ImGui::MenuItem("Place Sprite", nullptr, false, can_place)) {
            selected_sprite_id_ = id;
            canvas_viewer_->object_interaction().SetSpritePlacementMode(true,
                                                                        id);
          }
          if (ImGui::MenuItem("Copy Sprite ID")) {
            const std::string hex = absl::StrFormat("0x%02X", id);
            ImGui::SetClipboardText(hex.c_str());
          }
          ImGui::EndPopup();
        }
        if (picked && can_place) {
          selected_sprite_id_ = id;
          canvas_viewer_->object_interaction().SetSpritePlacementMode(true, id);
        }
      }
    }
    if (entries.empty()) {
      const bool has_filter =
          browser_state_.search[0] != '\0' || browser_state_.category != 0;
      ImGui::Spacing();
      if (browser_state_.search[0] != '\0') {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No sprites match \"%s\"",
                            browser_state_.search);
      } else if (browser_state_.category == 1) {
        ImGui::TextDisabled(ICON_MD_INFO " No sprites used in this room");
      } else {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No matching sprites");
      }
      if (has_filter) {
        if (ImGui::SmallButton(ICON_MD_CLEAR
                               " Clear filter##ClearWbSpriteFilter")) {
          browser_state_.search[0] = '\0';
          browser_state_.category = 0;
        }
        gui::AutoRegisterLastItem("button", "clear_sprite_filter",
                                  "Clear active sprite filter");
      }
    }
  }
  ImGui::EndChild();
}

void SpriteEditorPanel::DrawContent(bool show_room_sprites) {
  gui::AutoWidgetScope automation_scope("Dungeon/SpriteEditor");
  if (!current_room_id_ || !rooms_ || *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size())) {
    ImGui::TextDisabled("No room selected");
    return;
  }
  DrawPlacementControls();
  // Standalone selection stays above the library and room list. Both hosts
  // share these fields and their validation; Workbench owns its inspector.
  if (show_room_sprites && canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_) {
    const auto& selected = canvas_viewer_->object_interaction()
                               .entity_coordinator()
                               .GetSelectedEntities();
    if (selected.size() == 1 && selected.front().type == EntityType::Sprite) {
      DrawDungeonEntityInspector(*canvas_viewer_);
    }
  }
  DrawSpriteSelector(show_room_sprites);
  if (show_room_sprites) {
    ImGui::Separator();
    DrawRoomSprites();
  }
}

void SpriteEditorPanel::SetCanvasViewer(DungeonCanvasViewer* viewer) {
  canvas_viewer_ = viewer;
}

void SpriteEditorPanel::SetSpritePlacedCallback(
    std::function<void(const zelda3::Sprite&)> callback) {
  sprite_placed_callback_ = std::move(callback);
}

void SpriteEditorPanel::SetOpenSelectionInspectorCallback(
    std::function<void()> callback) {
  open_selection_inspector_callback_ = std::move(callback);
}

void SpriteEditorPanel::DrawPlacementControls() {
  const bool placing =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->object_interaction().IsSpritePlacementActive();
  if (placing) {
    selected_sprite_id_ = canvas_viewer_->object_interaction()
                              .entity_coordinator()
                              .sprite_handler()
                              .GetSpriteId();
    {
      gui::ScopedTabularFont tabular_font;
      ImGui::Text("Placing sprite %02X", selected_sprite_id_);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", SpriteName(selected_sprite_id_).c_str());
    ImGui::SameLine();
    const bool done = ImGui::SmallButton("Done (Esc)");
    gui::AutoRegisterLastItem("button", "finish_sprite_placement");
    if (done)
      canvas_viewer_->object_interaction().CancelPlacement();
  } else {
    ImGui::TextDisabled("Click a sprite, then the canvas.");
  }
}

bool SpriteEditorPanel::CachedSpritePreview::Draw(
    ImDrawList* draw_list, ImVec2 min, ImVec2 max,
    const std::array<SDL_Color, 256>& colors) const {
  if (sheet && !warning.empty()) {
    const auto size = ImGui::CalcTextSize(ICON_MD_WARNING);
    draw_list->AddText(
        ImVec2((min.x + max.x - size.x) / 2, (min.y + max.y - size.y) / 2),
        ImGui::GetColorU32(gui::GetWarningVec4()), ICON_MD_WARNING);
    return true;
  }
  if (sheet && bounds.w > 0 && bounds.h > 0) {
    // Use whole pixels whenever the slot can hold the native pose.
    const auto scale = std::floor(
        std::min((max.x - min.x) / bounds.w, (max.y - min.y) / bounds.h));
    if (scale >= 1) {
      const ImVec2 size(bounds.w * scale, bounds.h * scale);
      min.x = std::round((min.x + max.x - size.x) / 2);
      min.y = std::round((min.y + max.y - size.y) / 2);
      max = ImVec2(min.x + size.x, min.y + size.y);
    }
  }
  return DungeonRenderingHelpers::DrawSpritePreview(draw_list, pixels, bounds,
                                                    min, max, colors);
}

void SpriteEditorPanel::CachedSpritePreview::DrawSheetTooltip(
    const std::string& name, int id, const std::array<SDL_Color, 256>& colors,
    const char* instruction) const {
  // Respect the usual tooltip delay while browsing. Alt peeks immediately.
  const auto delay = ImGui::GetIO().KeyAlt ? ImGuiHoveredFlags_None
                                           : ImGuiHoveredFlags_ForTooltip;
  if (!sheet ||
      !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | delay))
    return;
  PositionSheetTooltip();
  if (!ImGui::BeginTooltip())
    return;
  ImGui::Text("%s ($%02X)", name.c_str(), id);
  if (warning.empty()) {
    const ImVec2 size(bounds.w * 4.0f, bounds.h * 4.0f);
    ImGui::Dummy(size);
    Draw(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(),
         ImGui::GetItemRectMax(), colors);
    ImGui::SameLine();
    ImGui::TextDisabled("Static pose\nSheet $%02X", *sheet);
  } else {
    ImGui::TextColored(gui::GetWarningVec4(), "%s", warning.c_str());
  }
  if (instruction) {
    gui::TextWrapScope wrap(ImGui::GetCursorPosX() + 18 * ImGui::GetFontSize());
    ImGui::TextUnformatted(instruction);
  }
  ImGui::EndTooltip();
}

const SpriteEditorPanel::CachedSpritePreview&
SpriteEditorPanel::GetOrCreateSpritePreview(int sprite_id,
                                            const zelda3::Room& room) {
  const project::YazeProject* project =
      canvas_viewer_ ? canvas_viewer_->project() : nullptr;
  const std::string_view hack_name =
      project != nullptr && project->hack_manifest.loaded()
          ? std::string_view(project->hack_manifest.hack_name())
          : std::string_view{};
  const bool resources_changed = sprite_preview_resources_.SetContext(
      project ? project->filepath : std::string{},
      project ? project->GetAbsolutePath(project->assets_folder)
              : std::string{},
      hack_name);
  if (resources_changed ||
      cached_graphics_revision_ != room.graphics_revision()) {
    sprite_preview_cache_.clear();
    cached_graphics_revision_ = room.graphics_revision();
  }
  const auto* preview_layout =
      zelda3::SpriteOamRegistry::GetDungeonPreviewOverride(sprite_id,
                                                           hack_name);
  if (!preview_layout) {
    preview_layout = zelda3::SpriteOamRegistry::GetLayout(sprite_id);
  }
  const auto* game_data =
      canvas_viewer_ ? canvas_viewer_->game_data() : room.game_data();
  const auto sheet_revision =
      preview_layout ? preview_layout->SheetRevision(game_data) : 0;
  auto it = sprite_preview_cache_.find(sprite_id);
  if (it != sprite_preview_cache_.end() &&
      it->second.sheet_revision == sheet_revision) {
    return it->second;
  }

  CachedSpritePreview cached;
  cached.sheet_revision = sheet_revision;
  zelda3::Sprite sprite;
  sprite.set_id(static_cast<uint8_t>(sprite_id));

  const auto& room_gfx = room.get_gfx_buffer();
  const std::span<const uint8_t> room_gfx_span(room_gfx.data(),
                                               room_gfx.size());
  const auto resource =
      sprite_preview_resources_.GetGraphics(preview_layout, game_data);
  if (preview_layout && preview_layout->graphics_sheet) {
    // The room canvas needs its anchor. Thumbnails need only the opaque crop
    // that sprite-render already computes, without the 64x64 preview padding.
    auto image = zelda3::RenderSpritePreview(sprite, room_gfx_span,
                                             preview_layout, resource);
    cached.sheet = preview_layout->graphics_sheet;
    cached.bounds = {0, 0, image.width, image.height};
    cached.pixels = std::move(image.indices);
    if (image.status != zelda3::SpritePreviewStatus::kOk) {
      cached.warning =
          image.status == zelda3::SpritePreviewStatus::kMissingResource
              ? absl::StrFormat("Sheet $%02X is unavailable.", *cached.sheet)
              : absl::StrFormat("No visible pose on sheet $%02X.",
                                *cached.sheet);
    }
  } else {
    sprite.RenderPreviewGraphics(room_gfx_span, preview_layout, resource);
    if (sprite.preview_graphics() != nullptr &&
        !sprite.preview_graphics()->empty()) {
      cached.pixels = *sprite.preview_graphics();
      cached.bounds = sprite.preview_bounds();
    }
  }
  auto [inserted_it, _] =
      sprite_preview_cache_.insert_or_assign(sprite_id, std::move(cached));
  return inserted_it->second;
}

void SpriteEditorPanel::DrawSpriteSelector(bool show_room_sprites) {
  const bool has_search = search_filter_[0] != '\0';
  const float clear_btn_w =
      has_search
          ? ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x
          : 0.0f;
  ImGui::SetNextItemWidth(
      std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_btn_w));
  ImGui::InputTextWithHint("##Search", "Search sprites by name or hex ID...",
                           search_filter_, sizeof(search_filter_));
  gui::AutoRegisterLastItem("input_text", "sprite_search");
  if (has_search) {
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearSpriteSearch")) {
      search_filter_[0] = '\0';
    }
    ImGui::SetItemTooltip("%s", tr("Clear search"));
  }
  workbench::DrawDungeonBrowserViewControls(browser_state_);

  const float available = std::max(1.0f, ImGui::GetContentRegionAvail().y);
  const float list_height =
      show_room_sprites ? std::max(1.0f, available * 0.55f) : available;
  const bool can_place =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->IsObjectInteractionEnabled() &&
      !canvas_viewer_->header_read_only();
  if (ImGui::BeginChild("##SpriteLibrary", ImVec2(0, list_height),
                        ImGuiChildFlags_Borders)) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    auto& room = (*rooms_)[*current_room_id_];
    const auto sprite_colors = zelda3::BuildDungeonSpriteRenderPalette(
        room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_icon_w =
        std::max(ImGui::GetFrameHeight() * 2.4f, ImGui::GetFontSize() * 4.2f);
    const int cols = std::max(
        1, static_cast<int>((avail_w + spacing) / (min_icon_w + spacing)));
    const float icon_w = std::max(
        1.0f, (avail_w - (cols - 1) * spacing) / static_cast<float>(cols));
    int col = 0;
    int matched_count = 0;

    {
      gui::DisabledScope disabled_place(!can_place);
      for (int id = 0; id < 256; ++id) {
        if (!MatchesFilter(id))
          continue;
        ++matched_count;
        const std::string name = SpriteName(id);
        gui::IdScope sprite_scope(id);
        auto draw_preview = [&, id = id](ImVec2 pos, ImVec2 size) {
          const auto& preview = GetOrCreateSpritePreview(id, room);
          if (preview.sheet || !preview.pixels.empty()) {
            return preview.Draw(draw_list, pos,
                                ImVec2(pos.x + size.x, pos.y + size.y),
                                sprite_colors);
          }
          draw_list->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                             ImGui::GetColorU32(theme.agent.status_inactive),
                             2.0f);
          return false;
        };

        bool selected = false;
        if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
          selected = workbench::DrawDungeonBrowserIcon(
              id, name, selected_sprite_id_ == id, icon_w, draw_preview,
              absl::StrFormat("%02X", id), false);
          ++col;
          if (col < cols) {
            ImGui::SameLine(0.0f, spacing);
          } else {
            col = 0;
          }
        } else {
          selected = workbench::DrawDungeonBrowserRow(
              id, name, selected_sprite_id_ == id, draw_preview,
              absl::StrFormat("%02X", id), false);
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("place_sprite_%02X", id));
        if (ImGui::BeginPopupContextItem("##SpriteLibCtx")) {
          if (ImGui::MenuItem("Place Sprite", nullptr, false, can_place)) {
            selected_sprite_id_ = id;
            canvas_viewer_->object_interaction().SetSpritePlacementMode(true,
                                                                        id);
          }
          if (ImGui::MenuItem("Copy Sprite ID")) {
            const std::string hex = absl::StrFormat("0x%02X", id);
            ImGui::SetClipboardText(hex.c_str());
          }
          ImGui::EndPopup();
        }
        if (selected && can_place) {
          selected_sprite_id_ = id;
          canvas_viewer_->object_interaction().SetSpritePlacementMode(true, id);
        }

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          const char* instruction =
              can_place ? "Click, then click the room to place."
                        : "Select an editable room to place sprites.";
          const auto& preview = GetOrCreateSpritePreview(id, room);
          if (preview.sheet)
            preview.DrawSheetTooltip(name, id, sprite_colors, instruction);
          else
            ImGui::SetTooltip("%s (%02X)\n%s", name.c_str(), id, instruction);
        }
      }
    }
    if (matched_count == 0) {
      ImGui::Spacing();
      ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No sprites match \"%s\"",
                          search_filter_);
      if (has_search) {
        if (ImGui::SmallButton(ICON_MD_CLEAR
                               " Clear filter##ClearStandaloneSpriteFilter")) {
          search_filter_[0] = '\0';
        }
        gui::AutoRegisterLastItem("button", "clear_sprite_filter",
                                  "Clear active sprite search");
      }
    }
  }
  ImGui::EndChild();
}

void SpriteEditorPanel::DrawRoomSprites() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& room = (*rooms_)[*current_room_id_];
  auto& sprites = room.GetSprites();
  int selected_sprite_list_index = -1;
  if (canvas_viewer_) {
    const auto& selected_entities = canvas_viewer_->object_interaction()
                                        .entity_coordinator()
                                        .GetSelectedEntities();
    if (selected_entities.size() == 1 &&
        selected_entities.front().type == EntityType::Sprite) {
      selected_sprite_list_index =
          static_cast<int>(selected_entities.front().index);
    }
  }

  // Sprite count with limit warning
  int sprite_count = static_cast<int>(sprites.size());
  ImVec4 count_color = sprite_count > 16 ? theme.error : theme.text_primary;
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextColored(count_color, ICON_MD_LIST " Room Sprites: %d/16",
                       sprite_count);
  }
  if (selected_sprite_list_index >= 0 && open_selection_inspector_callback_) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Inspect Selected")) {
      open_selection_inspector_callback_();
    }
  }

  if (sprite_count > 16) {
    ImGui::SameLine();
    ImGui::TextColored(theme.warning, ICON_MD_WARNING);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Room exceeds sprite limit (16 max)!\n"
             "This may cause game crashes."));
    }
  }

  if (sprites.empty()) {
    ImGui::TextColored(theme.text_secondary,
                       ICON_MD_INFO " No sprites in this room");
    return;
  }

  // Split view: list on top, properties below
  float available = ImGui::GetContentRegionAvail().y;
  float list_height =
      std::max(ImGui::GetFrameHeight() * 4.0f, available * 0.4f);

  const auto sprite_colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  const ImGuiStyle& style = ImGui::GetStyle();
  const float line_h = ImGui::GetTextLineHeight();
  const float pad = std::max(2.0f, style.FramePadding.y * 0.5f);
  const float row_height =
      std::max(ImGui::GetFrameHeight() + 2.0f, line_h + pad * 2.0f + 4.0f);
  const float preview_dim = std::max(16.0f, row_height - pad * 2.0f);
  const bool can_edit_room =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->IsObjectInteractionEnabled() &&
      !canvas_viewer_->header_read_only();
  ImGui::BeginChild("##SpriteList", ImVec2(0, list_height),
                    ImGuiChildFlags_Borders);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  for (size_t i = 0; i < sprites.size(); ++i) {
    const auto& sprite = sprites[i];
    bool is_selected = (selected_sprite_list_index == static_cast<int>(i));

    gui::IdScope sprite_scope(static_cast<int>(i));

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool row_selected =
        ImGui::Selectable("##row", is_selected, 0, ImVec2(0, row_height));
    const ImVec2 row_max = ImGui::GetItemRectMax();
    gui::AutoRegisterLastItem("selectable",
                              absl::StrFormat("sprite_row_%zu", i),
                              "Select a sprite in the current dungeon room");
    if (row_selected) {
      if (canvas_viewer_) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Sprite,
                                                          i);
      }
    }
    if (ImGui::BeginPopupContextItem("##RoomSpriteCtx")) {
      if (ImGui::MenuItem("Inspect", nullptr, false,
                          canvas_viewer_ != nullptr)) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Sprite,
                                                          i);
        if (open_selection_inspector_callback_) {
          open_selection_inspector_callback_();
        }
      }
      if (ImGui::MenuItem("Copy Sprite ID")) {
        const std::string hex = absl::StrFormat("0x%02X", sprite.id());
        ImGui::SetClipboardText(hex.c_str());
      }
      if (ImGui::MenuItem(ICON_MD_DELETE " Delete", nullptr, false,
                          can_edit_room)) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Sprite,
                                                          i);
        (void)canvas_viewer_->object_interaction().HandleDeleteSelected();
      }
      ImGui::EndPopup();
    }

    const auto& preview = GetOrCreateSpritePreview(sprite.id(), room);
    const ImVec2 preview_min(p0.x + pad, p0.y + pad);
    const ImVec2 preview_max(preview_min.x + preview_dim,
                             preview_min.y + preview_dim);
    preview.Draw(draw_list, preview_min, preview_max, sprite_colors);
    if (preview.sheet && ImGui::IsItemHovered())
      preview.DrawSheetTooltip(SpriteName(sprite.id()), sprite.id(),
                               sprite_colors);

    std::string label =
        absl::StrFormat("[%02X] %s", sprite.id(), SpriteName(sprite.id()));
    if (sprite.key_drop() == 1) {
      label += " " ICON_MD_KEY;
    } else if (sprite.key_drop() == 2) {
      label += " " ICON_MD_VPN_KEY;
    }
    if (sprite.IsOverlord()) {
      label += " " ICON_MD_STAR;
    }

    std::string pos_text =
        absl::StrFormat("(%d,%d) L%d", sprite.x(), sprite.y(), sprite.layer());
    ImVec2 pos_size(0.0f, 0.0f);
    {
      gui::ScopedTabularFont tabular_font;
      pos_size = ImGui::CalcTextSize(pos_text.c_str());
    }
    const float gap = std::max(4.0f, style.ItemInnerSpacing.x);
    const float right_margin = pad * 2.0f;
    const float label_x = preview_max.x + gap;
    const float pos_x = row_max.x - pos_size.x - right_margin;
    const float avail_label_w = std::max(0.0f, pos_x - gap - label_x);
    const std::string display_label =
        workbench::DungeonBrowserEllipsize(label, avail_label_w);
    const float text_y = p0.y + (row_height - line_h) * 0.5f;

    draw_list->AddText(ImVec2(label_x, text_y),
                       ImGui::GetColorU32(is_selected ? theme.text_primary
                                                      : theme.text_secondary),
                       display_label.c_str());

    if (pos_x > label_x + gap) {
      gui::ScopedTabularFont tabular_font;
      draw_list->AddText(ImVec2(pos_x, text_y),
                         ImGui::GetColorU32(theme.text_secondary),
                         pos_text.c_str());
    }
  }
  ImGui::EndChild();
}

std::string SpriteEditorPanel::SpriteName(int sprite_id) const {
  const auto labels = dungeon_project_labels::LabelsForProject(
      canvas_viewer_ ? canvas_viewer_->project() : nullptr);
  return labels.GetLabel(zelda3::ResourceType::kSprite, sprite_id);
}

bool SpriteEditorPanel::MatchesFilter(int sprite_id) const {
  if (search_filter_[0] == '\0')
    return true;
  std::string name =
      absl::StrFormat("%02X %s", sprite_id, SpriteName(sprite_id));
  std::string filter = search_filter_;
  const auto lower = [](unsigned char c) {
    return static_cast<char>(tolower(c));
  };
  std::transform(name.begin(), name.end(), name.begin(), lower);
  std::transform(filter.begin(), filter.end(), filter.begin(), lower);
  return name.find(filter) != std::string::npos;
}

}  // namespace editor
}  // namespace yaze
