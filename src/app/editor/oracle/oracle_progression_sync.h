#ifndef YAZE_APP_EDITOR_ORACLE_ORACLE_PROGRESSION_SYNC_H
#define YAZE_APP_EDITOR_ORACLE_ORACLE_PROGRESSION_SYNC_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/emu/mesen/mesen_client_registry.h"
#include "core/hack_manifest.h"
#include "hacks/oracle/oracle_progression.h"
#include "hacks/oracle/oracle_progression_loader.h"

namespace yaze::editor {

// Shared SRAM (.srm) import and live Mesen2 SRAM sync controller shared between
// ProgressionDashboardPanel and StoryEventGraphPanel.
struct OracleProgressionSyncController {
  ~OracleProgressionSyncController() { DetachLiveListener(); }

  static bool StatesEqual(const core::OracleProgressionState& a,
                          const core::OracleProgressionState& b) {
    return a.crystal_bitfield == b.crystal_bitfield &&
           a.game_state == b.game_state && a.oosprog == b.oosprog &&
           a.oosprog2 == b.oosprog2 && a.side_quest == b.side_quest &&
           a.pendants == b.pendants;
  }

  bool IsLiveConnected() const {
    return live_client && live_client->IsConnected();
  }

  std::optional<core::OracleProgressionState> ImportSrmFile(
      const std::string& file_path, core::HackManifest* manifest = nullptr,
      workflow::ProgressionCapability* backend = nullptr) {
    if (file_path.empty()) {
      return std::nullopt;
    }
    auto state_or = backend != nullptr
                        ? backend->LoadProgressionStateFromFile(file_path)
                        : core::LoadOracleProgressionFromSrmFile(file_path);
    if (!state_or.ok()) {
      last_srm_error = std::string(state_or.status().message());
      return std::nullopt;
    }
    if (manifest != nullptr) {
      if (backend != nullptr) {
        backend->SetProgressionState(*manifest, *state_or);
      } else {
        manifest->SetOracleProgressionState(*state_or);
      }
    }
    loaded_srm_path = file_path;
    last_srm_error.clear();
    return *state_or;
  }

  void ClearState(core::HackManifest* manifest = nullptr,
                  workflow::ProgressionCapability* backend = nullptr) {
    loaded_srm_path.clear();
    last_srm_error.clear();
    live_sync_error.clear();
    if (manifest != nullptr) {
      if (backend != nullptr) {
        backend->ClearProgressionState(*manifest);
      } else {
        manifest->ClearOracleProgressionState();
      }
    }
  }

  void RefreshLiveClientBinding() {
    auto client = emu::mesen::MesenClientRegistry::GetClient();
    if (client == live_client) {
      return;
    }
    DetachLiveListener();
    live_client = std::move(client);
    live_subscription_active = false;
    live_sync_error.clear();
    if (live_client && live_client->IsConnected()) {
      live_refresh_pending.store(true);
    }
  }

  void EnsureLiveSubscription(double now_seconds) {
    if (!live_sync_enabled) {
      return;
    }
    if (!live_client || !live_client->IsConnected()) {
      live_subscription_active = false;
      return;
    }

    if (live_listener_id == 0) {
      live_listener_id = live_client->AddEventListener(
          [this](const emu::mesen::MesenEvent& event) {
            if (event.type == "frame_complete" ||
                event.type == "breakpoint_hit" || event.type == "all") {
              live_refresh_pending.store(true);
            }
          });
    }

    if (live_subscription_active) {
      return;
    }
    if ((now_seconds - last_subscribe_attempt_time) < 1.0) {
      return;
    }
    last_subscribe_attempt_time = now_seconds;

    auto status = live_client->Subscribe({"frame_complete", "breakpoint_hit"});
    if (!status.ok()) {
      live_sync_error = std::string(status.message());
      return;
    }

    live_subscription_active = true;
    live_sync_error.clear();
    live_refresh_pending.store(true);
  }

  std::optional<core::OracleProgressionState> RefreshFromLiveSramNow(
      workflow::ProgressionCapability* backend = nullptr,
      core::HackManifest* manifest = nullptr) {
    if (!live_client || !live_client->IsConnected()) {
      live_sync_error = "Mesen client is not connected";
      return std::nullopt;
    }

    core::OracleProgressionState next_state;
    if (backend != nullptr) {
      auto state_or = backend->ReadProgressionStateFromLiveSram(*live_client);
      if (!state_or.ok()) {
        live_sync_error = std::string(state_or.status().message());
        return std::nullopt;
      }
      next_state = *state_or;
    } else {
      constexpr uint32_t kBaseAddress = 0x7EF000;
      constexpr uint16_t kStartOffset =
          core::OracleProgressionState::kPendantOffset;
      constexpr uint16_t kEndOffset =
          core::OracleProgressionState::kSideQuestOffset;
      constexpr size_t kReadLength = kEndOffset - kStartOffset + 1;
      constexpr uint32_t kReadAddress = kBaseAddress + kStartOffset;

      auto bytes_or = live_client->ReadBlock(kReadAddress, kReadLength);
      if (!bytes_or.ok()) {
        live_sync_error = std::string(bytes_or.status().message());
        return std::nullopt;
      }
      if (bytes_or->size() < kReadLength) {
        live_sync_error = "SRAM read returned truncated data";
        return std::nullopt;
      }
      const auto read_byte = [&](uint16_t offset) -> uint8_t {
        return (*bytes_or)[offset - kStartOffset];
      };
      next_state.pendants =
          read_byte(core::OracleProgressionState::kPendantOffset);
      next_state.crystal_bitfield =
          read_byte(core::OracleProgressionState::kCrystalOffset);
      next_state.game_state =
          read_byte(core::OracleProgressionState::kGameStateOffset);
      next_state.oosprog2 =
          read_byte(core::OracleProgressionState::kOosProg2Offset);
      next_state.oosprog =
          read_byte(core::OracleProgressionState::kOosProgOffset);
      next_state.side_quest =
          read_byte(core::OracleProgressionState::kSideQuestOffset);
    }

    if (manifest != nullptr) {
      if (backend != nullptr) {
        backend->SetProgressionState(*manifest, next_state);
      } else {
        manifest->SetOracleProgressionState(next_state);
      }
    }
    loaded_srm_path = "Mesen2 Live";
    last_srm_error.clear();
    live_sync_error.clear();
    return next_state;
  }

  std::optional<core::OracleProgressionState> PollLiveRefreshIfDue(
      double now_seconds, workflow::ProgressionCapability* backend = nullptr,
      core::HackManifest* manifest = nullptr) {
    if (!live_sync_enabled || !live_refresh_pending.load()) {
      return std::nullopt;
    }
    if ((now_seconds - last_live_refresh_time) <
        live_refresh_interval_seconds) {
      return std::nullopt;
    }
    auto refreshed = RefreshFromLiveSramNow(backend, manifest);
    if (refreshed.has_value()) {
      last_live_refresh_time = now_seconds;
    }
    live_refresh_pending.store(false);
    return refreshed;
  }

  std::optional<core::OracleProgressionState> TickLiveSync(
      double now_seconds, workflow::ProgressionCapability* backend = nullptr,
      core::HackManifest* manifest = nullptr) {
    RefreshLiveClientBinding();
    EnsureLiveSubscription(now_seconds);
    return PollLiveRefreshIfDue(now_seconds, backend, manifest);
  }

  void DetachLiveListener() {
    if (live_client && live_listener_id != 0) {
      live_client->RemoveEventListener(live_listener_id);
    }
    live_listener_id = 0;
    live_subscription_active = false;
  }

  std::string loaded_srm_path;
  std::string last_srm_error;

  std::shared_ptr<emu::mesen::MesenSocketClient> live_client;
  emu::mesen::EventListenerId live_listener_id = 0;
  bool live_sync_enabled = true;
  bool live_subscription_active = false;
  std::atomic<bool> live_refresh_pending{false};
  float live_refresh_interval_seconds = 0.10f;
  double last_live_refresh_time = 0.0;
  double last_subscribe_attempt_time = 0.0;
  std::string live_sync_error;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_ORACLE_PROGRESSION_SYNC_H
