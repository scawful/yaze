#include "app/editor/oracle/panels/apothecary_panel.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/net/network_factory.h"
#include "core/hack_manifest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::editor {
namespace {

std::string& PendingEntryFocus() {
  static std::string* id = new std::string();
  return *id;
}

std::string& PendingSearchFocus() {
  static std::string* query = new std::string();
  return *query;
}

std::filesystem::path ResolveCodeRoot(const project::YazeProject* project,
                                      const std::filesystem::path& board_dir) {
  std::error_code ec;
  if (project && !project->code_folder.empty()) {
    const std::filesystem::path code(project->code_folder);
    if (std::filesystem::is_directory(code, ec)) {
      return code;
    }
  }
  if (!board_dir.empty()) {
    // Standard Oracle setup keeps sibling source checkout near HOME.
    if (const char* home = std::getenv("HOME")) {
      const std::filesystem::path candidate =
          std::filesystem::path(home) / "src/hobby/oracle-of-secrets";
      if (std::filesystem::is_directory(candidate, ec)) {
        return candidate;
      }
    }
  }
  return {};
}

std::filesystem::path ResolveMinishDir() {
  std::error_code ec;
  if (const char* home = std::getenv("HOME")) {
    const auto p = std::filesystem::path(home) / "Zelda/Graphics/Minish";
    if (std::filesystem::is_directory(p, ec))
      return p;
  }
  return {};
}

core::ApothecaryHttpPostFn MakePlanningBoardFeedbackTransport() {
#ifdef __EMSCRIPTEN__
  return nullptr;
#else
  return [](const std::string& url, const std::string& json_body)
             -> absl::StatusOr<std::pair<int, std::string>> {
    auto client = net::CreateHttpClient();
    if (!client) {
      return absl::UnavailableError("HTTP client unavailable");
    }
    client->SetTimeout(2);
    auto resp =
        client->Post(url, json_body, {{"Content-Type", "application/json"}});
    if (!resp.ok()) {
      return resp.status();
    }
    return std::make_pair(resp->status_code, resp->body);
  };
#endif
}

ImVec4 VerdictColor(std::string_view verdict) {
  if (verdict == "approve_4bpp")
    return gui::GetSuccessColor();
  if (verdict == "keep_current")
    return gui::GetInfoColor();
  if (verdict == "audition")
    return gui::GetWarningColor();
  if (verdict == "needs_clarification")
    return gui::GetModifiedColor();
  if (verdict == "skip")
    return gui::GetErrorColor();
  if (verdict == "idea")
    return gui::GetAccentColor();
  return gui::GetDisabledColor();
}

ImU32 Bgr555ToImU32(uint16_t word) {
  const int r = (word & 31) * 255 / 31;
  const int g = ((word >> 5) & 31) * 255 / 31;
  const int b = ((word >> 10) & 31) * 255 / 31;
  return ImGui::ColorConvertFloat4ToU32(
      ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, 1.0f));
}

std::string CopyTextToBuffer(std::string_view src, char* buf, size_t cap) {
  if (!buf || cap == 0)
    return {};
  const size_t n = std::min(src.size(), cap - 1);
  if (n > 0)
    std::copy_n(src.data(), n, buf);
  buf[n] = '\0';
  return std::string(buf, n);
}

std::unique_ptr<gfx::Bitmap> UploadIndexedSheetBitmap(
    const core::ApothecaryPixelSheet& sheet) {
  if (!sheet.valid())
    return nullptr;
  auto bmp = std::make_unique<gfx::Bitmap>();
  bmp->Create(sheet.width, sheet.height, 8, sheet.indexed_pixels);
  bmp->metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  std::vector<SDL_Color> sdl_pal(
      std::max<size_t>(16, sheet.palette_rgba.size()));
  for (size_t i = 0; i < sheet.palette_rgba.size(); ++i) {
    sdl_pal[i] = {sheet.palette_rgba[i].r, sheet.palette_rgba[i].g,
                  sheet.palette_rgba[i].b, sheet.palette_rgba[i].a};
  }
  bmp->SetPalette(sdl_pal);
  if (bmp->is_active() && bmp->surface() != nullptr) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, bmp.get());
  }
  return bmp;
}

std::string DescribeWorlds(const std::vector<std::string>& worlds) {
  std::string out;
  for (size_t i = 0; i < worlds.size(); ++i) {
    if (i > 0)
      out += ", ";
    const auto& w = worlds[i];
    if (w == "world0") {
      out += "W0 LW";
    } else if (w == "world1") {
      out += "W1 Abyss";
    } else if (w == "sky") {
      out += "W2 Sky";
    } else if (w == "uw") {
      out += "UW";
    } else {
      out += w;
    }
  }
  return out;
}

}  // namespace

ApothecaryPanel::~ApothecaryPanel() {
  RetireAllTextures();
}

void ApothecaryPanel::RequestFocusEntry(std::string_view entry_id) {
  PendingEntryFocus() = std::string(entry_id);
}

void ApothecaryPanel::RequestFocusSearch(std::string_view query) {
  PendingSearchFocus() = std::string(query);
}

void ApothecaryPanel::RetireAllTextures() {
  for (auto& [k, tex] : live_textures_) {
    if (tex.bitmap) {
      gfx::Arena::Get().RetireBitmap(*tex.bitmap);
    }
  }
  live_textures_.clear();
  for (auto& [k, tex] : candidate_textures_) {
    if (tex.bitmap) {
      gfx::Arena::Get().RetireBitmap(*tex.bitmap);
    }
  }
  candidate_textures_.clear();
}

void ApothecaryPanel::EnsureLoaded() {
  auto* project = ContentRegistry::Context::current_project();
  auto* rom = ContentRegistry::Context::rom();
  const auto board_dir = ResolvePlanningBoardDir(project);
  const auto code_root = ResolveCodeRoot(project, board_dir);

  const bool rom_changed = rom_changes_.Changed(rom);
  const bool paths_changed = (code_root.string() != loaded_code_root_) ||
                             (board_dir.string() != loaded_board_dir_);

  if (!loaded_ || rom_changed || paths_changed) {
    RefreshIndex();
  }
}

void ApothecaryPanel::RefreshIndex() {
  RetireAllTextures();

  auto* project = ContentRegistry::Context::current_project();
  auto* rom = ContentRegistry::Context::rom();
  auto* game_data = ContentRegistry::Context::game_data();
  const auto board_dir = ResolvePlanningBoardDir(project);
  const auto code_root = ResolveCodeRoot(project, board_dir);

  core::ApothecaryIndexLoadOptions opts;
  opts.code_root = code_root;
  opts.board_dir = board_dir;
  if (!board_dir.empty()) {
    opts.queue_md_path = board_dir.parent_path() / "art_intake/QUEUE.md";
  }
  opts.minish_dir = ResolveMinishDir();
  opts.rom = (rom && rom->is_loaded()) ? rom : nullptr;
  opts.game_data = game_data;
  opts.scan_rom_placements = true;
  opts.include_vanilla_rom_sprites = true;

  auto idx_or = core::ApothecaryIndex::Load(opts);
  if (idx_or.ok()) {
    index_ = std::move(*idx_or);
  } else {
    index_ = core::ApothecaryIndex{};
    index_.warnings.push_back(std::string(idx_or.status().message()));
  }

  loaded_ = true;
  loaded_code_root_ = code_root.string();
  loaded_board_dir_ = board_dir.string();

  if (selected_id_.empty() || !index_.FindEntry(selected_id_)) {
    if (!index_.entries.empty()) {
      SelectEntry(index_.entries.front().id);
    } else {
      selected_id_.clear();
      draft_entry_id_.clear();
    }
  } else if (const auto* cur = index_.FindEntry(selected_id_)) {
    SyncFeedbackDraft(*cur);
  }
}

void ApothecaryPanel::ConsumePendingFocus() {
  auto& pending_entry = PendingEntryFocus();
  if (!pending_entry.empty()) {
    const std::string target = pending_entry;
    pending_entry.clear();
    if (const auto* exact = index_.FindEntry(target)) {
      SelectEntry(exact->id);
    } else {
      const std::string low = absl::AsciiStrToLower(target);
      for (const auto& e : index_.entries) {
        if (absl::StrContains(absl::AsciiStrToLower(e.id), low) ||
            absl::StrContains(absl::AsciiStrToLower(e.title), low)) {
          SelectEntry(e.id);
          break;
        }
      }
    }
  }
  auto& pending_search = PendingSearchFocus();
  if (!pending_search.empty()) {
    CopyTextToBuffer(pending_search, search_buf_.data(), search_buf_.size());
    pending_search.clear();
  }
}

void ApothecaryPanel::SelectEntry(const std::string& entry_id) {
  selected_id_ = entry_id;
  selected_page_ = 0;
  feedback_status_message_.clear();
  if (const auto* ent = index_.FindEntry(entry_id)) {
    SyncFeedbackDraft(*ent);
  }
}

void ApothecaryPanel::SyncFeedbackDraft(const core::ApothecaryEntry& entry) {
  draft_entry_id_ = entry.id;
  if (entry.feedback.has_value()) {
    draft_verdict_ = entry.feedback->verdict;
    draft_beat_id_ = entry.feedback->beat_id;
    CopyTextToBuffer(entry.feedback->target_world, draft_target_world_.data(),
                     draft_target_world_.size());
    CopyTextToBuffer(entry.feedback->note, draft_note_.data(),
                     draft_note_.size());
  } else {
    draft_verdict_.clear();
    draft_beat_id_ =
        entry.beat_ids.empty() ? std::string{} : entry.beat_ids.front();
    CopyTextToBuffer(
        entry.worlds.empty() ? std::string{} : entry.worlds.front(),
        draft_target_world_.data(), draft_target_world_.size());
    draft_note_[0] = '\0';
  }
}

const ApothecaryPreviewTexture* ApothecaryPanel::AcquireLivePreview(
    const core::ApothecaryEntry& entry, size_t page_index) {
  const std::string key = absl::StrFormat("%s#%zu", entry.id, page_index);
  if (auto it = live_textures_.find(key); it != live_textures_.end()) {
    return &it->second;
  }
  if (decodes_remaining_ <= 0)
    return nullptr;
  --decodes_remaining_;

  ApothecaryPreviewTexture tex;
  tex.attempted = true;

  absl::StatusOr<core::ApothecaryPixelSheet> sheet_or =
      absl::NotFoundError("No live decoder available");

  if (!entry.manifest_id.empty()) {
    for (const auto& asset : index_.custom_gfx_manifest.assets) {
      if (asset.id == entry.manifest_id) {
        sheet_or = core::DecodeCustomGfxLiveSheet(index_.custom_gfx_manifest,
                                                  asset, page_index);
        break;
      }
    }
  }

  auto* rom = ContentRegistry::Context::rom();
  auto* game_data = ContentRegistry::Context::game_data();
  if (!sheet_or.ok() && entry.numeric_sprite_id >= 0 &&
      ((rom && rom->is_loaded()) || game_data)) {
    const core::ApothecaryPlacement* hint =
        entry.placements.empty() ? nullptr : &entry.placements.front();
    std::string hack_name;
    zelda3::SpritePreviewResourceCache resources;
    if (auto* project = ContentRegistry::Context::current_project();
        project != nullptr && project->hack_manifest.loaded()) {
      hack_name = project->hack_manifest.hack_name();
      resources.SetContext(
          project->filepath, project->GetAbsolutePath(project->assets_folder),
          hack_name, project->GetAbsolutePath(project->code_folder));
    }
    sheet_or =
        core::DecodeRomSpriteLiveSheet(entry.numeric_sprite_id, rom, game_data,
                                       hint, nullptr, hack_name, &resources);
  }

  if (!sheet_or.ok() && entry.category == core::ApothecaryCategory::kItem &&
      game_data) {
    uint8_t item_id = 0;
    if (!entry.tracker_items.empty() &&
        entry.tracker_items.front().rom_chest_item_id.has_value()) {
      item_id = *entry.tracker_items.front().rom_chest_item_id;
    }
    sheet_or = core::DecodeRomItemSheet(item_id, game_data);
  }

  if (sheet_or.ok() && sheet_or->valid()) {
    tex.width = sheet_or->width;
    tex.height = sheet_or->height;
    tex.source_label = sheet_or->source_label;
    tex.palette_label = sheet_or->palette_label;
    tex.bgr555_words = sheet_or->bgr555_words;
    tex.bitmap = UploadIndexedSheetBitmap(*sheet_or);
    tex.loaded = (tex.bitmap != nullptr);
  } else {
    tex.error = std::string(sheet_or.status().message());
  }

  auto [ins_it, _] = live_textures_.emplace(key, std::move(tex));
  return &ins_it->second;
}

const ApothecaryPreviewTexture* ApothecaryPanel::AcquireCandidatePreview(
    const core::ApothecaryCandidate& cand) {
  const std::string& img_path = cand.preview_override_path.empty()
                                    ? cand.sheet_path
                                    : cand.preview_override_path;
  if (img_path.empty())
    return nullptr;
  if (auto it = candidate_textures_.find(cand.id);
      it != candidate_textures_.end()) {
    return &it->second;
  }
  if (decodes_remaining_ <= 0)
    return nullptr;
  --decodes_remaining_;

  ApothecaryPreviewTexture tex;
  tex.attempted = true;
  tex.source_label = std::filesystem::path(img_path).filename().string();

  const std::string ext = absl::AsciiStrToLower(
      std::filesystem::path(img_path).extension().string());
  if (ext == ".png") {
    auto rgba_or = LoadPngFileToRgba(img_path);
    if (rgba_or.ok() && rgba_or->width > 0 && rgba_or->height > 0 &&
        !rgba_or->rgba.empty()) {
      tex.width = rgba_or->width;
      tex.height = rgba_or->height;
      auto bmp = std::make_unique<gfx::Bitmap>();
      bmp->Create(rgba_or->width, rgba_or->height, 32, rgba_or->rgba);
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, bmp.get());
      tex.bitmap = std::move(bmp);
      tex.loaded = true;
    } else if (!rgba_or.ok()) {
      tex.error = std::string(rgba_or.status().message());
    }
  } else {
    tex.error = absl::StrFormat("Disk sheet (%s): open externally to convert",
                                ext.empty() ? "file" : ext);
  }

  auto [ins_it, _] = candidate_textures_.emplace(cand.id, std::move(tex));
  return &ins_it->second;
}

bool ApothecaryPanel::MatchesFilters(const core::ApothecaryEntry& entry) const {
  if (category_filter_ != core::ApothecaryCategory::kAll &&
      entry.category != category_filter_) {
    return false;
  }
  if (format_filter_ != "all" &&
      core::ApothecaryFormatName(entry.format) != format_filter_) {
    return false;
  }
  if (world_filter_ != "all") {
    if (std::find(entry.worlds.begin(), entry.worlds.end(), world_filter_) ==
        entry.worlds.end()) {
      return false;
    }
  }
  if (!beat_filter_.empty()) {
    if (std::find(entry.beat_ids.begin(), entry.beat_ids.end(), beat_filter_) ==
        entry.beat_ids.end()) {
      return false;
    }
  }
  if (only_with_candidate_ && !entry.candidate.has_value()) {
    return false;
  }
  if (verdict_filter_ != "all") {
    const std::string cur_v =
        entry.feedback.has_value() ? entry.feedback->verdict : std::string{};
    if (verdict_filter_ == "has_feedback") {
      if (!entry.feedback.has_value() ||
          (cur_v.empty() && entry.feedback->note.empty())) {
        return false;
      }
    } else if (verdict_filter_ == "none") {
      if (entry.feedback.has_value() &&
          (!cur_v.empty() || !entry.feedback->note.empty())) {
        return false;
      }
    } else if (cur_v != verdict_filter_) {
      return false;
    }
  }

  const std::string q = absl::AsciiStrToLower(
      absl::StripAsciiWhitespace(std::string_view(search_buf_.data())));
  if (!q.empty()) {
    std::string hay = absl::AsciiStrToLower(
        entry.id + " " + entry.sprite_id + " " + entry.title + " " +
        entry.subtitle + " " + entry.manifest_id + " " + entry.notes);
    for (const auto& b : entry.beat_ids)
      hay += " " + absl::AsciiStrToLower(b);
    for (const auto& r : entry.rooms)
      hay += " " + absl::AsciiStrToLower(r);
    for (const auto& a : entry.areas)
      hay += " " + absl::AsciiStrToLower(a);
    if (entry.candidate) {
      hay += " " + absl::AsciiStrToLower(entry.candidate->title);
    }
    if (!absl::StrContains(hay, q))
      return false;
  }
  return true;
}

void ApothecaryPanel::DrawHeaderBar() {
  DrawWorkflowPanelStrip("oracle.apothecary");

  auto* project = ContentRegistry::Context::current_project();
  core::HackManifest* manifest = (project && project->hack_manifest.loaded())
                                     ? &project->hack_manifest
                                     : nullptr;
  auto* prog_backend = ContentRegistry::Context::hack_progression_backend();
  if (!prog_initialized_ && manifest) {
    const auto existing = prog_backend
                              ? prog_backend->GetProgressionState(*manifest)
                              : manifest->oracle_progression_state();
    if (existing.has_value()) {
      prog_state_ = *existing;
    }
    prog_initialized_ = true;
  }
  if (DrawProgressionSyncBar(sync_controller_, manifest, prog_backend,
                             &prog_state_, show_hover_details_, "apothecary")) {
    prog_initialized_ = true;
  }

  if (!index_.rom_loaded && ContentRegistry::Context::rom() &&
      ContentRegistry::Context::rom()->is_loaded() &&
      !index_.warnings.empty()) {
    gui::StatusBadge("ROM scan failed", gui::ButtonType::Warning);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", index_.warnings.front().c_str());
  } else if (index_.rom_loaded) {
    const std::string badge =
        absl::StrFormat("Live ROM (%s)",
                        index_.rom_title.empty() ? "Loaded" : index_.rom_title);
    gui::StatusBadge(badge.c_str(), gui::ButtonType::Success);
  } else {
    gui::StatusBadge("Manifest / Queue Only (No ROM)",
                     gui::ButtonType::Warning);
  }

  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_REFRESH "##apoth_refresh",
                              ImGui::GetFrameHeight())) {
    RefreshIndex();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Reload sprite catalog, custom 4BPP manifest, QUEUE.md, and scan "
        "live ROM OW/UW placements");
  }

  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_MENU "##apoth_menu",
                              ImGui::GetFrameHeight())) {
    ImGui::OpenPopup("##apothecary_panels_popup");
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Open linked Oracle & Planning panels");
  }
  DrawWorkflowMenuPopup();

  ImGui::SameLine();
  DrawHoverDetailsToggle(&show_hover_details_, "apoth_hover");

  ImGui::SameLine();
  ImGui::TextDisabled(
      "%d entries · %d 4BPP · %d 3BPP · %d candidates · %d OW / %d UW live",
      index_.counts.total, index_.counts.four_bpp, index_.counts.three_bpp,
      index_.counts.candidate_only, index_.counts.live_ow_placements,
      index_.counts.live_uw_placements);
}

void ApothecaryPanel::DrawWorkflowMenuPopup() {
  if (!ImGui::BeginPopup("##apothecary_panels_popup"))
    return;
  struct NavItem {
    const char* icon;
    const char* label;
    const char* id;
  };
  static constexpr NavItem kNav[] = {
      {ICON_MD_ASSIGNMENT, "Plan Overview", "planning.overview"},
      {ICON_MD_PUBLIC, "World Atlas", "oracle.world_atlas"},
      {ICON_MD_TIMELINE, "Item Progression", "oracle.item_progression"},
      {ICON_MD_ACCOUNT_TREE, "Story Event Graph", "oracle.story_event_graph"},
      {ICON_MD_DASHBOARD, "Progression State", "oracle.progression_dashboard"},
      {ICON_MD_COLLECTIONS, "Project Assets (4BPP)", "graphics.project_assets"},
      {ICON_MD_COLLECTIONS_BOOKMARK, "Sheet Browser",
       "graphics.sheet_browser_v2"},
  };
  for (const auto& item : kNav) {
    if (ImGui::MenuItem(
            absl::StrFormat("%s %s", item.icon, item.label).c_str())) {
      OpenWorkflowPanel(item.id);
    }
  }
  ImGui::EndPopup();
}

void ApothecaryPanel::DrawFilterBar() {
  struct CatButton {
    core::ApothecaryCategory cat;
    const char* label;
  };
  static constexpr CatButton kCats[] = {
      {core::ApothecaryCategory::kAll, "All"},
      {core::ApothecaryCategory::kBoss, "Boss"},
      {core::ApothecaryCategory::kEnemy, "Enemy"},
      {core::ApothecaryCategory::kNpc, "NPC"},
      {core::ApothecaryCategory::kObject, "Object"},
      {core::ApothecaryCategory::kItem, "Item"},
  };
  const ImVec4 accent_col = gui::ConvertColorToImVec4(
      gui::ThemeManager::Get().GetCurrentTheme().accent);
  for (size_t i = 0; i < std::size(kCats); ++i) {
    if (i > 0)
      ImGui::SameLine();
    const bool active = (category_filter_ == kCats[i].cat);
    if (active) {
      gui::StyleColorGuard guard(ImGuiCol_Button, accent_col);
      if (ImGui::SmallButton(kCats[i].label)) {
        category_filter_ = kCats[i].cat;
      }
    } else if (ImGui::SmallButton(kCats[i].label)) {
      category_filter_ = kCats[i].cat;
    }
  }

  const float em = ImGui::GetFontSize();
  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 11.0f));
  ImGui::InputTextWithHint("##apoth_search", "Search $id, name, room, beat...",
                           search_buf_.data(), search_buf_.size());
  if (search_buf_[0] != '\0') {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##apoth_clear",
                                ImGui::GetFrameHeight())) {
      search_buf_[0] = '\0';
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear search filter");
    }
  }

  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 6.0f));
  if (ImGui::BeginCombo("##apoth_fmt", format_filter_.c_str())) {
    for (const char* f : {"all", "4bpp", "3bpp", "candidate"}) {
      if (ImGui::Selectable(f, format_filter_ == f))
        format_filter_ = f;
    }
    ImGui::EndCombo();
  }

  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 6.2f));
  if (ImGui::BeginCombo("##apoth_world", world_filter_.c_str())) {
    for (const char* w : {"all", "world0", "world1", "sky", "uw"}) {
      if (ImGui::Selectable(w, world_filter_ == w))
        world_filter_ = w;
    }
    ImGui::EndCombo();
  }

  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 8.8f));
  const char* beat_preview =
      beat_filter_.empty() ? "Beat: All" : beat_filter_.c_str();
  if (ImGui::BeginCombo("##apoth_beat", beat_preview)) {
    if (ImGui::Selectable("All Beats", beat_filter_.empty())) {
      beat_filter_.clear();
    }
    for (const auto& beat : core::CanonicalApothecaryBeats()) {
      const bool done = core::IsApothecaryBeatSatisfied(beat.id, prog_state_);
      const std::string lbl =
          absl::StrFormat("%s%s", beat.label, done ? " [DONE]" : "");
      if (ImGui::Selectable(lbl.c_str(), beat_filter_ == beat.id)) {
        beat_filter_ = beat.id;
      }
    }
    ImGui::EndCombo();
  }

  ImGui::SameLine();
  ImGui::Checkbox("Has Candidate", &only_with_candidate_);
}

void ApothecaryPanel::DrawEntryList(float height) {
  if (!ImGui::BeginChild("##apoth_list", ImVec2(0.0f, height),
                         ImGuiChildFlags_Borders)) {
    ImGui::EndChild();
    return;
  }

  int visible_count = 0;
  for (const auto& entry : index_.entries) {
    if (!MatchesFilters(entry))
      continue;
    ++visible_count;
    const bool selected = (entry.id == selected_id_);
    gui::IdScope entry_id(entry.id.c_str());

    const std::string line_title =
        absl::StrFormat("[%s] %s", entry.sprite_id, entry.title);
    if (ImGui::Selectable(line_title.c_str(), selected,
                          ImGuiSelectableFlags_None)) {
      SelectEntry(entry.id);
    }

    ImGui::Indent(10.0f);
    const std::string cat_name = core::ApothecaryCategoryName(entry.category);
    ImGui::TextDisabled("%s · %s · %s", cat_name.c_str(),
                        entry.format_label.c_str(),
                        DescribeWorlds(entry.worlds).c_str());
    if (entry.live_rom_scanned && !entry.placements.empty()) {
      ImGui::SameLine();
      ImGui::TextColored(gui::GetSuccessColor(), "· %zu loc",
                         entry.placements.size());
    }
    if (entry.candidate.has_value()) {
      ImGui::SameLine();
      ImGui::TextColored(gui::GetWarningColor(), "· CAND");
    }
    if (entry.feedback.has_value() && !entry.feedback->verdict.empty()) {
      ImGui::SameLine();
      ImGui::TextColored(VerdictColor(entry.feedback->verdict), "· %s",
                         entry.feedback->verdict.c_str());
    }
    ImGui::Unindent(10.0f);
  }

  if (visible_count == 0) {
    ImGui::TextDisabled("No entries match active filters.");
  }

  ImGui::EndChild();
}

void ApothecaryPanel::DrawPreviewSection(const core::ApothecaryEntry& entry) {
  ImGui::TextDisabled("Live Tile & Palette Decode vs Unlanded Donor Candidate");
  const float col_width =
      std::max(220.0f, (ImGui::GetContentRegionAvail().x - 16.0f) * 0.5f);

  if (ImGui::BeginTable(
          "##apoth_preview_split", 2,
          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit)) {
    ImGui::TableSetupColumn("Live ROM / 4BPP Sheet",
                            ImGuiTableColumnFlags_WidthFixed, col_width);
    ImGui::TableSetupColumn("Donor Candidate (QUEUE.md)",
                            ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    ImGui::TableNextRow();

    // Column 0: Live ROM / .4bpp/.pal decoded preview (ZERO disk PNGs!)
    ImGui::TableSetColumnIndex(0);
    const core::CustomGfxAsset* manifest_asset = nullptr;
    if (!entry.manifest_id.empty()) {
      for (const auto& a : index_.custom_gfx_manifest.assets) {
        if (a.id == entry.manifest_id) {
          manifest_asset = &a;
          break;
        }
      }
    }
    if (manifest_asset && manifest_asset->pages.size() > 1) {
      const ImVec4 active_col = gui::ConvertColorToImVec4(
          gui::ThemeManager::Get().GetCurrentTheme().accent);
      for (size_t p = 0; p < manifest_asset->pages.size(); ++p) {
        if (p > 0)
          ImGui::SameLine();
        const std::string lbl = absl::StrFormat("P%zu", p);
        if (p == selected_page_) {
          gui::StyleColorGuard guard(ImGuiCol_Button, active_col);
          ImGui::SmallButton(lbl.c_str());
        } else if (ImGui::SmallButton(lbl.c_str())) {
          selected_page_ = p;
        }
      }
    }

    const ApothecaryPreviewTexture* live_tex =
        AcquireLivePreview(entry, selected_page_);
    if (live_tex && live_tex->loaded && live_tex->bitmap &&
        live_tex->bitmap->texture()) {
      const float max_w = std::max(128.0f, col_width - 12.0f);
      const float scale =
          std::clamp(max_w / std::max(1, live_tex->width), 1.5f, 4.0f);
      const ImVec2 sz(live_tex->width * scale,
                      std::min(180.0f, live_tex->height * scale));
      ImGui::Image(reinterpret_cast<ImTextureID>(live_tex->bitmap->texture()),
                   sz);
      ImGui::TextDisabled("%s (%dx%d)", live_tex->source_label.c_str(),
                          live_tex->width, live_tex->height);
      if (!live_tex->palette_label.empty()) {
        ImGui::TextDisabled("Palette: %s", live_tex->palette_label.c_str());
      }
      if (!live_tex->bgr555_words.empty()) {
        const size_t swatch_n =
            std::min<size_t>(16, live_tex->bgr555_words.size());
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        auto* dl = ImGui::GetWindowDrawList();
        const float sw = 12.0f;
        for (size_t i = 0; i < swatch_n; ++i) {
          const ImVec2 a(p0.x + static_cast<float>(i) * (sw + 1.0f), p0.y);
          const ImVec2 b(a.x + sw, a.y + sw);
          dl->AddRectFilled(a, b, Bgr555ToImU32(live_tex->bgr555_words[i]));
          dl->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_Border));
        }
        ImGui::Dummy(
            ImVec2(static_cast<float>(swatch_n) * (sw + 1.0f), sw + 4.0f));
      }
    } else if (live_tex && !live_tex->error.empty()) {
      ImGui::TextDisabled("No live pixel sheet: %s", live_tex->error.c_str());
    } else {
      ImGui::TextDisabled(
          "Load a ROM or 4BPP manifest asset to decode live tiles.");
    }

    // Column 1: Unlanded QUEUE.md Donor Candidate ONLY
    ImGui::TableSetColumnIndex(1);
    if (entry.candidate.has_value()) {
      const auto& cand = *entry.candidate;
      ImGui::TextWrapped("%s", cand.title.c_str());
      ImGui::TextDisabled("Queue: %s", cand.queue_status.c_str());
      if (const ApothecaryPreviewTexture* ctex =
              AcquireCandidatePreview(cand)) {
        if (ctex->loaded && ctex->bitmap && ctex->bitmap->texture()) {
          const float avail = std::max(120.0f, col_width - 16.0f);
          const float scale = std::min(avail / std::max(1, ctex->width),
                                       160.0f / std::max(1, ctex->height));
          ImGui::Image(reinterpret_cast<ImTextureID>(ctex->bitmap->texture()),
                       ImVec2(ctex->width * scale, ctex->height * scale));
        } else if (!ctex->error.empty()) {
          ImGui::TextDisabled("%s", ctex->error.c_str());
        }
      } else {
        ImGui::TextDisabled("(Idea/concept entry - no PNG sheet attached yet)");
      }
      if (!cand.note.empty()) {
        ImGui::TextWrapped("%s", cand.note.c_str());
      }
    } else {
      ImGui::TextDisabled("No unlanded donor candidate linked.");
    }

    ImGui::EndTable();
  }
}

void ApothecaryPanel::DrawPlacementsSection(
    const core::ApothecaryEntry& entry) {
  // Progression Beats row with live SRAM / Mesen2 completion status
  if (!entry.beat_ids.empty()) {
    ImGui::TextDisabled("Story Beats:");
    for (size_t i = 0; i < entry.beat_ids.size(); ++i) {
      if (i > 0)
        ImGui::SameLine();
      const auto& bid = entry.beat_ids[i];
      const bool done = core::IsApothecaryBeatSatisfied(bid, prog_state_);
      const ImVec4 col =
          done ? gui::GetSuccessColor()
               : gui::ConvertColorToImVec4(
                     gui::ThemeManager::Get().GetCurrentTheme().surface);
      gui::StyleColorGuard guard(ImGuiCol_Button, col);
      const std::string lbl = absl::StrFormat("%s%s", bid, done ? " ✓" : "");
      if (ImGui::SmallButton(lbl.c_str())) {
        beat_filter_ = bid;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(done ? "Beat satisfied in active SRAM / Mesen2 state "
                                 "(click to filter)"
                               : "Click to filter Apothecary by this beat");
      }
    }
  }

  // Click-to-jump Placements from Live ROM OW/UW/Chest scans
  if (!entry.placements.empty()) {
    ImGui::TextDisabled("Live ROM Placements (%zu):", entry.placements.size());
    const size_t show_max = std::min<size_t>(entry.placements.size(), 16);
    for (size_t i = 0; i < show_max; ++i) {
      const auto& p = entry.placements[i];
      if (i % 3 != 0)
        ImGui::SameLine();
      gui::IdScope placement_id(static_cast<int>(i));
      if (ImGui::SmallButton(p.label.c_str())) {
        DispatchProjectWorkflowTargetJump(p.target,
                                          &index_.custom_gfx_manifest);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Jump editor directly to %s", p.target.c_str());
      }
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_PUBLIC "##apoth_atlas",
                                  ImGui::GetFrameHeight())) {
        if (p.kind == core::ApothecaryPlacement::Kind::kOverworld) {
          OracleAtlasBridge::Get().FocusOverworldMap(p.map_or_room_id);
        } else {
          OracleAtlasBridge::Get().FocusDungeonRoom(p.map_or_room_id);
        }
        OpenWorkflowPanel("oracle.world_atlas");
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Locate %s in World Atlas", p.target.c_str());
      }
    }
    if (entry.placements.size() > show_max) {
      ImGui::TextDisabled("... +%zu additional placement(s)",
                          entry.placements.size() - show_max);
    }
  } else if (!entry.primary_target.empty()) {
    if (ImGui::SmallButton(absl::StrFormat("%s Jump to %s", ICON_MD_OPEN_IN_NEW,
                                           entry.primary_target)
                               .c_str())) {
      DispatchProjectWorkflowTargetJump(entry.primary_target,
                                        &index_.custom_gfx_manifest);
    }
  }

  if (!entry.manifest_id.empty()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_COLLECTIONS " Custom 4BPP Assets")) {
      OpenWorkflowPanel("graphics.project_assets");
    }
  }

  if (!entry.tracker_items.empty()) {
    ImGui::TextDisabled("Tracker & ROM Chest Reconciliation:");
    for (const auto& ti : entry.tracker_items) {
      ImGui::BulletText(
          "%s (%s) · %s%s", ti.name.c_str(),
          ti.receipt_hex.empty() ? "-" : ti.receipt_hex.c_str(),
          ti.location.c_str(),
          ti.reconciled_with_rom
              ? absl::StrFormat(" [ROM Chest Room $%03X]", ti.room_id).c_str()
              : "");
    }
  }
}

void ApothecaryPanel::DrawFeedbackForm(core::ApothecaryEntry& entry) {
  if (draft_entry_id_ != entry.id) {
    SyncFeedbackDraft(entry);
  }

  ImGui::Separator();
  ImGui::TextUnformatted(ICON_MD_RATE_REVIEW " Review & Feedback");
  ImGui::SameLine();
  ImGui::TextDisabled("(posts to :55260 or saves offline to planning_board)");

  if (ImGui::BeginTable("##apoth_fb_form", 2,
                        ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 100.0f);
    ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthStretch);

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Verdict");
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    const std::string vlabel = core::ApothecaryVerdictLabel(draft_verdict_);
    if (ImGui::BeginCombo("##fb_verdict", vlabel.c_str())) {
      for (const auto& v : core::ValidApothecaryVerdicts()) {
        const std::string lbl = core::ApothecaryVerdictLabel(v);
        if (ImGui::Selectable(lbl.c_str(), draft_verdict_ == v)) {
          draft_verdict_ = v;
        }
      }
      ImGui::EndCombo();
    }

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Beat ID");
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    const char* beat_lbl =
        draft_beat_id_.empty() ? "(None)" : draft_beat_id_.c_str();
    if (ImGui::BeginCombo("##fb_beat", beat_lbl)) {
      if (ImGui::Selectable("(None)", draft_beat_id_.empty())) {
        draft_beat_id_.clear();
      }
      for (const auto& b : core::CanonicalApothecaryBeats()) {
        const bool done = core::IsApothecaryBeatSatisfied(b.id, prog_state_);
        const std::string item_lbl = absl::StrFormat(
            "%s - %s%s", b.id, b.summary, done ? " [DONE]" : "");
        if (ImGui::Selectable(item_lbl.c_str(), draft_beat_id_ == b.id)) {
          draft_beat_id_ = b.id;
        }
      }
      ImGui::EndCombo();
    }

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Target World");
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##fb_world", "world0 / world1 / sky / uw",
                             draft_target_world_.data(),
                             draft_target_world_.size());

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Note");
    ImGui::TableSetColumnIndex(1);
    ImGui::InputTextMultiline("##fb_note", draft_note_.data(),
                              draft_note_.size(), ImVec2(-1.0f, 64.0f));

    ImGui::EndTable();
  }

  if (ImGui::Button(ICON_MD_SAVE " Save & Sync Feedback")) {
    core::ApothecaryFeedbackRecord rec;
    rec.verdict = draft_verdict_;
    rec.beat_id = draft_beat_id_;
    rec.target_world = draft_target_world_.data();
    rec.note = draft_note_.data();

    const std::filesystem::path board_dir =
        index_.board_dir.empty()
            ? ResolvePlanningBoardDir(
                  ContentRegistry::Context::current_project())
            : std::filesystem::path(index_.board_dir);
    auto res = core::SubmitApothecaryFeedback(
        board_dir, entry.id, rec, MakePlanningBoardFeedbackTransport());
    feedback_status_ok_ = res.ok;
    feedback_status_message_ = res.message;
    if (res.ok || res.saved_local) {
      index_.feedback_by_id[entry.id] = res.record;
      entry.feedback = res.record;
      index_.RecomputeCounts();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "POST to http://127.0.0.1:55260/api/apothecary/feedback, or save "
        "locally to apothecary_feedback.json + updates.jsonl");
  }

  if (entry.feedback.has_value() && !entry.feedback->updated_at.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("Saved: %s", entry.feedback->updated_at.c_str());
  }
  if (!feedback_status_message_.empty()) {
    ImGui::TextColored(
        feedback_status_ok_ ? gui::GetSuccessColor() : gui::GetErrorColor(),
        "%s", feedback_status_message_.c_str());
  }
}

void ApothecaryPanel::DrawDetailPane(float height) {
  if (!ImGui::BeginChild("##apoth_detail", ImVec2(0.0f, height),
                         ImGuiChildFlags_Borders)) {
    ImGui::EndChild();
    return;
  }

  core::ApothecaryEntry* entry = index_.FindMutableEntry(selected_id_);
  if (!entry) {
    ImGui::TextDisabled("Select a sprite, 4BPP sheet, item, or candidate.");
    ImGui::EndChild();
    return;
  }

  ImGui::Text("[%s] %s", entry->sprite_id.c_str(), entry->title.c_str());
  ImGui::TextDisabled("%s · %s · %s", entry->subtitle.c_str(),
                      core::ApothecaryCategoryName(entry->category).c_str(),
                      entry->format_label.c_str());
  if (!entry->notes.empty()) {
    ImGui::TextWrapped("%s", entry->notes.c_str());
  }

  ImGui::Separator();
  DrawPreviewSection(*entry);
  ImGui::Separator();
  DrawPlacementsSection(*entry);
  DrawFeedbackForm(*entry);

  if (!entry->paths.empty() &&
      ImGui::CollapsingHeader("Source & Asset Paths")) {
    for (const auto& p : entry->paths) {
      ImGui::BulletText("%s", p.c_str());
    }
  }

  ImGui::EndChild();
}

void ApothecaryPanel::Draw(bool* /*p_open*/) {
  decodes_remaining_ = 6;
  EnsureLoaded();
  ConsumePendingFocus();

  DrawHeaderBar();
  DrawFilterBar();
  ImGui::Separator();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float height = std::max(260.0f, avail.y - 4.0f);

  if (ImGui::BeginTable(
          "##apoth_split", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn("Catalog", ImGuiTableColumnFlags_WidthStretch,
                            0.36f);
    ImGui::TableSetupColumn("Inspector", ImGuiTableColumnFlags_WidthStretch,
                            0.64f);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    DrawEntryList(height);
    ImGui::TableSetColumnIndex(1);
    DrawDetailPane(height);
    ImGui::EndTable();
  }
}

REGISTER_PANEL(ApothecaryPanel);

}  // namespace yaze::editor
