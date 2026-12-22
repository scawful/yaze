#include "app/editor/editor_control_json_args.h"
#include "app/editor/editor_control_schema.h"
#include "app/editor/editor_manager.h"
#include "app/editor/system/session/oracle_run.h"

#ifdef YAZE_WITH_JSON
#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/application.h"
#include "app/controller.h"
#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/agent/ui/review_boards/review_boards_view.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "app/editor/editor_context_snapshot.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/live_proposals_panel.h"
#include "app/editor/overworld/pencil_link.h"
#include "app/editor/overworld/tablet_stroke.h"
#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/project_workflow_status.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/platform/sdl_compat.h"
#include "core/custom_gfx_manifest.h"
#include "core/custom_gfx_wall_kit.h"
#include "core/project.h"
#include "core/project_editor_lock.h"
#include "core/proposal_queue.h"
#include "core/proposal_workspace.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/custom_object_authoring.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/dungeon/water_fill_zone.h"
#endif

namespace yaze {
namespace editor {

namespace {

int ResolveControlRoomCap(const Rom* rom) {
  return (rom != nullptr && rom->is_loaded())
             ? zelda3::ResolveRoomCount(rom->vector())
             : zelda3::kMaxExpandedDungeonRooms;
}

int ParseControlRoomIdValue(const nlohmann::json& value, int room_count,
                            std::string_view label) {
  const int cap = std::max(1, room_count);
  const auto invalid = [&]() {
    return std::invalid_argument(absl::StrFormat(
        "%s must be an integer or hex room ID from 0 to %d", label, cap - 1));
  };
  if (value.is_number_integer() && !value.is_boolean()) {
    const int64_t candidate = value.get<int64_t>();
    if (candidate < 0 || candidate >= cap) {
      throw invalid();
    }
    return static_cast<int>(candidate);
  }
  if (!value.is_string()) {
    throw invalid();
  }
  std::string text = value.get<std::string>();
  absl::StripAsciiWhitespace(&text);
  std::string_view digits = text;
  if (absl::StartsWith(digits, "$")) {
    digits.remove_prefix(1);
  } else if (absl::StartsWithIgnoreCase(digits, "0x")) {
    digits.remove_prefix(2);
  } else {
    throw invalid();
  }
  if (digits.empty()) {
    throw invalid();
  }
  for (unsigned char ch : digits) {
    if (!std::isxdigit(ch)) {
      throw invalid();
    }
  }
  uint32_t parsed = 0;
  const auto [ptr, ec] =
      std::from_chars(digits.data(), digits.data() + digits.size(), parsed, 16);
  if (ec != std::errc{} || ptr != digits.data() + digits.size() ||
      parsed >= static_cast<uint32_t>(cap)) {
    throw invalid();
  }
  return static_cast<int>(parsed);
}

std::optional<int> OptionalControlRoomIdArg(const nlohmann::json& body,
                                            const char* field, int room_count) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return std::nullopt;
  }
  return ParseControlRoomIdValue(body.at(field), room_count, field);
}

// The ordinary control endpoint stays loopback only. The paired bridge can
// request a snapshot, move the canvas, choose a tile, or paint one stroke.
// No arbitrary commands or file paths are accepted from the device.
inline nlohmann::json PencilControl(OverworldEditor& ow, size_t session,
                                    const nlohmann::json& msg) {
  using J = nlohmann::json;
  auto& link = GetPencilLink();
  auto* nav = ow.ActiveCanvasNav();
  auto fail = [](int status, const char* reason) -> J {
    return {{"http_status", status}, {"status", "error"}, {"error", reason}};
  };
  if (!link.active() || link.editor != &ow || !nav || link.nav != nav ||
      link.frame < ImGui::GetFrameCount() - 1 || !nav->viewport_known() ||
      !ow.GetCanvasLayout().IsUnified() ||
      ow.unified_world_visibility().Mask() != 5)
    return fail(403, "Enable Live Pencil in the Light + Special overworld");
  const std::string op = msg.at("op").get<std::string>();
  const bool editing = op != "read";
  if (editing &&
      (link.blocked || nav->is_panning() || link.pending.has_value() ||
       ImGui::IsAnyItemActive() ||
       ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) ||
       ImGui::GetIO().WantTextInput || !ow.tile_painting() ||
       ow.tile_painting()->HasActiveGesture() || ow.event_overlay_edit_mode()))
    return fail(409, "Mac canvas busy");
  const int map = ow.current_map_id();
  if (map < 0 || map >= 192 || map / 64 == 1 ||
      !ow.ReadLiveMapCell(map, 0, 0).ok())
    return fail(409, "Map unavailable");
  const auto& bmp = ow.map_bitmap(map);
  const auto* pal = platform::GetSurfacePalette(bmp.surface());
  if (!bmp.is_active() || bmp.width() != 512 || bmp.height() != 512 ||
      bmp.size() != 512 * 512 || !pal || !pal->colors || pal->ncolors < 1 ||
      pal->ncolors > 256)
    return fail(409, "Map still rendering");
  std::vector<std::array<uint8_t, 4>> colors;
  for (int i = 0; i < pal->ncolors; i++) {
    auto c = pal->colors[i];
    colors.push_back({c.r, c.g, c.b, 255});
  }
  std::vector<uint16_t> tiles;
  tiles.reserve(1024);
  for (int i = 0; i < 1024; ++i) {
    auto t = ow.ReadLiveMapCell(map, i % 32, i / 32);
    if (!t.ok())
      return fail(409, "Unavailable cell");
    tiles.push_back(*t);
  }
  const auto size = nav->viewport_size();
  const float scale = ow.ow_map_canvas().global_scale();
  if (!(scale > 0 && size.x > 0 && size.y > 0))
    return fail(409, "No canvas");
  const ImVec2 scroll = link.pending.value_or(link.scroll);
  const J viewport = {{"x", (scroll.x + size.x / 2) / scale},
                      {"y", (scroll.y + size.y / 2) / scale},
                      {"width", size.x / scale},
                      {"height", size.y / scale}};
  const auto target = core::ComputeSourceArtifactSha256(
      std::to_string(session) + "/" +
      std::to_string(link.expires.time_since_epoch().count()) + "/" +
      std::to_string(map));
  const int brush = ow.current_tile16_id();
  if (brush < 0 || brush >= ow.EditableTile16Count())
    return fail(409, "Choose a Tile16");
  std::string material = target + "/" + std::to_string(link.sequence) + "/" +
                         std::to_string(brush) + "/" + viewport.dump();
  material.append(reinterpret_cast<const char*>(tiles.data()),
                  tiles.size() * sizeof(uint16_t));
  material.append(reinterpret_cast<const char*>(bmp.data()), bmp.size());
  material.append(reinterpret_cast<const char*>(colors.data()),
                  colors.size() * 4);
  const auto rev = core::ComputeSourceArtifactSha256(material);
  if (!editing) {
    if (msg.value("revision", "") == rev && msg.value("target", "") == target)
      return J{{"same", true}};
    std::vector<uint8_t> pixels(bmp.data(), bmp.data() + bmp.size());
    auto png = util::EncodeIndexedPng(512, 512, pixels, colors);
    if (!png.ok())
      return fail(503, "Cannot render map");
    J out = {
        {"target", target},
        {"revision", rev},
        {"map", map},
        {"brush", brush},
        {"tiles", tiles},
        {"viewport", viewport},
        {"png", absl::Base64Escape(absl::string_view(
                    reinterpret_cast<const char*>(png->data()), png->size()))}};
    const auto& atlas = ow.tile16_blockset().atlas;
    if (atlas.is_active() && atlas.width() == 128 && atlas.height() > 0 &&
        atlas.height() <= 8192 && atlas.size() == 128 * atlas.height()) {
      const auto count =
          std::min(ow.EditableTile16Count(), (atlas.height() / 16) * 8);
      const auto key = core::ComputeSourceArtifactSha256(
          target +
          std::string(reinterpret_cast<const char*>(atlas.data()),
                      atlas.size()) +
          std::string(reinterpret_cast<const char*>(colors.data()),
                      colors.size() * 4));
      out["atlasKey"] = key;
      out["tileCount"] = count;
      if (key != msg.value("atlasKey", "")) {
        auto encoded =
            util::EncodeIndexedPng(128, atlas.height(), atlas.vector(), colors);
        if (encoded.ok())
          out["atlas"] = absl::Base64Escape(absl::string_view(
              reinterpret_cast<const char*>(encoded->data()), encoded->size()));
      }
    }
    return out;
  }
  if (msg.at("target") != target || msg.at("revision") != rev)
    return fail(409, "View changed");
  if (op == "navigate") {
    const double x = msg.at("x").get<double>(), y = msg.at("y").get<double>(),
                 width = msg.at("width").get<double>();
    if (!(x >= 0 && x <= 8224 && y >= 0 && y <= 4096 && width >= 1 &&
          width <= 65536))
      return fail(400, "Bad viewport");
    nav->SetZoomScale(size.x / width);
    const float z = ow.ow_map_canvas().global_scale();
    link.pending = ImVec2(std::round(std::max(0., x * z - size.x / 2)),
                          std::round(std::max(0., y * z - size.y / 2)));
  } else if (op == "select") {
    auto value = [](const J& n, int cap) -> int {
      return n.is_number_unsigned() &&
                     n.get<uint64_t>() < static_cast<uint64_t>(cap)
                 ? n.get<int>()
                 : -1;
    };
    const int next = value(msg.at("map"), 192);
    const int tile = msg.contains("brush")
                         ? value(msg.at("brush"), ow.EditableTile16Count())
                         : brush;
    if (next < 0 || next / 64 == 1 || tile < 0 ||
        !ow.ReadLiveMapCell(next, 0, 0).ok())
      return fail(400, "Invalid selection");
    if (next != map) {
      if (ow.map_pinned() || msg.contains("brush"))
        return fail(409, "Unpin the map first");
      ow.SelectMapForEditing(next);
      nav->SuspendHoverFollowUntilMouseMoves();
    } else if (msg.contains("brush")) {
      ow.RequestTile16Selection(tile);
    }
    if (ow.current_map_id() != next ||
        (msg.contains("brush") && ow.current_tile16_id() != tile))
      return fail(409, "Selection pending");
  } else if (op == "paint") {
    const auto packed = msg.at("packed").get<std::string>();
    if (packed.empty() || packed.size() % 12 || packed.size() > 12288 ||
        packed.find_first_not_of("0123456789abcdef") != std::string::npos)
      return fail(400, "Bad stroke encoding");
    J list = J::array();
    for (size_t pos = 0; pos < packed.size(); pos += 12) {
      auto num = [&](int start, int length) {
        unsigned n = 0;
        std::from_chars(packed.data() + pos + start,
                        packed.data() + pos + start + length, n, 16);
        return n;
      };
      list.push_back({{"x", num(0, 2)},
                      {"y", num(2, 2)},
                      {"before", num(4, 4)},
                      {"after", num(8, 4)}});
    }
    J stroke = {
        {"target", target}, {"revision", rev}, {"cells", std::move(list)}};
    auto cells = TabletStroke(stroke.dump(), target, rev, tiles,
                              ow.EditableTile16Count());
    if (!cells.ok())
      return fail(409, "Invalid or stale stroke");
    auto changed = ow.ApplyTile16Stencil(map, *cells);
    if (!changed.ok() || *changed != static_cast<int>(cells->size()))
      return fail(409, "Refresh the canvas");
  } else
    return fail(400, "Unknown Pencil operation");
  ++link.sequence;
  return J{{"accepted", true}};
}
}  // namespace

std::string EditorManager::ExecuteEditorControl(const std::string& request) {
#ifdef YAZE_WITH_JSON
  using nlohmann::json;
  json response = {{"protocol", "yaze-editor-control/v1"},
                   {"status", "ok"},
                   {"http_status", 200}};
  response["capabilities"]["commands"] = json::array();
  for (const std::string_view name : kEditorControlCommands) {
    response["capabilities"]["commands"].push_back(name);
  }
  if (ImGui::GetCurrentContext() &&
      (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)) {
    for (const std::string_view name : kEditorControlViewportCommands) {
      response["capabilities"]["commands"].push_back(name);
    }
  }
#ifdef _WIN32
  const auto pid = _getpid();
#else
  const auto pid = getpid();
#endif
  const auto rom_sha256 = [](const Rom& rom) {
    return core::ComputeSourceArtifactSha256(std::string_view(
        reinterpret_cast<const char*>(rom.data()), rom.size()));
  };
  auto fail = [&](int code, const std::string& message) {
    response["status"] = "error";
    response["http_status"] = code;
    response["error"] = message;
  };
  // Outside a frame, editor.switch can defer the visible editor. Inside a
  // frame, a selection command has to leave that editor current.
  auto editor_is_current = [&](EditorType type) {
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx == nullptr || !ctx->WithinFrameScope) {
      return true;
    }
    const auto* current = GetCurrentEditor();
    return current != nullptr && current->type() == type;
  };
  // SetWindowFocus is a request. focused is true only after that window owns
  // navigation, including when it is a child of the focused root.
  auto imgui_window_is_focused = [](const std::string& title) {
    if (title.empty()) {
      return false;
    }
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    const ImGuiWindow* window = ImGui::FindWindowByName(title.c_str());
    if (ctx == nullptr || ctx->NavWindow == nullptr || window == nullptr) {
      return false;
    }
    const ImGuiWindow* root =
        window->RootWindow != nullptr ? window->RootWindow : window;
    const ImGuiWindow* nav_root = ctx->NavWindow->RootWindow != nullptr
                                      ? ctx->NavWindow->RootWindow
                                      : ctx->NavWindow;
    return nav_root == root;
  };
  try {
    const auto body = json::parse(request);
    const std::string command = body.at("command").get<std::string>();
    response["command"] = command;
    if (command == "overworld.pencil") {
      auto* current = GetCurrentEditor();
      if (!ImGui::GetCurrentContext() || !current ||
          current->type() != EditorType::kOverworld ||
          !current_project_.project_opened() ||
          HasPendingUnsavedSessionAction() ||
          !window_manager_.IsWindowOpen("overworld.canvas") ||
          request.size() > 98304) {
        fail(409, "Overworld canvas unavailable");
      } else {
        auto reply = PencilControl(*static_cast<OverworldEditor*>(current),
                                   GetCurrentSessionId(), body.at("pencil"));
        if (reply.contains("error"))
          response.update(reply);
        else
          response["pencil"] = std::move(reply);
      }
      return response.dump();
    }
    CaptureActiveProjectEditingState();
    auto path_argument = [&]() -> std::string {
      const auto path = body.at("path").get<std::string>();
      if (path.empty() || path.find('\0') != std::string::npos ||
          !std::filesystem::path(path).is_absolute()) {
        throw std::invalid_argument("path must be an absolute local path");
      }
      return path;
    };
    auto dungeon_editor = [&]() -> DungeonEditorV2* {
      auto* editors = GetCurrentEditorSet();
      return editors
                 ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                 : nullptr;
    };
    const auto hash_argument = [](const json& value) {
      const auto hash = value.get<std::string>();
      if (hash.size() != 64 ||
          !std::all_of(hash.begin(), hash.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
          })) {
        throw std::invalid_argument(
            "SHA256 must contain 64 lowercase hexadecimal characters");
      }
      return hash;
    };
    // The caller names the exact editor it inspected; any other process,
    // session, project, ROM file or ROM bytes refuses the command.
    const auto expected_editor_matches = [&](const json& expected) {
      for (const auto* field : {"pid", "session_id"}) {
        if (!expected.at(field).is_number_integer() || expected.at(field) < 0 ||
            (std::string_view(field) == "pid" && expected.at(field) == 0)) {
          throw std::invalid_argument(
              "expected pid and session_id must be valid nonnegative integers");
        }
      }
      const auto expected_path = [&](const char* field) {
        const auto value = expected.at(field).get<std::string>();
        if (value.empty() || value.find('\0') != std::string::npos ||
            !std::filesystem::path(value).is_absolute()) {
          throw std::invalid_argument(std::string("expected ") + field +
                                      " must be an absolute local path");
        }
        return value;
      };
      const auto project_path = expected_path("project_path");
      const auto current_rom_path = expected_path("rom_path");
      const auto current_sha256 = hash_argument(expected.at("rom_sha256"));
      const auto* rom = GetCurrentRom();
      return current_project_.project_opened() && rom && rom->is_loaded() &&
             expected.at("pid") == pid &&
             expected.at("session_id") == GetCurrentSessionId() &&
             SessionCoordinator::PathsReferToSameBackingFile(
                 project_path, current_project_.filepath) &&
             SessionCoordinator::PathsReferToSameBackingFile(current_rom_path,
                                                             rom->filename()) &&
             current_sha256 == rom_sha256(*rom);
    };
    if (command == "status") {
      // Read-only; usable before a ROM is opened.
    } else if (command == "project.capabilities") {
      if (!current_project_.project_opened()) {
        fail(409, "No project opened");
      } else {
        const auto report = project::InspectProjectCapabilities(
            current_project_, GetCurrentRom());
        const auto capability =
            [](const project::DetectedCapabilityStatus& status) {
              const char* name = "not_detected";
              switch (status.state()) {
                case project::CapabilityState::kNotDetected:
                  name = "not_detected";
                  break;
                case project::CapabilityState::kDetectedInProjectOrOutputRom:
                  name = "detected";
                  break;
                case project::CapabilityState::kActive:
                  name = "active";
                  break;
                case project::CapabilityState::kOptedInOnly:
                  name = "opted_in_only";
                  break;
              }
              return json{
                  {"state", name},
                  {"detected", status.detected()},
                  {"opted_in", status.opted_in},
                  {"detected_in_rom", status.detected_in_rom},
                  {"detected_in_output_rom", status.detected_in_output_rom},
                  {"detected_in_project", status.detected_in_project},
                  {"evidence", status.evidence}};
            };
        response["opted_in_tier"] =
            project::CapabilityTierName(report.opted_in_tier);
        response["effective_tier"] =
            project::CapabilityTierName(report.effective_tier);
        response["active_rom_path"] = report.active_rom_path;
        response["output_rom_path"] = report.output_rom_path;
        response["object32_compiled_in_rom"] = report.object32_compiled_in_rom;
        response["object32_compiled_in_output_rom"] =
            report.object32_compiled_in_output_rom;
        response["object32_detected_slots"] = report.object32_detected_slots;
        response["has_unopted_detected_expansions"] =
            report.HasUnoptedDetectedExpansions();
        const json editor_commands = response["capabilities"]["commands"];
        response["capabilities"] = {
            {"custom_overworld", capability(report.custom_overworld)},
            {"special_world_expansion",
             capability(report.special_world_expansion)},
            {"expanded_graphics_sheets",
             capability(report.expanded_graphics_sheets)},
            {"expanded_entrances", capability(report.expanded_entrances)},
            {"expanded_transports", capability(report.expanded_transports)},
            {"compiled_wall_kits", capability(report.compiled_wall_kits)},
            {"custom_objects", capability(report.custom_objects)},
            {"dungeon_collision", capability(report.dungeon_collision)},
            {"water_fill_zones", capability(report.water_fill_zones)},
        };
        response["capabilities"]["commands"] = editor_commands;
      }
    } else if (command == "project.open") {
      const auto path = path_argument();
      const auto extension = std::filesystem::path(path).extension();
      if (extension != ".yaze" && extension != ".zsproj" &&
          extension != ".yazeproj") {
        fail(400, "project.open requires a .yaze, .zsproj or .yazeproj path");
      } else if (HasAnySessionPendingUnsavedWork() ||
                 HasPendingUnsavedSessionAction()) {
        fail(409, "Project switch blocked: " + DescribeAllPendingUnsavedWork());
      } else {
        if (current_project_.filepath != path) {
          // No implicit save/discard and no repair/file picker fallback.
          const auto status = OpenRomOrProjectInternal(path, false);
          if (!status.ok()) {
            fail(422, std::string(status.message()));
          }
        }
        if (response["status"] == "ok" &&
            (!current_project_.project_opened() ||
             !SessionCoordinator::PathsReferToSameBackingFile(
                 current_project_.filepath, path))) {
          fail(422, "Project open did not land the requested project");
        } else if (response["status"] == "ok") {
          response["project_path"] = current_project_.filepath;
        }
      }
    } else if (command == "project.save" || command == "project.build" ||
               command == "project.build.cancel" || command == "project.run") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Project command expected identity does not match the active "
             "editor");
      } else if (HasPendingUnsavedSessionAction()) {
        fail(409, "Finish the pending session action before a project command");
      } else if (command == "project.build") {
        QueueBuildCurrentProject();
        const auto queued = ContentRegistry::Context::build_workflow_status();
        if (queued.state != ProjectWorkflowState::kRunning) {
          fail(422, queued.detail.empty() ? "Project build did not start"
                                          : queued.detail);
        } else {
          response["build_state"] = "running";
        }
      } else if (command == "project.build.cancel") {
        if (!project_manager_.HasActiveProjectBuildForOrigin(
                GetCurrentSessionId(), current_project_.filepath)) {
          fail(409, "No running build belongs to this project session");
        } else {
          CancelQueuedProjectBuild();
          const auto queued = ContentRegistry::Context::build_workflow_status();
          if (queued.state != ProjectWorkflowState::kRunning ||
              queued.can_cancel) {
            fail(422, queued.detail.empty() ? "Project build did not cancel"
                                            : queued.detail);
          } else {
            response["build_state"] = "cancelling";
          }
        }
      } else {
        const bool save = command == "project.save";
        oracle_run::StrictRun strict;
        const auto status = save ? SaveCurrentSession(/*allow_dialogs=*/false)
                                 : RunCurrentProject();
        if (!status.ok()) {
          fail(422, std::string(status.message()));
        } else if (!save) {
          const auto ran = ContentRegistry::Context::run_workflow_status();
          if (ran.state != ProjectWorkflowState::kSuccess) {
            fail(422, ran.detail.empty() ? "Project run did not finish"
                                         : ran.detail);
          } else {
            response["run_state"] = "success";
          }
        } else if (IsCurrentProjectDirty()) {
          fail(422, "Project save did not clear the dirty state");
        } else {
          response["saved"] = true;
        }
      }
    } else if (command == "workspace.view.open") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409, "View expected identity does not match the active editor");
      } else if (HasPendingUnsavedSessionAction()) {
        fail(409, "Finish the pending session action before opening a view");
      } else {
        const auto type = body.at("kind").get<std::string>();
        const auto& id = body.at("id");
        const auto placement = body.value("placement", std::string("docked"));
        const auto mode_str = body.value("mode", std::string("workbench"));
        if (!id.is_number_integer() || id < 0 || id > 0xFFFF ||
            (placement != "docked" && placement != "detached") ||
            (mode_str != "workbench" && mode_str != "focused")) {
          throw std::invalid_argument(
              "View needs an unsigned 16-bit ID, docked or detached placement, "
              "and workbench or focused mode");
        }
        const ProjectViewMode mode = mode_str == "focused"
                                         ? ProjectViewMode::kFocused
                                         : ProjectViewMode::kWorkbench;
        const auto status = OpenProjectView(
            type, id.get<int>(),
            placement == "detached" ? ProjectViewPlacement::kDetached
                                    : ProjectViewPlacement::kDocked,
            body.value("focus", false), /*restore=*/false, std::nullopt, mode);
        if (!status.ok()) {
          fail(absl::IsNotFound(status)             ? 404
               : absl::IsInvalidArgument(status)    ? 400
               : absl::IsFailedPrecondition(status) ? 409
                                                    : 422,
               std::string(status.message()));
        } else {
          const int view_id = id.get<int>();
          bool landed = false;
          if (type == "room") {
            auto* dungeon = dungeon_editor();
            landed =
                dungeon != nullptr && dungeon->current_room_id() == view_id;
          } else if (type == "map") {
            auto* editors = GetCurrentEditorSet();
            auto* overworld = editors ? editors->GetEditorAs<OverworldEditor>(
                                            EditorType::kOverworld)
                                      : nullptr;
            landed =
                overworld != nullptr && overworld->current_map_id() == view_id;
          } else if (type == "sheet") {
            auto* editors = GetCurrentEditorSet();
            auto* graphics = editors ? editors->GetGraphicsEditor() : nullptr;
            landed =
                graphics != nullptr && graphics->state().current_sheet_id ==
                                           static_cast<uint16_t>(view_id);
          }
          if (!landed) {
            fail(422, "Workspace view did not select the requested target");
          } else {
            response["requested_view"] = {
                {"kind", type},
                {"id", view_id},
                {"placement", placement},
                {"mode", mode_str},
                {"key", ProjectViewKey(type, view_id, mode)}};
            response["current_id"] = view_id;
          }
        }
      }
    } else if (command == "project.rom.swap") {
      const auto path = path_argument();
      const auto candidate_sha256 = hash_argument(body.at("candidate_sha256"));
      const bool identity_matches =
          expected_editor_matches(body.at("expected"));
      if (HasAnySessionPendingUnsavedWork() ||
          HasPendingUnsavedSessionAction()) {
        fail(409, "ROM swap blocked by pending work or action: " +
                      DescribeAllPendingUnsavedWork());
      } else if (!identity_matches) {
        fail(409,
             "ROM swap expected identity does not match the active editor");
      } else {
        const auto status = SwapProjectRom(path, candidate_sha256);
        const auto* swapped = GetCurrentRom();
        const bool landed = swapped != nullptr && swapped->is_loaded() &&
                            rom_sha256(*swapped) == candidate_sha256 &&
                            SessionCoordinator::PathsReferToSameBackingFile(
                                swapped->filename(), path);
        if (!status.ok()) {
          fail(absl::IsAborted(status) ? 409 : 422,
               std::string(status.message()));
        } else if (!landed) {
          fail(422, "ROM swap did not land the candidate");
        } else {
          response["rom_path"] = swapped->filename();
          response["rom_sha256"] = candidate_sha256;
        }
      }
    } else if (command == "overworld.stencil.apply") {
      const auto path = path_argument();
      const auto stencil_sha256 = hash_argument(body.at("stencil_sha256"));
      const bool identity_matches =
          expected_editor_matches(body.at("expected"));
      std::ifstream file(path, std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
      if (!file.good() && !file.eof()) {
        fail(422, "Stencil file could not be read");
      } else if (core::ComputeSourceArtifactSha256(bytes) != stencil_sha256) {
        fail(409, "Stencil file does not match stencil_sha256");
      } else if (HasAnySessionPendingUnsavedWork() ||
                 HasPendingUnsavedSessionAction()) {
        fail(409, "Stencil blocked by pending work or action: " +
                      DescribeAllPendingUnsavedWork());
      } else if (!identity_matches) {
        fail(409, "Stencil expected identity does not match the active editor");
      } else {
        const auto stencil = json::parse(bytes);
        if (stencil.at("schema").get<std::string>() !=
            "yaze.overworld_tile16_stencil.v1") {
          throw std::invalid_argument(
              "Stencil schema must be yaze.overworld_tile16_stencil.v1");
        }
        const int map_id = stencil.at("map_id").get<int>();
        if (map_id < 0 || map_id > 0xBF) {
          throw std::invalid_argument("Stencil map_id must be in 0..191");
        }
        std::vector<GuardedTileCell> cells;
        for (const auto& cell : stencil.at("cells")) {
          const auto tile = [&](const char* field) {
            const int value = cell.at(field).get<int>();
            if (value < 0 || value > 0xFFFF) {
              throw std::invalid_argument(std::string("Stencil ") + field +
                                          " must be a Tile16 ID");
            }
            return static_cast<uint16_t>(value);
          };
          const int cell_x = cell.at("x").get<int>();
          const int cell_y = cell.at("y").get<int>();
          if (cell_x < 0 || cell_x >= 32 || cell_y < 0 || cell_y >= 32) {
            throw std::invalid_argument("Stencil cell x/y must be in 0..31");
          }
          cells.push_back({cell_x, cell_y, tile("expected"), tile("proposed")});
        }
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editors = GetCurrentEditorSet();
        auto* overworld =
            editors
                ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
                : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else {
          SwitchToEditor(EditorType::kOverworld, true);
          const auto changed = overworld->ApplyTile16Stencil(map_id, cells);
          if (!changed.ok()) {
            fail(absl::IsFailedPrecondition(changed.status()) ? 409
                 : absl::IsInvalidArgument(changed.status()) ||
                         absl::IsOutOfRange(changed.status())
                     ? 400
                     : 422,
                 std::string(changed.status().message()));
          } else if (overworld->current_map_id() != map_id) {
            fail(422, "Stencil apply did not stay on the requested map");
          } else {
            bool landed = true;
            for (const auto& cell : cells) {
              const auto tile =
                  overworld->ReadLiveMapCell(map_id, cell.x, cell.y);
              if (!tile.ok() || *tile != cell.proposed) {
                fail(422, "Stencil apply did not land the proposed tiles");
                landed = false;
                break;
              }
            }
            if (landed) {
              response["map_id"] = map_id;
              response["cells"] = cells.size();
              response["cells_changed"] = *changed;
              response["stencil_sha256"] = stencil_sha256;
            }
          }
        }
      }
    } else if (command == "proposal.offer") {
      // Live overworld proposal: preview only. Nothing is written until the
      // person at the editor accepts it in the Proposals panel, so unsaved
      // work does not block an offer.
      const auto path = path_argument();
      const auto proposal_sha256 = hash_argument(body.at("proposal_sha256"));
      const bool identity_matches =
          expected_editor_matches(body.at("expected"));
      std::ifstream file(path, std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
      if (!file.good() && !file.eof()) {
        fail(422, "Proposal file could not be read");
      } else if (core::ComputeSourceArtifactSha256(bytes) != proposal_sha256) {
        fail(409, "Proposal file does not match proposal_sha256");
      } else if (!identity_matches) {
        fail(409,
             "Proposal expected identity does not match the active editor");
      } else if (json::parse(bytes).value("schema", std::string{}) ==
                 core::kActorProposalSchema) {
        const auto status = ReviewCharacterPacket(bytes);
        if (!status.ok()) {
          fail(absl::IsFailedPrecondition(status) ? 409
               : absl::IsInvalidArgument(status) || absl::IsOutOfRange(status)
                   ? 400
                   : 422,
               std::string(status.message()));
        } else {
          const auto actor = json::parse(bytes);
          const auto id = actor.at("id").get<std::string>();
          auto* editors = GetCurrentEditorSet();
          auto* sprites = editors ? editors->GetSpriteEditor() : nullptr;
          const auto* selected =
              sprites ? sprites->actor_review().Selected() : nullptr;
          if (selected == nullptr || selected->offered.id != id) {
            fail(422, "Character packet did not select the actor");
          } else {
            const bool overworld_scene =
                actor.value("domain", std::string{}) == "overworld";
            const int target = actor.at("target").get<int>();
            const bool editor_current =
                editor_is_current(overworld_scene ? EditorType::kOverworld
                                                  : EditorType::kDungeon);
            bool scene_selected = false;
            if (editor_current && editors != nullptr) {
              if (overworld_scene) {
                if (const auto* world = editors->GetEditorAs<OverworldEditor>(
                        EditorType::kOverworld)) {
                  scene_selected = world->current_map_id() == target;
                }
              } else if (const auto* dungeon =
                             editors->GetEditorAs<DungeonEditorV2>(
                                 EditorType::kDungeon)) {
                scene_selected = dungeon->current_room_id() == target;
              }
            }
            if (!editor_current) {
              fail(422, overworld_scene
                            ? "Overworld editor did not become current"
                            : "Dungeon editor did not become current");
            } else if (!scene_selected) {
              fail(422, overworld_scene
                            ? "Character scene did not select the map"
                            : "Character scene did not select the room");
            } else {
              const size_t sid = GetCurrentSessionId();
              if (!window_manager_.GetWindowDescriptor(sid,
                                                       "proposal.workbench")) {
                window_manager_.RegisterRegistryWindowContentsForSession(sid);
              }
              window_manager_.OpenWindow(sid, "proposal.workbench");
              if (!window_manager_.IsWindowOpen("proposal.workbench")) {
                fail(422, "Proposal workbench did not open");
              } else {
                response["id"] = id;
                response["target"] = actor.at("target");
              }
            }
          }
        }
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editors = GetCurrentEditorSet();
        auto* overworld =
            editors
                ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
                : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else {
          auto proposal = ParseLiveProposal(
              bytes, overworld->overworld().materialized_map_count(),
              zelda3::kNumTile16Individual);
          if (!proposal.ok()) {
            const auto& status = proposal.status();
            fail(absl::IsInvalidArgument(status) || absl::IsOutOfRange(status)
                     ? 400
                     : 422,
                 std::string(status.message()));
          } else {
            proposal->packet_path = path;
            proposal->packet_sha256 = proposal_sha256;
            const auto images = LoadLiveProposalAttachments(*proposal);
            if (!images.ok()) {
              fail(422, std::string(images.message()));
            } else {
              const std::string id = proposal->id;
              const std::string title = proposal->title;
              const int map_id = proposal->map_id;
              const size_t cells = proposal->cells.size();
              const size_t attachments = proposal->attachments.size();
              const size_t notes = proposal->notes.size();
              const std::vector<int> maps = LiveProposalMaps(*proposal);
              json groups = json::array();
              for (int g = 0; g < static_cast<int>(proposal->groups.size());
                   ++g) {
                groups.push_back(
                    {{"id", proposal->groups[g].id},
                     {"label", proposal->groups[g].label},
                     {"cells", LiveProposalGroupCellCount(*proposal, g)}});
              }
              const auto offered =
                  overworld->OfferLiveProposal(*std::move(proposal));
              if (!offered.ok()) {
                fail(absl::IsFailedPrecondition(offered.status()) ? 409
                     : absl::IsInvalidArgument(offered.status()) ||
                             absl::IsOutOfRange(offered.status())
                         ? 400
                         : 422,
                     std::string(offered.status().message()));
              } else {
                const LiveProposal* selected =
                    overworld->live_proposals().Selected();
                if (selected == nullptr || selected->id != id) {
                  fail(422, "Proposal offer did not select the packet");
                } else {
                  SwitchToEditor(EditorType::kOverworld, true);
                  if (!editor_is_current(EditorType::kOverworld)) {
                    fail(422, "Overworld editor did not become current");
                  } else {
                    const size_t sid = GetCurrentSessionId();
                    if (!window_manager_.GetWindowDescriptor(
                            sid, OverworldPanelIds::kLiveProposals)) {
                      window_manager_.RegisterRegistryWindowContentsForSession(
                          sid);
                    }
                    if (!window_manager_.GetWindowDescriptor(
                            sid, OverworldPanelIds::kLiveProposals)) {
                      window_manager_.RegisterWindowContent(
                          std::make_unique<LiveProposalsPanel>());
                    }
                    window_manager_.OpenWindow(
                        sid, OverworldPanelIds::kLiveProposals);
                    if (!window_manager_.IsWindowOpen(
                            OverworldPanelIds::kLiveProposals)) {
                      fail(422, "Live proposals panel did not open");
                    } else {
                      toast_manager_.Show(
                          absl::StrFormat("New proposal: %s (map 0x%02X)",
                                          title, map_id),
                          ToastType::kInfo);
                      response["id"] = id;
                      response["map_id"] = map_id;
                      response["cells"] = cells;
                      response["maps"] = maps;
                      response["groups"] = std::move(groups);
                      response["notes"] = notes;
                      response["ready"] = offered->ready;
                      response["conflicts"] = offered->conflicts;
                      response["already_applied"] = offered->already_applied;
                      response["attachments"] = attachments;
                      response["feedback_path"] = selected->feedback_path;
                    }
                  }
                }
              }
            }
          }
        }
      }
    } else if (command == "overworld.cells.read") {
      // Read-only: live Tile16 values (unsaved edits included) for a proposal
      // author's `expected`. The response's `state` is the matching identity.
      // Range-check before narrowing: get<int>() would wrap 2^32 + 5 to 5.
      const auto small_int = [](const json& value, const char* field) {
        if (!value.is_number_integer() ||
            (value.is_number_unsigned() ? value.get<uint64_t>() > 0xFFFF
                                        : value.get<int64_t>() < -0xFFFF ||
                                              value.get<int64_t>() > 0xFFFF)) {
          throw std::invalid_argument(std::string(field) +
                                      " must be a small integer");
        }
        return value.get<int>();
      };
      const int map_id = small_int(body.at("map_id"), "map_id");
      std::vector<std::pair<int, int>> wanted;
      if (body.contains("cells")) {
        if (!body.at("cells").is_array() ||
            body.at("cells").size() > kLiveProposalMapCells) {
          // One map per read; a multi-map proposal reads each map in turn.
          throw std::invalid_argument("cells must be an array of at most 1024");
        }
        for (const auto& cell : body.at("cells")) {
          wanted.emplace_back(small_int(cell.at("x"), "x"),
                              small_int(cell.at("y"), "y"));
        }
      } else {
        for (int y = 0; y < 32; ++y) {
          for (int x = 0; x < 32; ++x)
            wanted.emplace_back(x, y);
        }
      }
      for (const auto& [x, y] : wanted) {
        if (x < 0 || x >= 32 || y < 0 || y >= 32) {
          throw std::invalid_argument(
              absl::StrFormat("Cell (%d,%d) is outside the 32x32 map", x, y));
        }
      }
      const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
      auto* editors = GetCurrentEditorSet();
      auto* overworld =
          editors
              ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
              : nullptr;
      if (!loaded.ok()) {
        fail(422, std::string(loaded.message()));
      } else if (!overworld) {
        fail(503, "Overworld editor is unavailable");
      } else {
        json cells = json::array();
        for (const auto& [x, y] : wanted) {
          const auto tile = overworld->ReadLiveMapCell(map_id, x, y);
          if (!tile.ok()) {
            fail(absl::IsFailedPrecondition(tile.status()) ? 409
                 : absl::IsOutOfRange(tile.status())       ? 400
                                                           : 422,
                 std::string(tile.status().message()));
            break;
          }
          cells.push_back({{"x", x}, {"y", y}, {"tile16", *tile}});
        }
        if (response["status"] == "ok" && cells.size() != wanted.size()) {
          fail(422, "Overworld cell read did not return every requested cell");
        }
        if (response["status"] == "ok") {
          response["map_id"] = map_id;
          response["cells"] = std::move(cells);
        }
      }
    } else if (command == "dungeon.select" || command == "proposal.load") {
      int room = -1;
      std::vector<int> rooms;
      std::string path;
      std::string mode_str = "workbench";
      std::string placement_str = "docked";
      bool has_rooms_arg = false;
      bool open_selector = false;
      if (command == "dungeon.select") {
        const int room_cap = ResolveControlRoomCap(GetCurrentRom());
        has_rooms_arg = body.contains("rooms");
        const bool has_room_arg = body.contains("room");
        if (has_rooms_arg && has_room_arg) {
          throw std::invalid_argument("Provide either room or rooms, not both");
        }
        if (has_rooms_arg) {
          if (!body.at("rooms").is_array() || body.at("rooms").empty() ||
              body.at("rooms").size() > 4) {
            throw std::invalid_argument(absl::StrFormat(
                "rooms must be a non-empty array of 1 to 4 room IDs (0..%d)",
                room_cap - 1));
          }
          for (const auto& entry : body.at("rooms")) {
            const int candidate =
                ParseControlRoomIdValue(entry, room_cap, "rooms entries");
            if (std::find(rooms.begin(), rooms.end(), candidate) ==
                rooms.end()) {
              rooms.push_back(candidate);
            }
          }
          room = rooms.front();
          mode_str = body.value("mode", std::string("focused"));
        } else {
          if (!has_room_arg || body.at("room").is_null()) {
            throw std::invalid_argument(absl::StrFormat(
                "room must be an integer or hex room ID from 0 to %d",
                room_cap - 1));
          }
          room = ParseControlRoomIdValue(body.at("room"), room_cap, "room");
          rooms.push_back(room);
          mode_str = body.value("mode", std::string("workbench"));
        }
        placement_str = body.value("placement", std::string("docked"));
        if ((mode_str != "workbench" && mode_str != "focused") ||
            (placement_str != "docked" && placement_str != "detached")) {
          throw std::invalid_argument(
              "mode must be workbench or focused and placement docked or "
              "detached");
        }
        open_selector = OptionalBoolArg(body, "open_selector", false);
      } else {
        path = path_argument();
      }
      if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (auto* dungeon = dungeon_editor()) {
          if (command == "dungeon.select") {
            if (mode_str == "focused") {
              if (has_rooms_arg) {
                SwitchToEditor(EditorType::kDungeon, true);
                dungeon->OpenModularRoomWorkspaces(rooms, /*lightweight=*/true,
                                                   open_selector);
                if (dungeon->current_room_id() != room) {
                  fail(422, "Dungeon room selection did not complete");
                } else {
                  const size_t sid = GetCurrentSessionId();
                  nlohmann::json panels = nlohmann::json::array();
                  for (int rid : rooms) {
                    const std::string cid =
                        absl::StrFormat("dungeon.room_%d", rid);
                    if (window_manager_.IsWindowOpen(sid, cid)) {
                      panels.push_back(cid);
                    }
                  }
                  response["room"] = dungeon->current_room_id();
                  response["rooms"] = rooms;
                  response["mode"] = mode_str;
                  response["open_selector"] = open_selector;
                  response["panels"] = std::move(panels);
                  response["panel"] = absl::StrFormat("dungeon.room_%d", room);
                }
              } else {
                const auto status = OpenProjectView(
                    "room", room,
                    placement_str == "detached"
                        ? ProjectViewPlacement::kDetached
                        : ProjectViewPlacement::kDocked,
                    body.value("focus", false), /*restore=*/false, std::nullopt,
                    ProjectViewMode::kFocused);
                if (!status.ok()) {
                  fail(absl::IsNotFound(status)             ? 404
                       : absl::IsInvalidArgument(status)    ? 400
                       : absl::IsFailedPrecondition(status) ? 409
                                                            : 422,
                       std::string(status.message()));
                } else if (dungeon->current_room_id() != room) {
                  fail(422, "Dungeon room selection did not complete");
                } else {
                  if (!open_selector) {
                    window_manager_.CloseWindow(
                        GetCurrentSessionId(),
                        DungeonEditorV2::kObjectSelectorId);
                  }
                  response["room"] = dungeon->current_room_id();
                  response["rooms"] = rooms;
                  response["mode"] = mode_str;
                  response["open_selector"] = open_selector;
                  response["panel"] =
                      ProjectViewKey("room", room, ProjectViewMode::kFocused);
                }
              }
            } else {
              SwitchToEditor(EditorType::kDungeon, true);
              for (int rid : rooms) {
                dungeon->add_room(rid);
              }
              dungeon->FocusRoom(room);
              if (dungeon->current_room_id() != room) {
                fail(422, "Dungeon room selection did not complete");
              } else if (!editor_is_current(EditorType::kDungeon)) {
                fail(422, "Dungeon editor did not become current");
              } else {
                const size_t sid = GetCurrentSessionId();
                window_manager_.OpenWindow(sid, "dungeon.workbench");
                if (!window_manager_.IsWindowOpen("dungeon.workbench")) {
                  fail(422, "Dungeon workbench did not open");
                } else {
                  response["room"] = dungeon->current_room_id();
                  response["rooms"] = rooms;
                  response["mode"] = mode_str;
                }
              }
            }
          } else {
            const auto views = GetProjectViews();
            const bool room_is_detached =
                std::any_of(views.begin(), views.end(), [](const auto& view) {
                  return view.kind == "room" && view.visible && view.detached;
                });
            const auto status = dungeon->LoadProposalForReview(path);
            if (!status.ok()) {
              fail(422, std::string(status.message()));
            } else if (!SessionCoordinator::PathsReferToSameBackingFile(
                           dungeon->proposal_review_path(), path)) {
              fail(422, "Proposal load did not keep the requested path");
            } else {
              if (!room_is_detached) {
                SwitchToEditor(EditorType::kDungeon, true);
              }
              if (!room_is_detached &&
                  !editor_is_current(EditorType::kDungeon)) {
                fail(422, "Dungeon editor did not become current");
              } else if (!room_is_detached) {
                const size_t sid = GetCurrentSessionId();
                window_manager_.OpenWindow(sid, "dungeon.workbench");
                if (!window_manager_.IsWindowOpen("dungeon.workbench")) {
                  fail(422, "Dungeon workbench did not open");
                } else {
                  response["path"] = dungeon->proposal_review_path();
                }
              } else {
                response["path"] = dungeon->proposal_review_path();
              }
            }
          }
        } else {
          fail(503, "Dungeon editor is unavailable");
        }
      }
    } else if (command == "proposal.open_draft") {
      const std::string raw_path =
          body.contains("path")
              ? RequireNonEmptyStringArg(body, "path")
              : RequireNonEmptyStringArg(body, "proposal_root");
      std::filesystem::path root(raw_path);
      if (root.filename() == "proposal.json") {
        root = root.parent_path();
      }
      CaptureActiveProjectEditingState();
      if (HasAnySessionPendingUnsavedWork() ||
          HasPendingUnsavedSessionAction()) {
        fail(409,
             "Proposal switch blocked: " + DescribeAllPendingUnsavedWork());
      } else {
        core::ProposalWorkspace draft;
        const auto open_status = OpenProposalDraft(root, &draft);
        if (!open_status.ok()) {
          fail(HttpStatusForAbsl(open_status),
               std::string(open_status.message()));
        } else {
          SetAutoReloadCleanOnExternalChange(true);
          if (draft.domain == "dungeon") {
            // OpenProposalDraft already activated the target room through
            // SetDungeonProposalLayoutMode.
            response["room"] = draft.target;
          } else if (draft.domain == "overworld") {
            response["map_id"] = draft.target;
          }
          if (auto* controller =
                  yaze::Application::Instance().GetController()) {
            controller->ShowWindow();
            if (SDL_Window* native_window = controller->window()) {
              SDL_RaiseWindow(native_window);
            }
          }
          response["proposal_root"] = draft.root.string();
          response["proposal_path"] = (draft.root / "proposal.json").string();
          response["project_path"] = current_project_.filepath;
          if (const auto* rom = GetCurrentRom(); rom && rom->is_loaded()) {
            response["rom_path"] = rom->filename();
          }
        }
      }
    } else if (command == "proposal.open_queued") {
      const auto id = RequireNonEmptyStringArg(body, "id");
      const auto kind = body.value("kind", std::string());
      const auto project = body.value("project", std::string());
      std::error_code ec;
      CaptureActiveProjectEditingState();
      if (current_project_.filepath.empty()) {
        fail(409, "Open the project that holds this proposal first");
      } else if (!project.empty() &&
                 !std::filesystem::equivalent(project,
                                              current_project_.filepath, ec)) {
        fail(409, "Another project is open: " + current_project_.filepath);
      } else if (HasAnySessionPendingUnsavedWork() ||
                 HasPendingUnsavedSessionAction()) {
        fail(409,
             "Proposal switch blocked: " + DescribeAllPendingUnsavedWork());
      } else {
        const auto queue = core::LoadProposalQueue(
            core::ProposalQueueDirectory(current_project_));
        absl::Status status = queue.status();
        core::ProposalQueueEntry entry;
        if (queue.ok()) {
          const auto found = core::FindQueuedProposal(*queue, id, kind);
          status = found.status();
          if (found.ok())
            entry = *found;
        }
        if (status.ok())
          status = OpenQueuedProposal(entry);
        if (!status.ok()) {
          fail(HttpStatusForAbsl(status), std::string(status.message()));
        } else {
          if (auto* controller =
                  yaze::Application::Instance().GetController()) {
            controller->ShowWindow();
            if (SDL_Window* native_window = controller->window())
              SDL_RaiseWindow(native_window);
          }
          response["id"] = entry.id;
          response["kind"] = entry.kind;
          response["title"] = entry.title;
          response["project_path"] = current_project_.filepath;
        }
      }
    } else if (command == "panel.hide") {
      const auto id = body.at("panel").get<std::string>();
      if (!window_manager_.GetWindowDescriptor(GetCurrentSessionId(), id)) {
        fail(404, "Unknown panel ID for the active session: " + id);
      } else {
        window_manager_.CloseWindow(id);
        if (window_manager_.IsWindowOpen(id)) {
          fail(409, "Panel did not close");
        } else {
          response["panel"] = id;
          response["panel_visible"] = false;
        }
      }
    } else if (command == "panel.open") {
      const std::string id = RequireNonEmptyStringArg(body, "panel");
      const bool focus = OptionalBoolArg(body, "focus", false);
      const size_t sid = GetCurrentSessionId();
      if (!window_manager_.GetWindowDescriptor(sid, id)) {
        window_manager_.RegisterRegistryWindowContentsForSession(sid);
      }
      if (!window_manager_.GetWindowDescriptor(sid, id)) {
        fail(404, "Unknown panel ID for the active session: " + id);
      } else {
        window_manager_.OpenWindow(sid, id);
        if (id == "agent.review_boards" && agent_ui_) {
          agent_ui_->SetProjectContext(&current_project_);
        }
        const bool visible = window_manager_.IsWindowOpen(id);
        if (!visible) {
          fail(409, "Panel did not open");
        } else {
          bool focused = false;
          if (focus && ImGui::GetCurrentContext() != nullptr) {
            const std::string title =
                window_manager_.GetWorkspaceWindowName(sid, id);
            if (!title.empty()) {
              ImGui::SetWindowFocus(title.c_str());
              focused = imgui_window_is_focused(title);
            }
          }
          response["panel"] = id;
          response["focus"] = focus;
          response["focused"] = focused;
          response["panel_visible"] = true;
        }
      }
    } else if (command == "editor.switch") {
      const std::string editor_name = RequireNonEmptyStringArg(body, "editor");
      const std::string lower = absl::AsciiStrToLower(editor_name);
      if (lower == "oracle") {
        SwitchToEditor(EditorType::kAgent, true);
        const size_t sid = GetCurrentSessionId();
        window_manager_.RegisterRegistryWindowContentsForSession(sid);
        nlohmann::json opened = nlohmann::json::array();
        for (const char* pid :
             {"oracle.progression_dashboard", "oracle.item_progression",
              "oracle.world_atlas", "oracle.story_event_graph",
              "oracle.validation"}) {
          if (window_manager_.GetWindowDescriptor(sid, pid)) {
            window_manager_.OpenWindow(sid, pid);
            if (window_manager_.IsWindowOpen(pid)) {
              opened.push_back(pid);
            }
          }
        }
        const bool agent_current =
            GetCurrentEditor() != nullptr &&
            GetCurrentEditor()->type() == EditorType::kAgent;
        const bool switched =
            agent_current || window_manager_.GetActiveCategory() == "Agent";
        const ImGuiContext* imgui_ctx = ImGui::GetCurrentContext();
        const bool frame_active =
            imgui_ctx != nullptr && imgui_ctx->WithinFrameScope;
        if (frame_active && !switched) {
          fail(422, "Editor switch did not complete");
        } else {
          response["editor"] = "Oracle";
          response["category"] = "Agent";
          response["switched"] = switched;
          response["opened_panels"] = std::move(opened);
        }
      } else {
        const auto parsed = ParseEditorTypeFromString(editor_name);
        if (!parsed.has_value()) {
          fail(400, "Unknown editor: " + editor_name);
        } else {
          if (GetCurrentRom() && GetCurrentRom()->is_loaded() &&
              *parsed != EditorType::kPlanning &&
              *parsed != EditorType::kAgent) {
            const auto loaded = EnsureEditorAssetsLoaded(*parsed);
            if (!loaded.ok()) {
              fail(422, std::string(loaded.message()));
            }
          }
          if (response["status"] == "ok") {
            const ImGuiContext* imgui_ctx = ImGui::GetCurrentContext();
            const bool frame_active =
                imgui_ctx != nullptr && imgui_ctx->WithinFrameScope;
            SwitchToEditor(*parsed, true);
            auto* current = GetCurrentEditor();
            const bool switched =
                current != nullptr && current->type() == *parsed;
            if (frame_active && !switched) {
              fail(422, "Editor switch did not complete");
            } else {
              response["editor"] = EditorRegistry::GetEditorName(*parsed);
              response["category"] = EditorRegistry::GetEditorCategory(*parsed);
              response["switched"] = switched;
            }
          }
        }
      }
    } else if (command == "overworld.select") {
      const int map_id = RequireStrictIntArg(body, "map_id");
      const auto tile_x = OptionalStrictIntArg(body, "tile_x");
      const auto tile_y = OptionalStrictIntArg(body, "tile_y");
      const auto tile16 = OptionalStrictIntArg(body, "tile16_id");
      const auto quadrant = OptionalStrictIntArg(body, "quadrant");
      const std::string mode_str = body.value("mode", std::string("workbench"));
      const std::string placement_str =
          body.value("placement", std::string("docked"));
      if (map_id < 0 || map_id > 0xBF) {
        fail(400, "map_id must be in 0..191 (0x00..0xBF)");
      } else if (tile16.has_value() != quadrant.has_value() ||
                 (tile16 && (*tile16 < 0 || *tile16 > 0xffff || *quadrant < 0 ||
                             *quadrant > 3 || mode_str != "workbench"))) {
        fail(400,
             "Edit Graphics requires a Tile16 ID and quadrant 0..3 in "
             "workbench mode");
      } else if (tile_x.has_value() != tile_y.has_value()) {
        fail(400, "tile_x and tile_y must be provided together");
      } else if ((mode_str != "workbench" && mode_str != "focused") ||
                 (placement_str != "docked" && placement_str != "detached")) {
        fail(400,
             "mode must be workbench or focused and placement docked or "
             "detached");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editor_set = GetCurrentEditorSet();
        auto* overworld =
            editor_set ? editor_set->GetOverworldEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else if (map_id >= overworld->DisplayedMapCount()) {
          fail(404, absl::StrFormat("Map ID %d exceeds displayed map count %d",
                                    map_id, overworld->DisplayedMapCount()));
        } else {
          if (mode_str != "focused") {
            SwitchToEditor(EditorType::kOverworld, true);
          }
          std::optional<int> reported_world_x;
          std::optional<int> reported_world_y;
          if (tile_x.has_value()) {
            const auto* ow_map = overworld->overworld().overworld_map(map_id);
            const int max_tile = (ow_map && ow_map->is_large_map()) ? 63 : 31;
            if (*tile_x < 0 || *tile_x > max_tile || *tile_y < 0 ||
                *tile_y > max_tile) {
              fail(400,
                   absl::StrFormat("tile_x/tile_y must be in 0..%d", max_tile));
            } else {
              const int world_x =
                  OverworldCanvasLayout::GridX(map_id) * 32 + *tile_x;
              const int world_y =
                  OverworldCanvasLayout::GridY(map_id) * 32 + *tile_y;
              overworld->LocateOverworldTile(map_id, world_x, world_y);
              if (overworld->current_map_id() != map_id) {
                fail(422, "Overworld map selection did not complete");
              } else {
                reported_world_x = world_x;
                reported_world_y = world_y;
              }
            }
          } else {
            overworld->JumpToMap(map_id);
            if (overworld->current_map_id() != map_id) {
              fail(422, "Overworld map selection did not complete");
            }
          }
          if (response["status"] == "ok" && mode_str == "focused") {
            const auto status = OpenProjectView(
                "map", map_id,
                placement_str == "detached" ? ProjectViewPlacement::kDetached
                                            : ProjectViewPlacement::kDocked,
                body.value("focus", false), /*restore=*/false, std::nullopt,
                ProjectViewMode::kFocused);
            if (!status.ok()) {
              fail(absl::IsNotFound(status)             ? 404
                   : absl::IsInvalidArgument(status)    ? 400
                   : absl::IsFailedPrecondition(status) ? 409
                                                        : 422,
                   std::string(status.message()));
            } else if (overworld->current_map_id() != map_id) {
              fail(422, "Overworld map selection did not complete");
            } else {
              response["mode"] = mode_str;
              response["panel"] =
                  ProjectViewKey("map", map_id, ProjectViewMode::kFocused);
            }
          }
          if (response["status"] == "ok" && mode_str != "focused" &&
              !editor_is_current(EditorType::kOverworld)) {
            fail(422, "Overworld editor did not become current");
          }
          if (response["status"] == "ok" && mode_str != "focused") {
            const size_t sid = GetCurrentSessionId();
            if (!window_manager_.GetWindowDescriptor(sid, "overworld.canvas")) {
              window_manager_.RegisterRegistryWindowContentsForSession(sid);
            }
            window_manager_.OpenWindow(sid, "overworld.canvas");
            if (!window_manager_.IsWindowOpen("overworld.canvas")) {
              fail(422, "Overworld canvas did not open");
            }
          }
          if (response["status"] == "ok" && tile16) {
            // Resolve the source sheet, flips and palette from this map just
            // as the Tile16 editor does. Never restore a stale sheet index.
            const auto opened =
                overworld->OpenGraphicsForTile16Quadrant(*tile16, *quadrant);
            if (!opened.ok()) {
              fail(absl::IsInvalidArgument(opened) ? 400 : 422,
                   std::string(opened.message()));
            } else {
              response["tile16_id"] = *tile16;
              response["quadrant"] = *quadrant;
            }
          }
          if (response["status"] == "ok") {
            response["map_id"] = map_id;
            response["current_map_id"] = overworld->current_map_id();
            if (reported_world_x.has_value() && reported_world_y.has_value()) {
              response["tile_x"] = *tile_x;
              response["tile_y"] = *tile_y;
              response["world_x"] = *reported_world_x;
              response["world_y"] = *reported_world_y;
            }
          }
        }
      }
    } else if (command == "overworld.tail.status") {
      const int map_id = RequireStrictIntArg(body, "map_id");
      if (map_id < 0xA0 || map_id >= 0xC0) {
        fail(400, "map_id must be in 0xA0..0xBF");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editor_set = GetCurrentEditorSet();
        auto* overworld =
            editor_set ? editor_set->GetOverworldEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else if (!overworld->overworld().is_loaded()) {
          fail(422, "Overworld data is not loaded");
        } else {
          const bool native = rom::IsNativeSpecialOverworldLayout(
              overworld->overworld().resolved_layout().lyra_layout);
          const TailMapEntityCensus census =
              CensusTailMapEntities(overworld->overworld(), map_id);
          const auto named = [](const TailMapEntityRef& row,
                                const char* source) {
            return row.source != nullptr && std::string(row.source) == source;
          };
          const auto list_matches =
              [&](const std::vector<TailMapEntityRef>& rows, int count,
                  const char* source) {
                return static_cast<int>(rows.size()) == count &&
                       std::all_of(rows.begin(), rows.end(),
                                   [&](const auto& row) {
                                     return !row.hole && named(row, source);
                                   });
              };
          const bool holes_match =
              static_cast<int>(census.hole_list.size()) == census.holes &&
              std::all_of(census.hole_list.begin(), census.hole_list.end(),
                          [&](const auto& row) {
                            return row.hole &&
                                   (named(row, "entrance") ||
                                    named(row, "hole") || named(row, "exit"));
                          });
          const bool sprites_match =
              census.sprites == census.sprites_beginning +
                                    census.sprites_pendants +
                                    census.sprites_crystals &&
              list_matches(census.sprite_list, census.sprites, "sprite") &&
              std::all_of(census.sprite_list.begin(), census.sprite_list.end(),
                          [](const auto& row) {
                            return row.phase >= 0 && row.phase <= 2;
                          });
          if (!list_matches(census.entrance_list, census.entrances,
                            "entrance") ||
              !holes_match ||
              !list_matches(census.exit_list, census.exits, "exit") ||
              !sprites_match ||
              !list_matches(census.item_list, census.items, "item")) {
            fail(422,
                 "Special World map census rows do not match their counts");
          } else {
            response["map_id"] = map_id;
            response["holes_merged"] = census.holes_merged;
            response["editor_map_id"] = overworld->current_map_id();
            response["matches_editor_map"] =
                overworld->current_map_id() == map_id;
            response["is_tail_map"] = true;
            response["native_special_layout"] = native;
            response["limitation"] = DescribeTailMapEntityLimitation(native);
            response["entrances"] = census.entrances;
            response["holes"] = census.holes;
            response["exits"] = census.exits;
            response["sprites"] = census.sprites;
            response["sprites_beginning"] = census.sprites_beginning;
            response["sprites_pendants"] = census.sprites_pendants;
            response["sprites_crystals"] = census.sprites_crystals;
            response["items"] = census.items;
            const auto entity_rows =
                [](const std::vector<TailMapEntityRef>& rows, bool sprites) {
                  auto out = json::array();
                  for (const auto& row : rows) {
                    json item = {
                        {"id", row.id},
                        {"x", row.x},
                        {"y", row.y},
                        {"source", row.source == nullptr ? "" : row.source}};
                    if (sprites) {
                      item["phase"] = row.phase;
                      item["phase_name"] = TailMapSpritePhaseName(row.phase);
                    } else if (row.hole) {
                      item["hole"] = true;
                    }
                    out.push_back(std::move(item));
                  }
                  return out;
                };
            response["entrance_list"] =
                entity_rows(census.entrance_list, false);
            response["hole_list"] = entity_rows(census.hole_list, false);
            response["exit_list"] = entity_rows(census.exit_list, false);
            response["sprite_list"] = entity_rows(census.sprite_list, true);
            response["item_list"] = entity_rows(census.item_list, false);
          }
        }
      }
    } else if (command == "dungeon.room.read") {
      const int room_id = RequireStrictIntArg(body, "room_id");
      auto* dungeon = dungeon_editor();
      auto* rom = GetCurrentRom();
      if (!rom || !rom->is_loaded() || !dungeon) {
        fail(409, "No active dungeon editor session");
      } else if (room_id < 0 ||
                 room_id >= zelda3::ResolveRoomCount(rom->vector())) {
        fail(400, "Room outside the active ROM");
      } else {
        auto document = dungeon->ExportRoomDocument(room_id);
        if (!document.ok()) {
          fail(HttpStatusForAbsl(document.status()),
               std::string(document.status().message()));
        } else {
          response["room_document"] = json::parse(*document);
        }
      }
    } else if (command == "dungeon.minecart.read" ||
               command == "dungeon.water.read") {
      const int room_id = RequireStrictIntArg(body, "room_id");
      if (room_id < 0 || (command == "dungeon.water.read" && room_id > 0xFF)) {
        fail(400, command == "dungeon.water.read" ? "room_id must be in 0..255"
                                                  : "room_id must be >= 0");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else if (command == "dungeon.water.read") {
        const auto& rom_bytes = GetCurrentRom()->vector();
        if (static_cast<int>(rom_bytes.size()) >= zelda3::kWaterFillTableEnd &&
            zelda3::WaterFillHeaderDeclaresTooManyZones(
                rom_bytes[static_cast<size_t>(zelda3::kWaterFillTableStart)])) {
          fail(422, "Water fill table declares more than 8 zones");
        } else {
          const auto zones = zelda3::LoadWaterFillTable(GetCurrentRom());
          if (!zones.ok()) {
            fail(absl::IsOutOfRange(zones.status())
                     ? 400
                     : HttpStatusForAbsl(zones.status()),
                 std::string(zones.status().message()));
          } else {
            const bool table_present = static_cast<int>(rom_bytes.size()) >=
                                       zelda3::kWaterFillTableEnd;
            std::optional<int> table_version;
            if (table_present) {
              const uint8_t header =
                  rom_bytes[static_cast<size_t>(zelda3::kWaterFillTableStart)];
              table_version =
                  (header & zelda3::kWaterFillVersion2Bit) != 0 ? 2 : 1;
            }
            if (const auto* zone =
                    zelda3::FindWaterFillZoneForRoom(*zones, room_id)) {
              auto tiles = json::array();
              bool tiles_match = true;
              for (const uint16_t offset : zone->fill_offsets) {
                const auto point = zelda3::WaterFillOffsetToPoint(offset);
                if (point.x < 0 || point.y < 0 || point.x >= 64 ||
                    point.y >= 64 ||
                    point.y * 64 + point.x != static_cast<int>(offset)) {
                  tiles_match = false;
                  break;
                }
                tiles.push_back(
                    {{"x", point.x}, {"y", point.y}, {"offset", offset}});
              }
              if (!tiles_match || tiles.size() != zone->fill_offsets.size()) {
                fail(422, "Water fill tile does not match its offset");
              } else {
                response["room_id"] = room_id;
                response["found"] = true;
                response["sram_bit_mask"] = zone->sram_bit_mask;
                response["tile_count"] =
                    static_cast<int>(zone->fill_offsets.size());
                response["tiles"] = std::move(tiles);
              }
            } else {
              response["room_id"] = room_id;
              response["found"] = false;
              response["tile_count"] = 0;
              response["tiles"] = json::array();
            }
            if (response["status"] == "ok") {
              response["table_present"] = table_present;
              if (table_version.has_value()) {
                response["table_version"] = *table_version;
              }
            }
          }
        }
      } else {
        const auto map =
            zelda3::LoadCustomCollisionMap(GetCurrentRom(), room_id);
        if (!map.ok()) {
          fail(absl::IsOutOfRange(map.status())
                   ? 400
                   : HttpStatusForAbsl(map.status()),
               std::string(map.status().message()));
        } else {
          const auto tiles = zelda3::ListMinecartTrackTiles(*map);
          int stop_count = 0;
          int switch_count = 0;
          bool tiles_classified = true;
          for (const auto& tile : tiles) {
            if (tile.x < 0 || tile.x >= 64 || tile.y < 0 || tile.y >= 64 ||
                std::string(zelda3::MinecartTrackTileKind(tile.value)) ==
                    "other") {
              tiles_classified = false;
              break;
            }
            if (zelda3::IsMinecartStopTile(tile.value)) {
              ++stop_count;
            } else if (zelda3::IsMinecartSwitchTile(tile.value)) {
              ++switch_count;
            }
          }
          if (!tiles_classified) {
            fail(422,
                 "Minecart track tile was outside the room grid or "
                 "unclassified");
          } else {
            response["room_id"] = room_id;
            response["has_custom_collision_data"] = map->has_data;
            response["tile_count"] = static_cast<int>(tiles.size());
            response["stop_count"] = stop_count;
            response["switch_count"] = switch_count;
            response["rail_count"] =
                static_cast<int>(tiles.size()) - stop_count - switch_count;
            auto tile_json = json::array();
            for (const auto& tile : tiles) {
              tile_json.push_back(
                  {{"x", tile.x},
                   {"y", tile.y},
                   {"value", tile.value},
                   {"kind", zelda3::MinecartTrackTileKind(tile.value)}});
            }
            response["tiles"] = std::move(tile_json);
          }
        }
      }
    } else if (command == "message.read") {
      const int message_id = RequireStrictIntArg(body, "message_id");
      if (message_id < 0 || message_id > 0xFFFF) {
        fail(400, "message_id must be in 0..65535");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kMessage);
        auto* editor_set = GetCurrentEditorSet();
        auto* messages = editor_set ? editor_set->GetMessageEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!messages) {
          fail(503, "Message editor is unavailable");
        } else {
          SwitchToEditor(EditorType::kMessage, true);
          if (messages->HasCurrentParseErrors()) {
            fail(409, "Message navigation is blocked by a parse error: " +
                          messages->CurrentParseError());
          } else {
            const bool found = messages->OpenMessageById(message_id);
            if (!found) {
              response["message_id"] = message_id;
              response["found"] = false;
            } else if (messages->CurrentDisplayId() != message_id) {
              fail(422, "Message navigation did not open the requested id");
            } else if (!editor_is_current(EditorType::kMessage)) {
              fail(422, "Message editor did not become current");
            } else if (!window_manager_.IsWindowOpen(
                           "message.message_editor")) {
              fail(422, "Message editor panel did not open");
            } else {
              response["message_id"] = message_id;
              response["found"] = true;
              response["display_id"] = messages->CurrentDisplayId();
              response["expanded"] = messages->CurrentMessageIsExpanded();
              response["text"] = messages->CurrentMessageText();
            }
          }
        }
      }
    } else if (command == "dungeon.custom_object.read") {
      const int object_id = RequireStrictIntArg(body, "object_id");
      if (object_id < 0 || object_id > 0xFF) {
        fail(400, "object_id must be in 0..255");
      } else {
        const auto& manager = zelda3::CustomObjectManager::Get();
        const auto files = manager.GetEffectiveFileList(object_id);
        const auto state = manager.SnapshotState();
        response["object_id"] = object_id;
        response["runtime_count"] =
            zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(
                object_id);
        response["file_count"] = static_cast<int>(files.size());
        response["filenames"] = files;
        response["admitted"] = state.source_declared_counts.contains(object_id);
        response["source_read"] = false;
        if (current_project_.project_opened() &&
            !current_project_.code_folder.empty()) {
          const auto tables = zelda3::LoadCustomObjectHandlerSource(
              current_project_.GetAbsolutePath(current_project_.code_folder));
          if (!tables.ok()) {
            response["source_error"] = std::string(tables.status().message());
          } else {
            response["source_read"] = true;
            response["source_filenames"] = json::array();
            response["source_file_count"] = 0;
            response["source_object_found"] = false;
            if (const auto* table = tables->Find(object_id)) {
              const auto names = zelda3::CustomObjectSourceFilenames(*table);
              response["source_filenames"] = names;
              response["source_file_count"] = static_cast<int>(names.size());
              response["source_object_found"] = true;
            }
          }
        }
      }
    } else if (command == "dungeon.custom_object.admit") {
      const int object_id = RequireStrictIntArg(body, "object_id");
      if (object_id < 0 || object_id > 0xFF) {
        fail(400, "object_id must be in 0..255");
      } else if (!body.contains("filenames") ||
                 !body.at("filenames").is_array()) {
        fail(400, "filenames must be an array of strings");
      } else {
        std::vector<std::string> filenames;
        filenames.reserve(body.at("filenames").size());
        for (const auto& item : body.at("filenames")) {
          if (!item.is_string() || item.get<std::string>().empty()) {
            fail(400, "filenames must be non-empty strings");
            break;
          }
          filenames.push_back(item.get<std::string>());
        }
        if (response["status"] == "ok") {
          const auto admitted =
              zelda3::CustomObjectManager::Get().AdmitSourceDeclaredSlots(
                  object_id, filenames);
          if (!admitted.ok()) {
            fail(absl::IsOutOfRange(admitted) ||
                         absl::IsInvalidArgument(admitted)
                     ? 400
                     : HttpStatusForAbsl(admitted),
                 std::string(admitted.message()));
          } else {
            const auto state =
                zelda3::CustomObjectManager::Get().SnapshotState();
            const auto recorded = state.source_declared_counts.find(object_id);
            const bool was_admitted =
                recorded != state.source_declared_counts.end();
            const int recorded_count = was_admitted ? recorded->second : 0;
            const int declared_count = static_cast<int>(filenames.size());
            const int runtime_count =
                zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(
                    object_id);
            if (was_admitted && recorded_count != declared_count) {
              fail(422,
                   "Custom object admission did not record the declared "
                   "count");
            } else if (was_admitted && runtime_count < recorded_count) {
              fail(422,
                   "Custom object admission did not raise the runtime count");
            } else {
              response["object_id"] = object_id;
              response["runtime_count"] = runtime_count;
              response["declared_count"] = declared_count;
              response["admitted"] = was_admitted;
              response["recorded_count"] = recorded_count;
            }
          }
        }
      }
    } else if (command == "graphics.select") {
      const auto sheet_id = OptionalStrictIntArg(body, "sheet_id");
      std::string asset_id = OptionalStringArg(body, "asset_id");
      absl::StripAsciiWhitespace(&asset_id);
      const auto page = OptionalStrictIntArg(body, "page");
      if (sheet_id.has_value() == !asset_id.empty()) {
        fail(400,
             "graphics.select requires exactly one of sheet_id or asset_id");
      } else if (page.has_value() && (*page < 0 || *page > 255)) {
        fail(400, "page must be in 0..255");
      } else if (sheet_id.has_value() && page.has_value()) {
        fail(400, "page applies only to a custom asset_id");
      } else if (sheet_id.has_value() &&
                 (*sheet_id < 0 ||
                  *sheet_id >= static_cast<int>(zelda3::kNumGfxSheets))) {
        fail(400, absl::StrFormat("sheet_id must be in 0..%d",
                                  static_cast<int>(zelda3::kNumGfxSheets) - 1));
      } else if (sheet_id.has_value()) {
        if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
          fail(409, "No ROM loaded");
        } else {
          const auto loaded = EnsureEditorAssetsLoaded(EditorType::kGraphics);
          auto* editor_set = GetCurrentEditorSet();
          auto* graphics =
              editor_set ? editor_set->GetGraphicsEditor() : nullptr;
          if (!loaded.ok()) {
            fail(422, std::string(loaded.message()));
          } else if (!graphics) {
            fail(503, "Graphics editor is unavailable");
          } else if (!graphics->state().game_data ||
                     !graphics->state().game_data->sheet_store.HasSheet(
                         static_cast<uint16_t>(*sheet_id))) {
            fail(404,
                 absl::StrFormat("Graphics sheet %d is not loaded", *sheet_id));
          } else {
            SwitchToEditor(EditorType::kGraphics, true);
            graphics->SelectSheet(static_cast<uint16_t>(*sheet_id));
            if (graphics->state().current_sheet_id !=
                static_cast<uint16_t>(*sheet_id)) {
              fail(422, "Graphics sheet selection did not complete");
            } else if (!editor_is_current(EditorType::kGraphics)) {
              fail(422, "Graphics editor did not become current");
            } else {
              const size_t sid = GetCurrentSessionId();
              window_manager_.OpenWindow(sid, "graphics.sheet_browser_v2");
              if (!window_manager_.IsWindowOpen("graphics.sheet_browser_v2")) {
                fail(422, "Graphics sheet browser did not open");
              } else {
                response["sheet_id"] = *sheet_id;
                response["current_sheet_id"] =
                    graphics->state().current_sheet_id;
              }
            }
          }
        }
      } else {
        if (!current_project_.project_opened()) {
          fail(409, "No project opened for custom asset lookup");
        } else {
          auto* editor_set = GetCurrentEditorSet();
          auto* graphics =
              editor_set ? editor_set->GetGraphicsEditor() : nullptr;
          if (!graphics) {
            fail(503, "Graphics editor is unavailable");
          } else {
            SwitchToEditor(EditorType::kGraphics, true);
            const auto status = graphics->OpenCustomAssetById(
                asset_id,
                page.has_value()
                    ? std::optional<size_t>(static_cast<size_t>(*page))
                    : std::nullopt,
                /*open_pixel_editor=*/true);
            const auto* browser = graphics->sheet_browser_panel();
            const bool browser_matches =
                browser != nullptr &&
                browser->selected_custom_asset_id() == asset_id;
            const auto* scratch = graphics->character_artwork();
            const auto scratch_id = graphics->state().active_scratch_asset_id;
            const auto* binding = scratch != nullptr && scratch_id.has_value()
                                      ? scratch->BindingFor(*scratch_id)
                                      : nullptr;
            const bool page_matches =
                !page.has_value() ||
                (binding != nullptr && binding->asset_id == asset_id &&
                 binding->page_index == static_cast<size_t>(*page));
            if (!status.ok()) {
              fail(HttpStatusForAbsl(status), std::string(status.message()));
            } else if (browser != nullptr && !browser_matches) {
              fail(422, "Custom asset selection did not complete");
            } else if (!page_matches) {
              fail(422, "Custom asset page did not open");
            } else if (!editor_is_current(EditorType::kGraphics)) {
              fail(422, "Graphics editor did not become current");
            } else if (!window_manager_.IsWindowOpen(
                           "graphics.sheet_browser_v2") ||
                       !window_manager_.IsWindowOpen("graphics.pixel_editor") ||
                       !window_manager_.IsWindowOpen("graphics.scratch")) {
              fail(422, "Custom asset panels did not open");
            } else {
              response["asset_id"] = asset_id;
              if (browser_matches) {
                response["selected_asset_id"] =
                    browser->selected_custom_asset_id();
              }
              if (page.has_value() && binding != nullptr) {
                response["page"] = *page;
                response["opened_page"] = static_cast<int>(binding->page_index);
              }
            }
          }
        }
      }
    } else if (command == "graphics.form.select") {
      const int form_index = RequireStrictIntArg(body, "form_index");
      if (form_index < 0) {
        fail(400, "form_index must be >= 0");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kGraphics);
        auto* editor_set = GetCurrentEditorSet();
        auto* graphics = editor_set ? editor_set->GetGraphicsEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!graphics) {
          fail(503, "Graphics editor is unavailable");
        } else {
          SwitchToEditor(EditorType::kGraphics, true);
          const auto status = graphics->SelectLinkForm(form_index);
          if (!status.ok()) {
            fail(absl::IsOutOfRange(status) ? 400 : HttpStatusForAbsl(status),
                 std::string(status.message()));
          } else if (auto* panel = graphics->link_sprite_panel()) {
            const auto form = panel->selected_form();
            if (form.index != form_index) {
              fail(422, "Form selection did not complete");
            } else if (form.index > 0 && form.id.empty()) {
              fail(422, "Form selection did not resolve a form");
            } else if (!editor_is_current(EditorType::kGraphics)) {
              fail(422, "Graphics editor did not become current");
            } else {
              const size_t sid = GetCurrentSessionId();
              window_manager_.OpenWindow(sid, "graphics.link_sprite_editor");
              if (!window_manager_.IsWindowOpen(
                      "graphics.link_sprite_editor")) {
                fail(422, "Link sprite panel did not open");
              } else {
                response["form_index"] = form.index;
                response["selected_form_index"] = form.index;
                response["form_id"] = form.id;
                response["form_label"] = form.label;
                response["form_category"] = form.category;
                response["custom_form_count"] = panel->custom_form_count();
              }
            }
          } else {
            fail(503, "Link sprite panel is unavailable");
          }
        }
      }
    } else if (command == "sprite.select") {
      const auto sprite_id = OptionalStrictIntArg(body, "sprite_id");
      const auto actor_id = OptionalStrictIntArg(body, "actor_id");
      if (!sprite_id.has_value() && !actor_id.has_value()) {
        fail(400, "sprite.select requires sprite_id or actor_id");
      } else if (sprite_id.has_value() && actor_id.has_value() &&
                 *sprite_id != *actor_id) {
        fail(400, "sprite_id and actor_id must match when both are provided");
      } else {
        const int target_id = sprite_id ? *sprite_id : *actor_id;
        if (target_id < 0 || target_id > 255) {
          fail(400, "sprite_id must be in 0..255");
        } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
          fail(409, "No ROM loaded");
        } else {
          const auto loaded = EnsureEditorAssetsLoaded(EditorType::kSprite);
          auto* editor_set = GetCurrentEditorSet();
          auto* sprite = editor_set ? editor_set->GetSpriteEditor() : nullptr;
          if (!loaded.ok()) {
            fail(422, std::string(loaded.message()));
          } else if (!sprite) {
            fail(503, "Sprite editor is unavailable");
          } else {
            SwitchToEditor(EditorType::kSprite, true);
            sprite->SelectDirectorySprite(target_id);
            const int selected = sprite->selected_directory_sprite();
            if (selected != target_id) {
              fail(422, "Sprite selection did not complete");
            } else if (!editor_is_current(EditorType::kSprite)) {
              fail(422, "Sprite editor did not become current");
            } else if (!window_manager_.IsWindowOpen("sprite.directory")) {
              fail(422, "Sprite directory did not open");
            } else {
              response["sprite_id"] = target_id;
              response["selected_sprite_id"] = selected;
              response["sprite_name"] =
                  sprite->selected_directory_sprite_name();
              response["sprite_name_source"] =
                  sprite->selected_directory_sprite_name_source();
            }
          }
        }
      }
    } else if (command == "dungeon.pattern") {
      const auto action = body.value("action", std::string("read"));
      auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
      auto* editors = GetCurrentEditorSet();
      auto* dungeon =
          editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                  : nullptr;
      auto* studio = dungeon ? dungeon->placed_pattern_studio() : nullptr;
      if (!loaded.ok())
        fail(HttpStatusForAbsl(loaded), std::string(loaded.message()));
      else if (!current_project_.project_opened() || !studio)
        fail(409, "The active project has no editable dungeon workspace");
      else {
        absl::Status status;
        if (action == "select" || action == "cell") {
          int room = RequireStrictIntArg(body, "room"),
              index = RequireStrictIntArg(body, "index");
          bool door = body.at("door").get<bool>();
          if (room < 0 || room >= dungeon->TotalRoomCount() || index < 0)
            throw std::invalid_argument("Invalid placement");
          if (action == "select") {
            SwitchToEditor(EditorType::kDungeon, true);
            dungeon->add_room(room);
            dungeon->FocusRoom(room);
            if (body.contains("regular_entrance")) {
              const int entrance =
                  RequireStrictIntArg(body, "regular_entrance");
              if (entrance < -1 ||
                  entrance >= zelda3::kMaxRegularDungeonEntrances)
                throw std::invalid_argument("Invalid regular entrance");
              dungeon->SetGraphicsPreviewRegularEntrance(entrance);
            }
            auto& r = dungeon->rooms()[room];
            if (index >=
                (door ? r.GetDoors().size() : r.GetTileObjects().size()))
              throw std::invalid_argument("Placement does not exist");
            dungeon->OpenPlacedPattern(room, door, index);
            if (body.contains("native_review"))
              status = studio->LoadPlacedNativeReview(
                  body.at("native_review").get<std::string>());
            auto selected = studio->DescribePlacedPattern();
            if (selected.is_null() || selected["room"] != room ||
                selected["index"] != index || selected["door"] != door)
              status = absl::FailedPreconditionError(
                  "The active draft retained its selection");
          } else {
            int cell = RequireStrictIntArg(body, "cell"),
                expected = RequireStrictIntArg(body, "expected"),
                word = RequireStrictIntArg(body, "word");
            if (cell < 0 || expected < 0 || expected > 65535 || word < 0 ||
                word > 65535)
              throw std::invalid_argument("Invalid pattern cell or tile word");
            status = studio->ChangePlacedCell(room, door, index, cell, expected,
                                              word, body.value("local", false));
          }
        } else if (action == "undo")
          status = dungeon->Undo();
        else if (action == "redo")
          status = dungeon->Redo();
        else if (action != "read")
          throw std::invalid_argument("Unknown dungeon pattern action");
        if (!status.ok())
          fail(HttpStatusForAbsl(status), std::string(status.message()));
        else
          response["pattern"] = studio->DescribePlacedPattern();
      }
    } else if (command == "wall_kit.preview") {
      const int room_id = RequireStrictIntArg(body, "room_id");
      std::string kit_id = OptionalStringArg(body, "kit_id");
      absl::StripAsciiWhitespace(&kit_id);
      const auto profile_id = OptionalStrictIntArg(body, "profile_id");
      const bool clear = OptionalBoolArg(body, "clear", false);
      if (room_id < 0) {
        fail(400, "room_id must be >= 0");
      } else if (profile_id.has_value() &&
                 (*profile_id < 0 || *profile_id > 255)) {
        fail(400, "profile_id must be in 0..255");
      } else if (!clear && kit_id.empty() && !profile_id.has_value()) {
        fail(400,
             "wall_kit.preview requires clear=true, kit_id, or profile_id");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
        auto* editor_set = GetCurrentEditorSet();
        auto* dungeon = editor_set ? editor_set->GetDungeonEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!dungeon) {
          fail(503, "Dungeon editor is unavailable");
        } else if (room_id >= dungeon->TotalRoomCount()) {
          fail(404, absl::StrFormat("Room ID %d exceeds room count %d", room_id,
                                    dungeon->TotalRoomCount()));
        } else {
          SwitchToEditor(EditorType::kDungeon, true);
          dungeon->add_room(room_id);
          dungeon->FocusRoom(room_id);
          if (dungeon->current_room_id() != room_id) {
            fail(422, "Wall kit preview did not focus the requested room");
          } else if (!editor_is_current(EditorType::kDungeon)) {
            fail(422, "Dungeon editor did not become current");
          } else {
            zelda3::Room& room = dungeon->rooms()[room_id];
            bool report_kit = false;
            bool reported_applied_words = false;
            json reported_notes = json::array();
            if (clear) {
              zelda3::ClearWallKitPreviewFromRoom(room);
            } else if (!kit_id.empty()) {
              if (!current_project_.project_opened()) {
                fail(409, "No project opened for kit_id lookup");
              } else {
                auto manifest = core::CustomGfxManifest::Load(current_project_);
                if (!manifest.ok()) {
                  fail(HttpStatusForAbsl(manifest.status()),
                       std::string(manifest.status().message()));
                } else {
                  const core::CustomGfxAsset* matched = nullptr;
                  for (const auto& asset : manifest->assets) {
                    if (asset.id == kit_id) {
                      matched = &asset;
                      break;
                    }
                  }
                  if (!matched) {
                    fail(404, "Unknown wall kit_id: " + kit_id);
                  } else {
                    auto source =
                        core::LoadWallKitPreviewSource(*manifest, *matched);
                    if (!source.ok()) {
                      fail(HttpStatusForAbsl(source.status()),
                           std::string(source.status().message()));
                    } else {
                      std::optional<std::array<uint16_t, 16>> variant;
                      std::string variant_name;
                      if (!source->palette_files.empty()) {
                        variant = source->palette_files.front().words;
                        variant_name = source->palette_files.front().name;
                      }
                      zelda3::WallKitRoomPreviewRequest request;
                      request.pages = source->pages;
                      request.primary_palette_variant = variant;
                      request.variant_name = variant_name;
                      if (source->words_file.has_value()) {
                        auto words = zelda3::DungeonWallWordsFile::LoadFromFile(
                            *source->words_file);
                        if (words.ok() && words->loaded()) {
                          request.class_words_override = words->classes();
                        }
                      }
                      const auto prior_mode = room.wall_kit_preview_mode();
                      const auto prior_profile =
                          room.forced_wall_kit_profile_id();
                      const auto prior_custom =
                          room.custom_wall_profile_override();
                      if (request.class_words_override.empty()) {
                        if (profile_id.has_value()) {
                          room.SetWallKitPreviewMode(
                              zelda3::Room::WallKitPreviewMode::kForcedProfile,
                              static_cast<uint8_t>(*profile_id));
                        } else {
                          room.SetWallKitPreviewMode(
                              zelda3::Room::WallKitPreviewMode::kAuto, 0);
                        }
                      }
                      const auto preview =
                          zelda3::ApplyWallKitPreviewToRoom(room, request);
                      if (!preview.graphics_status.ok()) {
                        zelda3::ClearWallKitPreviewFromRoom(
                            room, static_cast<uint8_t>(prior_mode),
                            prior_profile, prior_custom);
                        fail(HttpStatusForAbsl(preview.graphics_status),
                             std::string(preview.graphics_status.message()));
                      } else {
                        report_kit = true;
                        reported_applied_words = preview.applied_words;
                        if (!preview.notes.empty()) {
                          reported_notes = preview.notes;
                        }
                      }
                    }
                  }
                }
              }
            } else {
              zelda3::ClearWallKitPreviewFromRoom(
                  room,
                  static_cast<uint8_t>(
                      zelda3::Room::WallKitPreviewMode::kForcedProfile),
                  static_cast<uint8_t>(*profile_id));
            }
            if (response["status"] == "ok" && clear &&
                (room.wall_kit_preview_mode() !=
                     zelda3::Room::WallKitPreviewMode::kAuto ||
                 room.custom_wall_profile_override().has_value())) {
              fail(422, "Wall kit preview did not clear");
            } else if (response["status"] == "ok" && kit_id.empty() &&
                       profile_id.has_value() &&
                       (room.wall_kit_preview_mode() !=
                            zelda3::Room::WallKitPreviewMode::kForcedProfile ||
                        room.forced_wall_kit_profile_id() !=
                            static_cast<uint8_t>(*profile_id))) {
              fail(422, "Wall kit preview did not force the requested profile");
            }
            if (response["status"] == "ok") {
              const size_t sid = GetCurrentSessionId();
              window_manager_.OpenWindow(sid, "dungeon.workbench");
              if (!window_manager_.IsWindowOpen("dungeon.workbench")) {
                fail(422, "Dungeon workbench did not open");
              }
            }
            if (response["status"] == "ok") {
              response["room_id"] = room_id;
              response["read_only"] = true;
              response["room_dirty"] = room.HasUnsavedChanges();
              const char* preview_mode = "auto";
              switch (room.wall_kit_preview_mode()) {
                case zelda3::Room::WallKitPreviewMode::kDisabled:
                  preview_mode = "disabled";
                  break;
                case zelda3::Room::WallKitPreviewMode::kForcedProfile:
                  preview_mode = "forced";
                  response["profile_id"] = room.forced_wall_kit_profile_id();
                  break;
                case zelda3::Room::WallKitPreviewMode::kCustomProfile:
                  preview_mode = "custom";
                  if (const auto& custom =
                          room.custom_wall_profile_override()) {
                    response["profile_id"] = custom->profile_id;
                  }
                  break;
                case zelda3::Room::WallKitPreviewMode::kAuto:
                  break;
              }
              response["preview_mode"] = preview_mode;
              if (clear) {
                response["cleared"] = true;
              }
              if (report_kit) {
                response["kit_id"] = kit_id;
                response["applied_words"] = reported_applied_words;
                if (!reported_notes.empty()) {
                  response["notes"] = std::move(reported_notes);
                }
              }
            }
          }
        }
      }
    } else if (command == "review.publish") {
      const bool open_showcase = OptionalBoolArg(body, "open_showcase", true);
      const auto dir_or = DefaultAgentReviewsDirectory(&current_project_);
      if (!dir_or.ok()) {
        fail(HttpStatusForAbsl(dir_or.status()),
             std::string(dir_or.status().message()));
      } else {
        json card_json = body;
        card_json.erase("command");
        card_json.erase("open_showcase");
        const std::string requested_id = OptionalStringArg(body, "id");
        std::string trimmed_id = requested_id;
        absl::StripAsciiWhitespace(&trimmed_id);
        const bool auto_id = trimmed_id.empty();
        if (auto_id) {
          card_json["id"] = "pending-auto";
        }
        auto parsed = ParseAgentReviewCard(card_json.dump());
        if (!parsed.ok()) {
          fail(HttpStatusForAbsl(parsed.status(), 400),
               std::string(parsed.status().message()));
        } else {
          AgentReviewCard card = *parsed;
          if (auto_id) {
            card.id.clear();
          }
          const absl::Status wrote = WriteAgentReviewCard(*dir_or, card);
          if (!wrote.ok()) {
            fail(HttpStatusForAbsl(wrote), std::string(wrote.message()));
          } else {
            const AgentReviewCardScan scan = ScanAgentReviewCards(*dir_or);
            const bool listed =
                std::any_of(scan.cards.begin(), scan.cards.end(),
                            [&](const AgentReviewCard& found) {
                              return found.id == card.id;
                            });
            if (!listed) {
              fail(422, "Review card was not listed after publish");
            } else {
              bool showcase_opened = false;
              if (open_showcase && agent_ui_ &&
                  window_manager_.GetSessionCount() > 0) {
                agent_ui_->SetProjectContext(&current_project_);
                agent_ui_->OpenReviewShowcase(card.id, /*force_rescan=*/true);
                const size_t sid = GetCurrentSessionId();
                if (auto* view = dynamic_cast<ReviewBoardsView*>(
                        window_manager_.GetWindowContent(
                            sid, "agent.review_boards"))) {
                  showcase_opened =
                      window_manager_.IsWindowOpen("agent.review_boards") &&
                      view->selected_showcase_id() == card.id;
                }
              }
              response["reviews_dir"] = dir_or->string();
              response["card"] = SerializeReviewCardForControl(card);
              response["showcase_requested"] = open_showcase;
              response["showcase_opened"] = showcase_opened;
            }
          }
        }
      }
    } else if (command == "review.list") {
      const auto dir_or = DefaultAgentReviewsDirectory(&current_project_);
      if (!dir_or.ok()) {
        fail(HttpStatusForAbsl(dir_or.status()),
             std::string(dir_or.status().message()));
      } else {
        const AgentReviewCardScan scan = ScanAgentReviewCards(*dir_or);
        json cards = nlohmann::json::array();
        for (const auto& card : scan.cards) {
          cards.push_back(SerializeReviewCardForControl(card));
        }
        json errors = nlohmann::json::array();
        for (const auto& err : scan.errors) {
          errors.push_back({{"path", err.path}, {"message", err.message}});
        }
        response["reviews_dir"] = dir_or->string();
        response["cards"] = std::move(cards);
        response["errors"] = std::move(errors);
      }
    } else if (command == "review.dismiss") {
      const std::string id = RequireNonEmptyStringArg(body, "id");
      const auto dir_or = DefaultAgentReviewsDirectory(&current_project_);
      if (!dir_or.ok()) {
        fail(HttpStatusForAbsl(dir_or.status()),
             std::string(dir_or.status().message()));
      } else {
        const absl::Status dismissed = DismissAgentReviewCard(*dir_or, id);
        if (!dismissed.ok()) {
          fail(HttpStatusForAbsl(dismissed), std::string(dismissed.message()));
        } else {
          const std::filesystem::path card = *dir_or / (id + ".json");
          std::error_code ec;
          const bool remains = std::filesystem::exists(card, ec);
          if (remains || (ec && ec != std::errc::no_such_file_or_directory)) {
            fail(422, "Review card file remained after dismiss");
          } else {
            if (window_manager_.GetSessionCount() > 0) {
              const size_t sid = GetCurrentSessionId();
              if (auto* view = dynamic_cast<ReviewBoardsView*>(
                      window_manager_.GetWindowContent(
                          sid, "agent.review_boards"))) {
                view->SetProjectContext(&current_project_);
                view->ForceRefresh();
              }
            }
            response["id"] = id;
            response["dismissed"] = true;
            response["reviews_dir"] = dir_or->string();
          }
        }
      }
    } else if (command == "project.lock.yield") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Lock yield expected identity does not match the active editor");
      } else {
        const std::string lock_path =
            ResolveProjectEditorLockPath(current_project_);
        auto it = project_editor_locks_.find(lock_path);
        if (lock_path.empty() || it == project_editor_locks_.end() ||
            !it->second) {
          fail(409, "Active project does not hold an editor lock");
        } else {
          const int ttl_seconds =
              OptionalStrictIntArg(body, "ttl_seconds").value_or(120);
          std::string token;
          const auto lease_status = it->second->YieldLease(ttl_seconds, &token);
          if (!lease_status.ok()) {
            fail(HttpStatusForAbsl(lease_status),
                 std::string(lease_status.message()));
          } else if (token.empty() || !it->second->IsLeaseActive()) {
            fail(422, "Lock yield did not leave an active lease");
          } else {
            response["lock_path"] = lock_path;
            response["lease_token"] = token;
            response["ttl_seconds"] = ttl_seconds;
          }
        }
      }
    } else if (command == "project.lock.reacquire") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Lock reacquire expected identity does not match the active "
             "editor");
      } else {
        const std::string token = RequireNonEmptyStringArg(body, "token");
        const std::string lock_path =
            ResolveProjectEditorLockPath(current_project_);
        auto it = project_editor_locks_.find(lock_path);
        if (lock_path.empty() || it == project_editor_locks_.end() ||
            !it->second) {
          fail(409, "Active project does not hold an editor lock");
        } else {
          const auto lease_status = it->second->ReacquireLease(token);
          if (!lease_status.ok()) {
            fail(HttpStatusForAbsl(lease_status),
                 std::string(lease_status.message()));
          } else if (it->second->IsLeaseActive()) {
            fail(422, "Lock reacquire did not clear the lease");
          } else {
            response["lock_path"] = lock_path;
            response["lease_reacquired"] = true;
          }
        }
      }
    } else if (command == "project.reload") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Project reload expected identity does not match the active "
             "editor");
      } else if (HasPendingUnsavedSessionAction()) {
        fail(409, "Finish the pending session action before reloading");
      } else {
        const auto reload_status = ReloadExternalRomNow();
        if (!reload_status.ok()) {
          fail(absl::IsFailedPrecondition(reload_status) ? 409 : 422,
               std::string(reload_status.message()));
        } else {
          project_asset_watcher_.RefreshBaseline();
          const auto* rom = GetCurrentRom();
          if (!rom || !rom->is_loaded()) {
            fail(422, "Project reload did not leave a ROM loaded");
          } else {
            response["rom_sha256"] = rom_sha256(*rom);
          }
        }
      }
    } else if (command == "atlas.focus" || command == "progression.focus") {
      auto open_oracle_panel = [&](const char* panel_id, bool focus) -> bool {
        const size_t sid = GetCurrentSessionId();
        if (!window_manager_.GetWindowDescriptor(sid, panel_id)) {
          window_manager_.RegisterRegistryWindowContentsForSession(sid);
        }
        if (!window_manager_.GetWindowDescriptor(sid, panel_id)) {
          fail(404, std::string("Oracle panel is not registered: ") + panel_id);
          return false;
        }
        if (focus) {
          SwitchToEditor(EditorType::kAgent, true);
        }
        window_manager_.OpenWindow(sid, panel_id);
        const bool visible = window_manager_.IsWindowOpen(panel_id);
        if (!visible) {
          fail(409, "Oracle panel did not open");
          return false;
        }
        bool focused = false;
        if (focus && ImGui::GetCurrentContext() != nullptr) {
          const std::string title =
              window_manager_.GetWorkspaceWindowName(sid, panel_id);
          if (!title.empty()) {
            ImGui::SetWindowFocus(title.c_str());
            focused = imgui_window_is_focused(title);
          }
        }
        response["panel_id"] = panel_id;
        response["focus"] = focus;
        response["focused"] = focused;
        response["panel_visible"] = true;
        return true;
      };
      auto withhold_open_panel = [&]() {
        response.erase("panel_id");
        response.erase("focus");
        response.erase("focused");
        response.erase("panel_visible");
      };
      const bool focus = OptionalBoolArg(body, "focus", false);
      const std::string beat_id = OptionalStringArg(body, "beat_id");
      if (command == "atlas.focus") {
        const int room_cap = ResolveControlRoomCap(GetCurrentRom());
        const auto map_id = OptionalStrictIntArg(body, "map_id");
        const auto area_id = OptionalStrictIntArg(body, "area_id");
        const auto room_id =
            OptionalControlRoomIdArg(body, "room_id", room_cap);
        const std::string pin_id = OptionalStringArg(body, "pin_id");
        const std::string world = OptionalStringArg(body, "world");
        const std::string label = OptionalStringArg(body, "label");
        const std::optional<int> target_map =
            map_id.has_value() ? map_id : area_id;
        const int focus_targets =
            (target_map.has_value() ? 1 : 0) + (room_id.has_value() ? 1 : 0) +
            (!pin_id.empty() ? 1 : 0) + (!world.empty() ? 1 : 0);
        if (map_id.has_value() && area_id.has_value() && *map_id != *area_id) {
          fail(400, "map_id and area_id must match when both are provided");
        } else if (target_map.has_value() &&
                   (*target_map < 0 || *target_map > 0xBF)) {
          fail(400, "map_id must be in 0..191");
        } else if (focus_targets > 1) {
          fail(400,
               "atlas.focus accepts only one of map_id, room_id, pin_id, or "
               "world");
        } else if (open_oracle_panel("oracle.world_atlas", focus)) {
          AtlasFocusRequest req;
          req.beat_id = beat_id;
          req.label = label;
          if (target_map.has_value()) {
            req.kind = AtlasFocusRequest::Kind::kOverworldMap;
            req.numeric_id = *target_map;
          } else if (room_id.has_value()) {
            req.kind = AtlasFocusRequest::Kind::kDungeonRoom;
            req.numeric_id = *room_id;
          } else if (!pin_id.empty()) {
            req.kind = AtlasFocusRequest::Kind::kPin;
            req.pin_id = pin_id;
          } else if (!world.empty()) {
            req.kind = AtlasFocusRequest::Kind::kWorld;
            req.world = absl::AsciiStrToLower(world);
          } else if (!beat_id.empty()) {
            req.kind = AtlasFocusRequest::Kind::kBeatFilter;
          }
          if (req.kind != AtlasFocusRequest::Kind::kNone) {
            const auto kind = req.kind;
            const int numeric_id = req.numeric_id;
            const std::string pin = req.pin_id;
            const std::string world_name = req.world;
            const std::string beat = req.beat_id;
            OracleAtlasBridge::Get().RequestAtlasFocus(std::move(req));
            const auto pending = OracleAtlasBridge::Get().PeekAtlasFocus();
            if (!pending.has_value() || pending->kind != kind ||
                pending->numeric_id != numeric_id || pending->pin_id != pin ||
                pending->world != world_name || pending->beat_id != beat) {
              withhold_open_panel();
              fail(422, "Atlas focus did not record the request");
            } else {
              response["focus_recorded"] = true;
            }
          }
          if (response["status"] == "ok") {
            if (target_map.has_value())
              response["map_id"] = *target_map;
            if (room_id.has_value())
              response["room_id"] = *room_id;
            if (!pin_id.empty())
              response["pin_id"] = pin_id;
            if (!beat_id.empty())
              response["beat_id"] = beat_id;
            if (!world.empty())
              response["world"] = absl::AsciiStrToLower(world);
          }
        }
      } else {
        const std::string item_id = OptionalStringArg(body, "item_id");
        if (open_oracle_panel("oracle.item_progression", focus)) {
          if (!item_id.empty() || !beat_id.empty()) {
            ProgressionFocusRequest req;
            req.item_id = item_id;
            req.beat_id = beat_id;
            OracleAtlasBridge::Get().RequestProgressionFocus(std::move(req));
            const auto pending =
                OracleAtlasBridge::Get().PeekProgressionFocus();
            if (!pending.has_value() || pending->item_id != item_id ||
                pending->beat_id != beat_id) {
              withhold_open_panel();
              fail(422, "Progression focus did not record the request");
            } else {
              response["focus_recorded"] = true;
            }
          }
          if (response["status"] == "ok") {
            if (!item_id.empty())
              response["item_id"] = item_id;
            if (!beat_id.empty())
              response["beat_id"] = beat_id;
          }
        }
      }
    } else {
      fail(400, "Unknown editor command: " + command);
    }
  } catch (const std::exception& error) {
    fail(400, error.what());
  }
  // Report the state after completion or rejection, never the requested path.
  json state;
  state["pid"] = pid;
  state["project_path"] = current_project_.filepath;
  state["session_id"] = GetCurrentSessionId();
  state["session_count"] =
      session_coordinator_ ? session_coordinator_->GetTotalSessionCount() : 0;
  state["sessions"] = json::array();
  if (session_coordinator_) {
    for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      const auto* project =
          IsCurrentProjectContextOwnedBySession(session->session_id())
              ? &current_project_
          : session->project_context.has_value() ? &*session->project_context
                                                 : nullptr;
      json item = {{"session_id", session->session_id()},
                   {"active", i == GetCurrentSessionIndex()},
                   {"loaded", session->rom.is_loaded()},
                   {"project_path", project ? project->filepath : ""},
                   {"rom_dirty", session->rom.dirty()},
                   {"unsaved", SessionHasPendingUnsavedWork(i)}};
      item["rom_path"] = session->rom.is_loaded()
                             ? json(session->rom.filename())
                             : json(nullptr);
      state["sessions"].push_back(std::move(item));
    }
  }
  state["unsaved"] = HasAnySessionPendingUnsavedWork();
  state["unsaved_detail"] = DescribeAllPendingUnsavedWork();
  state["pending_action"] = HasPendingUnsavedSessionAction();
  state["auto_reload_clean_on_external_change"] =
      auto_reload_clean_on_external_change_;
  if (auto* rom = GetCurrentRom(); rom && rom->is_loaded()) {
    state["rom_path"] = rom->filename();
    state["rom_title"] = rom->title();
    state["rom_size"] = rom->size();
    state["rom_dirty"] = rom->dirty();
    state["rom_sha256"] = rom_sha256(*rom);
  } else {
    state["rom_path"] = nullptr;
    state["rom_sha256"] = nullptr;
  }
  state["room"] = nullptr;
  state["proposal_path"] = nullptr;
  if (auto* editors = GetCurrentEditorSet()) {
    if (auto* dungeon =
            editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
      state["room"] = dungeon->current_room_id();
      state["proposal_path"] = dungeon->proposal_review_path();
    }
  }
  const auto workflow_json = [](const ProjectWorkflowStatus& workflow) {
    return json{{"state", ProjectWorkflowStateName(workflow.state)},
                {"summary", workflow.summary},
                {"detail", workflow.detail},
                {"can_cancel", workflow.can_cancel}};
  };
  state["workflow"] = {
      {"presentation_only", true},
      {"build",
       workflow_json(ContentRegistry::Context::build_workflow_status())},
      {"run", workflow_json(ContentRegistry::Context::run_workflow_status())}};
  state["build_attempt"] = nullptr;
  if (const auto attempt = project_manager_.GetBuildStatusForOwner(
          GetCurrentSessionId(), current_project_.filepath)) {
    const char* terminal = "running";
    if (attempt->terminal_state == ProjectBuildTerminalState::kSucceeded)
      terminal = "success";
    else if (attempt->terminal_state == ProjectBuildTerminalState::kFailed)
      terminal = "failure";
    else if (attempt->terminal_state == ProjectBuildTerminalState::kCancelled)
      terminal = "cancelled";
    state["build_attempt"] = {
        {"attempt_id", attempt->attempt_id},
        {"session_id", attempt->origin.session_id},
        {"project_path", attempt->origin.project_descriptor_path},
        {"state", terminal},
        {"run_eligible", attempt->run_eligible},
        {"output_path", attempt->output_path},
        {"output_sha256", attempt->output_sha256},
        {"detail", std::string(attempt->process_status.message())}};
  }
  state["visible_panels"] = json::array();
  state["workspace_views"] = json::array();
  for (const auto& view : GetProjectViews()) {
    const char* placement = !view.platform_window_id ? "pending"
                            : view.detached          ? "detached"
                            : view.dock_id           ? "docked"
                                                     : "floating";
    state["workspace_views"].push_back(
        {{"kind", view.kind},
         {"id", view.id},
         {"key", view.key},
         {"mode",
          view.mode == ProjectViewMode::kFocused ? "focused" : "workbench"},
         {"panel", view.panel},
         {"title", view.title},
         {"visible", view.visible},
         {"placement", placement},
         {"dock_id", view.dock_id},
         {"platform_window_id", view.platform_window_id}});
  }
  for (const auto& id :
       window_manager_.GetWindowsInSession(GetCurrentSessionId())) {
    if (window_manager_.IsWindowOpen(id)) {
      state["visible_panels"].push_back(id);
    }
  }
  {
    const std::string lock_path =
        ResolveProjectEditorLockPath(current_project_);
    auto it = project_editor_locks_.find(lock_path);
    state["project_lock_lease_active"] =
        (!lock_path.empty() && it != project_editor_locks_.end() &&
         it->second != nullptr && it->second->IsLeaseActive());
  }
  const auto snapshot_to_json = [](const EditorContextSnapshot& snap) {
    json metadata = json::object();
    for (const auto& entry : snap.metadata) {
      metadata[entry.id] = entry.value;
    }
    return json{{"title", snap.title},
                {"subtitle", snap.subtitle},
                {"has_pending_changes", snap.has_pending_changes},
                {"pending_label", snap.pending_label},
                {"metadata", std::move(metadata)}};
  };
  if (auto* editors = GetCurrentEditorSet()) {
    if (auto* graphics = editors->GetExistingEditor(EditorType::kGraphics)) {
      state["graphics"] = snapshot_to_json(graphics->BuildContextSnapshot());
    }
    if (auto* sprite = editors->GetExistingEditor(EditorType::kSprite)) {
      state["sprite"] = snapshot_to_json(sprite->BuildContextSnapshot());
    }
  }
  response["state"] = std::move(state);
  return response.dump();
#else
  return R"({"status":"error","http_status":503,"error":"JSON support unavailable"})";
#endif
}
}  // namespace editor
}  // namespace yaze
