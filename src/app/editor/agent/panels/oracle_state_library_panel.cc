#include "app/editor/agent/panels/oracle_state_library_panel.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include "app/editor/agent/play_session.h"
#include "app/editor/agent/review_board.h"

#ifdef _WIN32
#define popen _popen
#define pclose _pclose
#endif

#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/agent/agent_ui_theme.h"
#include "app/emu/mesen/mesen_client_registry.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"

namespace yaze {
namespace editor {

namespace {

// Status colors
ImVec4 GetStatusColor(const std::string& status) {
  if (status == "canon") {
    return ImVec4(0.2f, 0.8f, 0.2f, 1.0f);  // Green
  } else if (status == "draft") {
    return ImVec4(0.9f, 0.7f, 0.1f, 1.0f);  // Yellow
  } else if (status == "deprecated") {
    return ImVec4(0.5f, 0.5f, 0.5f, 1.0f);  // Gray
  } else if (status == "story") {
    return ImVec4(0.45f, 0.75f, 1.0f, 1.0f);
  } else if (status == "warp") {
    return ImVec4(0.75f, 0.6f, 1.0f, 1.0f);
  }
  return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
}

std::string GetStatusBadge(const std::string& status) {
  if (status == "canon")
    return "[CANON]";
  if (status == "draft")
    return "[draft]";
  if (status == "deprecated")
    return "[DEPR]";
  if (status == "story")
    return "[STORY]";
  if (status == "warp")
    return "[WARP]";
  return "[???]";
}

}  // namespace

OracleStateLibraryPanel::OracleStateLibraryPanel() {
  LoadManifest();
}

OracleStateLibraryPanel::~OracleStateLibraryPanel() = default;

void OracleStateLibraryPanel::SetClient(
    std::shared_ptr<emu::mesen::MesenSocketClient> client) {
  client_ = std::move(client);
}

void OracleStateLibraryPanel::RefreshLibrary() {
  LoadManifest();
  status_message_ = absl::StrFormat("Loaded %d states", entries_.size());
  status_is_error_ = false;
}

void OracleStateLibraryPanel::LoadManifest() {
  entries_.clear();
  const std::filesystem::path root = FindOracleProjectRoot();
  if (!root.empty()) {
    manifest_path_ =
        (root / "Data" / "debug" / "save_state_library.json").string();
  }
  const FeatureSavestateCatalog states = LoadFeatureSavestates(root);
  if (!states.library_root.empty() && !root.empty()) {
    library_root_ = (root / states.library_root).string();
  }
  for (const FeatureSavestate& state : states.states) {
    StateEntry entry;
    entry.catalog_id = "savestate:" + state.id;
    entry.id = state.id;
    entry.kind = "savestate";
    entry.label = state.label;
    entry.path = state.state_path;
    entry.status = state.status;
    entry.location = state.location;
    entry.tags = state.tags;
    entries_.push_back(std::move(entry));
  }

  const std::filesystem::path debug = root / "Data" / "debug";
  std::ifstream checkpoints_in(debug / "checkpoints.json");
  std::ifstream warps_in(debug / "warps.json");
  if (checkpoints_in && warps_in) {
    const std::string checkpoints(
        std::istreambuf_iterator<char>(checkpoints_in), {});
    const std::string warps(std::istreambuf_iterator<char>(warps_in), {});
    const PlayCatalog catalog = ParsePlayCatalog(checkpoints, warps);
    auto add = [this](const PlayJump& jump) {
      if (jump.todo)
        return;
      StateEntry entry;
      entry.catalog_id = jump.kind + ":" + jump.id;
      entry.id = jump.id;
      entry.kind = jump.kind;
      entry.checkpoint_id = jump.kind == "checkpoint" ? jump.id : "";
      entry.label = jump.label;
      entry.status = jump.kind == "checkpoint" ? "story" : "warp";
      entry.location = jump.reason;
      entries_.push_back(std::move(entry));
    };
    for (const PlayJump& jump : catalog.checkpoints)
      add(jump);
    for (const PlayJump& jump : catalog.entrances)
      add(jump);
    for (const PlayJump& jump : catalog.areas)
      add(jump);
  }

  if (entries_.empty() && !states.errors.empty()) {
    status_message_ = states.errors.front();
    status_is_error_ = true;
    return;
  }
  status_message_ = absl::StrFormat("Loaded %d jumps", entries_.size());
  status_is_error_ = false;
}

void OracleStateLibraryPanel::SaveManifest() {
  // Re-read the full manifest, update entries, and write back
  std::ifstream file_in(manifest_path_);
  if (!file_in.is_open()) {
    status_message_ = "Failed to open manifest for writing";
    status_is_error_ = true;
    return;
  }

  nlohmann::json data;
  try {
    data = nlohmann::json::parse(file_in);
  } catch (...) {
    status_message_ = "Failed to parse manifest for update";
    status_is_error_ = true;
    return;
  }
  file_in.close();

  // Update entries in the JSON
  if (data.contains("entries") && data["entries"].is_array()) {
    for (auto& entry_json : data["entries"]) {
      std::string id = entry_json.value("id", "");
      for (const auto& entry : entries_) {
        if (entry.id == id) {
          entry_json["status"] = entry.status;
          if (!entry.verified_by.empty()) {
            entry_json["verified_by"] = entry.verified_by;
            entry_json["verified_at"] = entry.verified_at;
          }
          if (!entry.deprecated_reason.empty()) {
            entry_json["deprecated_reason"] = entry.deprecated_reason;
          }
          break;
        }
      }
    }
  }

  std::ofstream file_out(manifest_path_);
  if (!file_out.is_open()) {
    status_message_ = "Failed to write manifest";
    status_is_error_ = true;
    return;
  }
  file_out << data.dump(2);
  status_message_ = "Manifest saved";
  status_is_error_ = false;
}

absl::Status OracleStateLibraryPanel::LoadState(const std::string& state_id) {
  const StateEntry* entry = nullptr;
  for (const auto& ent : entries_) {
    if (ent.catalog_id == state_id || ent.id == state_id) {
      entry = &ent;
      break;
    }
  }
  if (!entry) {
    return absl::NotFoundError("Jump not found: " + state_id);
  }
  if (entry->kind != "savestate") {
    return absl::FailedPreconditionError(absl::StrFormat(
        "%s '%s' is applied from Desktop Cheats or Android Progress. "
        "It stays selected for in-play feedback.",
        entry->kind == "checkpoint" ? "Checkpoint" : "Warp", entry->label));
  }
  std::shared_ptr<emu::mesen::MesenSocketClient> client = client_;
  if (!client)
    client = emu::mesen::MesenClientRegistry::GetClient();
  if (!client || !client->IsConnected()) {
    return absl::FailedPreconditionError(
        "Connect to Mesen2 to load a savestate");
  }
  FeatureSavestate state;
  state.id = entry->id;
  state.state_path = entry->path;
  const std::filesystem::path file =
      ResolveFeatureSavestatePath(FindOracleProjectRoot(), state);
  if (file.empty()) {
    return absl::NotFoundError("Savestate path is missing for " + entry->label);
  }
  if (auto status = client->LoadStateFile(file.string()); !status.ok()) {
    return status;
  }
  status_message_ = absl::StrFormat("Loaded: %s", entry->label);
  status_is_error_ = false;
  return absl::OkStatus();
}

absl::Status OracleStateLibraryPanel::VerifyState(const std::string& state_id) {
  for (auto& entry : entries_) {
    if (entry.id == state_id) {
      entry.status = "canon";
      entry.verified_by = "scawful";  // TODO(scawful): Make configurable
      entry.verified_at = absl::FormatTime(absl::RFC3339_full, absl::Now(),
                                           absl::UTCTimeZone());
      SaveManifest();
      status_message_ = absl::StrFormat("Verified: %s", entry.label.c_str());
      status_is_error_ = false;
      return absl::OkStatus();
    }
  }
  return absl::NotFoundError("State not found: " + state_id);
}

absl::Status OracleStateLibraryPanel::DeprecateState(
    const std::string& state_id, const std::string& reason) {
  for (auto& entry : entries_) {
    if (entry.id == state_id) {
      entry.status = "deprecated";
      entry.deprecated_reason = reason;
      SaveManifest();
      status_message_ = absl::StrFormat("Deprecated: %s", entry.label.c_str());
      status_is_error_ = false;
      return absl::OkStatus();
    }
  }
  return absl::NotFoundError("State not found: " + state_id);
}

void OracleStateLibraryPanel::Draw() {
  ImGui::PushID("OracleStateLibraryPanel");

  DrawToolbar();
  ImGui::Separator();

  // Main content area
  float details_width = 300.0f;
  ImVec2 avail = ImGui::GetContentRegionAvail();

  // Left side: state list
  ImGui::BeginChild("StateList", ImVec2(avail.x - details_width - 10, 0), true);
  DrawStateList();
  ImGui::EndChild();

  ImGui::SameLine();

  // Right side: details
  ImGui::BeginChild("StateDetails", ImVec2(details_width, 0), true);
  DrawStateDetails();
  ImGui::EndChild();

  // Dialogs
  DrawVerificationDialog();

  ImGui::PopID();
}

void OracleStateLibraryPanel::DrawToolbar() {
  // Refresh button
  if (ImGui::Button(ICON_MD_REFRESH " Refresh")) {
    RefreshLibrary();
  }
  ImGui::SameLine();

  // Filter toggles
  ImGui::Checkbox("Canon", &show_canon_);
  ImGui::SameLine();
  ImGui::Checkbox("Draft", &show_draft_);
  ImGui::SameLine();
  ImGui::Checkbox("Story", &show_story_);
  ImGui::SameLine();
  ImGui::Checkbox("Warps", &show_warps_);
  ImGui::SameLine();
  ImGui::Checkbox("Deprecated", &show_deprecated_);
  ImGui::SameLine();

  // Text filter
  ImGui::SetNextItemWidth(150);
  ImGui::InputTextWithHint("##filter", "Filter...", filter_text_,
                           sizeof(filter_text_));

  // Status message
  if (!status_message_.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(
        status_is_error_ ? ImVec4(1, 0.3f, 0.3f, 1) : ImVec4(0.3f, 1, 0.3f, 1),
        "%s", status_message_.c_str());
  }

  // Stats
  int canon_count = 0, draft_count = 0, depr_count = 0;
  for (const auto& e : entries_) {
    if (e.status == "canon")
      canon_count++;
    else if (e.status == "draft")
      draft_count++;
    else if (e.status == "deprecated")
      depr_count++;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("| %d canon, %d draft, %d deprecated", canon_count,
                      draft_count, depr_count);
}

void OracleStateLibraryPanel::DrawStateList() {
  std::string filter_lower(filter_text_);
  std::transform(filter_lower.begin(), filter_lower.end(), filter_lower.begin(),
                 ::tolower);

  int visible_index = 0;
  for (size_t i = 0; i < entries_.size(); ++i) {
    const auto& entry = entries_[i];

    // Filter by status
    if (entry.status == "canon" && !show_canon_)
      continue;
    if (entry.status == "draft" && !show_draft_)
      continue;
    if (entry.status == "story" && !show_story_)
      continue;
    if (entry.status == "warp" && !show_warps_)
      continue;
    if (entry.status == "deprecated" && !show_deprecated_)
      continue;

    // Filter by text
    if (!filter_lower.empty()) {
      std::string label_lower = entry.label;
      std::transform(label_lower.begin(), label_lower.end(),
                     label_lower.begin(), ::tolower);
      std::string id_lower = entry.id;
      std::transform(id_lower.begin(), id_lower.end(), id_lower.begin(),
                     ::tolower);
      if (label_lower.find(filter_lower) == std::string::npos &&
          id_lower.find(filter_lower) == std::string::npos) {
        continue;
      }
    }

    // Status badge
    ImGui::TextColored(GetStatusColor(entry.status), "%s",
                       GetStatusBadge(entry.status).c_str());
    ImGui::SameLine();

    // Selectable
    bool is_selected = (selected_index_ == static_cast<int>(i));
    if (ImGui::Selectable(entry.label.c_str(), is_selected,
                          ImGuiSelectableFlags_SpanAllColumns)) {
      selected_index_ = static_cast<int>(i);
    }

    // Context menu
    gui::ItemContextMenu(nullptr, [&]() {
      const std::string id =
          entry.catalog_id.empty() ? entry.id : entry.catalog_id;
      std::vector<gui::MenuItemSpec> items;
      items.emplace_back("Load in Mesen2", ICON_MD_PLAY_ARROW, [this, id]() {
        auto status = LoadState(id);
        if (!status.ok()) {
          status_message_ = std::string(status.message());
          status_is_error_ = true;
        }
      });
      items.back().separator_after = true;
      items.push_back(gui::CopyToClipboardItem("Copy State ID", id));
      if (entry.kind == "savestate" && entry.status == "draft") {
        items.emplace_back("Verify as Canon...", ICON_MD_CHECK,
                           [this, id = entry.id]() {
                             verify_target_id_ = id;
                             show_verify_dialog_ = true;
                           });
      }
      if (entry.kind == "savestate" && entry.status != "deprecated") {
        items.back().separator_after = true;
        // Opens the deprecate dialog, which does its own confirmation.
        const std::string source_id = entry.id;
        items.push_back(gui::MenuItemSpec::Destructive(
            "Deprecate...", ICON_MD_DELETE,
            [this, source_id]() {
              deprecate_target_id_ = source_id;
              show_deprecate_dialog_ = true;
            },
            /*confirm=*/false));
      }
      return items;
    });

    // Tooltip with tags
    if (ImGui::IsItemHovered() && !entry.tags.empty()) {
      ImGui::BeginTooltip();
      ImGui::Text("Tags: ");
      for (size_t t = 0; t < entry.tags.size(); ++t) {
        if (t > 0)
          ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "[%s]",
                           entry.tags[t].c_str());
      }
      ImGui::EndTooltip();
    }

    ++visible_index;
  }
}

void OracleStateLibraryPanel::DrawStateDetails() {
  if (selected_index_ < 0 ||
      selected_index_ >= static_cast<int>(entries_.size())) {
    ImGui::TextDisabled("Select a state to view details");
    return;
  }

  const auto& entry = entries_[selected_index_];

  // Header
  ImGui::TextColored(GetStatusColor(entry.status), "%s",
                     GetStatusBadge(entry.status).c_str());
  ImGui::SameLine();
  ImGui::Text("%s", entry.label.c_str());
  ImGui::Separator();

  if (ImGui::Button(ICON_MD_PLAY_ARROW " Load", ImVec2(-1, 0))) {
    auto status =
        LoadState(entry.catalog_id.empty() ? entry.id : entry.catalog_id);
    if (!status.ok()) {
      status_message_ = std::string(status.message());
      status_is_error_ = true;
    }
  }

  if (entry.kind == "savestate" && entry.status == "draft") {
    if (ImGui::Button(ICON_MD_CHECK " Verify as Canon", ImVec2(-1, 0))) {
      verify_target_id_ = entry.id;
      show_verify_dialog_ = true;
    }
  }

  if (entry.kind == "savestate" && entry.status != "deprecated") {
    if (ImGui::Button(ICON_MD_DELETE " Deprecate", ImVec2(-1, 0))) {
      deprecate_target_id_ = entry.id;
      std::memset(deprecate_reason_, 0, sizeof(deprecate_reason_));
      show_deprecate_dialog_ = true;
    }
  }

  ImGui::Separator();
  ImGui::Text("In-play note");
  ImGui::InputTextMultiline("##play_note", play_note_, sizeof(play_note_),
                            ImVec2(-1, 60));
  auto log_note = [this, &entry](const char* decision, const char* category) {
    PlayContext play;
    play.source = std::string(kPlaySourceYaze);
    play.kind = entry.kind;
    play.id = entry.id;
    play.label = entry.label;
    if (entry.kind == "savestate")
      play.savestate = entry.path;
    auto boards = DefaultReviewBoardsDirectory();
    if (!boards.ok()) {
      status_message_ = std::string(boards.status().message());
      status_is_error_ = true;
      return;
    }
    if (auto status =
            AppendPlayFeedback(*boards, decision, category, play_note_, play);
        !status.ok()) {
      status_message_ = std::string(status.message());
      status_is_error_ = true;
      return;
    }
    status_message_ = "Logged in-play feedback";
    status_is_error_ = false;
    std::memset(play_note_, 0, sizeof(play_note_));
  };
  if (ImGui::Button("Log bug"))
    log_note("needs_changes", "bug");
  ImGui::SameLine();
  if (ImGui::Button("Log review"))
    log_note("comment", "review");
  ImGui::SameLine();
  if (ImGui::Button("Looks good"))
    log_note("looks_good", "review");

  ImGui::Separator();

  // Info
  ImGui::Text("ID: %s", entry.id.c_str());
  ImGui::Text("Path: %s", entry.path.c_str());

  if (!entry.md5.empty()) {
    ImGui::Text("MD5: %s", entry.md5.substr(0, 16).c_str());
  }

  if (!entry.location.empty()) {
    ImGui::Text("Location: %s", entry.location.c_str());
  }

  if (entry.area > 0 || entry.link_x > 0) {
    ImGui::Text("Area: 0x%02X  Pos: (%d, %d)", entry.area, entry.link_x,
                entry.link_y);
  }

  if (entry.health > 0) {
    float ratio =
        static_cast<float>(entry.health) / std::max(1, entry.max_health);
    ImGui::Text("Health: %d/%d", entry.health, entry.max_health);
    ImGui::ProgressBar(ratio, ImVec2(-1, 0));
  }

  if (!entry.captured_by.empty()) {
    ImGui::Text("Captured by: %s", entry.captured_by.c_str());
  }

  if (!entry.verified_by.empty()) {
    ImGui::TextColored(ImVec4(0.2f, 0.8f, 0.2f, 1.0f), "Verified by: %s",
                       entry.verified_by.c_str());
    if (!entry.verified_at.empty()) {
      ImGui::TextDisabled("at %s", entry.verified_at.c_str());
    }
  }

  if (!entry.deprecated_reason.empty()) {
    ImGui::TextColored(ImVec4(0.8f, 0.3f, 0.3f, 1.0f), "Deprecated: %s",
                       entry.deprecated_reason.c_str());
  }

  // Tags
  if (!entry.tags.empty()) {
    ImGui::Separator();
    ImGui::Text("Tags:");
    for (const auto& tag : entry.tags) {
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "[%s]", tag.c_str());
    }
  }
}

void OracleStateLibraryPanel::DrawVerificationDialog() {
  // Verify dialog
  if (show_verify_dialog_) {
    ImGui::OpenPopup("Verify State");
    show_verify_dialog_ = false;
  }
  if (ImGui::BeginPopupModal("Verify State", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Promote '%s' to CANON status?", verify_target_id_.c_str());
    ImGui::TextDisabled("This marks the state as verified and trusted.");

    ImGui::InputText("Notes (optional)", verify_notes_, sizeof(verify_notes_));

    if (ImGui::Button("Verify", ImVec2(120, 0))) {
      auto status = VerifyState(verify_target_id_);
      if (!status.ok()) {
        status_message_ = std::string(status.message());
        status_is_error_ = true;
      }
      std::memset(verify_notes_, 0, sizeof(verify_notes_));
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  // Deprecate dialog
  if (show_deprecate_dialog_) {
    ImGui::OpenPopup("Deprecate State");
    show_deprecate_dialog_ = false;
  }
  if (ImGui::BeginPopupModal("Deprecate State", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Mark '%s' as DEPRECATED?", deprecate_target_id_.c_str());
    ImGui::TextDisabled("This excludes the state from testing.");

    ImGui::InputText("Reason", deprecate_reason_, sizeof(deprecate_reason_));

    if (ImGui::Button("Deprecate", ImVec2(120, 0))) {
      auto status = DeprecateState(deprecate_target_id_, deprecate_reason_);
      if (!status.ok()) {
        status_message_ = std::string(status.message());
        status_is_error_ = true;
      }
      std::memset(deprecate_reason_, 0, sizeof(deprecate_reason_));
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

}  // namespace editor
}  // namespace yaze
