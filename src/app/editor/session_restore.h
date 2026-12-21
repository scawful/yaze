#ifndef YAZE_APP_EDITOR_SESSION_RESTORE_H_
#define YAZE_APP_EDITOR_SESSION_RESTORE_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "util/platform_paths.h"

#ifdef YAZE_WITH_JSON
#include "nlohmann/json.hpp"
#endif

namespace yaze::editor {

/**
 * @brief One-shot persistent multi-session restore snapshot written to
 *        `~/.yaze/session_restore.json` before update/relaunch and consumed
 *        on the next non-overridden startup.
 */
struct SessionRestoreState {
  static constexpr int kCurrentVersion = 1;

  struct SessionEntry {
    std::string project_path;
    std::string rom_path;

    bool operator==(const SessionEntry&) const = default;
  };

  struct DungeonViewport {
    std::vector<int> rooms;
    int primary_room = -1;
    bool was_workbench = false;
    bool has_focused_standalone = false;
    std::vector<std::pair<int, float>> zoom_scales;
    bool has_snapshot = false;

    bool operator==(const DungeonViewport&) const = default;
  };

  struct OverworldViewport {
    int current_map = 0;
    int current_world = 0;
    bool map_pinned = false;
    float scrolling_x = 0.0f;
    float scrolling_y = 0.0f;
    float global_scale = 1.0f;
    bool has_snapshot = false;

    bool operator==(const OverworldViewport&) const = default;
  };

  int version = kCurrentVersion;
  std::vector<SessionEntry> sessions;
  size_t active_session_index = 0;
  std::string active_editor_type;
  DungeonViewport dungeon_viewport;
  OverworldViewport overworld_viewport;
  bool auto_reload_clean_on_external_change = false;
  bool has_auto_reload_clean_on_external_change = false;

  // Optional relaunch origin metadata recorded by TriggerUpdateAndRelaunch()
  // so launcher-injected `--rom_file` / `--editor=Dungeon` / `--room` args
  // are recognized as part of the relaunch rather than a manual CLI override.
  std::string relaunch_project_path;
  int relaunch_room = -1;

  // Per-panel vertical scroll offsets (panel_id -> non-negative finite scroll_y).
  std::map<std::string, float> panel_scroll_y;
  // Per-panel search/filter strings (panel_id -> filter query).
  std::map<std::string, std::string> panel_filters;
  // Active tab identifier in the right utility drawer (empty when unset).
  std::string active_right_drawer_tab;

  bool operator==(const SessionRestoreState&) const = default;

  static bool IsValidScrollOffset(float value) {
    return std::isfinite(value) && value >= 0.0f;
  }

  static std::filesystem::path DefaultPath() {
    if (const char* override_path = std::getenv("YAZE_SESSION_RESTORE_PATH");
        override_path != nullptr && *override_path != '\0') {
      return std::filesystem::path(override_path);
    }
    const std::filesystem::path home = util::PlatformPaths::GetHomeDirectory();
    if (home.empty() || home == ".") {
      return {};
    }
    return home / ".yaze" / "session_restore.json";
  }

  static bool Exists(const std::filesystem::path& path = {}) {
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(resolved, ec) && !ec;
  }

  static absl::Status Delete(const std::filesystem::path& path = {}) {
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return absl::OkStatus();
    }
    std::error_code ec;
    std::filesystem::remove(resolved, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
      return absl::InternalError(
          absl::StrFormat("Failed to remove session restore file %s: %s",
                          resolved.string(), ec.message()));
    }
    return absl::OkStatus();
  }

#ifdef YAZE_WITH_JSON
  nlohmann::json ToJson() const {
    nlohmann::json session_list = nlohmann::json::array();
    for (const auto& entry : sessions) {
      if (entry.project_path.empty() && entry.rom_path.empty()) {
        continue;
      }
      session_list.push_back(nlohmann::json{
          {"project_path", entry.project_path},
          {"rom_path", entry.rom_path},
      });
    }

    nlohmann::json doc = {
        {"version", version},
        {"sessions", std::move(session_list)},
        {"active_session_index", active_session_index},
        {"active_editor_type", active_editor_type},
        {"auto_reload_clean_on_external_change",
         auto_reload_clean_on_external_change},
    };

    if (!relaunch_project_path.empty()) {
      doc["relaunch_project_path"] = relaunch_project_path;
    }
    if (relaunch_room >= 0) {
      doc["relaunch_room"] = relaunch_room;
    }

    if (!panel_scroll_y.empty()) {
      nlohmann::json scroll_obj = nlohmann::json::object();
      for (const auto& [panel_id, scroll_y] : panel_scroll_y) {
        if (panel_id.empty() || !IsValidScrollOffset(scroll_y)) {
          continue;
        }
        scroll_obj[panel_id] = scroll_y;
      }
      if (!scroll_obj.empty()) {
        doc["panel_scroll_y"] = std::move(scroll_obj);
      }
    }

    if (!panel_filters.empty()) {
      nlohmann::json filter_obj = nlohmann::json::object();
      for (const auto& [panel_id, filter_text] : panel_filters) {
        if (panel_id.empty()) {
          continue;
        }
        filter_obj[panel_id] = filter_text;
      }
      if (!filter_obj.empty()) {
        doc["panel_filters"] = std::move(filter_obj);
      }
    }

    if (!active_right_drawer_tab.empty()) {
      doc["active_right_drawer_tab"] = active_right_drawer_tab;
    }

    if (dungeon_viewport.has_snapshot) {
      nlohmann::json zoom_array = nlohmann::json::array();
      for (const auto& [room_id, scale] : dungeon_viewport.zoom_scales) {
        if (room_id < 0 || !std::isfinite(scale) || scale <= 0.0f) {
          continue;
        }
        zoom_array.push_back(nlohmann::json{
            {"room_id", room_id},
            {"scale", scale},
        });
      }
      doc["dungeon_viewport"] = {
          {"rooms", dungeon_viewport.rooms},
          {"primary_room", dungeon_viewport.primary_room},
          {"was_workbench", dungeon_viewport.was_workbench},
          {"has_focused_standalone", dungeon_viewport.has_focused_standalone},
          {"zoom_scales", std::move(zoom_array)},
      };
    } else {
      doc["dungeon_viewport"] = nullptr;
    }

    if (overworld_viewport.has_snapshot) {
      const float sx = std::isfinite(overworld_viewport.scrolling_x)
                           ? overworld_viewport.scrolling_x
                           : 0.0f;
      const float sy = std::isfinite(overworld_viewport.scrolling_y)
                           ? overworld_viewport.scrolling_y
                           : 0.0f;
      const float scale = (std::isfinite(overworld_viewport.global_scale) &&
                           overworld_viewport.global_scale > 0.0f)
                              ? overworld_viewport.global_scale
                              : 1.0f;
      doc["overworld_viewport"] = {
          {"current_map", overworld_viewport.current_map},
          {"current_world", overworld_viewport.current_world},
          {"map_pinned", overworld_viewport.map_pinned},
          {"scrolling", {{"x", sx}, {"y", sy}}},
          {"global_scale", scale},
      };
    } else {
      doc["overworld_viewport"] = nullptr;
    }

    return doc;
  }

  static absl::StatusOr<SessionRestoreState> FromJson(
      const nlohmann::json& doc) {
    if (!doc.is_object()) {
      return absl::InvalidArgumentError(
          "Session restore document must be a JSON object");
    }

    SessionRestoreState state;
    if (const auto it = doc.find("version"); it != doc.end()) {
      if (!it->is_number_integer()) {
        return absl::InvalidArgumentError(
            "Session restore 'version' must be an integer");
      }
      state.version = it->get<int>();
      if (state.version != kCurrentVersion) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Unsupported session restore version: %d", state.version));
      }
    }

    if (const auto it = doc.find("sessions"); it != doc.end()) {
      if (!it->is_array()) {
        return absl::InvalidArgumentError(
            "Session restore 'sessions' must be an array");
      }
      for (const auto& item : *it) {
        if (!item.is_object()) {
          continue;
        }
        SessionEntry entry;
        if (auto p_it = item.find("project_path");
            p_it != item.end() && p_it->is_string()) {
          entry.project_path = p_it->get<std::string>();
        }
        if (auto r_it = item.find("rom_path");
            r_it != item.end() && r_it->is_string()) {
          entry.rom_path = r_it->get<std::string>();
        }
        if (entry.project_path.empty() && entry.rom_path.empty()) {
          continue;
        }
        state.sessions.push_back(std::move(entry));
      }
    }

    if (const auto it = doc.find("active_session_index");
        it != doc.end() && it->is_number_integer()) {
      const int64_t raw_idx = it->get<int64_t>();
      if (raw_idx >= 0) {
        state.active_session_index = static_cast<size_t>(raw_idx);
      }
    }
    if (state.sessions.empty()) {
      state.active_session_index = 0;
    } else if (state.active_session_index >= state.sessions.size()) {
      state.active_session_index = state.sessions.size() - 1;
    }

    if (const auto it = doc.find("active_editor_type");
        it != doc.end() && it->is_string()) {
      state.active_editor_type = it->get<std::string>();
    }

    if (const auto it = doc.find("auto_reload_clean_on_external_change");
        it != doc.end() && it->is_boolean()) {
      state.auto_reload_clean_on_external_change = it->get<bool>();
      state.has_auto_reload_clean_on_external_change = true;
    }

    if (const auto it = doc.find("relaunch_project_path");
        it != doc.end() && it->is_string()) {
      state.relaunch_project_path = it->get<std::string>();
    }
    if (const auto it = doc.find("relaunch_room");
        it != doc.end() && it->is_number_integer()) {
      state.relaunch_room = it->get<int>();
    }

    if (const auto it = doc.find("panel_scroll_y");
        it != doc.end() && it->is_object()) {
      for (const auto& [panel_id, raw_val] : it->items()) {
        if (panel_id.empty() || !raw_val.is_number()) {
          continue;
        }
        const double raw = raw_val.get<double>();
        if (!std::isfinite(raw) || raw < 0.0) {
          continue;
        }
        const float scroll_y = static_cast<float>(raw);
        if (!IsValidScrollOffset(scroll_y)) {
          continue;
        }
        state.panel_scroll_y[panel_id] = scroll_y;
      }
    }

    if (const auto it = doc.find("panel_filters");
        it != doc.end() && it->is_object()) {
      for (const auto& [panel_id, raw_val] : it->items()) {
        if (panel_id.empty() || !raw_val.is_string()) {
          continue;
        }
        state.panel_filters[panel_id] = raw_val.get<std::string>();
      }
    }

    if (const auto it = doc.find("active_right_drawer_tab");
        it != doc.end() && it->is_string()) {
      state.active_right_drawer_tab = it->get<std::string>();
    }

    if (const auto it = doc.find("dungeon_viewport");
        it != doc.end() && it->is_object()) {
      DungeonViewport dv;
      dv.has_snapshot = true;
      if (auto rooms_it = it->find("rooms");
          rooms_it != it->end() && rooms_it->is_array()) {
        for (const auto& r : *rooms_it) {
          if (r.is_number_integer()) {
            const int rid = r.get<int>();
            if (rid >= 0) {
              dv.rooms.push_back(rid);
            }
          }
        }
      }
      if (auto prim_it = it->find("primary_room");
          prim_it != it->end() && prim_it->is_number_integer()) {
        dv.primary_room = prim_it->get<int>();
      }
      if (auto wb_it = it->find("was_workbench");
          wb_it != it->end() && wb_it->is_boolean()) {
        dv.was_workbench = wb_it->get<bool>();
      }
      if (auto focused_it = it->find("has_focused_standalone");
          focused_it != it->end() && focused_it->is_boolean()) {
        dv.has_focused_standalone = focused_it->get<bool>();
      }
      if (auto zoom_it = it->find("zoom_scales");
          zoom_it != it->end() && zoom_it->is_array()) {
        for (const auto& z : *zoom_it) {
          int room_id = -1;
          float scale = 0.0f;
          if (z.is_object()) {
            if (auto rid_it = z.find("room_id");
                rid_it != z.end() && rid_it->is_number_integer()) {
              room_id = rid_it->get<int>();
            }
            if (auto sc_it = z.find("scale");
                sc_it != z.end() && sc_it->is_number()) {
              scale = sc_it->get<float>();
            }
          } else if (z.is_array() && z.size() == 2 &&
                     z[0].is_number_integer() && z[1].is_number()) {
            room_id = z[0].get<int>();
            scale = z[1].get<float>();
          }
          if (room_id >= 0 && std::isfinite(scale) && scale > 0.0f) {
            dv.zoom_scales.emplace_back(room_id, scale);
          }
        }
      }
      state.dungeon_viewport = std::move(dv);
    } else if (const auto room_it = doc.find("active_room");
               room_it != doc.end() && room_it->is_number_integer()) {
      const int rid = room_it->get<int>();
      if (rid >= 0) {
        state.dungeon_viewport.has_snapshot = true;
        state.dungeon_viewport.primary_room = rid;
      }
    }

    if (const auto it = doc.find("overworld_viewport");
        it != doc.end() && it->is_object()) {
      OverworldViewport ow;
      ow.has_snapshot = true;
      if (auto map_it = it->find("current_map");
          map_it != it->end() && map_it->is_number_integer()) {
        ow.current_map = std::max(0, map_it->get<int>());
      }
      if (auto world_it = it->find("current_world");
          world_it != it->end() && world_it->is_number_integer()) {
        ow.current_world = std::max(0, world_it->get<int>());
      }
      if (auto pinned_it = it->find("map_pinned");
          pinned_it != it->end() && pinned_it->is_boolean()) {
        ow.map_pinned = pinned_it->get<bool>();
      }
      if (auto scroll_it = it->find("scrolling"); scroll_it != it->end()) {
        float sx = 0.0f;
        float sy = 0.0f;
        if (scroll_it->is_object()) {
          if (auto x_it = scroll_it->find("x");
              x_it != scroll_it->end() && x_it->is_number()) {
            sx = x_it->get<float>();
          }
          if (auto y_it = scroll_it->find("y");
              y_it != scroll_it->end() && y_it->is_number()) {
            sy = y_it->get<float>();
          }
        } else if (scroll_it->is_array() && scroll_it->size() == 2 &&
                   (*scroll_it)[0].is_number() && (*scroll_it)[1].is_number()) {
          sx = (*scroll_it)[0].get<float>();
          sy = (*scroll_it)[1].get<float>();
        }
        if (std::isfinite(sx) && std::isfinite(sy)) {
          ow.scrolling_x = sx;
          ow.scrolling_y = sy;
        }
      } else {
        if (auto x_it = it->find("scrolling_x");
            x_it != it->end() && x_it->is_number()) {
          const float sx = x_it->get<float>();
          if (std::isfinite(sx)) {
            ow.scrolling_x = sx;
          }
        }
        if (auto y_it = it->find("scrolling_y");
            y_it != it->end() && y_it->is_number()) {
          const float sy = y_it->get<float>();
          if (std::isfinite(sy)) {
            ow.scrolling_y = sy;
          }
        }
      }
      if (auto scale_it = it->find("global_scale");
          scale_it != it->end() && scale_it->is_number()) {
        const float scale = scale_it->get<float>();
        if (std::isfinite(scale) && scale > 0.0f) {
          ow.global_scale = scale;
        }
      }
      state.overworld_viewport = ow;
    }

    return state;
  }
#endif

  absl::Status Save(const std::filesystem::path& path = {}) const {
#ifdef YAZE_WITH_JSON
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return absl::FailedPreconditionError(
          "Cannot resolve session restore path");
    }
    std::error_code ec;
    if (!resolved.parent_path().empty()) {
      std::filesystem::create_directories(resolved.parent_path(), ec);
      if (ec) {
        return absl::InternalError(
            absl::StrFormat("Failed to create session restore directory %s: %s",
                            resolved.parent_path().string(), ec.message()));
      }
    }
    const std::string payload = ToJson().dump(2) + "\n";
    return project::WriteProjectFileAtomically(resolved.string(), payload,
                                               /*replace_existing=*/true);
#else
    (void)path;
    return absl::UnimplementedError(
        "Session restore requires JSON support (YAZE_WITH_JSON)");
#endif
  }

  static absl::StatusOr<SessionRestoreState> Load(
      const std::filesystem::path& path = {}) {
#ifdef YAZE_WITH_JSON
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return absl::FailedPreconditionError(
          "Cannot resolve session restore path");
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(resolved, ec) || ec) {
      return absl::NotFoundError(absl::StrFormat(
          "Session restore file not found: %s", resolved.string()));
    }
    std::ifstream in(resolved, std::ios::binary);
    if (!in.is_open()) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot open session restore file: %s", resolved.string()));
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
      return absl::InternalError(absl::StrFormat(
          "Failed reading session restore file: %s", resolved.string()));
    }
    const auto parsed = nlohmann::json::parse(buffer.str(), nullptr,
                                              /*allow_exceptions=*/false);
    if (parsed.is_discarded()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Malformed JSON in session restore file: %s", resolved.string()));
    }
    return FromJson(parsed);
#else
    (void)path;
    return absl::UnimplementedError(
        "Session restore requires JSON support (YAZE_WITH_JSON)");
#endif
  }

  static absl::StatusOr<std::optional<SessionRestoreState>> Consume(
      const std::filesystem::path& path = {}) {
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (!Exists(resolved)) {
      return std::optional<SessionRestoreState>(std::nullopt);
    }
    auto loaded = Load(resolved);
    const absl::Status del_status = Delete(resolved);
    if (!loaded.ok()) {
      return loaded.status();
    }
    if (!del_status.ok()) {
      return del_status;
    }
    return std::optional<SessionRestoreState>(*loaded);
  }
};

/**
 * @brief Persistent view zoom and splitter width preferences saved at
 *        `$YAZE_APP_DATA_DIR/view_prefs.json` (or `~/.yaze/view_prefs.json`
 *        when `YAZE_APP_DATA_DIR` is unset) across normal application restarts.
 */
struct ViewPreferences {
  static constexpr int kCurrentVersion = 1;

  static constexpr float kDefaultOverworldZoom = 1.0f;
  static constexpr float kMinOverworldZoom = 0.02f;
  static constexpr float kMaxOverworldZoom = 5.0f;

  static constexpr float kDefaultDungeonZoom = 1.0f;
  static constexpr float kMinDungeonZoom = 0.25f;
  static constexpr float kMaxDungeonZoom = 8.0f;

  static constexpr float kDefaultPixelEditorZoom = 2.0f;
  static constexpr float kMinPixelEditorZoom = 1.0f;
  static constexpr float kMaxPixelEditorZoom = 16.0f;

  static constexpr float kDefaultScratchListWidth = 220.0f;
  static constexpr float kMinScratchListWidth = 140.0f;
  static constexpr float kMaxScratchListWidth = 480.0f;

  int version = kCurrentVersion;
  std::optional<float> overworld_zoom;
  std::optional<float> dungeon_zoom;
  std::optional<float> pixel_editor_zoom;
  std::optional<float> scratch_list_width;

  bool operator==(const ViewPreferences&) const = default;

  bool HasAnyValue() const {
    return overworld_zoom.has_value() || dungeon_zoom.has_value() ||
           pixel_editor_zoom.has_value() || scratch_list_width.has_value();
  }

  static float ClampValue(float value, float min_val, float max_val,
                          float fallback) {
    if (std::isnan(value)) {
      return std::clamp(fallback, min_val, max_val);
    }
    if (std::isinf(value)) {
      return value > 0.0f ? max_val : min_val;
    }
    return std::clamp(value, min_val, max_val);
  }

  static float ClampOverworldZoom(float zoom) {
    return ClampValue(zoom, kMinOverworldZoom, kMaxOverworldZoom,
                      kDefaultOverworldZoom);
  }

  static float ClampDungeonZoom(float zoom) {
    return ClampValue(zoom, kMinDungeonZoom, kMaxDungeonZoom,
                      kDefaultDungeonZoom);
  }

  static float ClampPixelEditorZoom(float zoom) {
    return ClampValue(zoom, kMinPixelEditorZoom, kMaxPixelEditorZoom,
                      kDefaultPixelEditorZoom);
  }

  static float ClampScratchListWidth(float width) {
    return ClampValue(width, kMinScratchListWidth, kMaxScratchListWidth,
                      kDefaultScratchListWidth);
  }

  void ClampInPlace() {
    if (overworld_zoom.has_value()) {
      overworld_zoom = ClampOverworldZoom(*overworld_zoom);
    }
    if (dungeon_zoom.has_value()) {
      dungeon_zoom = ClampDungeonZoom(*dungeon_zoom);
    }
    if (pixel_editor_zoom.has_value()) {
      pixel_editor_zoom = ClampPixelEditorZoom(*pixel_editor_zoom);
    }
    if (scratch_list_width.has_value()) {
      scratch_list_width = ClampScratchListWidth(*scratch_list_width);
    }
  }

  static std::filesystem::path DefaultPath() {
    if (const char* override_path = std::getenv("YAZE_VIEW_PREFS_PATH");
        override_path != nullptr && *override_path != '\0') {
      return std::filesystem::path(override_path);
    }
    if (const char* app_data = std::getenv("YAZE_APP_DATA_DIR");
        app_data != nullptr && *app_data != '\0') {
      return std::filesystem::path(app_data) / "view_prefs.json";
    }
    const std::filesystem::path home = util::PlatformPaths::GetHomeDirectory();
    if (home.empty() || home == ".") {
      return {};
    }
    return home / ".yaze" / "view_prefs.json";
  }

  static bool Exists(const std::filesystem::path& path = {}) {
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(resolved, ec) && !ec;
  }

#ifdef YAZE_WITH_JSON
  nlohmann::json ToJson() const {
    nlohmann::json doc = {{"version", version}};
    if (overworld_zoom.has_value()) {
      doc["overworld_zoom"] = ClampOverworldZoom(*overworld_zoom);
    }
    if (dungeon_zoom.has_value()) {
      doc["dungeon_zoom"] = ClampDungeonZoom(*dungeon_zoom);
    }
    if (pixel_editor_zoom.has_value()) {
      doc["pixel_editor_zoom"] = ClampPixelEditorZoom(*pixel_editor_zoom);
    }
    if (scratch_list_width.has_value()) {
      doc["scratch_list_width"] = ClampScratchListWidth(*scratch_list_width);
    }
    return doc;
  }

  static absl::StatusOr<ViewPreferences> FromJson(const nlohmann::json& doc) {
    if (!doc.is_object()) {
      return absl::InvalidArgumentError(
          "View preferences document must be a JSON object");
    }

    ViewPreferences prefs;
    if (const auto it = doc.find("version"); it != doc.end()) {
      if (!it->is_number_integer()) {
        return absl::InvalidArgumentError(
            "View preferences 'version' must be an integer");
      }
      prefs.version = it->get<int>();
      if (prefs.version != kCurrentVersion) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Unsupported view preferences version: %d", prefs.version));
      }
    }

    auto parse_clamped = [&](const char* key, float min_val,
                             float max_val) -> std::optional<float> {
      const auto it = doc.find(key);
      if (it == doc.end() || !it->is_number()) {
        return std::nullopt;
      }
      const double raw = it->get<double>();
      if (std::isnan(raw)) {
        return std::nullopt;
      }
      if (std::isinf(raw)) {
        return raw > 0.0 ? max_val : min_val;
      }
      const double clamped = std::clamp(raw, static_cast<double>(min_val),
                                        static_cast<double>(max_val));
      return static_cast<float>(clamped);
    };

    prefs.overworld_zoom =
        parse_clamped("overworld_zoom", kMinOverworldZoom, kMaxOverworldZoom);
    prefs.dungeon_zoom =
        parse_clamped("dungeon_zoom", kMinDungeonZoom, kMaxDungeonZoom);
    prefs.pixel_editor_zoom = parse_clamped(
        "pixel_editor_zoom", kMinPixelEditorZoom, kMaxPixelEditorZoom);
    prefs.scratch_list_width = parse_clamped(
        "scratch_list_width", kMinScratchListWidth, kMaxScratchListWidth);
    return prefs;
  }
#endif

  absl::Status Save(const std::filesystem::path& path = {}) const {
#ifdef YAZE_WITH_JSON
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return absl::FailedPreconditionError(
          "Cannot resolve view preferences path");
    }
    std::error_code ec;
    if (!resolved.parent_path().empty()) {
      std::filesystem::create_directories(resolved.parent_path(), ec);
      if (ec) {
        return absl::InternalError(absl::StrFormat(
            "Failed to create view preferences directory %s: %s",
            resolved.parent_path().string(), ec.message()));
      }
    }
    const std::string payload = ToJson().dump(2) + "\n";
    return project::WriteProjectFileAtomically(resolved.string(), payload,
                                               /*replace_existing=*/true);
#else
    (void)path;
    return absl::UnimplementedError(
        "View preferences require JSON support (YAZE_WITH_JSON)");
#endif
  }

  static absl::StatusOr<ViewPreferences> Load(
      const std::filesystem::path& path = {}) {
#ifdef YAZE_WITH_JSON
    const std::filesystem::path resolved = path.empty() ? DefaultPath() : path;
    if (resolved.empty()) {
      return absl::FailedPreconditionError(
          "Cannot resolve view preferences path");
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(resolved, ec) || ec) {
      return absl::NotFoundError(absl::StrFormat(
          "View preferences file not found: %s", resolved.string()));
    }
    std::ifstream in(resolved, std::ios::binary);
    if (!in.is_open()) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot open view preferences file: %s", resolved.string()));
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
      return absl::InternalError(absl::StrFormat(
          "Failed reading view preferences file: %s", resolved.string()));
    }
    const auto parsed = nlohmann::json::parse(buffer.str(), nullptr,
                                              /*allow_exceptions=*/false);
    if (parsed.is_discarded()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Malformed JSON in view preferences file: %s", resolved.string()));
    }
    return FromJson(parsed);
#else
    (void)path;
    return absl::UnimplementedError(
        "View preferences require JSON support (YAZE_WITH_JSON)");
#endif
  }
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SESSION_RESTORE_H_
