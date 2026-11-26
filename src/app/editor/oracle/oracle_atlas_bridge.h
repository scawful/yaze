#ifndef YAZE_APP_EDITOR_ORACLE_ORACLE_ATLAS_BRIDGE_H
#define YAZE_APP_EDITOR_ORACLE_ORACLE_ATLAS_BRIDGE_H

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace yaze::editor {

/**
 * @brief Cross-panel navigation request directed at WorldAtlasPanel.
 */
struct AtlasFocusRequest {
  enum class Kind {
    kNone,
    kOverworldMap,
    kDungeonRoom,
    kWorld,
    kBeatFilter,
    kPin,
  };

  Kind kind = Kind::kNone;
  int numeric_id = -1;
  std::string world;
  std::string beat_id;
  std::string pin_id;
  std::string label;
  uint64_t serial = 0;
};

/**
 * @brief Cross-panel navigation request directed at ItemProgressionPanel.
 */
struct ProgressionFocusRequest {
  std::string beat_id;
  std::string item_id;
  uint64_t serial = 0;
};

/**
 * @brief Lightweight process-local bridge connecting ItemProgressionPanel and
 *        WorldAtlasPanel without coupling panel lifetimes or editor_manager.cc.
 */
class OracleAtlasBridge {
 public:
  static OracleAtlasBridge& Get() {
    static OracleAtlasBridge instance;
    return instance;
  }

  void RequestAtlasFocus(AtlasFocusRequest req) {
    std::lock_guard<std::mutex> lock(mutex_);
    req.serial = ++next_serial_;
    pending_atlas_ = std::move(req);
  }

  std::optional<AtlasFocusRequest> PeekAtlasFocus() {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_atlas_;
  }

  std::optional<AtlasFocusRequest> ConsumeAtlasFocus(
      uint64_t* last_seen_serial) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_atlas_.has_value()) {
      return std::nullopt;
    }
    if (last_seen_serial != nullptr &&
        pending_atlas_->serial <= *last_seen_serial) {
      return std::nullopt;
    }
    if (last_seen_serial != nullptr) {
      *last_seen_serial = pending_atlas_->serial;
    }
    AtlasFocusRequest copy = *pending_atlas_;
    pending_atlas_.reset();
    return copy;
  }

  void FocusOverworldMap(int map_id, const std::string& label = "",
                         const std::string& beat_id = "") {
    AtlasFocusRequest req;
    req.kind = AtlasFocusRequest::Kind::kOverworldMap;
    req.numeric_id = map_id;
    req.label = label;
    req.beat_id = beat_id;
    RequestAtlasFocus(std::move(req));
  }

  void FocusDungeonRoom(int room_id, const std::string& label = "",
                        const std::string& beat_id = "") {
    AtlasFocusRequest req;
    req.kind = AtlasFocusRequest::Kind::kDungeonRoom;
    req.numeric_id = room_id;
    req.label = label;
    req.beat_id = beat_id;
    RequestAtlasFocus(std::move(req));
  }

  void FocusBeat(const std::string& beat_id, const std::string& world = "") {
    AtlasFocusRequest req;
    req.kind = AtlasFocusRequest::Kind::kBeatFilter;
    req.beat_id = beat_id;
    req.world = world;
    RequestAtlasFocus(std::move(req));
  }

  void FocusPin(const std::string& pin_id) {
    AtlasFocusRequest req;
    req.kind = AtlasFocusRequest::Kind::kPin;
    req.pin_id = pin_id;
    RequestAtlasFocus(std::move(req));
  }

  void RequestProgressionFocus(ProgressionFocusRequest req) {
    std::lock_guard<std::mutex> lock(mutex_);
    req.serial = ++next_serial_;
    pending_progression_ = std::move(req);
  }

  std::optional<ProgressionFocusRequest> PeekProgressionFocus() {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_progression_;
  }

  std::optional<ProgressionFocusRequest> ConsumeProgressionFocus(
      uint64_t* last_seen_serial) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_progression_.has_value()) {
      return std::nullopt;
    }
    if (last_seen_serial != nullptr &&
        pending_progression_->serial <= *last_seen_serial) {
      return std::nullopt;
    }
    if (last_seen_serial != nullptr) {
      *last_seen_serial = pending_progression_->serial;
    }
    ProgressionFocusRequest copy = *pending_progression_;
    pending_progression_.reset();
    return copy;
  }

  void FocusProgressionBeat(const std::string& beat_id) {
    ProgressionFocusRequest req;
    req.beat_id = beat_id;
    RequestProgressionFocus(std::move(req));
  }

  void FocusProgressionItem(const std::string& item_id) {
    ProgressionFocusRequest req;
    req.item_id = item_id;
    RequestProgressionFocus(std::move(req));
  }

  void ClearForTest() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_atlas_.reset();
    pending_progression_.reset();
  }

 private:
  OracleAtlasBridge() = default;

  std::mutex mutex_;
  uint64_t next_serial_ = 0;
  std::optional<AtlasFocusRequest> pending_atlas_;
  std::optional<ProgressionFocusRequest> pending_progression_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_ORACLE_ATLAS_BRIDGE_H
