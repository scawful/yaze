// Sprite Directory: one list of every sprite ID with its project metadata,
// placements, message links, notes and dialogue ideas, capability/subtype
// inspector, 24h schedule scrubber, vanilla ROM stats editor, OAM re-slicer,
// Talk-NPC wizard, and read-only ASM state graph.

#include "app/editor/sprite/sprite_directory_view.h"

#include <algorithm>
#include <array>
#include <cmath>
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
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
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

std::string SpriteDirectoryView::SelectedDisplayName() const {
  if (selected_ >= 0 && static_cast<size_t>(selected_) < entries_.size() &&
      entries_[static_cast<size_t>(selected_)].id == selected_) {
    return entries_[static_cast<size_t>(selected_)].DisplayName();
  }
  if (selected_ < 0 || selected_ > 255) {
    return {};
  }
  return zelda3::ResolveSpriteName(static_cast<uint16_t>(selected_));
}

const char* SpriteDirectoryView::SelectedNameSource() const {
  if (selected_ >= 0 && static_cast<size_t>(selected_) < entries_.size() &&
      entries_[static_cast<size_t>(selected_)].id == selected_) {
    return entries_[static_cast<size_t>(selected_)].project_name.empty()
               ? "directory"
               : "project";
  }
  return "vanilla";
}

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

ImU32 ThemeColorU32(const gui::Color& color, float alpha = -1.0f) {
  ImVec4 v = gui::ConvertColorToImVec4(color);
  if (alpha >= 0.0f) {
    v.w = alpha;
  }
  return ImGui::GetColorU32(v);
}

std::string FormatDialoguePreview(
    const std::function<std::string_view(int)>& dialogue_text, int id,
    size_t max_chars = 160) {
  if (!dialogue_text) {
    return {};
  }
  const std::string_view text = dialogue_text(id);
  if (text.empty()) {
    return {};
  }
  const size_t page_end = text.find("[K]");
  std::string preview = MessageListPreview(text.substr(0, page_end), max_chars);
  if (preview.empty()) {
    preview = MessageListPreview(text, max_chars);
  } else if (page_end != std::string_view::npos && page_end + 3 < text.size() &&
             !preview.empty() && absl::ascii_isalnum(preview.back())) {
    preview += "...";
  }
  return preview;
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

// Sprite ASM source root when explicitly configured, else code root.
fs::path SpriteSourceRootFor(const project::YazeProject* project,
                             const fs::path& code_root) {
  if (project != nullptr && !project->sprite_source_root.empty()) {
    std::error_code error;
    const fs::path folder(
        project->GetAbsolutePath(project->sprite_source_root));
    if (fs::is_directory(folder, error)) {
      return folder;
    }
  }
  return code_root;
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
    gui::IdScope msg_scope(static_cast<int>(i));
    DrawStageMessageLink(id, context.session_id);
    const std::string preview =
        FormatDialoguePreview(context.dialogue_text, id, 192);
    if (!preview.empty())
      ImGui::TextWrapped("%s", preview.c_str());
  }
}

std::optional<int> ParseHexAreaId(std::string_view raw) {
  const int parsed = zelda3::ParseScheduleAreaId(raw);
  return parsed >= 0 ? std::optional<int>(parsed) : std::nullopt;
}

gui::ButtonType CapabilityBadgeType(std::string_view label) {
  if (label == "Talk NPC" || label == "Scheduled") {
    return gui::ButtonType::Success;
  }
  if (label == "Combat/Damage") {
    return gui::ButtonType::Error;
  }
  if (label == "Blocks Player" || label == "Multi-Subtype") {
    return gui::ButtonType::Warning;
  }
  if (label == "JumpTable FSM" || label == "DrawMultiple OAM" ||
      label == "Movable") {
    return gui::ButtonType::Info;
  }
  return gui::ButtonType::Default;
}

}  // namespace

SpriteDirectoryView::SpriteDirectoryView()
    : notes_(std::make_shared<NotesState>()) {
  oam_plan_ = zelda3::BuildOamFootprintPlan(oam_spec_);
  oam_plan_initialized_ = true;
}

void SpriteDirectoryView::Refresh(const SpriteDirectoryContext& context) {
  if (context.session_id == std::numeric_limits<size_t>::max()) {
    source_key_.clear();
    code_root_.clear();
    asm_source_root_.clear();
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
    cached_cap_sprite_id_ = -1;
    cached_cap_key_.clear();
    cached_capabilities_ = {};
    cached_graph_sprite_id_ = -1;
    cached_graph_key_.clear();
    cached_state_graph_ = {};
    rom_props_sprite_id_ = -1;
    rom_props_key_.clear();
    rom_props_loaded_ok_ = false;
    rom_props_error_.clear();
    return;
  }

  const fs::path code_root = CodeRootFor(context.project);
  const fs::path asm_root = SpriteSourceRootFor(context.project, code_root);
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
      code_root.string(), "|", asm_root.string(), "|", notes_path.string(), "|",
      catalog_stamp, "|", roster_stamp, "|", quest_stamp, "|",
      reinterpret_cast<uintptr_t>(context.rom), ":",
      (context.rom && context.rom->is_loaded()) ? context.rom->size() : 0, ":",
      context.session_id);
  if (!entries_.empty() && key == source_key_)
    return;
  source_key_ = key;
  code_root_ = code_root.string();
  asm_source_root_ = asm_root.string();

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
  cached_cap_sprite_id_ = -1;
  cached_cap_key_.clear();
  cached_graph_sprite_id_ = -1;
  cached_graph_key_.clear();
  rom_props_sprite_id_ = -1;
  rom_props_key_.clear();
}

void SpriteDirectoryView::EnsureCapabilitiesCached(
    const zelda3::SpriteDirectoryEntry& entry) {
  if (cached_cap_sprite_id_ == entry.id && cached_cap_key_ == source_key_) {
    return;
  }
  cached_cap_sprite_id_ = entry.id;
  cached_cap_key_ = source_key_;
  cached_capabilities_ = zelda3::InspectSpriteCapabilities(
      entry, fs::path(asm_source_root_), &npc_roster_);
}

void SpriteDirectoryView::EnsureStateGraphCached(
    const zelda3::SpriteDirectoryEntry& entry) {
  if (cached_graph_sprite_id_ == entry.id && cached_graph_key_ == source_key_) {
    return;
  }
  cached_graph_sprite_id_ = entry.id;
  cached_graph_key_ = source_key_;
  cached_state_graph_ =
      zelda3::LoadSpriteStateGraphForEntry(entry, fs::path(asm_source_root_));
  selected_graph_state_ = cached_state_graph_.nodes.empty()
                              ? -1
                              : cached_state_graph_.nodes.front().state_index;
  state_graph_scroll_x_ = 0.0f;
  state_graph_scroll_y_ = 0.0f;
}

void SpriteDirectoryView::EnsureRomPropsLoaded(
    int sprite_id, const SpriteDirectoryContext& context) {
  const std::string key = absl::StrCat(
      reinterpret_cast<uintptr_t>(context.rom), ":",
      (context.rom && context.rom->is_loaded()) ? context.rom->size() : 0, ":",
      sprite_id);
  if (rom_props_sprite_id_ == sprite_id && rom_props_key_ == key) {
    return;
  }
  rom_props_sprite_id_ = sprite_id;
  rom_props_key_ = key;
  rom_props_status_msg_.clear();
  rom_props_status_error_ = false;

  if (context.rom == nullptr || !context.rom->is_loaded()) {
    rom_props_loaded_ok_ = false;
    rom_props_error_ =
        tr("Load a ROM to inspect and edit vanilla sprite "
           "properties ($00-$F2).");
    return;
  }
  if (sprite_id < 0 || sprite_id > zelda3::kMaxVanillaSpritePropertyId) {
    rom_props_loaded_ok_ = false;
    rom_props_error_ = absl::StrFormat(
        "Sprite ID $%02X is outside the vanilla ROM property tables ($00-$F2).",
        sprite_id & 0xFF);
    return;
  }
  auto loaded = zelda3::ReadSpriteRomProperties(
      *context.rom, static_cast<uint8_t>(sprite_id));
  if (!loaded.ok()) {
    rom_props_loaded_ok_ = false;
    rom_props_error_ = std::string(loaded.status().message());
    return;
  }
  rom_props_loaded_ = *loaded;
  rom_props_edit_ = *loaded;
  rom_props_loaded_ok_ = true;
  rom_props_error_.clear();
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
  const fs::path scan_root =
      !code_root_.empty() ? fs::path(code_root_) : fs::path(asm_source_root_);
  if (scan_root.empty())
    return;
  MessageContextIndex index;
  index.AddAsmSources(CollectAsmSources(scan_root));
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
  gui::AutoWidgetScope scope("Sprite/Directory");
  Refresh(context);
  DrawToolbar(context);
  ImGui::Separator();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  if (avail.x >= 680.0f) {
    const float detail_width = std::max(320.0f, avail.x * 0.50f);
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
  } else {
    const float list_height = std::max(140.0f, avail.y * 0.36f);
    if (ImGui::BeginChild("##sprite_directory_list", ImVec2(0, list_height))) {
      DrawTable();
    }
    ImGui::EndChild();
    if (ImGui::BeginChild("##sprite_directory_detail", ImVec2(0, 0),
                          ImGuiChildFlags_Borders)) {
      DrawDetail(context);
    }
    ImGui::EndChild();
  }
}

bool SpriteDirectoryView::ShouldShowHoverDetails() const {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                         ImGui::GetIO().KeyAlt);
}

size_t SpriteDirectoryView::MatchingEntryCount() const {
  size_t count = 0;
  for (const auto& entry : entries_) {
    if (Matches(entry)) {
      ++count;
    }
  }
  return count;
}

void SpriteDirectoryView::DrawToolbar(const SpriteDirectoryContext& context) {
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 14.0f));
  if (focus_search_) {
    ImGui::SetKeyboardFocusHere();
    focus_search_ = false;
  }
  ImGui::InputTextWithHint("##sprite_directory_filter",
                           tr("Filter: ID, name, label, note"), &filter_);
  if (!filter_.empty() && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    filter_.clear();
  }
  if (HasActiveFilters()) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLOSE "##clear_sprite_filters")) {
      ClearFilters();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Clear all directory filters"));
    }
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 8.5f));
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
  size_t matched = 0;
  for (const auto& entry : entries_) {
    ++counts[static_cast<int>(entry.status)];
    if (Matches(entry)) {
      ++matched;
    }
  }
  {
    gui::ScopedTabularFont tabular;
    if (HasActiveFilters()) {
      ImGui::TextDisabled(
          "%s", absl::StrFormat("Showing %zu / %zu · %d vanilla, %d "
                                "overridden, %d new",
                                matched, entries_.size(), counts[0], counts[1],
                                counts[2])
                    .c_str());
    } else {
      ImGui::TextDisabled(
          "%s", absl::StrFormat("%d vanilla, %d overridden, %d new", counts[0],
                                counts[1], counts[2])
                    .c_str());
    }
  }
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
  std::vector<const zelda3::SpriteDirectoryEntry*> visible;
  visible.reserve(entries_.size());
  int selected_row = -1;
  for (const auto& entry : entries_) {
    if (!Matches(entry))
      continue;
    if (entry.id == selected_) {
      selected_row = static_cast<int>(visible.size());
    }
    visible.push_back(&entry);
  }

  if (visible.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_SEARCH_OFF;
    empty.title = tr("No matching sprites");
    empty.detail = HasActiveFilters()
                       ? tr("No sprites match the active filters. Clear "
                            "filters to show all entries.")
                       : tr("No sprite directory entries loaded.");
    if (HasActiveFilters()) {
      empty.action_label = ICON_MD_CLOSE " Clear filter";
      empty.on_action = [this]() {
        ClearFilters();
      };
    }
    gui::DrawEmptyState(empty);
    return;
  }

  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
      ImGuiTableFlags_SizingStretchProp;
  if (!ImGui::BeginTable("##sprite_directory_table", 6, kFlags))
    return;
  const float pad_x = ImGui::GetStyle().CellPadding.x * 2.0f;
  const float id_col_w =
      std::max(gui::ScaledPx(38.0f), ImGui::CalcTextSize("$FF").x + pad_x);
  const float status_col_w = std::max(
      gui::ScaledPx(84.0f), ImGui::CalcTextSize("Overridden").x + pad_x);
  const float placed_col_w = std::max(
      gui::ScaledPx(52.0f), ImGui::CalcTextSize(tr("Placed")).x + pad_x);
  const float msgs_col_w =
      std::max(gui::ScaledPx(42.0f), ImGui::CalcTextSize(tr("Msgs")).x + pad_x);
  const float notes_col_w = std::max(
      gui::ScaledPx(46.0f), ImGui::CalcTextSize(tr("Notes")).x + pad_x);
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "id").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, id_col_w);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Name"), "name").c_str(),
                          ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, status_col_w);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Placed"), "placed").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, placed_col_w);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Msgs"), "messages").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, msgs_col_w);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Notes"), "notes").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, notes_col_w);
  ImGui::TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(visible.size()));
  if (scroll_to_selection_ && selected_row >= 0) {
    clipper.IncludeItemByIndex(selected_row);
  }
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const auto& entry = *visible[static_cast<size_t>(row)];
      gui::IdScope row_scope(entry.id);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      {
        gui::ScopedTabularFont tabular;
        const std::string id_text = absl::StrFormat("$%02X", entry.id);
        if (ImGui::Selectable(id_text.c_str(), selected_ == entry.id,
                              ImGuiSelectableFlags_SpanAllColumns)) {
          selected_ = entry.id;
        }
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
      {
        gui::ScopedTabularFont tabular;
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
      }
      ImGui::TableNextColumn();
      {
        gui::ScopedTabularFont tabular;
        if (messages_scanned_) {
          auto it = message_links_.find(entry.id);
          const size_t count =
              it == message_links_.end() ? 0 : it->second.size();
          if (count > 0)
            ImGui::Text("%zu", count);
          else
            ImGui::TextDisabled("0");
        } else {
          ImGui::TextDisabled("-");
        }
      }
      ImGui::TableNextColumn();
      if (auto it = notes_->notes.find(entry.id);
          it != notes_->notes.end() && !it->second.empty()) {
        if (it->second.ideas.empty()) {
          ImGui::TextUnformatted(ICON_MD_NOTES);
        } else {
          gui::ScopedTabularFont tabular;
          ImGui::Text(ICON_MD_LIGHTBULB "%zu", it->second.ideas.size());
        }
      }
    }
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
    if (!npc_roster_.npcs.empty()) {
      ImGui::Separator();
      if (ImGui::CollapsingHeader(tr("24-Hour NPC Schedule Scrubber"),
                                  ImGuiTreeNodeFlags_DefaultOpen)) {
        DrawScheduleScrubberTab(-1, context);
      }
    }
    return;
  }
  const auto& entry = *found;
  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("$%02X", entry.id);
  }
  ImGui::SameLine();
  ImGui::TextUnformatted(entry.DisplayName().c_str());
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

  talk_npc_wizard_.SyncFromDirectoryEntry(entry);

  if (gui::BeginThemedTabBar("##sprite_directory_detail_tabs",
                             ImGuiTabBarFlags_FittingPolicyScroll)) {
    if (ImGui::BeginTabItem(ICON_MD_LIST_ALT " Overview###tab_overview")) {
      DrawCapabilitiesAndSubtypes(entry);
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
          if (auto it = notes_->notes.find(entry.id);
              it != notes_->notes.end()) {
            note = it->second.note;
          }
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
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(ICON_MD_SCHEDULE
                            " Schedule (24h)###tab_schedule")) {
      DrawScheduleScrubberTab(entry.id, context);
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(ICON_MD_TUNE " ROM Properties###tab_rom_props")) {
      DrawRomPropertiesTab(entry.id, context);
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(ICON_MD_GRID_ON " OAM Re-Slicer###tab_oam")) {
      DrawOamReslicerTab(entry);
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(ICON_MD_ADD_COMMENT
                            " Talk NPC Wizard###tab_talk_wizard")) {
      talk_npc_wizard_.Draw(&entry, oam_plan_, context.session_id,
                            context.dialogue_text, ShouldShowHoverDetails());
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(ICON_MD_ACCOUNT_TREE
                            " State Graph###tab_state_graph")) {
      DrawStateGraphTab(entry, context);
      ImGui::EndTabItem();
    }

    gui::EndThemedTabBar();
  }
}

void SpriteDirectoryView::DrawCapabilitiesAndSubtypes(
    const zelda3::SpriteDirectoryEntry& entry) {
  EnsureCapabilitiesCached(entry);

  const auto labels =
      zelda3::SpriteCapabilityLabels(cached_capabilities_.flags);
  if (!labels.empty() || !cached_capabilities_.source_files_scanned.empty() ||
      !cached_capabilities_.unreadable_sources.empty()) {
    if (ImGui::CollapsingHeader(tr("Capabilities & Source"),
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      if (labels.empty()) {
        ImGui::TextDisabled("%s", tr("No source capability badges detected."));
      } else {
        for (size_t i = 0; i < labels.size(); ++i) {
          gui::IdScope badge_scope(static_cast<int>(i));
          if (i > 0 && !ShouldWrapInlineButton("DrawMultiple OAM")) {
            ImGui::SameLine(0.0f, 4.0f);
          }
          const std::string lbl(labels[i]);
          gui::StatusBadge(lbl.c_str(), CapabilityBadgeType(labels[i]));
        }
      }
      if (!cached_capabilities_.source_files_scanned.empty()) {
        ImGui::TextDisabled("Scanned %zu ASM file(s)",
                            cached_capabilities_.source_files_scanned.size());
      }
      if (!cached_capabilities_.unreadable_sources.empty()) {
        ImGui::TextColored(gui::GetWarningColor(),
                           "Skipped %zu unreadable/missing ASM path(s)",
                           cached_capabilities_.unreadable_sources.size());
      }
    }
  }

  const auto& subtypes = cached_capabilities_.subtypes;
  if (!subtypes.empty() &&
      ImGui::CollapsingHeader(absl::StrFormat("%s (%zu)###subtypes",
                                              tr("Subtypes"), subtypes.size())
                                  .c_str(),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint(
        "##subtype_filter", tr("Filter subtypes ($XX.YY, const, scope, notes)"),
        &subtype_filter_);
    const std::string needle = Lower(subtype_filter_);

    constexpr ImGuiTableFlags kSubFlags =
        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
        ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable |
        ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##sprite_subtype_table", 5, kSubFlags)) {
      ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "sub_id").c_str(),
                              ImGuiTableColumnFlags_WidthFixed,
                              gui::ScaledPx(54.0f));
      ImGui::TableSetupColumn(gui::ColumnLabel(tr("Label"), "sub_lbl").c_str(),
                              ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn(
          gui::ColumnLabel(tr("Const"), "sub_const").c_str(),
          ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn(
          gui::ColumnLabel(tr("Scope"), "sub_scope").c_str(),
          ImGuiTableColumnFlags_WidthFixed, gui::ScaledPx(96.0f));
      ImGui::TableSetupColumn(
          gui::ColumnLabel(tr("Notes"), "sub_notes").c_str(),
          ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableHeadersRow();

      for (size_t i = 0; i < subtypes.size(); ++i) {
        const auto& row = subtypes[i];
        const std::string sub_hex =
            absl::StrFormat("$%02X.%02X", entry.id & 0xFF, row.subtype & 0xFF);
        const std::string scope =
            (!row.world_scope.empty() || !row.room_scope.empty())
                ? absl::StrCat(row.world_scope.empty() ? "-" : row.world_scope,
                               " / ",
                               row.room_scope.empty() ? "-" : row.room_scope)
                : std::string("-");
        std::string combined_notes = row.placement_notes;
        if (!row.notes.empty()) {
          if (!combined_notes.empty())
            combined_notes += " | ";
          combined_notes += row.notes;
        }
        if (!needle.empty() && !absl::StrContains(Lower(sub_hex), needle) &&
            !absl::StrContains(Lower(row.label), needle) &&
            !absl::StrContains(Lower(row.subtype_const), needle) &&
            !absl::StrContains(Lower(scope), needle) &&
            !absl::StrContains(Lower(combined_notes), needle)) {
          continue;
        }
        gui::IdScope sub_scope(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(sub_hex.c_str());
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", row.label.c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled(
            "%s", row.subtype_const.empty() ? "-" : row.subtype_const.c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", scope.c_str());
        ImGui::TableNextColumn();
        ImGui::TextWrapped(
            "%s", combined_notes.empty() ? "-" : combined_notes.c_str());
      }
      ImGui::EndTable();
    }
  }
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
    gui::IdScope npc_scope(npc);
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
        gui::IdScope msg_scope(static_cast<int>(i));
        const int id = npc->message_ids[i];
        const std::string btn =
            absl::StrFormat("Open $%04X##npc_msg_%zu", id & 0xFFFF, i);
        if (ImGui::SmallButton(btn.c_str())) {
          PublishEvent(
              JumpToMessageRequestEvent::Create(id, context.session_id));
        }
        const std::string preview =
            FormatDialoguePreview(context.dialogue_text, id, 140);
        if (!preview.empty()) {
          ImGui::SameLine();
          ImGui::TextWrapped("%s", preview.c_str());
        }
      }
    }
    for (size_t s = 0; s < npc->schedule.size(); ++s) {
      const auto& slot = npc->schedule[s];
      gui::IdScope slot_scope(static_cast<int>(s));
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
    }
    if (!npc->notes.empty()) {
      ImGui::TextWrapped("%s", npc->notes.c_str());
    }
    ImGui::Unindent();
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
  gui::IdScope source_scope(source_key_.c_str());
  gui::IdScope sprite_scope(sprite_id);
  for (const auto* linked : quests) {
    const QuestSummary& quest = *linked;
    gui::IdScope quest_scope(quest.quest_id.c_str());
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
          gui::IdScope side_scope(side);
          if (count > 1) {
            ImGui::TextDisabled("%s",
                                side == 0 ? tr("Stage A") : tr("Stage B"));
            const int old = selected[side];
            int next = old;
            {
              gui::DisabledScope prev_dis(old <= 0);
              if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##prev_stage",
                                          ImGui::GetFrameHeight()) &&
                  old > 0) {
                next = old - 1;
              }
            }
            if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
              ImGui::SetTooltip("%s", tr("Previous stage"));
            }
            ImGui::SameLine(0.0f, 2.0f);
            {
              gui::DisabledScope next_dis(old + 1 >= count);
              if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##next_stage",
                                          ImGui::GetFrameHeight()) &&
                  old + 1 < count) {
                next = old + 1;
              }
            }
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
        gui::IdScope stage_scope(&stage);
        ImGui::TextWrapped("%s", stage.label.empty() ? stage.stage_id.c_str()
                                                     : stage.label.c_str());
        if (!stage.sram_bit_const.empty()) {
          ImGui::SameLine();
          ImGui::TextDisabled("%s", stage.sram_bit_const.c_str());
        }
        bool has_link = DrawStageLocation(stage, context.session_id, false);
        for (size_t i = 0; i < stage.message_ids.size(); ++i) {
          const int id = stage.message_ids[i];
          gui::IdScope msg_scope(static_cast<int>(i));
          if (has_link && !ShouldWrapInlineButton("Open $FFFF"))
            ImGui::SameLine();
          DrawStageMessageLink(id, context.session_id);
          const std::string preview =
              FormatDialoguePreview(context.dialogue_text, id, 120);
          if (!preview.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", preview.c_str());
          }
          has_link = true;
        }
      }
    }
    ImGui::Unindent();
  }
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
      gui::IdScope place_scope(&placement);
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
    }
  }

  const auto links = message_links_.find(sprite_id);
  if (links != message_links_.end() && !links->second.empty()) {
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Messages in its code:"));
    for (const auto& link : links->second) {
      gui::IdScope link_scope(&link);
      if (ImGui::SmallButton(
              absl::StrFormat("$%04X", link.message_id & 0xFFFF).c_str())) {
        PublishEvent(JumpToMessageRequestEvent::Create(link.message_id,
                                                       context.session_id));
      }
      ImGui::SameLine();
      ImGui::TextDisabled("%s  %s", link.routine.c_str(),
                          link.location.c_str());
      const std::string preview =
          FormatDialoguePreview(context.dialogue_text, link.message_id, 140);
      if (!preview.empty()) {
        ImGui::Indent();
        ImGui::TextWrapped("%s", preview.c_str());
        ImGui::Unindent();
      }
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
      gui::IdScope idea_scope(static_cast<int>(i));
      ImGui::Separator();
      ImGui::SetNextItemWidth(gui::ScaledPx(150.0f));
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
      ImGui::SetNextItemWidth(gui::ScaledPx(160.0f));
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
      if (idea.message_id >= 0) {
        const std::string preview =
            FormatDialoguePreview(context.dialogue_text, idea.message_id, 140);
        if (!preview.empty()) {
          ImGui::TextWrapped("%s", preview.c_str());
        }
      }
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

void SpriteDirectoryView::DrawScheduleScrubberTab(
    int sprite_id, const SpriteDirectoryContext& context) {
  gui::IdScope sched_scope("ScheduleScrubber");

  if (npc_roster_.npcs.empty()) {
    ImGui::TextDisabled(
        "%s", tr("No Data/npcs/npc_roster.json schedule entries loaded."));
    return;
  }

  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 14.0f));
  if (ImGui::SliderInt(tr("Hour"), &schedule_hour_, 0, 23, "%02d:00")) {
    schedule_hour_ = std::clamp(schedule_hour_, 0, 23);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Dawn 06:00")))
    schedule_hour_ = 6;
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Noon 12:00")))
    schedule_hour_ = 12;
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Dusk 18:00")))
    schedule_hour_ = 18;
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Night 22:00")))
    schedule_hour_ = 22;

  if (sprite_id >= 0) {
    ImGui::Checkbox(
        absl::StrFormat("Only sprite $%02X##sched_only_spr", sprite_id & 0xFF)
            .c_str(),
        &schedule_filter_selected_);
  }

  struct TimelineRow {
    const zelda3::NpcRosterEntry* npc = nullptr;
    const zelda3::NpcScheduleEntry* slot = nullptr;
  };
  std::vector<TimelineRow> rows;
  for (const auto& npc : npc_roster_.npcs) {
    if (sprite_id >= 0 && schedule_filter_selected_ &&
        npc.sprite_id != sprite_id) {
      continue;
    }
    for (const auto& slot : npc.schedule) {
      rows.push_back({&npc, &slot});
    }
  }

  if (rows.empty()) {
    ImGui::TextDisabled("%s", tr("No scheduled NPC slots match this filter."));
    return;
  }

  // 24-hour ImDrawList timeline bars.
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 bg_col = ThemeColorU32(theme.surface);
  const ImU32 border_col = ThemeColorU32(theme.border);
  const ImU32 grid_col = ThemeColorU32(theme.border, 0.45f);
  const ImU32 text_col = ThemeColorU32(theme.text_primary);
  const ImU32 muted_text_col = ThemeColorU32(theme.text_secondary);
  const ImU32 playhead_col = ThemeColorU32(theme.primary);
  const ImU32 playhead_fill = ThemeColorU32(theme.primary, 0.16f);
  const ImU32 active_bar_col = ThemeColorU32(theme.success, 0.85f);
  const ImU32 inactive_bar_col = ThemeColorU32(theme.text_secondary, 0.35f);
  const ImU32 selected_bar_col = ThemeColorU32(theme.accent, 0.90f);

  const float row_h = ImGui::GetTextLineHeight() + 8.0f;
  const float header_h = ImGui::GetTextLineHeight() + 6.0f;
  const float label_col_w =
      std::min(150.0f, ImGui::GetContentRegionAvail().x * 0.34f);
  const float canvas_h = std::min(
      260.0f, header_h + static_cast<float>(rows.size()) * row_h + 6.0f);

  if (ImGui::BeginChild("##schedule_timeline_canvas", ImVec2(-1.0f, canvas_h),
                        ImGuiChildFlags_Borders)) {
    const float avail_w = std::max(240.0f, ImGui::GetContentRegionAvail().x);
    const float total_h = header_h + static_cast<float>(rows.size()) * row_h;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 canvas_size(avail_w, total_h);
    ImGui::InvisibleButton("##timeline_hit", canvas_size);
    const bool hovered = ImGui::IsItemHovered();
    const float bar_x0 = origin.x + label_col_w;
    const float bar_w = std::max(60.0f, avail_w - label_col_w - 6.0f);
    const float hour_w = bar_w / 24.0f;

    if (hovered && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      const float mx = ImGui::GetIO().MousePos.x;
      if (mx >= bar_x0 && mx <= bar_x0 + bar_w) {
        schedule_hour_ =
            std::clamp(static_cast<int>((mx - bar_x0) / hour_w), 0, 23);
      }
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + avail_w, origin.y + total_h),
                        bg_col, 3.0f);

    // Highlight scrubbed hour band + vertical hour ticks.
    const float hx0 = bar_x0 + static_cast<float>(schedule_hour_) * hour_w;
    draw->AddRectFilled(ImVec2(hx0, origin.y + header_h),
                        ImVec2(hx0 + hour_w, origin.y + total_h),
                        playhead_fill);

    for (int h = 0; h <= 24; ++h) {
      const float x = bar_x0 + static_cast<float>(h) * hour_w;
      draw->AddLine(ImVec2(x, origin.y + header_h),
                    ImVec2(x, origin.y + total_h),
                    (h % 6 == 0) ? border_col : grid_col);
      if (h % 6 == 0 && h < 24) {
        const std::string htxt = absl::StrFormat("%02d", h);
        draw->AddText(ImVec2(x + 2.0f, origin.y + 2.0f), muted_text_col,
                      htxt.c_str());
      }
    }

    for (size_t i = 0; i < rows.size(); ++i) {
      const auto& r = rows[i];
      const float ry0 = origin.y + header_h + static_cast<float>(i) * row_h;
      const float ry1 = ry0 + row_h;
      const bool active =
          zelda3::IsScheduleSlotActiveAtHour(*r.slot, schedule_hour_);
      const bool matches_sprite =
          sprite_id >= 0 && r.npc->sprite_id == sprite_id;

      const std::string row_label =
          r.npc->label.empty() ? r.npc->npc_id : r.npc->label;
      draw->PushClipRect(ImVec2(origin.x + 2.0f, ry0),
                         ImVec2(bar_x0 - 4.0f, ry1), true);
      draw->AddText(ImVec2(origin.x + 4.0f, ry0 + 3.0f),
                    active ? text_col : muted_text_col, row_label.c_str());
      draw->PopClipRect();

      auto draw_segment = [&](int seg_start, int seg_end_excl) {
        const float sx0 =
            bar_x0 + static_cast<float>(std::clamp(seg_start, 0, 24)) * hour_w;
        const float sx1 =
            bar_x0 +
            static_cast<float>(std::clamp(seg_end_excl, 0, 24)) * hour_w;
        const ImU32 fill =
            active ? (matches_sprite ? selected_bar_col : active_bar_col)
                   : inactive_bar_col;
        draw->AddRectFilled(
            ImVec2(sx0 + 1.0f, ry0 + 4.0f),
            ImVec2(std::max(sx0 + 3.0f, sx1 - 1.0f), ry1 - 4.0f), fill, 3.0f);
        if (matches_sprite) {
          draw->AddRect(ImVec2(sx0 + 1.0f, ry0 + 4.0f),
                        ImVec2(std::max(sx0 + 3.0f, sx1 - 1.0f), ry1 - 4.0f),
                        playhead_col, 3.0f, 1.5f);
        }
      };

      if (r.slot->start_hour <= r.slot->end_hour) {
        draw_segment(r.slot->start_hour, r.slot->end_hour + 1);
      } else {
        // Overnight wrap: [start..24) + [0..end+1)
        draw_segment(r.slot->start_hour, 24);
        draw_segment(0, r.slot->end_hour + 1);
      }
    }

    draw->AddLine(ImVec2(hx0, origin.y), ImVec2(hx0, origin.y + total_h),
                  playhead_col, 2.0f);
  }
  ImGui::EndChild();

  // Active NPC list at scrubbed hour.
  const int filter_id =
      (sprite_id >= 0 && schedule_filter_selected_) ? sprite_id : -1;
  const auto active_slots =
      zelda3::FilterActiveNpcSchedules(npc_roster_, schedule_hour_, filter_id);
  ImGui::Spacing();
  ImGui::Text("%s", absl::StrFormat("Active at %02d:00 (%zu)", schedule_hour_,
                                    active_slots.size())
                        .c_str());

  if (active_slots.empty()) {
    ImGui::TextDisabled("%s", tr("No NPCs scheduled for this hour."));
    return;
  }

  for (size_t i = 0; i < active_slots.size(); ++i) {
    gui::IdScope active_scope(static_cast<int>(i));
    const auto& item = active_slots[i];
    const std::string npc_title =
        item.npc->label.empty() ? item.npc->npc_id : item.npc->label;
    ImGui::BulletText("%s", npc_title.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(
            absl::StrFormat("Sprite $%02X", item.npc->sprite_id & 0xFF)
                .c_str())) {
      Select(item.npc->sprite_id);
    }
    if (item.area_id >= 0) {
      ImGui::SameLine();
      if (ImGui::SmallButton(
              absl::StrFormat("Map $%02X", item.area_id & 0xFF).c_str())) {
        PublishEvent(
            JumpToMapRequestEvent::Create(item.area_id, context.session_id));
      }
      if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
        const std::string area_name =
            zelda3::GetOverworldMapLabel(item.area_id);
        ImGui::SetTooltip("Jump to Overworld Map $%02X%s%s",
                          item.area_id & 0xFF, area_name.empty() ? "" : " ",
                          area_name.c_str());
      }
    }
    ImGui::Indent();
    ImGui::TextDisabled(
        "Window %02d:00-%02d:00 | Pos (%s, %s) | Facing %d | Flags %s",
        item.slot->start_hour, item.slot->end_hour,
        item.slot->x.empty() ? "?" : item.slot->x.c_str(),
        item.slot->y.empty() ? "?" : item.slot->y.c_str(), item.slot->facing,
        item.slot->flags_req.empty() ? "0" : item.slot->flags_req.c_str());
    ImGui::Unindent();
  }
}

void SpriteDirectoryView::DrawRomPropertiesTab(
    int sprite_id, const SpriteDirectoryContext& context) {
  gui::IdScope rom_scope("RomProperties");
  EnsureRomPropsLoaded(sprite_id, context);

  if (!rom_props_loaded_ok_) {
    ImGui::TextColored(gui::GetWarningColor(), "%s", rom_props_error_.c_str());
    return;
  }

  const bool dirty = (rom_props_edit_ != rom_props_loaded_);
  gui::StatusBadge(dirty ? tr("Modified") : tr("Synced"),
                   dirty ? gui::ButtonType::Warning : gui::ButtonType::Success);
  ImGui::SameLine();
  {
    gui::DisabledScope rev_dis(!dirty);
    if (ImGui::SmallButton(ICON_MD_RESTORE " Revert")) {
      rom_props_edit_ = rom_props_loaded_;
      rom_props_status_msg_ = tr("Reverted to loaded ROM bytes.");
      rom_props_status_error_ = false;
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope apply_dis(!dirty || context.rom == nullptr ||
                                 !context.rom->is_loaded());
    if (ImGui::SmallButton(ICON_MD_SAVE " Apply to ROM") &&
        context.rom != nullptr) {
      const auto write_status = zelda3::WriteSpriteRomProperties(
          *context.rom, static_cast<uint8_t>(sprite_id), rom_props_edit_);
      if (write_status.ok()) {
        rom_props_loaded_ = rom_props_edit_;
        rom_props_status_msg_ = absl::StrFormat(
            "Applied ROM properties for sprite $%02X.", sprite_id & 0xFF);
        rom_props_status_error_ = false;
        if (context.toasts) {
          context.toasts->Show(rom_props_status_msg_, ToastType::kSuccess,
                               4.0f);
        }
      } else {
        rom_props_status_msg_ = std::string(write_status.message());
        rom_props_status_error_ = true;
      }
    }
  }
  if (!rom_props_status_msg_.empty()) {
    ImGui::TextColored(
        rom_props_status_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", rom_props_status_msg_.c_str());
  }

  ImGui::Separator();
  auto edit_u8 = [](const char* label, uint8_t* val, int max_val) {
    int tmp = static_cast<int>(*val);
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
    if (ImGui::InputInt(label, &tmp, 1, 8)) {
      *val = static_cast<uint8_t>(std::clamp(tmp, 0, max_val));
    }
  };
  edit_u8(tr("HP (0-255)"), &rom_props_edit_.hp, 255);
  edit_u8(tr("Damage Subclass (0-15)"), &rom_props_edit_.damage_subclass, 15);
  edit_u8(tr("Prize Pack (0-15)"), &rom_props_edit_.prize_pack, 15);
  edit_u8(tr("Palette (0-7)"), &rom_props_edit_.palette, 7);
  edit_u8(tr("OAM Tile Count (0-31)"), &rom_props_edit_.oam_tile_count, 31);
  edit_u8(tr("Hitbox ID (0-31)"), &rom_props_edit_.hitbox_id, 31);
  edit_u8(tr("Name Table (0-1)"), &rom_props_edit_.name_table, 1);

  ImGui::Separator();
  if (ImGui::BeginTable("##rom_bool_props", 2, ImGuiTableFlags_None)) {
    ImGui::TableNextColumn();
    ImGui::Checkbox(tr("Harmless"), &rom_props_edit_.harmless);
    ImGui::Checkbox(tr("Impervious"), &rom_props_edit_.impervious);
    ImGui::Checkbox(tr("Impervious Arrow"), &rom_props_edit_.impervious_arrow);
    ImGui::Checkbox(tr("Impervious Melee"), &rom_props_edit_.impervious_melee);
    ImGui::Checkbox(tr("Deflect Arrows"), &rom_props_edit_.deflect_arrows);
    ImGui::Checkbox(tr("Deflect Projectiles"),
                    &rom_props_edit_.deflect_projectiles);
    ImGui::Checkbox(tr("Small Shadow"), &rom_props_edit_.small_shadow);
    ImGui::Checkbox(tr("Shadow"), &rom_props_edit_.shadow);
    ImGui::Checkbox(tr("Water Sprite"), &rom_props_edit_.water_sprite);
    ImGui::Checkbox(tr("Persist"), &rom_props_edit_.persist);

    ImGui::TableNextColumn();
    ImGui::Checkbox(tr("Blockable"), &rom_props_edit_.blockable);
    ImGui::Checkbox(tr("Can Fall"), &rom_props_edit_.can_fall);
    ImGui::Checkbox(tr("Fast"), &rom_props_edit_.fast);
    ImGui::Checkbox(tr("Collision Layer"), &rom_props_edit_.collision_layer);
    ImGui::Checkbox(tr("Custom Death"), &rom_props_edit_.custom_death);
    ImGui::Checkbox(tr("Damage Sound"), &rom_props_edit_.damage_sound);
    ImGui::Checkbox(tr("Interaction"), &rom_props_edit_.interaction);
    ImGui::Checkbox(tr("Is Boss"), &rom_props_edit_.is_boss);
    ImGui::Checkbox(tr("Statis"), &rom_props_edit_.statis);
    ImGui::Checkbox(tr("Statue"), &rom_props_edit_.statue);
    ImGui::EndTable();
  }

  if (ImGui::CollapsingHeader(tr("Raw ROM Table Bytes ($0DB080-$0DB725)"))) {
    const auto raw = zelda3::EncodeSpriteRomBytes(rom_props_edit_);
    static constexpr std::array<const char*, 8> kTableNames = {
        "$0DB080 OAMHarm", "$0DB173 Health", "$0DB266 Bump",
        "$0DB359 OAMProp", "$0DB44C HitBox", "$0DB53F TileInt",
        "$0DB632 Prize",   "$0DB725 Deflect"};
    for (size_t i = 0; i < raw.size(); ++i) {
      ImGui::Text("%-18s : $%02X", kTableNames[i], raw[i]);
    }
  }
}

void SpriteDirectoryView::DrawOamReslicerTab(
    const zelda3::SpriteDirectoryEntry& entry) {
  gui::IdScope oam_scope("OamReslicer");
  if (!oam_plan_initialized_) {
    oam_plan_ = zelda3::BuildOamFootprintPlan(oam_spec_);
    oam_plan_initialized_ = true;
  }

  bool reslice = false;
  struct Preset {
    const char* label;
    int w;
    int h;
  };
  static constexpr std::array<Preset, 6> kPresets = {{
      {"16x16", 16, 16},
      {"16x24", 16, 24},
      {"16x32", 16, 32},
      {"24x24", 24, 24},
      {"24x32", 24, 32},
      {"32x32", 32, 32},
  }};
  for (size_t i = 0; i < kPresets.size(); ++i) {
    gui::IdScope p_scope(static_cast<int>(i));
    if (i > 0) {
      ImGui::SameLine();
    }
    if (ImGui::SmallButton(kPresets[i].label)) {
      oam_spec_.width_px = kPresets[i].w;
      oam_spec_.height_px = kPresets[i].h;
      reslice = true;
    }
  }

  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputInt(tr("Width px"), &oam_spec_.width_px, 8, 16)) {
    oam_spec_.width_px = zelda3::NormalizeOamDimensionPx(oam_spec_.width_px);
    reslice = true;
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputInt(tr("Height px"), &oam_spec_.height_px, 8, 16)) {
    oam_spec_.height_px = zelda3::NormalizeOamDimensionPx(oam_spec_.height_px);
    reslice = true;
  }

  static constexpr std::array<const char*, 3> kAnchors = {"Bottom-Center",
                                                          "Top-Left", "Center"};
  int anchor_idx = static_cast<int>(oam_spec_.anchor);
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  if (ImGui::Combo(tr("Anchor"), &anchor_idx, kAnchors.data(),
                   static_cast<int>(kAnchors.size()))) {
    oam_spec_.anchor = static_cast<zelda3::OamAnchorMode>(anchor_idx);
    reslice = true;
  }

  int base_tile = static_cast<int>(oam_spec_.base_tile);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth() * 1.4f);
  if (ImGui::InputScalar(tr("Base Tile"), ImGuiDataType_S32, &base_tile,
                         nullptr, nullptr, "%02X",
                         ImGuiInputTextFlags_CharsHexadecimal)) {
    oam_spec_.base_tile = static_cast<uint8_t>(std::clamp(base_tile, 0, 255));
    reslice = true;
  }

  int pal = static_cast<int>(oam_spec_.palette);
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
  if (ImGui::InputInt(tr("Palette (0-7)"), &pal, 1, 1)) {
    oam_spec_.palette = static_cast<uint8_t>(std::clamp(pal, 0, 7));
    reslice = true;
  }
  ImGui::SameLine();
  if (ImGui::Checkbox(tr("H-Flip Mirror"), &oam_spec_.hflip_mirror)) {
    reslice = true;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Auto-Slice")) {
    reslice = true;
  }
  if (reslice) {
    oam_plan_ = zelda3::BuildOamFootprintPlan(oam_spec_);
    selected_oam_entry_ = -1;
  }

  ImGui::TextDisabled("%d OAM slots (%d x 16x16, %d x 8x8)",
                      oam_plan_.OamSlotCount(), oam_plan_.Count16x16(),
                      oam_plan_.Count8x8());

  // Scaled bounding-box & OAM-slot preview via ImDrawList.
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 canvas_bg = ThemeColorU32(theme.surface);
  const ImU32 border_col = ThemeColorU32(theme.border);
  const ImU32 grid_col = ThemeColorU32(theme.border, 0.35f);
  const ImU32 axis_col = ThemeColorU32(theme.warning, 0.70f);
  const ImU32 slot16_fill = ThemeColorU32(theme.info, 0.25f);
  const ImU32 slot16_line = ThemeColorU32(theme.info);
  const ImU32 slot8_fill = ThemeColorU32(theme.success, 0.28f);
  const ImU32 slot8_line = ThemeColorU32(theme.success);
  const ImU32 sel_line = ThemeColorU32(theme.primary);
  const ImU32 label_col = ThemeColorU32(theme.text_primary);

  const float preview_h = 180.0f;
  if (ImGui::BeginChild("##oam_reslicer_preview", ImVec2(-1.0f, preview_h),
                        ImGuiChildFlags_Borders)) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 sz = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("##oam_canvas_hit", ImVec2(std::max(120.0f, sz.x),
                                                      std::max(120.0f, sz.y)));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), canvas_bg, 4.0f);

    const float scale = 3.0f;
    float cx = p0.x + sz.x * 0.5f;
    float cy = p0.y + sz.y * 0.5f;
    if (oam_spec_.anchor == zelda3::OamAnchorMode::kBottomCenter) {
      cy = p0.y + sz.y * 0.5f +
           static_cast<float>(oam_spec_.height_px) * scale * 0.5f;
    } else if (oam_spec_.anchor == zelda3::OamAnchorMode::kTopLeft) {
      cx = p0.x + sz.x * 0.5f -
           static_cast<float>(oam_spec_.width_px) * scale * 0.5f;
      cy = p0.y + sz.y * 0.5f -
           static_cast<float>(oam_spec_.height_px) * scale * 0.5f;
    }

    // 8px grid centered around origin.
    for (int gx = -64; gx <= 64; gx += 8) {
      const float x = cx + static_cast<float>(gx) * scale;
      if (x >= p0.x && x <= p0.x + sz.x) {
        draw->AddLine(ImVec2(x, p0.y), ImVec2(x, p0.y + sz.y), grid_col);
      }
    }
    for (int gy = -64; gy <= 64; gy += 8) {
      const float y = cy + static_cast<float>(gy) * scale;
      if (y >= p0.y && y <= p0.y + sz.y) {
        draw->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + sz.x, y), grid_col);
      }
    }
    draw->AddLine(ImVec2(cx, p0.y), ImVec2(cx, p0.y + sz.y), axis_col);
    draw->AddLine(ImVec2(p0.x, cy), ImVec2(p0.x + sz.x, cy), axis_col);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    for (size_t i = 0; i < oam_plan_.entries.size(); ++i) {
      const auto& e = oam_plan_.entries[i];
      const float px = static_cast<float>(e.PixelSize()) * scale;
      const ImVec2 r0(cx + static_cast<float>(e.dx) * scale,
                      cy + static_cast<float>(e.dy) * scale);
      const ImVec2 r1(r0.x + px, r0.y + px);
      const bool sel = (selected_oam_entry_ == static_cast<int>(i));
      const bool is16 = (e.size == 0x02);
      draw->AddRectFilled(r0, r1, is16 ? slot16_fill : slot8_fill);
      draw->AddRect(r0, r1, sel ? sel_line : (is16 ? slot16_line : slot8_line),
                    0.0f, sel ? 2.5f : 1.5f);
      const std::string tag =
          absl::StrFormat("%zu:$%02X%s", i, e.tile, e.hflip ? "H" : "");
      draw->AddText(ImVec2(r0.x + 2.0f, r0.y + 2.0f), label_col, tag.c_str());

      if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
          mouse.x >= r0.x && mouse.x <= r1.x && mouse.y >= r0.y &&
          mouse.y <= r1.y) {
        selected_oam_entry_ = static_cast<int>(i);
      }
    }
    draw->AddRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), border_col, 4.0f);
  }
  ImGui::EndChild();

  if (ImGui::SmallButton(ICON_MD_ADD " Add OAM Entry")) {
    zelda3::OamSlicedEntry extra;
    extra.palette = oam_spec_.palette;
    extra.priority = oam_spec_.priority;
    extra.tile = oam_spec_.base_tile;
    oam_plan_.entries.push_back(extra);
  }

  constexpr ImGuiTableFlags kOamFlags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
  if (ImGui::BeginTable("##oam_entries_table", 7, kOamFlags)) {
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(24.0f));
    ImGui::TableSetupColumn("dx", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(54.0f));
    ImGui::TableSetupColumn("dy", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(54.0f));
    ImGui::TableSetupColumn("Tile", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(54.0f));
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(60.0f));
    ImGui::TableSetupColumn("H", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(28.0f));
    ImGui::TableSetupColumn("Del", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(30.0f));
    ImGui::TableHeadersRow();

    int remove_oam = -1;
    for (size_t i = 0; i < oam_plan_.entries.size(); ++i) {
      gui::IdScope row_scope(static_cast<int>(i));
      auto& e = oam_plan_.entries[i];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable(absl::StrFormat("%zu", i).c_str(),
                            selected_oam_entry_ == static_cast<int>(i))) {
        selected_oam_entry_ = static_cast<int>(i);
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1.0f);
      ImGui::InputInt("##dx", &e.dx, 0, 0);
      e.dx = std::clamp(e.dx, -128, 127);
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1.0f);
      ImGui::InputInt("##dy", &e.dy, 0, 0);
      e.dy = std::clamp(e.dy, -128, 127);
      ImGui::TableNextColumn();
      int tile = static_cast<int>(e.tile);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputScalar("##tile", ImGuiDataType_S32, &tile, nullptr,
                             nullptr, "%02X",
                             ImGuiInputTextFlags_CharsHexadecimal)) {
        e.tile = static_cast<uint8_t>(std::clamp(tile, 0, 255));
      }
      ImGui::TableNextColumn();
      bool is16 = (e.size == 0x02);
      if (ImGui::SmallButton(is16 ? "16x16" : "8x8")) {
        e.size = is16 ? 0x00 : 0x02;
      }
      ImGui::TableNextColumn();
      ImGui::Checkbox("##hflip", &e.hflip);
      ImGui::TableNextColumn();
      if (gui::CenteredIconButton(ICON_MD_DELETE "##rm_oam",
                                  ImGui::GetFrameHeight())) {
        remove_oam = static_cast<int>(i);
      }
    }
    if (remove_oam >= 0) {
      oam_plan_.entries.erase(oam_plan_.entries.begin() + remove_oam);
      selected_oam_entry_ = -1;
    }
    ImGui::EndTable();
  }

  const std::string prefix =
      entry.DisplayName().empty() ? std::string("Sprite") : entry.DisplayName();
  const std::string asm_text =
      zelda3::ExportOamDrawMultipleAsm(oam_plan_, prefix);
  const std::string json_text = zelda3::ExportOamJsonManifest(oam_plan_);

  if (ImGui::Button(ICON_MD_CONTENT_COPY " Copy ASM Table")) {
    ImGui::SetClipboardText(asm_text.c_str());
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CONTENT_COPY " Copy JSON Manifest")) {
    ImGui::SetClipboardText(json_text.c_str());
  }

  if (ImGui::CollapsingHeader(tr("Sprite_DrawMultiple ASM"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginChild("##oam_asm_preview",
                          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 7.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextUnformatted(asm_text.c_str());
    }
    ImGui::EndChild();
  }
  if (ImGui::CollapsingHeader(tr("OAM JSON Snippet"))) {
    if (ImGui::BeginChild("##oam_json_preview",
                          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 7.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextUnformatted(json_text.c_str());
    }
    ImGui::EndChild();
  }
}

void SpriteDirectoryView::DrawStateGraphTab(
    const zelda3::SpriteDirectoryEntry& entry,
    const SpriteDirectoryContext& context) {
  gui::IdScope graph_scope("StateGraphReadOnly");
  EnsureStateGraphCached(entry);

  if (cached_state_graph_.empty()) {
    if (entry.source_paths.empty()) {
      ImGui::TextDisabled(
          "%s", tr("No ASM source_paths listed for this sprite in the "
                   "catalog."));
    } else if (asm_source_root_.empty()) {
      ImGui::TextDisabled(
          "%s", tr("Configure project code_folder or sprite_source_root to "
                   "inspect ASM state graphs (read-only)."));
    } else {
      ImGui::TextDisabled(
          "%s", tr("No JumpTableLocal / %SpriteJumpTable state machine "
                   "detected in the sprite's ASM source files."));
    }
    if (!cached_state_graph_.unreadable_files.empty()) {
      ImGui::TextColored(gui::GetWarningColor(),
                         "Unreadable sources: %zu file(s)",
                         cached_state_graph_.unreadable_files.size());
    }
    return;
  }

  if (ImGui::SmallButton(tr("Reset View"))) {
    state_graph_scroll_x_ = 0.0f;
    state_graph_scroll_y_ = 0.0f;
    state_graph_zoom_ = 1.0f;
  }
  ImGui::SameLine();
  gui::ZoomControl("state_graph_zoom", &state_graph_zoom_, 0.3f, 2.0f, 0.1f,
                   1.0f);
  ImGui::SameLine();
  ImGui::TextDisabled("Reg: %s | States: %zu | Edges: %zu",
                      cached_state_graph_.dispatch_register.c_str(),
                      cached_state_graph_.nodes.size(),
                      cached_state_graph_.edges.size());

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 canvas_bg = ThemeColorU32(theme.surface);
  const ImU32 border_col = ThemeColorU32(theme.border);
  const ImU32 node_fill = ThemeColorU32(theme.background, 0.92f);
  const ImU32 node_sel_fill = ThemeColorU32(theme.selection_primary, 0.28f);
  const ImU32 node_sel_border = ThemeColorU32(theme.primary);
  const ImU32 edge_col = ThemeColorU32(theme.text_secondary, 0.80f);
  const ImU32 back_edge_col = ThemeColorU32(theme.warning, 0.85f);
  const ImU32 pill_bg = ThemeColorU32(theme.surface, 0.95f);
  const ImU32 text_col = ThemeColorU32(theme.text_primary);
  const ImU32 muted_col = ThemeColorU32(theme.text_secondary);
  const ImU32 accent_col = ThemeColorU32(theme.accent);

  const float canvas_h = 250.0f;
  const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  const ImVec2 canvas_size(std::max(200.0f, ImGui::GetContentRegionAvail().x),
                           canvas_h);
  ImGui::InvisibleButton(
      "##state_graph_canvas", canvas_size,
      ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();

  if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
    const ImVec2 delta = ImGui::GetIO().MouseDelta;
    state_graph_scroll_x_ += delta.x;
    state_graph_scroll_y_ += delta.y;
  }
  if (hovered) {
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0.0f) {
      state_graph_zoom_ =
          std::clamp(state_graph_zoom_ * (wheel > 0 ? 1.1f : 0.9f), 0.3f, 2.0f);
    }
  }

  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);
  draw->AddRectFilled(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      canvas_bg, 4.0f);

  const float kNodeW = 190.0f * state_graph_zoom_;
  const float kNodeH = 66.0f * state_graph_zoom_;
  const float cx = canvas_pos.x + 120.0f + state_graph_scroll_x_;
  const float cy = canvas_pos.y + canvas_size.y * 0.5f + state_graph_scroll_y_;

  auto node_rect = [&](const zelda3::SpriteStateNode& n) {
    const float nx = cx + n.pos_x * state_graph_zoom_ - kNodeW * 0.5f;
    const float ny = cy + n.pos_y * state_graph_zoom_ - kNodeH * 0.5f;
    return std::pair<ImVec2, ImVec2>{ImVec2(nx, ny),
                                     ImVec2(nx + kNodeW, ny + kNodeH)};
  };

  // Edges first (behind nodes).
  for (const auto& edge : cached_state_graph_.edges) {
    const auto* from_node = cached_state_graph_.FindNode(edge.from_state);
    const auto* to_node = cached_state_graph_.FindNode(edge.to_state);
    if (!from_node || !to_node)
      continue;

    const auto [f0, f1] = node_rect(*from_node);
    const auto [t0, t1] = node_rect(*to_node);
    const ImU32 col =
        (edge.is_self_loop || edge.is_back_edge) ? back_edge_col : edge_col;

    ImVec2 p1, p2, cp1, cp2, pill_center;
    if (edge.is_self_loop) {
      p1 = ImVec2((f0.x + f1.x) * 0.5f - kNodeW * 0.22f, f0.y);
      p2 = ImVec2((f0.x + f1.x) * 0.5f + kNodeW * 0.22f, f0.y);
      const float arch = 44.0f * state_graph_zoom_;
      cp1 = ImVec2(p1.x - 10.0f * state_graph_zoom_, p1.y - arch);
      cp2 = ImVec2(p2.x + 10.0f * state_graph_zoom_, p2.y - arch);
      pill_center = ImVec2((p1.x + p2.x) * 0.5f, p1.y - arch * 0.78f);
    } else if (edge.is_back_edge) {
      p1 = ImVec2((f0.x + f1.x) * 0.5f, f1.y);
      p2 = ImVec2((t0.x + t1.x) * 0.5f, t1.y);
      const float drop = 48.0f * state_graph_zoom_;
      cp1 = ImVec2(p1.x, p1.y + drop);
      cp2 = ImVec2(p2.x, p2.y + drop);
      pill_center =
          ImVec2((p1.x + p2.x) * 0.5f, std::max(p1.y, p2.y) + drop * 0.75f);
    } else {
      p1 = ImVec2(f1.x, (f0.y + f1.y) * 0.5f);
      p2 = ImVec2(t0.x, (t0.y + t1.y) * 0.5f);
      const float dx =
          std::max(36.0f * state_graph_zoom_, std::abs(p2.x - p1.x) * 0.45f);
      cp1 = ImVec2(p1.x + dx, p1.y);
      cp2 = ImVec2(p2.x - dx, p2.y);
      pill_center = ImVec2((p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f);
    }

    draw->AddBezierCubic(p1, cp1, cp2, p2, col, 1.8f * state_graph_zoom_);
    ImVec2 dir(p2.x - cp2.x, p2.y - cp2.y);
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (len > 0.001f) {
      dir.x /= len;
      dir.y /= len;
      const float a_sz = 7.0f * state_graph_zoom_;
      const ImVec2 a1(p2.x - dir.x * a_sz + dir.y * a_sz * 0.45f,
                      p2.y - dir.y * a_sz - dir.x * a_sz * 0.45f);
      const ImVec2 a2(p2.x - dir.x * a_sz - dir.y * a_sz * 0.45f,
                      p2.y - dir.y * a_sz + dir.x * a_sz * 0.45f);
      draw->AddTriangleFilled(p2, a1, a2, col);
    }

    if (state_graph_zoom_ >= 0.55f && !edge.trigger_label.empty()) {
      const ImVec2 tsz = ImGui::CalcTextSize(edge.trigger_label.c_str());
      const ImVec2 pad(4.0f, 2.0f);
      const ImVec2 pr0(pill_center.x - tsz.x * 0.5f - pad.x,
                       pill_center.y - tsz.y * 0.5f - pad.y);
      const ImVec2 pr1(pill_center.x + tsz.x * 0.5f + pad.x,
                       pill_center.y + tsz.y * 0.5f + pad.y);
      draw->AddRectFilled(pr0, pr1, pill_bg, 4.0f);
      draw->AddRect(pr0, pr1, col, 4.0f);
      draw->AddText(ImVec2(pr0.x + pad.x, pr0.y + pad.y), text_col,
                    edge.trigger_label.c_str());
    }
  }

  // Nodes.
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const zelda3::SpriteStateNode* hovered_node = nullptr;
  for (const auto& node : cached_state_graph_.nodes) {
    const auto [n0, n1] = node_rect(node);
    const bool selected = (selected_graph_state_ == node.state_index);
    draw->AddRectFilled(n0, n1, selected ? node_sel_fill : node_fill,
                        6.0f * state_graph_zoom_);
    draw->AddRect(n0, n1, selected ? node_sel_border : border_col,
                  6.0f * state_graph_zoom_, selected ? 2.2f : 1.2f);

    if (state_graph_zoom_ >= 0.45f) {
      draw->PushClipRect(n0, n1, true);
      const std::string title =
          absl::StrFormat("#%d %s", node.state_index, node.label);
      draw->AddText(ImVec2(n0.x + 6.0f * state_graph_zoom_,
                           n0.y + 5.0f * state_graph_zoom_),
                    text_col, title.c_str());

      std::string sub;
      if (!node.animations.empty()) {
        const auto& a = node.animations.front();
        absl::StrAppendFormat(&sub, "Anim %d..%d (%d)", a.frame_start,
                              a.frame_end, a.frame_speed);
      }
      if (!node.message_ids.empty()) {
        if (!sub.empty())
          sub += "  ";
        absl::StrAppendFormat(&sub, "Msg $%04X",
                              node.message_ids.front() & 0xFFFF);
      }
      if (!sub.empty()) {
        draw->AddText(ImVec2(n0.x + 6.0f * state_graph_zoom_,
                             n0.y + 24.0f * state_graph_zoom_),
                      accent_col, sub.c_str());
      }
      if (!node.helper_badges.empty()) {
        draw->AddText(ImVec2(n0.x + 6.0f * state_graph_zoom_,
                             n0.y + 42.0f * state_graph_zoom_),
                      muted_col,
                      absl::StrJoin(node.helper_badges, ", ").c_str());
      }
      draw->PopClipRect();
    }

    if (hovered && mouse.x >= n0.x && mouse.x <= n1.x && mouse.y >= n0.y &&
        mouse.y <= n1.y) {
      hovered_node = &node;
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        selected_graph_state_ = node.state_index;
      }
    }
  }

  draw->AddRect(
      canvas_pos,
      ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
      border_col, 4.0f);
  draw->PopClipRect();

  if (hovered_node != nullptr && ShouldShowHoverDetails()) {
    ImGui::SetTooltip("#%d %s (%s:%d-%d)", hovered_node->state_index,
                      hovered_node->label.c_str(),
                      hovered_node->source_file.c_str(),
                      hovered_node->start_line, hovered_node->end_line);
  }

  // Selected state node inspector.
  const auto* sel_node = cached_state_graph_.FindNode(selected_graph_state_);
  if (sel_node == nullptr) {
    ImGui::TextDisabled("%s", tr("Click a state node to inspect its ASM and "
                                 "message triggers."));
    return;
  }

  ImGui::Separator();
  ImGui::Text("#%d  %s", sel_node->state_index, sel_node->label.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s:%d-%d", sel_node->source_file.c_str(),
                      sel_node->start_line, sel_node->end_line);

  if (!sel_node->helper_badges.empty()) {
    for (size_t i = 0; i < sel_node->helper_badges.size(); ++i) {
      gui::IdScope badge_scope(static_cast<int>(i));
      if (i > 0 && !ShouldWrapInlineButton("Sprite_PlayerCantPassThrough")) {
        ImGui::SameLine(0.0f, 4.0f);
      }
      gui::StatusBadge(sel_node->helper_badges[i].c_str(),
                       gui::ButtonType::Info);
    }
  }

  if (!sel_node->message_ids.empty()) {
    ImGui::TextDisabled("%s", tr("Message triggers:"));
    for (size_t i = 0; i < sel_node->message_ids.size(); ++i) {
      gui::IdScope msg_scope(static_cast<int>(i));
      const int msg_id = sel_node->message_ids[i];
      if (ImGui::SmallButton(
              absl::StrFormat("Open $%04X", msg_id & 0xFFFF).c_str())) {
        PublishEvent(
            JumpToMessageRequestEvent::Create(msg_id, context.session_id));
      }
      const std::string preview =
          FormatDialoguePreview(context.dialogue_text, msg_id, 140);
      if (!preview.empty()) {
        ImGui::SameLine();
        ImGui::TextWrapped("%s", preview.c_str());
      }
    }
  }

  for (size_t i = 0; i < cached_state_graph_.edges.size(); ++i) {
    const auto& edge = cached_state_graph_.edges[i];
    if (edge.from_state != sel_node->state_index)
      continue;
    gui::IdScope edge_scope(static_cast<int>(i));
    if (ImGui::SmallButton(absl::StrFormat("-> State #%d (%s)", edge.to_state,
                                           edge.trigger_label)
                               .c_str())) {
      selected_graph_state_ = edge.to_state;
    }
  }

  if (!sel_node->asm_snippet.empty()) {
    if (ImGui::BeginChild("##state_asm_snippet",
                          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 10.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextUnformatted(sel_node->asm_snippet.c_str());
    }
    ImGui::EndChild();
  }
}

}  // namespace yaze::editor
