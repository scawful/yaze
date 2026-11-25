// Sprite Directory: one list of every sprite ID with its project metadata,
// placements, message links, notes and dialogue ideas.

#include "app/editor/sprite/sprite_directory_view.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <system_error>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/events/core_events.h"
#include "app/editor/message/message_context_index.h"
#include "app/editor/message/message_list_query.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/event_bus.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {

namespace fs = std::filesystem;

namespace {

constexpr std::array<const char*, 4> kStatusFilters = {"All", "Vanilla",
                                                       "Overridden", "New"};
constexpr std::array<zelda3::SpriteIdeaKind, 3> kIdeaKinds = {
    zelda3::SpriteIdeaKind::kHintNpc, zelda3::SpriteIdeaKind::kQuestNpc,
    zelda3::SpriteIdeaKind::kOther};

std::string Lower(std::string_view text) {
  return absl::AsciiStrToLower(text);
}

ImVec4 StatusColor(zelda3::SpriteIdStatus status) {
  switch (status) {
    case zelda3::SpriteIdStatus::kOverridden:
      return gui::GetWarningColor();
    case zelda3::SpriteIdStatus::kNew:
      return gui::GetSuccessColor();
    case zelda3::SpriteIdStatus::kVanilla:
      break;
  }
  return ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
}

// Code folder when it exists, else the folder holding the project file.
fs::path CodeRootFor(const project::YazeProject* project) {
  if (project == nullptr)
    return {};
  std::error_code error;
  if (!project->code_folder.empty()) {
    const fs::path folder(project->GetAbsolutePath(project->code_folder));
    if (fs::is_directory(folder, error))
      return folder;
  }
  if (project->filepath.empty())
    return {};
  return fs::absolute(project->filepath, error).parent_path();
}

// Beside the canonical message bundle, so dialogue reviewers share one
// folder; else beside the project file.
fs::path NotesPathFor(const project::YazeProject* project) {
  if (project == nullptr || project->filepath.empty())
    return {};
  std::error_code error;
  const fs::path root = fs::absolute(project->filepath, error).parent_path();
  if (error)
    return {};
  if (project->hack_manifest.loaded() &&
      project->hack_manifest.message_layout().source.has_value()) {
    const fs::path relative = fs::path(project->hack_manifest.message_layout()
                                           .source->canonical_bundle_path)
                                  .lexically_normal();
    if (!relative.empty() && relative.is_relative() &&
        !relative.has_root_name() && *relative.begin() != "..") {
      return root / relative.parent_path() / zelda3::kSpriteNotesFileName;
    }
  }
  return root / zelda3::kSpriteNotesFileName;
}

std::string FileStamp(const fs::path& path) {
  if (path.empty())
    return {};
  std::error_code error;
  const auto mtime = fs::last_write_time(path, error);
  if (error)
    return "missing";
  const auto size = fs::file_size(path, error);
  if (error)
    return "missing";
  return absl::StrCat(static_cast<int64_t>(mtime.time_since_epoch().count()),
                      ":", size);
}

void AddPlacement(std::vector<SpritePlacement>& list,
                  const SpritePlacement& placement) {
  for (auto& existing : list) {
    if (existing.kind == placement.kind &&
        existing.location == placement.location &&
        existing.state == placement.state &&
        existing.subtype == placement.subtype) {
      ++existing.count;
      return;
    }
  }
  list.push_back(placement);
}

const char* OverworldStateName(int state) {
  switch (state) {
    case 0:
      return "start";
    case 1:
      return "after Zelda";
    case 2:
      return "after Agahnim";
  }
  return "?";
}

template <typename EventT>
void PublishEvent(EventT event) {
  if (auto* bus = ContentRegistry::Context::event_bus())
    bus->Publish(event);
}

std::string QuestStageName(const QuestStageSummary& stage, int index) {
  const auto& name = stage.label.empty() ? stage.stage_id : stage.label;
  return absl::StrFormat("%d. %s", index + 1, name);
}

int DrawStageSelector(const std::vector<QuestStageSummary>& stages,
                      int selected) {
  const std::string name = QuestStageName(stages[selected], selected);
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##stage", name.c_str())) {
    for (int i = 0; i < static_cast<int>(stages.size()); ++i) {
      if (ImGui::Selectable(QuestStageName(stages[i], i).c_str(),
                            selected == i))
        selected = i;
      if (selected == i)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  return selected;
}

bool DrawStageLocation(const QuestStageSummary& stage, size_t session_id,
                       bool show_name) {
  const bool room =
      stage.location_kind == "room" || stage.location_kind == "dungeon";
  const bool map = stage.location_kind == "ow" ||
                   stage.location_kind == "map" ||
                   stage.location_kind == "overworld";
  if (stage.location_id >= 0 && (room || map)) {
    const auto id = stage.location_id;
    const auto label = room ? absl::StrFormat("Room $%03X", id)
                            : absl::StrFormat("Map $%02X", id);
    if (ImGui::SmallButton(label.c_str())) {
      if (room)
        PublishEvent(JumpToRoomRequestEvent::Create(id, session_id));
      else
        PublishEvent(JumpToMapRequestEvent::Create(id, session_id));
    }
    if (show_name) {
      const auto name = zelda3::GetResourceLabels().ResolveLabel(
          room ? zelda3::ResourceType::kRoom
               : zelda3::ResourceType::kOverworldMap,
          id);
      if (name.from_project)
        ImGui::TextWrapped("%s", name.name.c_str());
    }
    return true;
  }
  return false;
}

void DrawStageMessageLink(int id, size_t session_id) {
  if (ImGui::SmallButton(absl::StrFormat("Open $%04X", id).c_str()))
    PublishEvent(JumpToMessageRequestEvent::Create(id, session_id));
}

bool ShouldWrapInlineButton(const char* sample_label) {
  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float next_w = ImGui::CalcTextSize(sample_label).x +
                       ImGui::GetStyle().FramePadding.x * 2.0f + 4.0f;
  return (line_right - ImGui::GetItemRectMax().x) < next_w;
}

void DrawFieldHeader(const char* label, bool differs) {
  ImGui::TextDisabled("%s", label);
  if (differs) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetInfoColor(), "%s", tr("[diff]"));
  }
}

void DrawStageDetails(const QuestStageSummary& stage,
                      const zelda3::NpcRoster& roster,
                      const SpriteDirectoryContext& context,
                      int current_sprite_id,
                      const QuestStageSummary* compare_other,
                      bool show_hover_details, int* requested_sprite_select) {
  const auto actor =
      std::find_if(roster.npcs.begin(), roster.npcs.end(),
                   [&](const auto& npc) { return npc.npc_id == stage.npc_id; });
  const auto& actor_name = actor != roster.npcs.end() && !actor->label.empty()
                               ? actor->label
                               : stage.npc_id;
  DrawFieldHeader(tr("NPC"),
                  compare_other && compare_other->npc_id != stage.npc_id);
  ImGui::TextWrapped(
      "%s", actor_name.empty() ? tr("Unspecified") : actor_name.c_str());
  if (stage.sprite_id >= 0) {
    if (stage.sprite_id == current_sprite_id) {
      ImGui::TextDisabled("%s", tr("(this sprite)"));
    } else {
      if (ImGui::SmallButton(
              absl::StrFormat("Sprite $%02X##stage_spr", stage.sprite_id)
                  .c_str())) {
        if (requested_sprite_select)
          *requested_sprite_select = stage.sprite_id;
      }
      if (show_hover_details && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr("Select this sprite in the directory"));
      }
    }
  }

  const bool loc_differs =
      compare_other && (compare_other->location_kind != stage.location_kind ||
                        compare_other->location_id != stage.location_id);
  DrawFieldHeader(tr("Location"), loc_differs);
  if (!DrawStageLocation(stage, context.session_id, true))
    ImGui::TextUnformatted(tr("Unspecified"));

  const bool req_differs =
      compare_other && (compare_other->required_items != stage.required_items ||
                        compare_other->required_flags != stage.required_flags);
  DrawFieldHeader(tr("Requires"), req_differs);
  if (stage.required_items.empty() && stage.required_flags.empty())
    ImGui::TextUnformatted(tr("None listed"));
  for (const auto& item : stage.required_items)
    ImGui::TextWrapped("%s", item.c_str());
  for (const auto& flag : stage.required_flags)
    ImGui::TextWrapped("%s", flag.c_str());

  DrawFieldHeader(tr("Reward"), compare_other && compare_other->grants_item !=
                                                     stage.grants_item);
  ImGui::TextWrapped("%s", stage.grants_item.empty()
                               ? tr("None listed")
                               : stage.grants_item.c_str());
  if (!stage.sets_flag.empty()) {
    DrawFieldHeader(
        tr("Sets flag"),
        compare_other && compare_other->sets_flag != stage.sets_flag);
    ImGui::TextWrapped("%s", stage.sets_flag.c_str());
  }
  if (!stage.sram_bit_const.empty() &&
      !absl::StrContains(stage.sets_flag, stage.sram_bit_const)) {
    DrawFieldHeader(
        tr("SRAM bit"),
        compare_other && compare_other->sram_bit_const != stage.sram_bit_const);
    ImGui::TextWrapped("%s", stage.sram_bit_const.c_str());
  }

  DrawFieldHeader(tr("Dialogue"), compare_other && compare_other->message_ids !=
                                                       stage.message_ids);
  if (stage.message_ids.empty())
    ImGui::TextUnformatted(tr("None listed"));
  for (size_t i = 0; i < stage.message_ids.size(); ++i) {
    const int id = stage.message_ids[i];
    ImGui::PushID(static_cast<int>(i));
    DrawStageMessageLink(id, context.session_id);
    const auto text =
        context.dialogue_text ? context.dialogue_text(id) : std::string_view{};
    const size_t page_end = text.find("[K]");
    auto preview = MessageListPreview(text.substr(0, page_end), 192);
    if (preview.empty())
      preview = MessageListPreview(text, 192);
    else if (page_end != std::string_view::npos && page_end + 3 < text.size() &&
             absl::ascii_isalnum(preview.back()))
      preview += "...";
    if (!preview.empty())
      ImGui::TextWrapped("%s", preview.c_str());
    ImGui::PopID();
  }
}

std::optional<int> ParseHexAreaId(std::string_view raw) {
  raw = absl::StripAsciiWhitespace(raw);
  if (raw.empty()) {
    return std::nullopt;
  }
  if (raw.size() >= 2 && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X')) {
    raw.remove_prefix(2);
  } else if (raw[0] == '$') {
    raw.remove_prefix(1);
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  const std::string digits(raw);
  char* end = nullptr;
  const long value = std::strtol(digits.c_str(), &end, 16);
  if (end == nullptr || *end != '\0' || value < 0 || value > 0xBF) {
    return std::nullopt;
  }
  return static_cast<int>(value);
}

}  // namespace

SpriteDirectoryView::SpriteDirectoryView()
    : notes_(std::make_shared<NotesState>()) {}

void SpriteDirectoryView::Refresh(const SpriteDirectoryContext& context) {
  if (context.session_id == std::numeric_limits<size_t>::max()) {
    source_key_.clear();
    entries_.clear();
    directory_problem_.clear();
    npc_roster_ = {};
    roster_problem_.clear();
    quest_context_.Clear();
    notes_ = std::make_shared<NotesState>();
    placements_scanned_ = false;
    placements_.clear();
    placement_problem_.clear();
    messages_scanned_ = false;
    message_links_.clear();
    return;
  }

  const fs::path code_root = CodeRootFor(context.project);
  const fs::path notes_path = NotesPathFor(context.project);
  const std::string catalog_stamp =
      code_root.empty()
          ? ""
          : FileStamp(code_root / zelda3::kProjectSpriteCatalogPath);
  const std::string roster_stamp =
      code_root.empty() ? ""
                        : FileStamp(code_root / zelda3::kProjectNpcRosterPath);
  const std::string quest_stamp =
      code_root.empty()
          ? ""
          : FileStamp(code_root / "Data" / "npcs" / "quest_tracker.json");
  const std::string key = absl::StrCat(
      code_root.string(), "|", notes_path.string(), "|", catalog_stamp, "|",
      roster_stamp, "|", quest_stamp, "|",
      reinterpret_cast<uintptr_t>(context.rom), ":",
      (context.rom && context.rom->is_loaded()) ? context.rom->size() : 0, ":",
      context.session_id);
  if (!entries_.empty() && key == source_key_)
    return;
  source_key_ = key;
  code_root_ = code_root.string();

  directory_problem_.clear();
  entries_ =
      zelda3::LoadSpriteDirectoryForCodeRoot(code_root, &directory_problem_);
  roster_problem_.clear();
  npc_roster_ = zelda3::LoadNpcRosterForCodeRoot(code_root, &roster_problem_);
  quest_context_.Clear();
  if (!code_root.empty()) {
    quest_context_.LoadNpcRosterFile(code_root / zelda3::kProjectNpcRosterPath,
                                     zelda3::kProjectNpcRosterPath);
    quest_context_.LoadQuestTrackerFile(
        code_root / "Data" / "npcs" / "quest_tracker.json",
        "Data/npcs/quest_tracker.json");
  }

  // A fresh state: callbacks still holding the old one keep saving there.
  notes_ = std::make_shared<NotesState>();
  notes_->path = notes_path;
  if (!notes_path.empty()) {
    auto loaded = zelda3::LoadSpriteNotesFile(notes_path);
    if (loaded.ok()) {
      notes_->notes = std::move(*loaded);
    } else {
      notes_->problem = std::string(loaded.status().message());
      notes_->keep_unreadable = true;
    }
  }

  placements_scanned_ = false;
  placements_.clear();
  placement_problem_.clear();
  messages_scanned_ = false;
  message_links_.clear();
}

namespace {

// Saves `state`; a file that failed to parse is copied aside first so a
// save never destroys what was there.
absl::Status SaveNotesState(SpriteDirectoryView::NotesState& state) {
  if (state.path.empty())
    return absl::FailedPreconditionError("Open a project to keep notes");
  if (state.keep_unreadable) {
    std::error_code error;
    if (fs::exists(state.path, error)) {
      fs::copy_file(state.path, fs::path(state.path.string() + ".unreadable"),
                    fs::copy_options::overwrite_existing, error);
      if (error) {
        return absl::InternalError(
            absl::StrCat("Could not keep a copy of the unreadable notes file: ",
                         error.message()));
      }
    }
    state.keep_unreadable = false;
  }
  return zelda3::SaveSpriteNotesFile(state.path, state.notes);
}

}  // namespace

void SpriteDirectoryView::SaveNotes(const SpriteDirectoryContext& context) {
  const auto status = SaveNotesState(*notes_);
  if (status.ok()) {
    notes_->problem.clear();
    return;
  }
  if (context.toasts) {
    context.toasts->Show(
        absl::StrCat("Sprite notes not saved: ", status.message()),
        ToastType::kError, 8.0f);
  }
}

void SpriteDirectoryView::ScanPlacements(
    const SpriteDirectoryContext& context) {
  placements_.clear();
  placement_problem_.clear();
  placements_scanned_ = true;
  if (context.rom == nullptr || !context.rom->is_loaded()) {
    placement_problem_ = "Load a ROM to see where sprites are placed.";
    return;
  }

  const int room_count = zelda3::ResolveRoomCount(context.rom);
  for (int room_id = 0; room_id < room_count; ++room_id) {
    zelda3::Room room = zelda3::LoadRoomHeaderFromRom(context.rom, room_id);
    room.LoadSprites();
    for (const auto& sprite : room.GetSprites()) {
      if (sprite.deleted())
        continue;
      SpritePlacement placement;
      placement.kind = SpritePlacement::Kind::kRoom;
      placement.location = room_id;
      placement.subtype = sprite.subtype();
      AddPlacement(placements_[sprite.id() & 0xFF], placement);
    }
  }

  auto overworld =
      std::make_unique<zelda3::Overworld>(context.rom, context.game_data);
  const auto status = overworld->Load(context.rom);
  if (!status.ok()) {
    placement_problem_ =
        absl::StrCat("Overworld placements skipped: ", status.message());
    return;
  }
  for (int state = 0; state < 3; ++state) {
    const auto* sprites = overworld->mutable_sprites(state);
    if (sprites == nullptr)
      continue;
    for (const auto& sprite : *sprites) {
      if (sprite.deleted())
        continue;
      SpritePlacement placement;
      placement.kind = SpritePlacement::Kind::kOverworld;
      placement.location = sprite.map_id();
      placement.state = state;
      placement.subtype = sprite.subtype();
      AddPlacement(placements_[sprite.id() & 0xFF], placement);
    }
  }
}

void SpriteDirectoryView::ScanMessageLinks() {
  message_links_.clear();
  messages_scanned_ = true;
  if (code_root_.empty())
    return;
  MessageContextIndex index;
  index.AddAsmSources(CollectAsmSources(code_root_));
  for (const auto& ref : index.references()) {
    if (ref.sprite_id < 0 || ref.sprite_id > 0xFF || ref.message_id < 0)
      continue;
    auto& links = message_links_[ref.sprite_id];
    const bool seen = std::any_of(links.begin(), links.end(), [&](auto& l) {
      return l.message_id == ref.message_id;
    });
    if (!seen)
      links.push_back({ref.message_id, ref.Location(), ref.routine});
  }
  for (auto& [id, links] : message_links_) {
    std::sort(links.begin(), links.end(),
              [](auto& a, auto& b) { return a.message_id < b.message_id; });
  }
}

bool SpriteDirectoryView::Matches(
    const zelda3::SpriteDirectoryEntry& entry) const {
  if (status_filter_ > 0 &&
      static_cast<int>(entry.status) != status_filter_ - 1) {
    return false;
  }
  if (only_with_notes_) {
    auto it = notes_->notes.find(entry.id);
    if (it == notes_->notes.end() || it->second.empty())
      return false;
  }
  if (filter_.empty())
    return true;
  const std::string needle = Lower(filter_);
  if (absl::StrContains(Lower(absl::StrFormat("%02x", entry.id)), needle) ||
      absl::StrContains(Lower(entry.vanilla_name), needle) ||
      absl::StrContains(Lower(entry.project_name), needle) ||
      absl::StrContains(Lower(entry.group), needle)) {
    return true;
  }
  for (const auto& variant : entry.variants) {
    if (absl::StrContains(Lower(variant.label), needle))
      return true;
  }
  for (const auto& name : entry.asm_names) {
    if (absl::StrContains(Lower(name), needle))
      return true;
  }
  for (const auto* npc : npc_roster_.NpcsForSprite(entry.id)) {
    if (absl::StrContains(Lower(npc->npc_id), needle) ||
        absl::StrContains(Lower(npc->label), needle) ||
        absl::StrContains(Lower(npc->npc_role), needle) ||
        absl::StrContains(Lower(npc->donor_source), needle) ||
        absl::StrContains(Lower(npc->asset_id), needle) ||
        absl::StrContains(Lower(npc_roster_.TradeStepLabel(npc->trade_step)),
                          needle)) {
      return true;
    }
  }
  for (const auto* quest : quest_context_.QuestsForSprite(entry.id)) {
    if (absl::StrContains(Lower(quest->quest_id), needle) ||
        absl::StrContains(Lower(quest->label), needle) ||
        absl::StrContains(Lower(quest->category), needle)) {
      return true;
    }
    for (const auto& stage : quest->stages) {
      if (absl::StrContains(Lower(stage.label), needle)) {
        return true;
      }
    }
  }
  auto it = notes_->notes.find(entry.id);
  return it != notes_->notes.end() &&
         absl::StrContains(Lower(it->second.note), needle);
}

void SpriteDirectoryView::Draw(const SpriteDirectoryContext& context) {
  Refresh(context);
  DrawToolbar(context);
  ImGui::Separator();

  const float detail_width =
      std::max(320.0f, ImGui::GetContentRegionAvail().x * 0.45f);
  if (ImGui::BeginChild(
          "##sprite_directory_list",
          ImVec2(-detail_width - ImGui::GetStyle().ItemSpacing.x, 0))) {
    DrawTable();
  }
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("##sprite_directory_detail", ImVec2(0, 0),
                        ImGuiChildFlags_Borders)) {
    DrawDetail(context);
  }
  ImGui::EndChild();
}

bool SpriteDirectoryView::ShouldShowHoverDetails() const {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                         ImGui::GetIO().KeyAlt);
}

void SpriteDirectoryView::DrawToolbar(const SpriteDirectoryContext& context) {
  ImGui::SetNextItemWidth(220.0f);
  ImGui::InputTextWithHint("##sprite_directory_filter",
                           tr("Filter: ID, name, label, note"), &filter_);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(130.0f);
  ImGui::Combo("##sprite_directory_status", &status_filter_,
               kStatusFilters.data(), static_cast<int>(kStatusFilters.size()));
  ImGui::SameLine();
  ImGui::Checkbox(tr("With notes"), &only_with_notes_);
  ImGui::SameLine();
  if (ImGui::Button(placements_scanned_ ? ICON_MD_REFRESH
                        " Rescan###scan_placements"
                                        : ICON_MD_SEARCH
                        " Scan placements###scan_placements")) {
    ScanPlacements(context);
    ScanMessageLinks();
  }
  if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("Read every dungeon room and overworld map in the loaded ROM, "
                 "and the project ASM, to list where each sprite appears and "
                 "which messages it shows."));
  }
  ImGui::SameLine();
  const std::string hover_label =
      absl::StrFormat("%s %s##DirectoryHoverDetails", ICON_MD_INFO_OUTLINE,
                      tr("Hover Details"));
  if (gui::ToggleButton(hover_label.c_str(), show_hover_details_)) {
    show_hover_details_ = !show_hover_details_;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", show_hover_details_
                                ? tr("Hover details: ON (click to hide)")
                                : tr("Hover details: OFF (hold Alt to peek)"));
  }

  int counts[3] = {0, 0, 0};
  for (const auto& entry : entries_)
    ++counts[static_cast<int>(entry.status)];
  ImGui::TextDisabled("%s", absl::StrFormat("%d vanilla, %d overridden, %d new",
                                            counts[0], counts[1], counts[2])
                                .c_str());
  if (!directory_problem_.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_WARNING " %s",
                       directory_problem_.c_str());
  }
  if (!roster_problem_.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_WARNING " %s",
                       roster_problem_.c_str());
  }
  if (!notes_->problem.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_WARNING " %s: %s. %s",
                       tr("Sprite notes unreadable"), notes_->problem.c_str(),
                       tr("The next save keeps a .unreadable copy."));
  }
  if (!placement_problem_.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_WARNING " %s",
                       placement_problem_.c_str());
  }
}

void SpriteDirectoryView::DrawTable() {
  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
      ImGuiTableFlags_SizingStretchProp;
  if (!ImGui::BeginTable("##sprite_directory_table", 6, kFlags))
    return;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "id").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, 36.0f);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Name"), "name").c_str(),
                          ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, 80.0f);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Placed"), "placed").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, 52.0f);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Msgs"), "messages").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, 40.0f);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Notes"), "notes").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, 44.0f);
  ImGui::TableHeadersRow();

  for (const auto& entry : entries_) {
    if (!Matches(entry))
      continue;
    ImGui::PushID(entry.id);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    const std::string id_text = absl::StrFormat("$%02X", entry.id);
    if (ImGui::Selectable(id_text.c_str(), selected_ == entry.id,
                          ImGuiSelectableFlags_SpanAllColumns)) {
      selected_ = entry.id;
    }
    if (scroll_to_selection_ && selected_ == entry.id) {
      ImGui::SetScrollHereY(0.25f);
      scroll_to_selection_ = false;
    }
    ImGui::TableNextColumn();
    const std::string name = entry.DisplayName();
    if (entry.variants.size() > 1) {
      ImGui::Text("%s  (%zu variants)", name.c_str(), entry.variants.size());
    } else {
      ImGui::TextUnformatted(name.c_str());
    }
    ImGui::TableNextColumn();
    ImGui::TextColored(StatusColor(entry.status), "%s",
                       zelda3::SpriteIdStatusName(entry.status));
    ImGui::TableNextColumn();
    if (placements_scanned_) {
      int total = 0;
      if (auto it = placements_.find(entry.id); it != placements_.end()) {
        for (const auto& placement : it->second)
          total += placement.count;
      }
      if (total > 0)
        ImGui::Text("%d", total);
      else
        ImGui::TextDisabled("0");
    } else {
      ImGui::TextDisabled("-");
    }
    ImGui::TableNextColumn();
    if (messages_scanned_) {
      auto it = message_links_.find(entry.id);
      const size_t count = it == message_links_.end() ? 0 : it->second.size();
      if (count > 0)
        ImGui::Text("%zu", count);
      else
        ImGui::TextDisabled("0");
    } else {
      ImGui::TextDisabled("-");
    }
    ImGui::TableNextColumn();
    if (auto it = notes_->notes.find(entry.id);
        it != notes_->notes.end() && !it->second.empty()) {
      if (it->second.ideas.empty())
        ImGui::TextUnformatted(ICON_MD_NOTES);
      else
        ImGui::Text(ICON_MD_LIGHTBULB "%zu", it->second.ideas.size());
    }
    ImGui::PopID();
  }
  ImGui::EndTable();
}

void SpriteDirectoryView::DrawDetail(const SpriteDirectoryContext& context) {
  const auto found =
      std::find_if(entries_.begin(), entries_.end(),
                   [this](const auto& e) { return e.id == selected_; });
  if (found == entries_.end()) {
    ImGui::TextDisabled("%s", tr("Select a sprite to see its details, notes "
                                 "and dialogue ideas."));
    return;
  }
  const auto& entry = *found;
  ImGui::Text("$%02X  %s", entry.id, entry.DisplayName().c_str());
  ImGui::SameLine();
  ImGui::TextColored(StatusColor(entry.status), "[%s]",
                     zelda3::SpriteIdStatusName(entry.status));
  if (entry.status != zelda3::SpriteIdStatus::kVanilla) {
    ImGui::TextDisabled("%s %s", tr("Vanilla:"),
                        entry.vanilla_name.empty()
                            ? tr("(unused ID)")
                            : entry.vanilla_name.c_str());
  }
  if (!entry.group.empty())
    ImGui::TextDisabled("%s %s", tr("Group:"), entry.group.c_str());
  for (const auto& path : entry.source_paths)
    ImGui::BulletText("%s", path.c_str());

  if (!entry.variants.empty() &&
      ImGui::CollapsingHeader(
          absl::StrFormat("%s (%zu)###variants", tr("Variants"),
                          entry.variants.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    for (const auto& variant : entry.variants) {
      ImGui::BulletText("$%02X.%02X  %s", entry.id, variant.subtype & 0xFF,
                        variant.label.c_str());
      ImGui::Indent();
      if (!variant.subtype_const.empty())
        ImGui::TextDisabled("%s", variant.subtype_const.c_str());
      if (!variant.world_scope.empty() || !variant.room_scope.empty()) {
        ImGui::TextDisabled("%s %s / %s", tr("Scope:"),
                            variant.world_scope.c_str(),
                            variant.room_scope.c_str());
      }
      if (!variant.placement_notes.empty())
        ImGui::TextWrapped("%s", variant.placement_notes.c_str());
      if (!variant.notes.empty())
        ImGui::TextWrapped("%s", variant.notes.c_str());
      ImGui::Unindent();
    }
  }

  DrawNpcRosterSection(entry.id, context);
  DrawLinkedQuestsSection(entry.id, context);
  DrawPlacements(entry.id, context);

  if (ImGui::CollapsingHeader(tr("Note"), ImGuiTreeNodeFlags_DefaultOpen)) {
    const bool can_save = !notes_->path.empty();
    if (!can_save) {
      ImGui::TextDisabled("%s", tr("Open a project to keep notes."));
    } else {
      // Edit a copy so an untouched sprite does not gain an empty entry.
      std::string note;
      if (auto it = notes_->notes.find(entry.id); it != notes_->notes.end())
        note = it->second.note;
      ImGui::InputTextMultiline("##sprite_note", &note,
                                ImVec2(-1, ImGui::GetTextLineHeight() * 4));
      if (ImGui::IsItemEdited())
        notes_->notes[entry.id].note = note;
      if (ImGui::IsItemDeactivatedAfterEdit())
        SaveNotes(context);
      ImGui::TextDisabled("%s", notes_->path.string().c_str());
    }
  }

  DrawIdeas(entry.id, context);
}

void SpriteDirectoryView::DrawNpcRosterSection(
    int sprite_id, const SpriteDirectoryContext& context) {
  const auto npcs = npc_roster_.NpcsForSprite(sprite_id);
  if (npcs.empty())
    return;
  if (!ImGui::CollapsingHeader(absl::StrFormat("%s (%zu)###npc_roster",
                                               tr("NPC Roster"), npcs.size())
                                   .c_str(),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  for (const auto* npc : npcs) {
    ImGui::PushID(npc);
    const char* state = npc->active ? "[Active]" : "[Catalog]";
    const std::string title =
        npc->label.empty()
            ? npc->npc_id
            : absl::StrFormat("%s (%s)", npc->label, npc->npc_id);
    if (npc->subtype >= 0) {
      ImGui::BulletText("%s $%02X.%02X  %s", state, sprite_id, npc->subtype,
                        title.c_str());
    } else {
      ImGui::BulletText("%s (unassigned)  %s", state, title.c_str());
    }
    ImGui::Indent();
    if (!npc->subtype_const.empty()) {
      ImGui::TextDisabled("%s", npc->subtype_const.c_str());
    }
    if (!npc->npc_role.empty() || npc->trade_step >= 0 ||
        npc->trade_give_step >= 0) {
      std::string meta;
      if (!npc->npc_role.empty()) {
        absl::StrAppend(&meta, "Role: ", npc->npc_role);
      }
      if (npc->trade_step >= 0) {
        const std::string step_label =
            npc_roster_.TradeStepLabel(npc->trade_step);
        if (!meta.empty())
          meta += "  |  ";
        absl::StrAppendFormat(&meta, "Trade req: $%02X", npc->trade_step);
        if (!step_label.empty())
          absl::StrAppend(&meta, " (", step_label, ")");
      }
      if (npc->trade_give_step >= 0) {
        const std::string give_label =
            npc_roster_.TradeStepLabel(npc->trade_give_step);
        if (!meta.empty())
          meta += "  |  ";
        absl::StrAppendFormat(&meta, "Gives: $%02X", npc->trade_give_step);
        if (!give_label.empty())
          absl::StrAppend(&meta, " (", give_label, ")");
      }
      ImGui::TextUnformatted(meta.c_str());
    }
    if (!npc->asset_id.empty() || !npc->editable_png.empty() ||
        !npc->bank.empty()) {
      const std::string bank_suffix = npc->bank.empty()
                                          ? std::string{}
                                          : absl::StrCat("  Bank ", npc->bank);
      ImGui::TextDisabled(
          "Asset: %s  PNG: %s%s",
          npc->asset_id.empty() ? "-" : npc->asset_id.c_str(),
          npc->editable_png.empty() ? "-" : npc->editable_png.c_str(),
          bank_suffix.c_str());
    }
    if (!npc->donor_source.empty() || npc->width_px > 0 || npc->oam_slots > 0) {
      ImGui::TextDisabled(
          "Donor: %s  (%dx%d px, %d OAM)",
          npc->donor_source.empty() ? "-" : npc->donor_source.c_str(),
          npc->width_px, npc->height_px, npc->oam_slots);
    }
    if (!npc->message_ids.empty()) {
      ImGui::TextDisabled("%s", tr("Messages:"));
      for (size_t i = 0; i < npc->message_ids.size(); ++i) {
        const int id = npc->message_ids[i];
        if (!ShouldWrapInlineButton("Open $FFFF")) {
          ImGui::SameLine(0.0f, 4.0f);
        }
        const std::string btn =
            absl::StrFormat("Open $%04X##npc_msg_%zu", id & 0xFFFF, i);
        if (ImGui::SmallButton(btn.c_str())) {
          PublishEvent(
              JumpToMessageRequestEvent::Create(id, context.session_id));
        }
      }
    }
    for (size_t s = 0; s < npc->schedule.size(); ++s) {
      const auto& slot = npc->schedule[s];
      ImGui::PushID(static_cast<int>(s));
      if (const auto area = ParseHexAreaId(slot.area)) {
        const std::string map_btn =
            absl::StrFormat("Map $%02X##sched_map", *area & 0xFF);
        if (ImGui::SmallButton(map_btn.c_str())) {
          PublishEvent(
              JumpToMapRequestEvent::Create(*area, context.session_id));
        }
        if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
          const std::string area_name = zelda3::GetOverworldMapLabel(*area);
          ImGui::SetTooltip("Jump to Overworld Map $%02X%s%s", *area & 0xFF,
                            area_name.empty() ? "" : " ", area_name.c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled(
            "%02d-%02d (%s,%s) dir=%d flags=%s", slot.start_hour, slot.end_hour,
            slot.x.c_str(), slot.y.c_str(), slot.facing,
            slot.flags_req.empty() ? "0" : slot.flags_req.c_str());
      } else {
        ImGui::TextDisabled(
            "Schedule: area %s %02d-%02d (%s,%s) dir=%d flags=%s",
            slot.area.c_str(), slot.start_hour, slot.end_hour, slot.x.c_str(),
            slot.y.c_str(), slot.facing,
            slot.flags_req.empty() ? "0" : slot.flags_req.c_str());
      }
      ImGui::PopID();
    }
    if (!npc->notes.empty()) {
      ImGui::TextWrapped("%s", npc->notes.c_str());
    }
    ImGui::Unindent();
    ImGui::PopID();
  }
}

void SpriteDirectoryView::DrawLinkedQuestsSection(
    int sprite_id, const SpriteDirectoryContext& context) {
  const auto quests = quest_context_.QuestsForSprite(sprite_id);
  if (quests.empty()) {
    return;
  }
  if (!ImGui::CollapsingHeader(
          absl::StrFormat("%s (%zu)###linked_quests", tr("Linked Quests"),
                          quests.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  int requested_sprite_select = -1;
  ImGui::PushID(source_key_.c_str());
  ImGui::PushID(sprite_id);
  for (const auto* linked : quests) {
    const QuestSummary& quest = *linked;
    ImGui::PushID(quest.quest_id.c_str());
    const std::string title =
        quest.label.empty() ? quest.quest_id : quest.label;
    ImGui::BulletText("%s", title.c_str());
    if (!quest.category.empty() || !quest.status.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled(
          "[%s%s%s]", quest.category.c_str(),
          (!quest.category.empty() && !quest.status.empty()) ? "/" : "",
          quest.status.c_str());
    }
    ImGui::Indent();
    if (!quest.sram_symbol.empty() || !quest.sram_address.empty()) {
      ImGui::TextDisabled("SRAM: %s %s %s", quest.sram_symbol.c_str(),
                          quest.sram_address.c_str(), quest.bitmask.c_str());
    }
    const int count = static_cast<int>(quest.stages.size());
    const auto first = std::find_if(quest.stages.begin(), quest.stages.end(),
                                    [sprite_id](const auto& stage) {
                                      return stage.sprite_id == sprite_id;
                                    });
    if (count && ImGui::TreeNode(tr("Stage preview"))) {
      const int initial = first == quest.stages.end()
                              ? 0
                              : static_cast<int>(first - quest.stages.begin());
      const std::array<ImGuiID, 2> keys = {ImGui::GetID("stage_a"),
                                           ImGui::GetID("stage_b")};
      auto* storage = ImGui::GetStateStorage();
      std::array<int, 2> selected = {
          std::clamp(storage->GetInt(keys[0], initial), 0, count - 1),
          std::clamp(storage->GetInt(keys[1], initial + 1 < count
                                                  ? initial + 1
                                                  : std::max(0, initial - 1)),
                     0, count - 1)};
      if (count > 1 && selected[0] == selected[1]) {
        selected[1] = (selected[0] + 1) % count;
      }
      if (count > 1) {
        ImGui::TextDisabled("%d %s", count, tr("stages"));
        ImGui::SameLine();
        if (gui::CenteredIconButton(ICON_MD_SWAP_HORIZ "##swap_stages",
                                    ImGui::GetFrameHeight())) {
          std::swap(selected[0], selected[1]);
        }
        if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s", tr("Swap Stage A and Stage B"));
        }
        if (first != quest.stages.end() && selected[0] != initial) {
          ImGui::SameLine();
          if (ImGui::SmallButton(tr("Focus sprite stage"))) {
            const int prev = selected[0];
            selected[0] = initial;
            if (selected[1] == selected[0])
              selected[1] = prev;
          }
        }
      }
      const int columns =
          count > 1 && ImGui::GetContentRegionAvail().x > 380.0f ? 2 : 1;
      if (ImGui::BeginTable(
              "stage_comparison", columns,
              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersInnerV)) {
        for (int side = 0; side < std::min(count, 2); ++side) {
          ImGui::TableNextColumn();
          ImGui::PushID(side);
          if (count > 1) {
            ImGui::TextDisabled("%s",
                                side == 0 ? tr("Stage A") : tr("Stage B"));
            const int old = selected[side];
            int next = old;
            ImGui::BeginDisabled(old <= 0);
            if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##prev_stage",
                                        ImGui::GetFrameHeight()) &&
                old > 0) {
              next = old - 1;
            }
            ImGui::EndDisabled();
            if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
              ImGui::SetTooltip("%s", tr("Previous stage"));
            }
            ImGui::SameLine(0.0f, 2.0f);
            ImGui::BeginDisabled(old + 1 >= count);
            if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##next_stage",
                                        ImGui::GetFrameHeight()) &&
                old + 1 < count) {
              next = old + 1;
            }
            ImGui::EndDisabled();
            if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
              ImGui::SetTooltip("%s", tr("Next stage"));
            }
            ImGui::SameLine(0.0f, 4.0f);
            const int picked = DrawStageSelector(quest.stages, old);
            if (picked != old)
              next = picked;
            if (next != old) {
              selected[side] = next;
              if (selected[side] == selected[1 - side])
                selected[1 - side] = old;
            }
          } else {
            ImGui::TextWrapped("%s",
                               QuestStageName(quest.stages[0], 0).c_str());
          }
          const auto& stage = quest.stages[selected[side]];
          const QuestStageSummary* compare_other =
              count > 1 ? &quest.stages[selected[1 - side]] : nullptr;
          DrawStageDetails(stage, npc_roster_, context, sprite_id,
                           compare_other, ShouldShowHoverDetails(),
                           &requested_sprite_select);
          ImGui::PopID();
        }
        ImGui::EndTable();
        for (int side = 0; side < 2; ++side)
          storage->SetInt(keys[side], selected[side]);
      }
      ImGui::TreePop();
    } else {
      for (const auto& stage : quest.stages) {
        if (first != quest.stages.end() && stage.sprite_id != sprite_id)
          continue;
        ImGui::PushID(&stage);
        ImGui::TextWrapped("%s", stage.label.empty() ? stage.stage_id.c_str()
                                                     : stage.label.c_str());
        if (!stage.sram_bit_const.empty()) {
          ImGui::SameLine();
          ImGui::TextDisabled("%s", stage.sram_bit_const.c_str());
        }
        bool has_link = DrawStageLocation(stage, context.session_id, false);
        for (size_t i = 0; i < stage.message_ids.size(); ++i) {
          const int id = stage.message_ids[i];
          ImGui::PushID(static_cast<int>(i));
          if (has_link && !ShouldWrapInlineButton("Open $FFFF"))
            ImGui::SameLine();
          DrawStageMessageLink(id, context.session_id);
          has_link = true;
          ImGui::PopID();
        }
        ImGui::PopID();
      }
    }
    ImGui::Unindent();
    ImGui::PopID();
  }
  ImGui::PopID();
  ImGui::PopID();
  if (requested_sprite_select >= 0) {
    Select(requested_sprite_select);
  }
}

void SpriteDirectoryView::DrawPlacements(
    int sprite_id, const SpriteDirectoryContext& context) {
  if (!ImGui::CollapsingHeader(tr("Where it appears"),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (!placements_scanned_) {
    ImGui::TextDisabled("%s",
                        tr("Press Scan placements to list rooms, maps and "
                           "messages."));
    return;
  }
  const auto it = placements_.find(sprite_id);
  if (it == placements_.end() || it->second.empty()) {
    ImGui::TextDisabled("%s", tr("Not placed in any room or overworld map."));
  } else {
    for (const auto& placement : it->second) {
      std::string btn_label;
      std::string suffix;
      if (placement.kind == SpritePlacement::Kind::kRoom) {
        btn_label = absl::StrFormat("Room $%03X", placement.location & 0xFFF);
        const std::string room_name = zelda3::GetRoomLabel(placement.location);
        if (!room_name.empty()) {
          suffix = room_name;
        }
      } else {
        btn_label = absl::StrFormat("Map $%02X", placement.location & 0xFF);
        suffix = absl::StrFormat("(%s)", OverworldStateName(placement.state));
        const std::string area_name =
            zelda3::GetOverworldMapLabel(placement.location);
        if (!area_name.empty()) {
          absl::StrAppend(&suffix, " ", area_name);
        }
      }
      if (placement.subtype != 0)
        absl::StrAppendFormat(&suffix, "  sub %d", placement.subtype);
      if (placement.count > 1)
        absl::StrAppendFormat(&suffix, "  x%d", placement.count);
      ImGui::PushID(&placement);
      if (ImGui::SmallButton(btn_label.c_str())) {
        if (placement.kind == SpritePlacement::Kind::kRoom) {
          PublishEvent(JumpToRoomRequestEvent::Create(placement.location,
                                                      context.session_id));
        } else {
          PublishEvent(JumpToMapRequestEvent::Create(placement.location,
                                                     context.session_id));
        }
      }
      if (!suffix.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", suffix.c_str());
      }
      ImGui::PopID();
    }
  }

  const auto links = message_links_.find(sprite_id);
  if (links != message_links_.end() && !links->second.empty()) {
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Messages in its code:"));
    for (const auto& link : links->second) {
      ImGui::PushID(&link);
      if (ImGui::SmallButton(
              absl::StrFormat("$%04X", link.message_id & 0xFFFF).c_str())) {
        PublishEvent(JumpToMessageRequestEvent::Create(link.message_id,
                                                       context.session_id));
      }
      ImGui::SameLine();
      ImGui::TextDisabled("%s  %s", link.routine.c_str(),
                          link.location.c_str());
      ImGui::PopID();
    }
  }
}

void SpriteDirectoryView::DrawIdeas(int sprite_id,
                                    const SpriteDirectoryContext& context) {
  auto it = notes_->notes.find(sprite_id);
  const size_t count = it == notes_->notes.end() ? 0 : it->second.ideas.size();
  if (!ImGui::CollapsingHeader(
          absl::StrFormat("%s (%zu)###ideas", tr("Dialogue ideas"), count)
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (notes_->path.empty()) {
    ImGui::TextDisabled("%s", tr("Open a project to keep ideas."));
    return;
  }
  ImGui::TextDisabled("%s", tr("Hint NPC or small quest ideas for this "
                               "sprite. Draft dialogue opens a new message "
                               "with this sprite as the speaker."));

  bool commit = false;
  int remove_index = -1;
  if (it != notes_->notes.end()) {
    auto& ideas = it->second.ideas;
    for (size_t i = 0; i < ideas.size(); ++i) {
      auto& idea = ideas[i];
      ImGui::PushID(static_cast<int>(i));
      ImGui::Separator();
      ImGui::SetNextItemWidth(150.0f);
      if (ImGui::BeginCombo("##kind", zelda3::SpriteIdeaKindLabel(idea.kind))) {
        for (const auto option : kIdeaKinds) {
          if (ImGui::Selectable(zelda3::SpriteIdeaKindLabel(option),
                                idea.kind == option)) {
            idea.kind = option;
            commit = true;
          }
        }
        ImGui::EndCombo();
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##title", tr("Title"), &idea.title);
      commit |= ImGui::IsItemDeactivatedAfterEdit();
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextMultiline("##text", &idea.text,
                                ImVec2(-1, ImGui::GetTextLineHeight() * 3));
      commit |= ImGui::IsItemDeactivatedAfterEdit();
      ImGui::SetNextItemWidth(160.0f);
      ImGui::InputTextWithHint("##author", tr("Author"), &idea.author);
      if (ImGui::IsItemDeactivatedAfterEdit()) {
        commit = true;
        last_author_ = idea.author;
      }
      ImGui::SameLine();
      if (idea.message_id >= 0) {
        if (ImGui::Button(absl::StrFormat(ICON_MD_CHAT " Open $%04X",
                                          idea.message_id & 0xFFFF)
                              .c_str())) {
          PublishEvent(JumpToMessageRequestEvent::Create(idea.message_id,
                                                         context.session_id));
        }
      } else if (ImGui::Button(ICON_MD_ADD_COMMENT " Draft dialogue")) {
        DraftDialogue(sprite_id, i, context);
      }
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_DELETE "##remove_idea_btn",
                                  ImGui::GetFrameHeight()))
        ImGui::OpenPopup("##remove_idea");
      if (ShouldShowHoverDetails() && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Remove this idea"));
      if (ImGui::BeginPopup("##remove_idea")) {
        ImGui::TextUnformatted(tr("Remove this idea from sprite_notes.json?"));
        if (idea.message_id >= 0) {
          ImGui::TextDisabled("%s", tr("Its drafted message stays."));
        }
        if (ImGui::Button(tr("Remove"))) {
          remove_index = static_cast<int>(i);
          ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel")))
          ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
      }
      ImGui::PopID();
    }
    if (remove_index >= 0) {
      ideas.erase(ideas.begin() + remove_index);
      commit = true;
    }
  }

  ImGui::Spacing();
  if (ImGui::Button(ICON_MD_LIGHTBULB " Add idea")) {
    zelda3::SpriteIdea idea;
    idea.kind = zelda3::SpriteIdeaKind::kHintNpc;
    idea.author = last_author_;
    notes_->notes[sprite_id].ideas.push_back(std::move(idea));
    commit = true;
  }
  if (commit)
    SaveNotes(context);
}

void SpriteDirectoryView::DraftDialogue(int sprite_id, size_t idea_index,
                                        const SpriteDirectoryContext& context) {
  auto it = notes_->notes.find(sprite_id);
  if (it == notes_->notes.end() || idea_index >= it->second.ideas.size())
    return;
  // Save first so the idea exists on disk before the message links to it.
  SaveNotes(context);
  const auto& idea = it->second.ideas[idea_index];

  CreateMessageRequestEvent request;
  request.sprite_id = sprite_id;
  request.purpose = zelda3::SpriteIdeaKindLabel(idea.kind);
  request.text = idea.text;
  request.note = idea.title;
  request.author = idea.author;
  request.session_id = context.session_id;
  std::weak_ptr<NotesState> weak = notes_;
  ToastManager* toasts = context.toasts;
  const std::string title = idea.title;
  request.on_created = [weak, sprite_id, idea_index, title,
                        toasts](int message_id) {
    auto state = weak.lock();
    if (!state)
      return;
    auto found = state->notes.find(sprite_id);
    if (found == state->notes.end())
      return;
    auto& ideas = found->second.ideas;
    // Match by index, then by title if the list changed meanwhile.
    zelda3::SpriteIdea* target = nullptr;
    if (idea_index < ideas.size() && ideas[idea_index].title == title)
      target = &ideas[idea_index];
    for (size_t i = 0; target == nullptr && i < ideas.size(); ++i) {
      if (ideas[i].title == title && ideas[i].message_id < 0)
        target = &ideas[i];
    }
    if (target == nullptr)
      return;
    target->message_id = message_id;
    const auto status = SaveNotesState(*state);
    if (!status.ok() && toasts) {
      toasts->Show(absl::StrCat("Message linked but sprite notes not saved: ",
                                status.message()),
                   ToastType::kWarning, 8.0f);
    }
  };
  PublishEvent(std::move(request));
}

}  // namespace yaze::editor
