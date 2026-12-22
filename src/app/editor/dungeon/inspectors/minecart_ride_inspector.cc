#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/editor/dungeon/inspectors/minecart_return_preview.h"
#include "app/editor/dungeon/inspectors/minecart_return_source.h"
#include "zelda3/dungeon/minecart_junction.h"
#include "zelda3/dungeon/minecart_switch_channel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/minecart_leg_choice.h"
#include "app/editor/dungeon/inspectors/minecart_ore_wagon.h"
#include "app/editor/dungeon/inspectors/minecart_recall_check.h"
#include "app/editor/dungeon/inspectors/minecart_rubble_preview.h"
#include "app/editor/dungeon/inspectors/minecart_stop_placement.h"
#include "app/editor/dungeon/ui/minecart/minecart_node_tool.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_inspector_helpers.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/minecart_object_semantics.h"

namespace yaze::editor {
namespace {

ImVec4 ThemeColorVec4(const gui::Color& c, float alpha = 1.0f) {
  return gui::ConvertColorToImVec4(c.WithAlpha(alpha));
}

ImU32 ThemeColorU32(const gui::Color& c, float alpha = 1.0f) {
  return ImGui::GetColorU32(ThemeColorVec4(c, alpha));
}

uint64_t ComputeRoomSetSignature(DungeonRoomStore* rooms, int focus_room_id,
                                 const std::vector<MinecartTrack>& tracks) {
  uint64_t sig = 14695981039346656037ULL;
  auto mix = [&](uint64_t v) {
    sig ^= v;
    sig *= 1099511628211ULL;
  };
  mix(static_cast<uint64_t>(focus_room_id));
  mix(tracks.size());
  for (const auto& t : tracks) {
    mix(static_cast<uint64_t>(t.id));
    mix(static_cast<uint64_t>(t.room_id));
    mix(static_cast<uint64_t>(t.start_x));
    mix(static_cast<uint64_t>(t.start_y));
  }
  if (!rooms) {
    return sig;
  }
  // Include all already-loaded rooms so cross-room changes invalidate cache.
  for (int room_id = 0; room_id < static_cast<int>(rooms->size()); ++room_id) {
    const auto* r = rooms->GetIfMaterialized(room_id);
    if (!r) {
      continue;
    }
    mix(static_cast<uint64_t>(room_id));
    mix(r->IsLoaded() ? 1 : 0);
    mix(r->AreSpritesLoaded() || r->sprites_dirty() ? 1 : 0);
    mix(r->GetSprites().size());
    mix(r->GetTileObjects().size());
    for (const auto& s : r->GetSprites()) {
      mix(static_cast<uint64_t>(s.id()) | (static_cast<uint64_t>(s.x()) << 8) |
          (static_cast<uint64_t>(s.y()) << 16) |
          (static_cast<uint64_t>(s.subtype()) << 24) |
          (static_cast<uint64_t>(s.layer()) << 33) |
          (static_cast<uint64_t>(s.deleted() ? 1 : 0) << 32));
    }
    for (const auto& o : r->GetTileObjects()) {
      mix(static_cast<uint64_t>(static_cast<uint16_t>(o.id_)) |
          (static_cast<uint64_t>(o.x_) << 16) |
          (static_cast<uint64_t>(o.y_) << 24) |
          (static_cast<uint64_t>(o.size_) << 32) |
          (static_cast<uint64_t>(o.GetLayerValue()) << 40));
    }
    const auto& cc = r->custom_collision();
    for (int i = 0; i < 64 * 64; ++i) {
      if (cc.HasOverride(i)) {
        mix(static_cast<uint64_t>(i) |
            (static_cast<uint64_t>(cc.tiles[i]) << 16));
      }
    }
  }
  return sig;
}

const char* StopTileDepartureLabel(uint8_t stop_tile) {
  switch (stop_tile) {
    case 0xB7:
      return "South ($B7)";
    case 0xB8:
      return "North ($B8)";
    case 0xB9:
      return "East ($B9)";
    case 0xBA:
      return "West ($BA)";
    default:
      return "None";
  }
}

uint8_t StopTileForIndex(int idx) {
  switch (idx) {
    case 0:
      return 0xB8;  // North
    case 1:
      return 0xB7;  // South
    case 2:
      return 0xB9;  // East
    case 3:
      return 0xBA;  // West
    default:
      return 0xB9;
  }
}

int IndexForStopTile(uint8_t tile) {
  switch (tile) {
    case 0xB8:
      return 0;  // North
    case 0xB7:
      return 1;  // South
    case 0xB9:
      return 2;  // East
    case 0xBA:
      return 3;  // West
    default:
      return 2;
  }
}

std::vector<int> CollectSeedRoomIds(DungeonCanvasViewer& viewer, int center) {
  std::set<int> ids;
  ids.insert(center);
  // Seed neighbors up to 2 hops on the 16x16 dungeon grid so nearby seam rides
  // trace cleanly without scanning all 336 rooms upfront.
  auto* rooms = viewer.rooms();
  const int room_count = zelda3::ResolveRoomCount(viewer.rom());
  auto add_neighbors = [&](int r) {
    for (int d = 0; d < 4; ++d) {
      int n = zelda3::DungeonNeighborRoom(r, d, room_count);
      if (n >= 0) {
        ids.insert(n);
      }
    }
  };
  add_neighbors(center);
  std::vector<int> first_hop(ids.begin(), ids.end());
  for (int r : first_hop) {
    add_neighbors(r);
  }
  if (rooms) {
    for (int r = 0; r < room_count; ++r) {
      if (rooms->GetIfMaterialized(r) != nullptr) {
        ids.insert(r);
      }
    }
  }
  return std::vector<int>(ids.begin(), ids.end());
}

void FocusRideTile(DungeonCanvasViewer& viewer, int room_id, int tile_x,
                   int tile_y) {
  if (room_id >= 0 && room_id != viewer.current_room_id()) {
    viewer.NavigateToRoom(room_id);
  }
  if (tile_x >= 0 && tile_y >= 0) {
    viewer.ScrollToTile(tile_x, tile_y);
    viewer.TriggerCanvasPingRect(tile_x * 8, tile_y * 8, 16, 16);
  }
}

bool HasKnownRecallSource(const project::YazeProject& project) {
  if (project.code_folder.empty())
    return false;
  const auto source =
      std::filesystem::path(project.GetAbsolutePath(project.code_folder)) /
      "Dungeons/d6_cart_circuit.asm";
  // Cache only source identity. Placement and collision follow the current
  // room model, including uncommitted edits, on every frame.
  struct Stamp {
    std::filesystem::path path;
    std::filesystem::file_time_type time;
    bool known = false;
  };
  static thread_local Stamp stamp;
  std::error_code error;
  const auto time = std::filesystem::last_write_time(source, error);
  if (error) {
    stamp = {};
    return false;
  }
  if (source != stamp.path || time != stamp.time) {
    const auto sha = core::ComputeSourceArtifactFileSha256(source);
    if (!sha.ok()) {
      stamp = {};
      return false;
    }
    stamp = {source, time, *sha == minecart_recall::kCircuitSha};
  }
  return stamp.known;
}

void DrawNetworkFindingsSection(DungeonCanvasViewer& viewer,
                                const zelda3::MinecartNetworkModel& network,
                                int room_id) {
  if (network.network_findings.empty()) {
    return;
  }
  int room_count = 0;
  for (const auto& f : network.network_findings) {
    if (f.room_id == room_id) {
      ++room_count;
    }
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const std::string header = absl::StrFormat(
      "Route findings (%d here / %zu total)###MinecartNetworkFindings",
      room_count, network.network_findings.size());
  const ImGuiTreeNodeFlags flags =
      room_count > 0 ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
  if (!ImGui::CollapsingHeader(header.c_str(), flags)) {
    return;
  }
  const auto key = ImGui::GetID("MinecartFindingsAll");
  auto* storage = ImGui::GetStateStorage();
  bool show_all_rooms = storage->GetBool(key, room_count == 0);
  if (ImGui::Checkbox("Show all rooms##MinecartFindingsAll", &show_all_rooms))
    storage->SetBool(key, show_all_rooms);
  int shown = 0;
  for (size_t i = 0; i < network.network_findings.size(); ++i) {
    const auto& f = network.network_findings[i];
    if (!show_all_rooms && f.room_id != room_id) {
      continue;
    }
    ++shown;
    ImGui::PushID(static_cast<int>(i));
    const bool is_error = f.severity == zelda3::MinecartAuditSeverity::kError;
    {
      gui::StyleColorGuard guard(
          ImGuiCol_Text,
          ThemeColorVec4(is_error ? theme.error : theme.warning));
      ImGui::TextWrapped("%s  $%03X (%d,%d): %s", is_error ? "[err]" : "[warn]",
                         f.room_id, f.x, f.y, f.message.c_str());
    }
    if (ImGui::SmallButton("Focus")) {
      FocusRideTile(viewer, f.room_id, f.x, f.y);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", f.code.c_str());
    ImGui::PopID();
  }
  if (shown == 0) {
    ImGui::TextDisabled("No findings in room $%03X.", room_id);
  }
}

void DrawRecallReview(DungeonCanvasViewer& viewer,
                      const zelda3::MinecartRoomRouteView& room) {
  if (room.room_id != 0xd7 && room.room_id != 0xd8)
    return;
  const auto* project = viewer.project();
  if (!project || !project->IsOracleCompatible())
    return;
  if (!HasKnownRecallSource(*project)) {
    ImGui::TextDisabled("Recall post rules unavailable.");
    return;
  }
  const auto* rooms = viewer.rooms();
  const auto* current = rooms ? rooms->GetIfLoaded(room.room_id) : nullptr;
  if (current && minecart_recall::MissingRecallTag(*current)) {
    ImGui::TextWrapped(
        "Recall posts need room tag $39. Check the tags in Room properties.");
  }
  for (const auto& post : minecart_recall::kPosts) {
    if (post.room != room.room_id)
      continue;
    const auto check = minecart_recall::Inspect(room, post);
    if (!check.needs_review())
      continue;
    ImGui::PushID(post.x);
    ImGui::TextWrapped("Check recall for route %d after the Veteran rescue.",
                       post.route);
    if (!check.matching_cart)
      ImGui::TextWrapped("No cart for this route is placed in this room.");
    if (!check.matching_stop)
      ImGui::TextWrapped("The destination needs a stop going %s.",
                         zelda3::MinecartDirName(post.departure));
    if (!check.solid_post_override)
      ImGui::TextWrapped("Check the four solid tiles under the post.");
    if (ImGui::SmallButton("Show post"))
      FocusRideTile(viewer, post.room, post.x, post.y);
    ImGui::SameLine();
    if (ImGui::SmallButton("Show destination"))
      FocusRideTile(viewer, post.room, post.dock_x, post.dock_y);
    ImGui::PopID();
  }
}

bool IsInspectorTrackObject(const zelda3::RoomObject& obj) {
  const int sub = obj.size_ & 0x1F;
  return zelda3::IsMinecartTrackVisualObject(obj.id_, sub);
}

bool IsInspectorRubbleObject(const zelda3::RoomObject& obj) {
  return obj.id_ == zelda3::kMinecartLooseRubbleObjectId &&
         (obj.size_ & 0x1F) == zelda3::kMinecartLooseRubbleSubtype;
}

const char* OutcomeFriendlyText(zelda3::MinecartRideOutcome outcome) {
  switch (outcome) {
    case zelda3::MinecartRideOutcome::kReachedDock:
      return "Reached a rail stop";
    case zelda3::MinecartRideOutcome::kBlockedByRubble:
      return "Stopped at loose rubble";
    case zelda3::MinecartRideOutcome::kBlockedByCart:
      return "Possible cart collision";
    case zelda3::MinecartRideOutcome::kBlockedByDecorativeArt:
      return "Blocked by decorative room object";
    case zelda3::MinecartRideOutcome::kWrongFacingStop:
      return "Stop bumper faces the wrong way";
    case zelda3::MinecartRideOutcome::kDerailOrDeadEnd:
      return "Rail dead-ends without a stop";
    case zelda3::MinecartRideOutcome::kLoop:
      return "Loops back onto track";
    case zelda3::MinecartRideOutcome::kStepLimit:
      return "Stopped at preview step limit";
  }
  return "Unknown outcome";
}

void DrawTraceSection(DungeonCanvasViewer& viewer,
                      const zelda3::MinecartNetworkModel& network,
                      int start_room_id, int start_x, int start_y,
                      uint8_t start_dir, int start_floor, int route_id,
                      const char* label) {
  auto& state = viewer.minecart_ride_state();
  bool refresh = false;
  const auto previous_mask = state.preview_switch_mask;

  // Switch previews affecting this network.
  if (!network.channels.empty()) {
    ImGui::TextDisabled("Preview switch channels:");
    for (const auto& [ch_id, ch] : network.channels) {
      if (ch_id < 0 || ch_id >= 32) {
        continue;
      }
      bool on = (state.preview_switch_mask >> ch_id) & 1u;
      std::string tag = absl::StrFormat("Ch %d##sw_prev_%d", ch_id, ch_id);
      const float width = ImGui::CalcTextSize(tag.c_str(), nullptr, true).x +
                          ImGui::GetFrameHeight() +
                          ImGui::GetStyle().ItemInnerSpacing.x;
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <=
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {
        ImGui::SameLine();
      }
      if (gui::AutoCheckbox(tag.c_str(), &on)) {
        if (on) {
          state.preview_switch_mask |= (1u << ch_id);
        } else {
          state.preview_switch_mask &= ~(1u << ch_id);
        }
        refresh = true;
      }
    }
  }

  // Switches and simulated rubble apply to the leg currently on the canvas.
  // The original test button always restarts at the selected dock.
  if (state.active_trace && state.active_trace->blocking_rubble) {
    const auto& rb = *state.active_trace->blocking_rubble;
    if (gui::AutoButton("Step: Clear next rubble")) {
      state.preview_rubble_states[{rb.room_id, rb.object_index}] =
          zelda3::RubbleSimState::kCleared;
      refresh = true;
    }
  }
  if (!state.preview_rubble_states.empty()) {
    int cleared = 0;
    for (const auto& entry : state.preview_rubble_states) {
      if (entry.second == zelda3::RubbleSimState::kCleared)
        ++cleared;
    }
    ImGui::TextDisabled("Cleared in preview: %d", cleared);
    if (gui::AutoButton("Reset rubble")) {
      state.preview_rubble_states.clear();
      refresh = true;
    }
  }
  const bool restart = workbench::DrawActionButton(label, ImVec2(-1, 0));
  gui::AutoRegisterLastItem("button", label);
  if (restart || refresh) {
    zelda3::MinecartRideTraceOptions opts;
    if (!restart && state.active_trace && !state.active_trace->steps.empty()) {
      const auto& first = state.active_trace->steps.front();
      opts.start_room_id = first.room_id;
      opts.start_tile_x = first.tile_x;
      opts.start_tile_y = first.tile_y;
      opts.start_dir = first.dir;
      opts.start_floor = first.floor;
      if (previous_mask == state.preview_switch_mask)
        KeepRideTurn(*state.active_trace, opts);
    } else {
      opts.start_room_id = start_room_id;
      opts.start_tile_x = start_x;
      opts.start_tile_y = start_y;
      opts.start_dir = start_dir;
      opts.start_floor = start_floor;
    }
    opts.route_id = route_id;
    opts.switch_channel_mask = state.preview_switch_mask;
    opts.rubble_states = state.preview_rubble_states;
    state.active_trace = zelda3::TraceMinecartRide(network, opts);
    state.has_switch_branches = false;
  }

  if (state.active_trace) {
    const auto& tr = *state.active_trace;
    ImGui::TextWrapped("%s in room 0x%03X (%d,%d) after %zu step(s).",
                       OutcomeFriendlyText(tr.outcome), tr.end_room_id,
                       tr.end_tile_x, tr.end_tile_y, tr.steps.size());
    // A three-way junction can send the cart to a different bumper even
    // with the same switch state. Offer one D-pad change on this leg.
    for (const auto& step : tr.steps) {
      if (step.rail_tile != 0xB6 &&
          (step.rail_tile < 0xBB || step.rail_tile > 0xBE))
        continue;
      const auto automatic =
          zelda3::MinecartJunctionDefault(step.rail_tile, step.dir);
      const auto selected = RideExit(tr, &step - tr.steps.data());
      for (uint8_t dir : {zelda3::kMinecartDirNorth, zelda3::kMinecartDirSouth,
                          zelda3::kMinecartDirWest, zelda3::kMinecartDirEast}) {
        if (!RideHasExit(step, dir))
          continue;
        gui::IdScope id(static_cast<int>(&step - tr.steps.data()));
        if (dir == selected) {
          ImGui::TextDisabled("Following %s at %03X (%d,%d)",
                              zelda3::MinecartDirName(dir), step.room_id,
                              step.tile_x, step.tile_y);
          continue;
        }
        const auto turn = absl::StrFormat(
            "%s %s at %03X (%d,%d)", dir == automatic ? "Default" : "Try",
            zelda3::MinecartDirName(dir), step.room_id, step.tile_x,
            step.tile_y);
        if (gui::AutoSmallButton(turn.c_str())) {
          const auto& first = tr.steps.front();
          zelda3::MinecartRideTraceOptions choice;
          choice.start_room_id = first.room_id;
          choice.start_tile_x = first.tile_x;
          choice.start_tile_y = first.tile_y;
          choice.start_floor = first.floor;
          choice.start_dir = first.dir;
          choice.route_id = route_id;
          choice.switch_channel_mask = state.preview_switch_mask;
          choice.rubble_states = state.preview_rubble_states;
          choice.turn_room = step.room_id;
          choice.turn_x = step.tile_x;
          choice.turn_y = step.tile_y;
          choice.turn_dir = dir;
          state.active_trace = zelda3::TraceMinecartRide(network, choice);
          return;
        }
      }
    }
    if (tr.outcome == zelda3::MinecartRideOutcome::kReachedDock) {
      if (IsOreWagonBerth(
              viewer.project() && viewer.project()->IsOracleCompatible(),
              start_room_id, route_id)) {
        ImGui::TextWrapped("The empty wagon returns to its berth on reload.");
        return;
      }
      ImGui::TextWrapped("%s Re-entry is unverified.",
                         MinecartStopPlacementText(network, route_id, tr));
      if (gui::AutoButton("Preview return from this stop")) {
        zelda3::MinecartRideTraceOptions back;
        back.start_room_id = tr.end_room_id;
        back.start_tile_x = tr.end_tile_x;
        back.start_tile_y = tr.end_tile_y;
        back.start_floor = tr.end_floor;
        back.route_id = route_id;
        back.switch_channel_mask = state.preview_switch_mask;
        back.rubble_states = state.preview_rubble_states;
        state.active_trace = zelda3::TraceMinecartRide(network, back);
        return;
      }
      const auto* project = viewer.project();
      const char* hint = project && project->IsOracleCompatible()
                             ? MinecartYardReturnHint(network, route_id, tr)
                             : nullptr;
      if (hint)
        ImGui::TextWrapped("%s", hint);
      else if ((tr.end_tile_x | tr.end_tile_y) & 1)
        ImGui::TextWrapped("This stop lies between 16px cart positions.");
    }
    if (tr.blocking_rubble) {
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      ImGui::TextColored(
          ThemeColorVec4(theme.warning), "Roadblock at 0x%03X (%d,%d) (%s)",
          tr.blocking_rubble->room_id, tr.blocking_rubble->tile_x,
          tr.blocking_rubble->tile_y,
          tr.blocking_rubble->is_registered_rubble ? "registered"
                                                   : "OVER 16 SLOTS");
      if (const auto* hint = GoronRubbleReturnHint(
              viewer.project() && viewer.project()->IsOracleCompatible(),
              route_id, network, tr))
        ImGui::TextWrapped("%s", hint);
    }
    for (size_t i = 0; i < tr.issues.size(); ++i) {
      const auto& issue = tr.issues[i];
      gui::IdScope issue_scope(static_cast<int>(i));
      std::string btn = absl::StrFormat("Go -> 0x%03X (%d,%d)", issue.room_id,
                                        issue.tile_x, issue.tile_y);
      if (ImGui::SmallButton(btn.c_str())) {
        FocusRideTile(viewer, issue.room_id, issue.tile_x, issue.tile_y);
      }
      ImGui::SameLine();
      ImGui::TextWrapped("%s", issue.message.c_str());
    }
  }
}

bool CheckArmedReturn(DungeonCanvasViewer& viewer, const zelda3::Room* room,
                      std::span<const MinecartTrack> tracks) {
  auto& state = viewer.minecart_ride_state();
  if (!state.move_return_dock_mode)
    return true;
  auto& interaction = viewer.object_interaction();
  std::optional<size_t> selected;
  if (interaction.HasEntitySelection()) {
    const auto entity = interaction.GetSelectedEntity();
    if (entity.type == EntityType::Sprite)
      selected = entity.index;
  }
  if (room && ReturnDockSourceMatches(state, *room, selected, tracks))
    return true;
  state.move_return_dock_mode = false;
  state.move_dock_stop_tile = 0;
  state.status_message =
      "Cart, route or collision changed. Select the dock again.";
  state.status_is_error = true;
  return false;
}

void DrawStatusBanner(const MinecartRideInspectorState& state) {
  if (state.status_message.empty()) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImVec4 color = state.status_is_error ? ThemeColorVec4(theme.error)
                                       : ThemeColorVec4(theme.success);
  gui::StyleColorGuard text_color(ImGuiCol_Text, color);
  ImGui::TextWrapped("%s", state.status_message.c_str());
}

}  // namespace

std::optional<zelda3::MinecartRoomInput> BuildMinecartRideRoomInput(
    DungeonRoomStore& rooms, int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms.size())) {
    return std::nullopt;
  }
  // Authored (loaded) rooms carry live unsaved edits, so they win.
  if (const auto* live = rooms.GetIfLoaded(room_id)) {
    return zelda3::BuildMinecartRoomInputFromRoom(*live);
  }
  // TryEnsureRoom only materializes an empty shell (no objects, sprites or
  // custom collision), which made cold neighbors invisible to the tracer and
  // stopped rides at the seam. Read such rooms from the ROM without mutating
  // the store.
  Rom* rom = rooms.rom();
  if (!rom || !rom->is_loaded()) {
    return std::nullopt;
  }
  auto inputs = zelda3::BuildMinecartRoomInputsFromRom(rom, {room_id});
  if (inputs.empty()) {
    return std::nullopt;
  }
  if (const auto* partial = rooms.GetIfMaterialized(room_id);
      partial && (partial->AreSpritesLoaded() || partial->sprites_dirty())) {
    inputs.front().sprites = partial->GetSprites();
  }
  return std::move(inputs.front());
}

const zelda3::MinecartNetworkModel* EnsureMinecartRideNetworkModel(
    DungeonCanvasViewer& viewer) {
  auto& state = viewer.minecart_ride_state();
  auto* panel = viewer.minecart_track_panel();
  auto* rooms = viewer.rooms();
  const int room_id = viewer.current_room_id();
  if (!rooms || room_id < 0) {
    return nullptr;
  }
  const std::vector<MinecartTrack> empty_tracks;
  const auto& panel_tracks = panel ? panel->GetBoundTracks() : empty_tracks;
  CheckArmedReturn(viewer, rooms->GetIfLoaded(room_id), panel_tracks);
  const uint64_t sig = ComputeRoomSetSignature(rooms, room_id, panel_tracks);
  if (state.network && state.network_room_id == room_id &&
      state.network_signature == sig) {
    return &(*state.network);
  }

  state.starts.clear();
  for (const auto& t : panel_tracks) {
    state.starts.push_back(
        zelda3::MinecartTrackStart{t.id, t.room_id, t.start_x, t.start_y});
  }
  // Ensure immediate grid neighbors are loaded for cross-room dock jumps and
  // route tracing.
  std::vector<int> seed_ids = CollectSeedRoomIds(viewer, room_id);
  // A remote return can be farther than the two-hop preview radius.
  if (const auto* focus = rooms->GetIfLoaded(room_id)) {
    for (const auto& cart : focus->GetSprites()) {
      if (cart.deleted() || cart.id() != zelda3::kMinecartSpriteId)
        continue;
      for (const auto& start : state.starts) {
        if (start.id == cart.subtype() && start.room_id > 0 &&
            start.room_id < static_cast<int>(rooms->size()) &&
            std::find(seed_ids.begin(), seed_ids.end(), start.room_id) ==
                seed_ids.end()) {
          seed_ids.push_back(start.room_id);
        }
      }
    }
  }
  std::vector<zelda3::MinecartRoomInput> inputs;
  inputs.reserve(seed_ids.size());
  for (int id : seed_ids) {
    if (auto input = BuildMinecartRideRoomInput(*rooms, id)) {
      inputs.push_back(std::move(*input));
    }
  }
  ReplaceRideNetwork(state,
                     zelda3::BuildMinecartNetworkModel(inputs, state.starts));
  state.network_room_id = room_id;
  state.network_signature = sig;
  // A home cart can move in another room without changing the track row.
  // Retire the gesture before drawing targets from the replacement network.
  CheckArmedReturn(viewer, rooms->GetIfLoaded(room_id), panel_tracks);
  return &(*state.network);
}

bool HasMinecartRideInspectorSelection(DungeonCanvasViewer& viewer) {
  auto& state = viewer.minecart_ride_state();
  if (state.move_return_dock_mode || state.link_lever_mode ||
      state.draw_rail_mode) {
    return true;
  }
  auto* rooms = viewer.rooms();
  const int room_id = viewer.current_room_id();
  if (!rooms || room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return false;
  }
  const auto& room = (*rooms)[room_id];
  auto& interaction = viewer.object_interaction();
  if (interaction.HasEntitySelection()) {
    const auto sel = interaction.GetSelectedEntity();
    if (sel.type == EntityType::Sprite &&
        sel.index < room.GetSprites().size()) {
      const uint8_t sid = room.GetSprites()[sel.index].id();
      return sid == zelda3::kMinecartSpriteId ||
             sid == zelda3::kMinecartLeverSpriteId ||
             sid == zelda3::kMinecartSwitchTrackSpriteId;
    }
  }
  const auto obj_indices = interaction.GetSelectedObjectIndices();
  if (obj_indices.size() == 1 &&
      obj_indices.front() < room.GetTileObjects().size()) {
    const auto& obj = room.GetTileObjects()[obj_indices.front()];
    return IsInspectorTrackObject(obj) || IsInspectorRubbleObject(obj);
  }
  return false;
}

void DrawMinecartRideInspector(DungeonCanvasViewer& viewer) {
  auto& state = viewer.minecart_ride_state();
  auto* rooms = viewer.rooms();
  auto* panel = viewer.minecart_track_panel();
  const int room_id = viewer.current_room_id();
  if (!rooms || room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return;
  }
  const auto& room = (*rooms)[room_id];
  const auto* network = EnsureMinecartRideNetworkModel(viewer);
  if (!network) {
    return;
  }
  const auto* room_view = network->FindRoom(room_id);
  auto& interaction = viewer.object_interaction();

  workbench::DrawInspectorSectionHeader(ICON_MD_TRAIN " Ride Inspector");
  DrawStatusBanner(state);
  if (room_view)
    DrawRecallReview(viewer, *room_view);
  DrawNetworkFindingsSection(viewer, *network, room_id);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // Active interactive gesture banner controls remain accessible even if canvas
  // click temporarily shifts focus.
  if (state.move_return_dock_mode) {
    if (room_id == state.move_dock_room &&
        InGoronBerthHeatZone(
            viewer.project() && viewer.project()->IsOracleCompatible(), room_id,
            state.move_dock_source_x, state.move_dock_source_y)) {
      ImGui::TextColored(ThemeColorVec4(theme.warning),
                         "Bare floor under this stop becomes hot.");
    }
    ImGui::TextWrapped("Click a highlighted rail to move the dock.");
    if (workbench::DrawActionButton("Cancel move return dock", ImVec2(-1, 0))) {
      state.move_return_dock_mode = false;
    }
  }
  if (state.link_lever_mode) {
    ImGui::TextColored(
        ThemeColorVec4(theme.warning),
        "Click a lever ($AF) or switch track ($B0) on canvas to link.");
    if (workbench::DrawActionButton("Cancel lever link", ImVec2(-1, 0))) {
      state.link_lever_mode = false;
    }
  }
  if (state.draw_rail_mode) {
    ImGui::TextColored(
        ThemeColorVec4(theme.success),
        "Drag along 16px centerline to draw rail. Release to preview/apply.");
    int style_idx = static_cast<int>(state.stroke_style);
    if (ImGui::Combo("Rail style##stroke", &style_idx,
                     "Floor rail\0Pit rail\0")) {
      state.stroke_style = static_cast<zelda3::RailStrokeStyle>(style_idx);
    }
    ImGui::Checkbox("Cap ends with stops##stroke", &state.stroke_cap_endpoints);
    if (workbench::DrawActionButton("Finish drawing rail", ImVec2(-1, 0))) {
      state.draw_rail_mode = false;
      state.stroke_points.clear();
      state.stroke_dragging = false;
    }
  }

  if (state.open_crossing_popup) {
    ImGui::OpenPopup("Ambiguous Rail Crossing##MinecartCrossing");
    state.open_crossing_popup = false;
  }
  if (ImGui::BeginPopupModal("Ambiguous Rail Crossing##MinecartCrossing",
                             nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (!state.draw_rail_mode || !state.pending_crossing_plan ||
        state.pending_crossing_plan->room_id != room_id ||
        state.stroke_points.empty()) {
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    ImGui::TextWrapped(
        "This rail stroke meets existing rails, turnouts, or switch tracks.");
    ImGui::Spacing();
    auto commit_with_policy = [&](zelda3::RailCrossingPolicy policy) {
      if (panel && panel->rail_stroke_callback()) {
        auto plan_or = zelda3::PlanRailCenterlineStroke(
            room, state.stroke_points, state.stroke_style, policy,
            state.stroke_cap_endpoints);
        if (!plan_or.ok()) {
          state.status_message = std::string(plan_or.status().message());
          state.status_is_error = true;
        } else {
          auto st = panel->rail_stroke_callback()(room_id, *plan_or);
          if (!st.ok()) {
            state.status_message = std::string(st.message());
            state.status_is_error = true;
          } else {
            state.status_message = "Applied rail stroke";
            state.status_is_error = false;
          }
        }
      }
      state.pending_crossing_plan.reset();
      state.stroke_points.clear();
      state.stroke_dragging = false;
      ImGui::CloseCurrentPopup();
    };
    if (ImGui::Button("Join as junction / cross", ImVec2(200, 0))) {
      commit_with_policy(zelda3::RailCrossingPolicy::kJunction);
    }
    if (ImGui::Button("Place on separate floor (BG2)", ImVec2(200, 0))) {
      commit_with_policy(zelda3::RailCrossingPolicy::kSeparateFloor);
    }
    if (ImGui::Button("Cancel stroke", ImVec2(200, 0))) {
      state.pending_crossing_plan.reset();
      state.stroke_points.clear();
      state.stroke_dragging = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  // Case 1: Selected Sprite ($A3 dock, $AF lever, or $B0 switch track).
  if (interaction.HasEntitySelection()) {
    const auto sel = interaction.GetSelectedEntity();
    if (sel.type == EntityType::Sprite &&
        sel.index < room.GetSprites().size()) {
      const auto& sprite = room.GetSprites()[sel.index];
      const int tx = sprite.x() * 2;
      const int ty = sprite.y() * 2;

      if (sprite.id() == zelda3::kMinecartSpriteId) {
        const int route_id = sprite.subtype();
        const auto* summary = network->FindRoute(route_id);
        const zelda3::MinecartDockInfo* dock_info = nullptr;
        if (room_view) {
          for (const auto& d : room_view->docks) {
            if (d.sprite_index == sel.index) {
              dock_info = &d;
              break;
            }
          }
        }

        const auto role =
            dock_info ? dock_info->role : zelda3::MinecartDockRole::kStandalone;
        bool verified =
            zelda3::HasConsistentDockStart(room, network->starts, route_id);
        for (const auto& start : network->starts) {
          if (!verified || start.id != route_id || start.room_id == room_id)
            continue;
          verified = HasUniqueRideHome(*network, start);
        }
        ImGui::Text(
            "Cart route: #%d (%s)", route_id,
            verified ? zelda3::MinecartDockRoleName(role) : "home unverified");
        const bool wagon = IsOreWagonBerth(
            viewer.project() && viewer.project()->IsOracleCompatible(), room_id,
            route_id);
        if (wagon) {
          ImGui::TextWrapped(
              "Ore wagon always departs west. Roll left into it "
              "with momentum to board.");
          if (!dock_info || dock_info->stop_tile != 0xBA)
            ImGui::TextWrapped(
                "Check the westbound stop ($BA) under the wagon.");
          switch (FindWagonWedge(room.GetSprites(), sprite.layer())) {
            case WagonWedge::kSameFloor:
              ImGui::TextWrapped("First ride: punch the wheel chock loose.");
              break;
            case WagonWedge::kAbsent:
              ImGui::TextWrapped("No separate chock. Punch the wagon first.");
              break;
            case WagonWedge::kOtherFloor:
              ImGui::TextWrapped(
                  "The chock is on another floor. It still "
                  "blocks the first ride until broken.");
              break;
            case WagonWedge::kMultiple:
              ImGui::TextWrapped(
                  "Multiple chocks. Each live chock blocks "
                  "the first ride until broken.");
              break;
          }
        } else {
          ImGui::Text("Departing: %s",
                      dock_info && dock_info->has_valid_stop
                          ? StopTileDepartureLabel(dock_info->stop_tile)
                          : "Missing $B7-$BA stop tile");
        }

        // Partner dock navigation.
        if (summary) {
          if (verified && role == zelda3::MinecartDockRole::kReturn &&
              summary->home_dock) {
            std::string jump_label = absl::StrFormat(
                "Go to home dock (0x%03X %d,%d)", summary->home_dock->room_id,
                summary->home_dock->tile_x, summary->home_dock->tile_y);
            if (workbench::DrawActionButton(jump_label.c_str(),
                                            ImVec2(-1, 0))) {
              FocusRideTile(viewer, summary->home_dock->room_id,
                            summary->home_dock->tile_x,
                            summary->home_dock->tile_y);
            }
          }
          for (size_t ri = 0; ri < summary->return_docks.size(); ++ri) {
            const auto& rd = summary->return_docks[ri];
            if (rd.room_id == room_id && rd.sprite_index == sel.index) {
              continue;
            }
            gui::IdScope dock_scope(static_cast<int>(ri));
            std::string jump_label =
                absl::StrFormat("Go to return dock (0x%03X %d,%d)", rd.room_id,
                                rd.tile_x, rd.tile_y);
            if (workbench::DrawActionButton(jump_label.c_str(),
                                            ImVec2(-1, 0))) {
              FocusRideTile(viewer, rd.room_id, rd.tile_x, rd.tile_y);
            }
          }
          if (!summary->competing_route_ids.empty()) {
            ImGui::TextColored(ThemeColorVec4(theme.error),
                               "Check the cart on route %d.",
                               summary->competing_route_ids.front());
          }
          for (int missing_r : summary->missing_restoration_rooms) {
            ImGui::TextWrapped(
                "Rubble can stop route %d in 0x%03X. No matching cart placed.",
                route_id, missing_r);
          }
        }

        if (!verified) {
          ImGui::TextWrapped(
              "Cannot verify the home dock. Check the start and cart before "
              "moving this cart.");
        } else if (role == zelda3::MinecartDockRole::kReturn &&
                   dock_info->layer != 0) {
          ImGui::TextWrapped("Return dock moves currently edit floor 0 only.");
        } else if (role == zelda3::MinecartDockRole::kReturn) {
          const char* move_label = state.move_return_dock_mode
                                       ? "Moving return dock..."
                                       : "Move return dock";
          const bool move =
              workbench::DrawActionButton(move_label, ImVec2(-1, 0));
          gui::AutoRegisterLastItem("button", move_label);
          if (move) {
            state.status_message.clear();
            state.status_is_error = false;
            state.move_return_dock_mode = true;
            state.link_lever_mode = false;
            state.draw_rail_mode = false;
            state.move_dock_route_id = route_id;
            state.move_dock_source_x = tx;
            state.move_dock_source_y = ty;
            state.move_dock_room = room_id;
            state.move_dock_stop_tile = 0;
          }
          if (state.move_return_dock_mode && state.move_dock_room == room_id &&
              state.move_dock_route_id == route_id &&
              state.move_dock_source_x == tx &&
              state.move_dock_source_y == ty) {
            constexpr const char* choices[] = {"From rail", "North ($B8)",
                                               "South ($B7)", "East ($B9)",
                                               "West ($BA)"};
            const int selected =
                state.move_dock_stop_tile
                    ? IndexForStopTile(state.move_dock_stop_tile) + 1
                    : 0;
            if (ImGui::BeginCombo("Return departure", choices[selected])) {
              for (int i = 0; i < IM_ARRAYSIZE(choices); ++i) {
                if (gui::AutoSelectable(choices[i], i == selected))
                  state.move_dock_stop_tile = i ? StopTileForIndex(i - 1) : 0;
                if (i == selected)
                  ImGui::SetItemDefaultFocus();
              }
              ImGui::EndCombo();
            } else {
              gui::AutoRegisterLastItem("combo", "Return departure");
            }
          }
        }

        const uint8_t depart =
            BerthDeparture(wagon, dock_info ? dock_info->depart_dir
                                            : zelda3::kMinecartDirNone);
        DrawTraceSection(viewer, *network, room_id, tx, ty, depart,
                         sprite.layer() == 1 ? 1 : 0, route_id, "Test ride");

        if (ImGui::CollapsingHeader("Technical details##CartTech")) {
          ImGui::Text("Sprite index: %zu  ID: 0x%02X  Subtype (route): %d",
                      sel.index, sprite.id(), route_id);
          ImGui::Text("Tile8 pos: (%d, %d)  Tile16 pos: (%d, %d)", tx, ty,
                      sprite.x(), sprite.y());
          ImGui::Text("Stop byte: 0x%02X  Interactive slots ($042C): %d/%d",
                      dock_info ? dock_info->stop_tile : 0,
                      room_view ? room_view->interactive_slot_count : 0,
                      zelda3::kMaxRoomInteractiveSlots);
          for (const auto& s : network->starts) {
            if (s.id == route_id && s.room_id > 0) {
              ImGui::Text("Start table: room 0x%03X  X=$%04X  Y=$%04X",
                          s.room_id, s.start_x, s.start_y);
            }
          }
        }
        return;
      }

      if (sprite.id() == zelda3::kMinecartLeverSpriteId ||
          sprite.id() == zelda3::kMinecartSwitchTrackSpriteId) {
        const bool is_lever = sprite.id() == zelda3::kMinecartLeverSpriteId;
        if (zelda3::IsMinecartBombchuTarget(room_id, sprite.id(),
                                            sprite.subtype())) {
          if (room_id == 0xD7) {
            const bool aligned =
                sprite.x() == 12 && sprite.y() == 12 && sprite.layer() == 0;
            ImGui::TextWrapped(
                aligned ? "Bombchu target. Moving it leaves the hit area here."
                        : "Bombchu target moved. The hit area stays at sprite "
                          "cell (12, 12) on the upper floor.");
          } else {
            ImGui::TextWrapped("Bombchu target. No rail channel.");
          }
          return;
        }
        const int channel = zelda3::MinecartRoomSwitchChannel(
            room.id(), sprite.id(), sprite.subtype());
        if (channel < 0) {
          ImGui::TextWrapped(is_lever && sprite.subtype() == 0x1E
                                 ? "Brakeman express lever. Rescue the "
                                   "Brakeman to enable speed control on route "
                                   "3. This lever does not change a junction."
                                 : "Reserved sprite flags. This actor cannot "
                                   "link to a switch.");
          return;
        }
        const auto* ch = network->FindChannel(channel);
        const bool form =
            is_lever && zelda3::IsMinecartFormLever(sprite.subtype());
        const char* kind =
            is_lever ? "Track Lever ($AF)" : "Switch Track ($B0)";
        if (form)
          kind = sprite.subtype() < 16 ? "Hammer stake" : "Goron bumper";
        ImGui::Text("%s · Channel %d", kind, channel);
        if (ch) {
          ImGui::Text("Shared across %zu room(s): %zu lever(s), %zu track(s)",
                      ch->affected_rooms.size(), ch->levers.size(),
                      ch->tracks.size());
          for (const auto& sw : ch->tracks) {
            if (sw.room_id == room_id && sw.sprite_index == sel.index) {
              continue;
            }
            std::string jump =
                absl::StrFormat("Go to switch 0x%03X (%d,%d)", sw.room_id,
                                sw.tile_x, sw.tile_y);
            if (ImGui::SmallButton(jump.c_str())) {
              FocusRideTile(viewer, sw.room_id, sw.tile_x, sw.tile_y);
            }
          }
        }

        // Preview Off/On branches on canvas.
        if (channel >= 0 && channel < 32) {
          bool preview_on = (state.preview_switch_mask >> channel) & 1u;
          if (ImGui::Checkbox("Preview switch State 1 (On)", &preview_on)) {
            if (preview_on) {
              state.preview_switch_mask |= (1u << channel);
            } else {
              state.preview_switch_mask &= ~(1u << channel);
            }
          }
        }

        // Keep the proposed channel alive until the separate Apply click.
        gui::IdScope room_scope(room_id);
        gui::IdScope sprite_scope(static_cast<int>(sel.index));
        gui::IdScope flags_scope((sprite.id() << 8) | sprite.subtype());
        auto* storage = ImGui::GetStateStorage();
        const auto pending = ImGui::GetID("Pending switch channel");
        int new_channel = storage->GetInt(pending, channel);
        if (ImGui::BeginCombo("Channel##SwitchChan",
                              std::to_string(new_channel).c_str())) {
          for (int n = 0; n < zelda3::kMinecartTrackSlotCount; ++n) {
            if (form ? n > 6
                     : zelda3::MinecartRoomSwitchChannel(room.id(), sprite.id(),
                                                         n) != n)
              continue;
            if (ImGui::Selectable(std::to_string(n).c_str(),
                                  n == new_channel)) {
              new_channel = n;
              storage->SetInt(pending, n);
            }
          }
          ImGui::EndCombo();
        }
        if (new_channel != channel) {
          const auto preview = zelda3::PreviewSwitchChannelChange(
              *network, room_id, tx, ty, new_channel);
          ImGui::TextWrapped("Affects %zu room(s) (%d lever(s) -> %d)",
                             preview.affected_rooms.size(),
                             preview.levers_in_old_channel,
                             preview.levers_in_new_channel);
          for (const auto& w : preview.warnings) {
            ImGui::TextColored(ThemeColorVec4(theme.warning), "%s", w.c_str());
          }
          if (panel && panel->switch_channel_callback() &&
              workbench::DrawActionButton("Apply channel change",
                                          ImVec2(-1, 0))) {
            auto st = panel->switch_channel_callback()(room_id, sel.index,
                                                       new_channel);
            storage->SetInt(pending, channel);
            if (!st.ok()) {
              state.status_message = std::string(st.message());
              state.status_is_error = true;
            } else {
              state.status_message =
                  absl::StrFormat("Updated switch channel to %d", new_channel);
              state.status_is_error = false;
            }
            return;
          }
        }

        if (panel && panel->switch_channel_callback() &&
            workbench::DrawActionButton(is_lever
                                            ? "Link to switch track on canvas"
                                            : "Link to lever on canvas",
                                        ImVec2(-1, 0))) {
          state.link_lever_mode = true;
          state.move_return_dock_mode = false;
          state.draw_rail_mode = false;
          state.link_source_room_id = room_id;
          state.link_source_sprite_index = sel.index;
          state.link_source_record = state.LinkRecord(sprite);
        }

        // Branch trace preview for Switch Track ($B0).
        if (!is_lever && room_view) {
          const uint8_t sw_tile = room_view->RailTileAt(tx, ty, 0);
          if (sw_tile >= 0xD0 && sw_tile <= 0xD3) {
            static const char* kDirs[] = {"North", "East", "South", "West"};
            static int approach_idx = 3;  // Default West
            ImGui::Combo("Approach dir##SwTrace", &approach_idx, kDirs, 4);
            static constexpr uint8_t kDirMasks[] = {
                zelda3::kMinecartDirNorth, zelda3::kMinecartDirEast,
                zelda3::kMinecartDirSouth, zelda3::kMinecartDirWest};
            if (workbench::DrawActionButton("Preview Off/On branches",
                                            ImVec2(-1, 0))) {
              state.active_switch_branches = zelda3::TraceSwitchTrackBranches(
                  *network, room_id, tx, ty, kDirMasks[approach_idx], -1);
              state.has_switch_branches = true;
            }
            if (state.has_switch_branches) {
              ImGui::Text("State 0 (Off): %s (0x%03X %d,%d)",
                          OutcomeFriendlyText(
                              state.active_switch_branches.first.outcome),
                          state.active_switch_branches.first.end_room_id,
                          state.active_switch_branches.first.end_tile_x,
                          state.active_switch_branches.first.end_tile_y);
              ImGui::Text("State 1 (On):  %s (0x%03X %d,%d)",
                          OutcomeFriendlyText(
                              state.active_switch_branches.second.outcome),
                          state.active_switch_branches.second.end_room_id,
                          state.active_switch_branches.second.end_tile_x,
                          state.active_switch_branches.second.end_tile_y);
            }
          }
        }

        if (ImGui::CollapsingHeader("Technical details##SwitchTech")) {
          ImGui::Text("Sprite index: %zu  ID: 0x%02X  Channel: %d", sel.index,
                      sprite.id(), channel);
          ImGui::Text("Tile8 pos: (%d, %d)", tx, ty);
          if (!is_lever && room_view) {
            ImGui::Text("Switch col tile: 0x%02X",
                        room_view->RailTileAt(tx, ty, 0));
          }
        }
        return;
      }
    }
  }

  // Case 2: Selected single Rail or Loose Rubble object.
  const auto obj_indices = interaction.GetSelectedObjectIndices();
  if (obj_indices.size() == 1 &&
      obj_indices.front() < room.GetTileObjects().size()) {
    const size_t obj_idx = obj_indices.front();
    const auto& obj = room.GetTileObjects()[obj_idx];

    if (IsInspectorRubbleObject(obj)) {
      ImGui::Text("Loose Rubble Roadblock (0x6E sub 2)");
      if (room_view) {
        bool registered = true;
        int slot_idx = -1;
        for (const auto& rb : room_view->roadblocks) {
          if (rb.object_index == obj_idx) {
            registered = rb.is_registered_rubble;
            slot_idx = rb.interactive_slot_index;
            break;
          }
        }
        ImGui::Text("Room interactive slots ($042C): %d / %d",
                    room_view->interactive_slot_count,
                    zelda3::kMaxRoomInteractiveSlots);
        if (!registered) {
          ImGui::TextColored(ThemeColorVec4(theme.error),
                             "Slot %d exceeds 16. Rubble cannot register.",
                             slot_idx + 1);
        } else {
          auto key = std::make_pair(room_id, obj_idx);
          const auto it = state.preview_rubble_states.find(key);
          int sim_idx = it == state.preview_rubble_states.end()
                            ? static_cast<int>(zelda3::RubbleSimState::kIntact)
                            : static_cast<int>(it->second);
          if (ImGui::Combo("Preview state##RubbleSim", &sim_idx,
                           "Intact\0Cracked\0Cleared\0")) {
            const auto value = static_cast<zelda3::RubbleSimState>(sim_idx);
            if (value == zelda3::RubbleSimState::kIntact) {
              state.preview_rubble_states.erase(key);
            } else {
              state.preview_rubble_states[key] = value;
            }
            InvalidateRidePreview(state);
          }
          for (const auto& [route, summary] : network->routes) {
            if (summary.missing_restoration_rubble.contains(key)) {
              ImGui::TextWrapped(
                  "This rubble can stop route %d. No matching cart is placed "
                  "here for re-entry.",
                  route);
            }
          }
        }
      }
      if (ImGui::CollapsingHeader("Technical details##RubbleTech")) {
        ImGui::Text("Object index: %zu  ID: 0x%03X  Size/sub: 0x%02X", obj_idx,
                    obj.id_, obj.size_);
        ImGui::Text("Tile8 pos: (%d, %d)  Layer list: %d", obj.x_, obj.y_,
                    obj.GetLayerValue());
      }
    } else if (IsInspectorTrackObject(obj)) {
      ImGui::Text("Rail Tile (object 0x%02X sub %d)", obj.id_,
                  obj.size_ & 0x1F);
      if (workbench::DrawActionButton("Draw rail centerline", ImVec2(-1, 0))) {
        state.draw_rail_mode = true;
        state.move_return_dock_mode = false;
        state.link_lever_mode = false;
        state.stroke_points.clear();
      }
      ImGui::Separator();
      // Attach return dock action directly from selected rail cell.
      std::vector<int> active_routes;
      for (const auto& s : network->starts) {
        if (s.room_id > 0) {
          active_routes.push_back(s.id);
        }
      }
      if (!active_routes.empty() && obj.GetLayerValue() == 1) {
        ImGui::TextWrapped("Return docks attach to floor 0 rails only.");
      } else if (!active_routes.empty() && ((obj.x_ | obj.y_) & 1)) {
        ImGui::TextWrapped("Choose a rail aligned to the 16px cart grid.");
      } else if (!active_routes.empty()) {
        if (std::find(active_routes.begin(), active_routes.end(),
                      state.attach_route_id) == active_routes.end()) {
          state.attach_route_id = active_routes.front();
        }
        ImGui::InputInt("Route ID##AttachDock", &state.attach_route_id);
        int dir_idx = IndexForStopTile(state.attach_stop_tile);
        if (ImGui::Combo(
                "Depart dir##AttachDock", &dir_idx,
                "North ($B8)\0South ($B7)\0East ($B9)\0West ($BA)\0")) {
          state.attach_stop_tile = StopTileForIndex(dir_idx);
        }
        if (panel && panel->node_placement_callback() &&
            workbench::DrawActionButton("Attach return dock here",
                                        ImVec2(-1, 0))) {
          MinecartNodeBrush brush;
          brush.kind = MinecartNodeKind::kReturnDock;
          brush.id = state.attach_route_id;
          brush.collision = state.attach_stop_tile;
          auto st =
              panel->node_placement_callback()(room_id, obj.x_, obj.y_, brush);
          if (!st.ok()) {
            state.status_message = std::string(st.message());
            state.status_is_error = true;
          } else {
            state.status_message =
                absl::StrFormat("Attached route %d return dock at (%d,%d)",
                                state.attach_route_id, obj.x_, obj.y_);
            state.status_is_error = false;
          }
        }
      }
      if (ImGui::CollapsingHeader("Technical details##RailObjTech")) {
        ImGui::Text("Object index: %zu  Tile8: (%d,%d)  Layer list: %d",
                    obj_idx, obj.x_, obj.y_, obj.GetLayerValue());
        if (room_view) {
          ImGui::Text("Derived runtime col tile: 0x%02X",
                      room_view->RailTileAt(obj.x_ & ~1, obj.y_ & ~1,
                                            obj.GetLayerValue() == 1 ? 1 : 0));
        }
      }
    }
  }
}

void DrawMinecartRideCanvasOverlay(DungeonCanvasViewer& viewer,
                                   const gui::CanvasRuntime& rt,
                                   zelda3::Room& room, int room_id) {
  auto& state = viewer.minecart_ride_state();
  const auto* network = EnsureMinecartRideNetworkModel(viewer);
  if (!network || !rt.draw_list) {
    return;
  }
  const auto* room_view = network->FindRoom(room_id);
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const DungeonCanvasTransform tf(rt.canvas_p0, rt.scrolling, rt.scale);

  // Auto-populate route/switch preview when selecting a dock ($A3), lever
  // ($AF), or switch track ($B0) on the canvas.
  auto& interaction = viewer.object_interaction();
  uint64_t sel_token = static_cast<uint64_t>(room_id + 1) << 32;
  if (interaction.HasEntitySelection()) {
    const auto sel = interaction.GetSelectedEntity();
    sel_token ^= (static_cast<uint64_t>(sel.type) << 16) ^ sel.index ^
                 state.network_signature;
    if (sel_token != state.auto_selection_token) {
      state.auto_selection_token = sel_token;
      state.active_trace.reset();
      state.has_switch_branches = false;
      if (room_view && sel.type == EntityType::Sprite &&
          sel.index < room.GetSprites().size()) {
        const auto& sp = room.GetSprites()[sel.index];
        if (sp.id() == zelda3::kMinecartSpriteId) {
          for (const auto& dock : room_view->docks) {
            if (dock.sprite_index != sel.index)
              continue;
            const bool wagon = IsOreWagonBerth(
                viewer.project() && viewer.project()->IsOracleCompatible(),
                room_id, dock.route_id);
            if (wagon || dock.has_valid_stop) {
              zelda3::MinecartRideTraceOptions opts;
              opts.start_room_id = room_id;
              opts.start_tile_x = dock.tile_x;
              opts.start_tile_y = dock.tile_y;
              opts.start_dir = BerthDeparture(wagon, dock.depart_dir);
              opts.start_floor = dock.layer == 1 ? 1 : 0;
              opts.route_id = dock.route_id;
              opts.switch_channel_mask = state.preview_switch_mask;
              opts.rubble_states = state.preview_rubble_states;
              state.active_trace = zelda3::TraceMinecartRide(*network, opts);
              break;
            }
          }
        } else if (sp.id() == zelda3::kMinecartLeverSpriteId ||
                   sp.id() == zelda3::kMinecartSwitchTrackSpriteId) {
          const auto* ch =
              network->FindChannel(zelda3::MinecartRoomSwitchChannel(
                  room.id(), sp.id(), sp.subtype()));
          if (ch && !ch->tracks.empty()) {
            const auto& sw = ch->tracks.front();
            // Pick a live incoming heading supported by the switch tile.
            const auto ports =
                zelda3::MinecartSwitchTileStatePorts(sw.switch_tile);
            uint8_t guess_dir = zelda3::kMinecartDirWest;
            if (ports.first & zelda3::kMinecartDirWest) {
              guess_dir = zelda3::kMinecartDirEast;
            } else if (ports.first & zelda3::kMinecartDirEast) {
              guess_dir = zelda3::kMinecartDirWest;
            } else if (ports.first & zelda3::kMinecartDirSouth) {
              guess_dir = zelda3::kMinecartDirNorth;
            } else if (ports.first & zelda3::kMinecartDirNorth) {
              guess_dir = zelda3::kMinecartDirSouth;
            }
            state.active_switch_branches = zelda3::TraceSwitchTrackBranches(
                *network, sw.room_id, sw.tile_x, sw.tile_y, guess_dir, -1);
            state.has_switch_branches = true;
          }
        }
      }
    }
  }

  auto cell_center = [&](int tx, int ty) {
    return tf.RoomPixelsToScreen(ImVec2((tx + 1) * 8.0f, (ty + 1) * 8.0f));
  };

  // Highlight active trace path & two-wheel roadblock stop.
  auto draw_trace = [&](const zelda3::MinecartRideTraceResult& trace,
                        ImU32 color) {
    ImVec2 prev{};
    bool has_prev = false;
    int prev_room = -1;
    for (const auto& step : trace.steps) {
      if (step.room_id != room_id) {
        has_prev = false;
        prev_room = step.room_id;
        continue;
      }
      ImVec2 p = cell_center(step.tile_x, step.tile_y);
      if (has_prev && prev_room == room_id) {
        rt.draw_list->AddLine(prev, p, color, 3.0f * std::max(0.75f, rt.scale));
      }
      prev = p;
      has_prev = true;
      prev_room = room_id;
    }
    if (trace.blocking_rubble && trace.blocking_rubble->room_id == room_id) {
      ImVec2 tl =
          tf.RoomPixelsToScreen(ImVec2(trace.blocking_rubble->tile_x * 8.0f,
                                       trace.blocking_rubble->tile_y * 8.0f));
      ImVec2 br = tf.RoomPixelsToScreen(
          ImVec2((trace.blocking_rubble->tile_x + 2) * 8.0f,
                 (trace.blocking_rubble->tile_y + 2) * 8.0f));
      rt.draw_list->AddRect(tl, br, ThemeColorU32(theme.warning, 1.0f), 2.0f,
                            2.5f);
    }
    for (const auto& issue : trace.issues) {
      if (issue.room_id == room_id && issue.tile_x >= 0 && issue.tile_y >= 0) {
        ImVec2 c = cell_center(issue.tile_x, issue.tile_y);
        rt.draw_list->AddCircle(c, 9.0f * rt.scale,
                                ThemeColorU32(theme.error, 0.94f), 16, 2.5f);
      }
    }
  };

  if (state.active_trace) {
    draw_trace(*state.active_trace, ThemeColorU32(theme.info, 0.86f));
  }
  if (state.has_switch_branches) {
    draw_trace(state.active_switch_branches.first,
               ThemeColorU32(theme.info, 0.82f));
    draw_trace(state.active_switch_branches.second,
               ThemeColorU32(theme.warning, 0.82f));
  }

  // When a switch/lever is selected, draw lines to same-channel sprites
  // in the current room.
  if (room_view && interaction.HasEntitySelection()) {
    const auto sel = interaction.GetSelectedEntity();
    if (sel.type == EntityType::Sprite &&
        sel.index < room.GetSprites().size()) {
      const auto& sp = room.GetSprites()[sel.index];
      if (sp.id() == zelda3::kMinecartLeverSpriteId ||
          sp.id() == zelda3::kMinecartSwitchTrackSpriteId) {
        const auto* ch = network->FindChannel(zelda3::MinecartRoomSwitchChannel(
            room.id(), sp.id(), sp.subtype()));
        if (ch) {
          ImVec2 origin = cell_center(sp.x() * 2, sp.y() * 2);
          for (const auto& l : ch->levers) {
            if (l.room_id == room_id && l.sprite_index != sel.index) {
              rt.draw_list->AddLine(origin, cell_center(l.tile_x, l.tile_y),
                                    ThemeColorU32(theme.warning, 0.82f), 2.0f);
            }
          }
          for (const auto& sw : ch->tracks) {
            if (sw.room_id == room_id && sw.sprite_index != sel.index) {
              rt.draw_list->AddLine(origin, cell_center(sw.tile_x, sw.tile_y),
                                    ThemeColorU32(theme.success, 0.82f), 2.0f);
            }
          }
        }
      }
    }
  }

  // Highlight only in the room where the move started.
  if (state.move_return_dock_mode && state.move_dock_room == room_id) {
    const auto candidates = PreviewReturnCells(state, room);
    for (const auto& cand : candidates) {
      ImVec2 tl =
          tf.RoomPixelsToScreen(ImVec2(cand.tile_x * 8.0f, cand.tile_y * 8.0f));
      ImVec2 br = tf.RoomPixelsToScreen(
          ImVec2((cand.tile_x + 2) * 8.0f, (cand.tile_y + 2) * 8.0f));
      ImU32 fill = cand.current_dock ? ThemeColorU32(theme.text_disabled, 0.35f)
                                     : ThemeColorU32(theme.info, 0.43f);
      ImU32 edge = cand.current_dock ? ThemeColorU32(theme.text_primary, 0.86f)
                                     : ThemeColorU32(theme.info, 0.94f);
      rt.draw_list->AddRectFilled(tl, br, fill);
      rt.draw_list->AddRect(tl, br, edge, 0.0f, 1.5f);
      if (!cand.current_dock && rt.hovered &&
          ImGui::IsMouseHoveringRect(tl, br)) {
        const auto stop = state.move_dock_stop_tile ? state.move_dock_stop_tile
                                                    : cand.inferred_stop_tile;
        ImGui::SetTooltip("Route %d returns %s", state.move_dock_route_id,
                          StopTileDepartureLabel(stop));
      }
    }
  }

  // Highlight rail stroke polyline during drag.
  if (state.draw_rail_mode && !state.stroke_points.empty()) {
    for (size_t i = 0; i < state.stroke_points.size(); ++i) {
      const auto [sx, sy] = state.stroke_points[i];
      ImVec2 tl = tf.RoomPixelsToScreen(ImVec2(sx * 8.0f, sy * 8.0f));
      ImVec2 br =
          tf.RoomPixelsToScreen(ImVec2((sx + 2) * 8.0f, (sy + 2) * 8.0f));
      rt.draw_list->AddRectFilled(tl, br, ThemeColorU32(theme.success, 0.39f));
      rt.draw_list->AddRect(tl, br, ThemeColorU32(theme.success, 0.94f), 0.0f,
                            1.5f);
      if (i > 0) {
        rt.draw_list->AddLine(cell_center(state.stroke_points[i - 1].first,
                                          state.stroke_points[i - 1].second),
                              cell_center(sx, sy),
                              ThemeColorU32(theme.success, 0.94f), 2.5f);
      }
    }
  }
}

bool HandleMinecartRideCanvasInput(DungeonCanvasViewer& viewer,
                                   const gui::CanvasRuntime& rt,
                                   zelda3::Room& room, int room_id) {
  auto& state = viewer.minecart_ride_state();
  auto* panel = viewer.minecart_track_panel();
  if (!state.move_return_dock_mode && !state.link_lever_mode &&
      !state.draw_rail_mode) {
    return false;
  }
  if (!viewer.IsObjectInteractionEnabled() || viewer.header_read_only()) {
    return false;
  }
  if (!rt.hovered && !state.stroke_dragging) {
    return false;
  }

  const DungeonCanvasTransform tf(rt.canvas_p0, rt.scrolling, rt.scale);
  const auto [rx, ry] = tf.ScreenToRoomTiles(ImGui::GetIO().MousePos, 8);
  const int aligned_x = std::clamp(rx & ~1, 0, 62);
  const int aligned_y = std::clamp(ry & ~1, 0, 62);

  if (state.move_return_dock_mode) {
    if (state.move_dock_room != room_id) {
      state.move_return_dock_mode = false;
      state.status_message = "Room changed. Select the return dock again.";
      state.status_is_error = true;
      return true;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      state.move_return_dock_mode = false;
      return true;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && panel &&
        panel->node_placement_callback()) {
      if (!CheckArmedReturn(viewer, &room, panel->GetBoundTracks()))
        return true;
      const auto candidates = PreviewReturnCells(state, room);
      const auto target = state.ReturnDockTarget(room_id, rx, ry, candidates);
      if (!target) {
        state.status_message =
            "Choose a highlighted rail away from the current dock.";
        state.status_is_error = true;
        return true;
      }
      const uint8_t stop_tile = *target;
      MinecartNodeBrush brush;
      brush.kind = MinecartNodeKind::kReturnDock;
      brush.id = state.move_dock_route_id;
      brush.collision = stop_tile;
      brush.source_x = state.move_dock_source_x;
      brush.source_y = state.move_dock_source_y;
      brush.expected_collision = room.custom_collision();
      auto st = panel->node_placement_callback()(room_id, aligned_x, aligned_y,
                                                 brush);
      if (!st.ok()) {
        state.status_message = std::string(st.message());
        state.status_is_error = true;
      } else {
        state.move_dock_source_x = aligned_x;
        state.move_dock_source_y = aligned_y;
        state.move_dock_stop_tile = stop_tile;
        state.move_return_dock_mode = false;
        state.status_message = absl::StrFormat("Moved return dock to (%d,%d)",
                                               aligned_x, aligned_y);
        state.status_is_error = false;
      }
      return true;
    }
    return true;
  }

  if (state.link_lever_mode) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      state.link_lever_mode = false;
      return true;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && panel &&
        panel->switch_channel_callback()) {
      auto* rooms = viewer.rooms();
      const auto* source =
          rooms ? rooms->GetIfLoaded(state.link_source_room_id) : nullptr;
      if (!source ||
          !state.LinkSourceMatches(source->id(), source->GetSprites())) {
        state.status_message = "The source changed. Select the control again.";
        state.status_is_error = true;
        state.link_lever_mode = false;
        return true;
      }
      const auto channel =
          state.LinkPeerChannel(room_id, room.GetSprites(), rx, ry);
      if (!channel) {
        state.status_message = "Choose one matching lever or switch track.";
        state.status_is_error = true;
        return true;
      }
      auto st = panel->switch_channel_callback()(
          state.link_source_room_id, state.link_source_sprite_index, *channel);
      state.status_is_error = !st.ok();
      state.status_message =
          st.ok() ? absl::StrFormat("Linked switch channel %d", *channel)
                  : std::string(st.message());
      state.link_lever_mode = false;
      return true;
    }
    return true;
  }

  if (state.draw_rail_mode) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      state.draw_rail_mode = false;
      state.stroke_points.clear();
      state.stroke_dragging = false;
      return true;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      state.stroke_dragging = true;
      state.stroke_points.clear();
      state.stroke_points.emplace_back(aligned_x, aligned_y);
      return true;
    }
    if (state.stroke_dragging && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (!state.stroke_points.empty()) {
        auto [px, py] = state.stroke_points.back();
        if (px != aligned_x || py != aligned_y) {
          // Clamp each stroke hop orthogonally so mouse diagonals stay valid
          // L-bends along cardinal axes.
          if (px != aligned_x && py != aligned_y) {
            if (std::abs(aligned_x - px) >= std::abs(aligned_y - py)) {
              state.stroke_points.emplace_back(aligned_x, py);
              state.stroke_points.emplace_back(aligned_x, aligned_y);
            } else {
              state.stroke_points.emplace_back(px, aligned_y);
              state.stroke_points.emplace_back(aligned_x, aligned_y);
            }
          } else {
            state.stroke_points.emplace_back(aligned_x, aligned_y);
          }
        }
      }
      return true;
    }
    if (state.stroke_dragging &&
        ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
      state.stroke_dragging = false;
      if (panel && panel->rail_stroke_callback() &&
          !state.stroke_points.empty()) {
        auto plan_or = zelda3::PlanRailCenterlineStroke(
            room, state.stroke_points, state.stroke_style,
            zelda3::RailCrossingPolicy::kAskAmbiguous,
            state.stroke_cap_endpoints);
        if (!plan_or.ok()) {
          state.status_message = std::string(plan_or.status().message());
          state.status_is_error = true;
          state.stroke_points.clear();
        } else if (!plan_or->ambiguous_crossings.empty()) {
          state.pending_crossing_plan = std::move(*plan_or);
          state.open_crossing_popup = true;
        } else {
          auto st = panel->rail_stroke_callback()(room_id, *plan_or);
          if (!st.ok()) {
            state.status_message = std::string(st.message());
            state.status_is_error = true;
          } else {
            state.status_message = absl::StrFormat(
                "Drew %zu rail cell(s)", plan_or->touched_cells.size());
            state.status_is_error = false;
          }
          state.stroke_points.clear();
        }
      }
      return true;
    }
    return true;
  }

  return false;
}

}  // namespace yaze::editor
