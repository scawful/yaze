#ifndef YAZE_APP_SERVICE_EDITOR_HTTP_SERVER_H_
#define YAZE_APP_SERVICE_EDITOR_HTTP_SERVER_H_

#if !defined(__EMSCRIPTEN__) && defined(YAZE_HTTP_API_ENABLED)

#include <memory>
#include <mutex>
#include <string>

#include "absl/status/status.h"
#include "app/application.h"
#include "app/controller.h"
#include "app/editor/editor_manager.h"
#include "app/service/render_service.h"
#include "cli/service/api/http_server.h"
#include "util/build_identity.h"
#include "util/log.h"
#include "util/rom_hash.h"
#include "util/ui_thread_queue.h"
#include "yaze_config.h"

namespace yaze::app {

namespace detail {

inline std::unique_ptr<cli::api::HttpServer> CreateConfiguredEditorHttpServer(
    const AppConfig& config, Controller* controller) {
  auto server = std::make_unique<cli::api::HttpServer>();
  server->SetServiceName("yaze-desktop");
  server->SetVersion(YAZE_VERSION_STRING);
  server->SetRemoteApiEnabled(config.enable_remote_api);
  server->SetBoardProxyUrl(config.board_proxy_url);
  server->SetInstanceRegistryEnabled(true);
  server->SetInstanceChannel(util::ResolveBuildIdentity().channel);

  if (config.enable_remote_api || !config.auth_token_file.empty()) {
    auto token_status = server->LoadOrGenerateAuthToken(config.auth_token_file);
    if (!token_status.ok()) {
      LOG_ERROR("App", "Failed to load/generate remote API auth token: %s",
                std::string(token_status.message()).c_str());
      return nullptr;
    }
  }
  if (config.enable_remote_api) {
    // Keep remote companion HTTP strictly non-mutating on live desktop ROM.
    server->SetCommandExecutionEnabled(false);
  }

  server->SetUiDispatch([](const std::function<void()>& fn) {
    return util::UiThreadQueue::Get().RunOnUiThread([&fn]() -> absl::Status {
      fn();
      return absl::OkStatus();
    });
  });

  server->SetSymbolProviderSource(
      [controller]() -> emu::debug::SymbolProvider* {
        auto* manager = controller->editor_manager();
        return manager ? &manager->emulator().symbol_provider() : nullptr;
      });

  server->SetProjectPathSource([controller]() -> std::string {
    auto* manager = controller->editor_manager();
    if (!manager)
      return {};
    const auto* project = manager->GetCurrentProject();
    return (project && project->project_opened()) ? project->filepath
                                                  : std::string();
  });

  server->SetRomSource([controller]() -> Rom* {
    auto* manager = controller->editor_manager();
    return manager ? manager->GetCurrentRom() : nullptr;
  });

  server->SetRomInfoSource([controller]() -> cli::api::HttpServer::RomInfo {
    cli::api::HttpServer::RomInfo info;
    auto* manager = controller->editor_manager();
    if (!manager)
      return info;
    const Rom* rom = manager->GetCurrentRom();
    if (rom && rom->is_loaded()) {
      info.title = rom->title();
      info.sha1 = util::ComputeSha1Hex(rom->data(), rom->size());
      info.mtime = cli::api::HttpServer::ReadFileMtimeIso(rom->filename());
      info.stale = rom->dirty();
    }
    return info;
  });

  struct CachedRenderService {
    std::mutex mu;
    Rom* rom = nullptr;
    zelda3::GameData* game_data = nullptr;
    std::unique_ptr<app::service::RenderService> service;
  };
  auto render_cache = std::make_shared<CachedRenderService>();
  server->SetRenderServiceSource(
      [controller, render_cache]() -> app::service::RenderService* {
        auto* manager = controller->editor_manager();
        if (!manager)
          return nullptr;
        Rom* rom = manager->GetCurrentRom();
        zelda3::GameData* gd = manager->GetCurrentGameData();
        std::lock_guard<std::mutex> lock(render_cache->mu);
        if (!rom || !rom->is_loaded() || !gd) {
          render_cache->rom = nullptr;
          render_cache->game_data = nullptr;
          render_cache->service.reset();
          return nullptr;
        }
        if (render_cache->rom != rom || render_cache->game_data != gd ||
            !render_cache->service) {
          render_cache->rom = rom;
          render_cache->game_data = gd;
          render_cache->service =
              std::make_unique<app::service::RenderService>(rom, gd);
        }
        return render_cache->service.get();
      });

  // HTTP callbacks run on service threads; SDL window actions belong to the
  // UI thread. The server stops before its captured controller is destroyed.
  auto run_window_action = [controller](void (Controller::*action)()) -> bool {
    absl::Status status = util::UiThreadQueue::Get().RunOnUiThread(
        [controller, action]() -> absl::Status {
          (controller->*action)();
          return absl::OkStatus();
        });
    if (!status.ok()) {
      LOG_WARN("App", "HTTP window action failed: %s",
               std::string(status.message()).c_str());
    }
    return status.ok();
  };
  server->SetWindowActions(
      [run_window_action]() {
        return run_window_action(&Controller::ShowWindow);
      },
      [run_window_action]() {
        return run_window_action(&Controller::HideWindow);
      });

  if (config.editor_control) {
    server->SetEditorControl([controller](const std::string& request) {
      return controller->RequestEditorControl(request);
    });
  }
  return server;
}

}  // namespace detail

// Both Cocoa and the ordinary desktop loop own this server locally. Create it
// after Initialize succeeds, and Stop it before Application::Shutdown destroys
// the controller captured by its callbacks.
inline std::unique_ptr<cli::api::HttpServer> SetupEditorHttpServer(
    const AppConfig& config) {
  auto* controller = Application::Instance().GetController();
  if (!config.enable_api || !controller || !controller->IsActive()) {
    return nullptr;
  }

  auto server = detail::CreateConfiguredEditorHttpServer(config, controller);
  if (!server) {
    return nullptr;
  }

  const bool loopback_only = config.editor_control && !config.enable_remote_api;
  auto status = server->Start(config.api_port, loopback_only);
  if (!status.ok() && loopback_only && config.api_port == 8080 &&
      absl::IsUnavailable(status)) {
    LOG_WARN("App",
             "Default API port %d is in use; falling back to ephemeral port",
             config.api_port);
    server = detail::CreateConfiguredEditorHttpServer(config, controller);
    if (!server) {
      return nullptr;
    }
    status = server->Start(0, loopback_only);
  }
  if (!status.ok()) {
    LOG_ERROR("App", "Failed to start API server: %s",
              std::string(status.message()).c_str());
    return nullptr;
  }
  LOG_INFO("App", "API Server started on port %d", server->port());
  return server;
}

}  // namespace yaze::app
#endif
#endif
