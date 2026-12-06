#include "cli/service/api/http_server.h"
#include "app/editor/editor_control_schema.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/service/project_render_data.h"
#include "app/service/render_service.h"
#include "cli/service/api/api_handlers.h"
#include "core/instance_registry.h"
#include "core/overworld_graphics_preview.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "util/build_identity.h"
#include "util/log.h"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"

#include "httplib.h"
#ifdef ERROR
#undef ERROR
#endif

namespace yaze {
namespace cli {
namespace api {

absl::Status HttpServer::LoadOrGenerateAuthToken(
    const std::string& token_file) {
  auto token_or = LoadOrCreateAuthToken(token_file);
  if (!token_or.ok()) {
    return token_or.status();
  }
  auth_token_ = std::move(*token_or);
  return absl::OkStatus();
}

std::vector<std::string> HttpServer::CapabilitiesList() const {
  std::vector<std::string> caps = {"proposals", "annotations", "render"};
  if (!board_proxy_url_.empty()) {
    caps.emplace_back("board");
  }
  if (command_execution_enabled_) {
    caps.emplace_back("commands");
  }
  if (safe_commands_enabled_) {
    caps.emplace_back("safe_commands");
  }
  return caps;
}

struct HttpServer::WatchedRomSnapshot {
  std::unique_ptr<Rom> rom;
  std::unique_ptr<zelda3::GameData> game_data;
  std::unique_ptr<app::service::RenderService> render_service;
  std::map<std::filesystem::path, std::filesystem::file_time_type>
      preview_files;

  bool InputsCurrent() const {
    for (const auto& [path, time] : preview_files) {
      std::error_code ec;
      if (std::filesystem::last_write_time(path, ec) != time || ec)
        return false;
    }
    return !game_data->gfx_sheet_source ||
           game_data->gfx_sheet_source->CheckDisk().ok();
  }
  std::string title;
  std::string sha1;
  zelda3::OverworldGraphicsPreview preview;
  zelda3::OverworldGraphicsDisplayOverrides display_overrides;
  std::filesystem::file_time_type project_mtime{};
  std::string mtime_iso;
  std::filesystem::file_time_type disk_mtime{};
  std::uintmax_t disk_size = 0;
  bool has_disk_stat = false;
};

std::string HttpServer::FormatFileTimeIso(
    std::filesystem::file_time_type ftime) {
  static const auto kClockDelta = []() {
    return std::chrono::system_clock::now().time_since_epoch() -
           std::filesystem::file_time_type::clock::now().time_since_epoch();
  }();
  const auto sys_dur = std::chrono::duration_cast<std::chrono::milliseconds>(
      ftime.time_since_epoch() + kClockDelta);
  const auto total_ms = sys_dur.count();
  std::time_t secs = static_cast<std::time_t>(total_ms / 1000);
  int millis = static_cast<int>(total_ms % 1000);
  if (millis < 0) {
    millis += 1000;
    secs -= 1;
  }
  std::tm utc_tm{};
#ifdef _WIN32
  if (gmtime_s(&utc_tm, &secs) != 0) {
    return "";
  }
#else
  if (gmtime_r(&secs, &utc_tm) == nullptr) {
    return "";
  }
#endif
  char buf[40] = {};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
                utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec, millis);
  return std::string(buf);
}

std::string HttpServer::ReadFileMtimeIso(const std::string& path) {
  if (path.empty()) {
    return "";
  }
  std::error_code ec;
  const auto ftime = std::filesystem::last_write_time(path, ec);
  if (ec) {
    return "";
  }
  return FormatFileTimeIso(ftime);
}

void HttpServer::SetWatchedRomPath(const std::string& rom_path) {
  {
    std::lock_guard<std::mutex> lock(watched_rom_mutex_);
    watched_rom_path_ = rom_path;
    watched_snapshot_.reset();
    watched_stale_ = !rom_path.empty();
  }
  if (!rom_path.empty()) {
    (void)RefreshWatchedRom();
  }
}

std::string HttpServer::watched_rom_path() const {
  std::lock_guard<std::mutex> lock(watched_rom_mutex_);
  return watched_rom_path_;
}

absl::Status HttpServer::RefreshWatchedRom() {
  std::lock_guard<std::mutex> lock(watched_rom_mutex_);
  if (watched_rom_path_.empty()) {
    return absl::OkStatus();
  }

  std::error_code ec;
  const auto ftime = std::filesystem::last_write_time(watched_rom_path_, ec);
  if (ec) {
    watched_stale_ = true;
    return absl::NotFoundError(absl::StrFormat(
        "Watched ROM stat failed (%s): %s", watched_rom_path_, ec.message()));
  }
  const auto fsize = std::filesystem::file_size(watched_rom_path_, ec);
  if (ec) {
    watched_stale_ = true;
    return absl::UnavailableError(absl::StrFormat(
        "Watched ROM size failed (%s): %s", watched_rom_path_, ec.message()));
  }

  const auto project_path =
      project_path_source_ ? project_path_source_() : std::string();
  std::filesystem::file_time_type project_mtime{};
  if (!project_path.empty()) {
    project_mtime = std::filesystem::last_write_time(project_path, ec);
    if (ec) {
      watched_stale_ = true;
      return absl::NotFoundError("Cannot read watched project " + project_path);
    }
  }
  if (watched_snapshot_ && watched_snapshot_->project_mtime == project_mtime &&
      watched_snapshot_->has_disk_stat &&
      watched_snapshot_->disk_mtime == ftime &&
      watched_snapshot_->disk_size == fsize && !watched_stale_ &&
      watched_snapshot_->InputsCurrent()) {
    return absl::OkStatus();
  }

  auto rom = std::make_unique<Rom>();
  absl::Status status = rom->LoadFromFile(watched_rom_path_);
  if (!status.ok()) {
    watched_stale_ = true;
    return status;
  }
  // Hash the image as loaded from disk, before LoadGameData can normalize it,
  // so rom_sha1 identifies the file contents.
  const std::string loaded_sha1 =
      ::yaze::util::ComputeSha1Hex(rom->data(), rom->size());

  auto game_data = std::make_unique<zelda3::GameData>();
  auto next = std::make_shared<WatchedRomSnapshot>();
  next->project_mtime = project_mtime;
  watched_stale_ = true;
  if (!project_path.empty()) {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(project_path));
    if (!project.rom_metadata.expected_hash.empty() &&
        ::yaze::util::ComputeRomIdentityHashes(rom->data(), rom->size())
                .Match(project.rom_metadata.expected_hash) ==
            ::yaze::util::RomHashMatch::kMismatch) {
      return absl::FailedPreconditionError(
          "Watched ROM differs from its project expected_hash");
    }
    if (rom::EnvRequestsExperimentalPageTile16()) {
      rom->EnableExperimentalPageTile16();
    } else {
      rom::AdmitProjectExperimentalPageTile16(project, rom.get());
    }
    RETURN_IF_ERROR(
        app::service::LoadProjectRenderGameData(*rom, &project, *game_data));
    if (!project.overworld_graphics_preview.empty()) {
      std::vector<std::filesystem::path> files;
      ASSIGN_OR_RETURN(
          next->preview,
          core::LoadOverworldGraphicsPreview(
              project.GetAbsolutePath(project.overworld_graphics_preview),
              &files, &next->display_overrides));
      for (const auto& path : files) {
        auto time = std::filesystem::last_write_time(path, ec);
        if (ec)
          return absl::NotFoundError("Graphics preview input disappeared: " +
                                     path.string());
        next->preview_files.emplace(path, time);
      }
    }
  } else {
    RETURN_IF_ERROR(zelda3::LoadGameData(*rom, *game_data));
  }

  next->title = rom->title();
  next->sha1 = loaded_sha1;
  next->mtime_iso = FormatFileTimeIso(ftime);
  next->disk_mtime = ftime;
  next->disk_size = fsize;
  next->has_disk_stat = true;
  next->rom = std::move(rom);
  next->game_data = std::move(game_data);
  next->render_service = std::make_unique<app::service::RenderService>(
      next->rom.get(), next->game_data.get());

  // Re-stat to detect concurrent disk modification while loading.
  std::error_code post_ec;
  const auto post_mtime =
      std::filesystem::last_write_time(watched_rom_path_, post_ec);
  const auto post_size =
      post_ec ? 0 : std::filesystem::file_size(watched_rom_path_, post_ec);
  const bool changed_during_load =
      post_ec || post_mtime != ftime || post_size != fsize;

  watched_snapshot_ = std::move(next);
  watched_stale_ = changed_during_load;
  return absl::OkStatus();
}

std::shared_ptr<HttpServer::WatchedRomSnapshot>
HttpServer::AcquireWatchedSnapshot() {
  (void)RefreshWatchedRom();
  std::lock_guard<std::mutex> lock(watched_rom_mutex_);
  return watched_stale_ ? nullptr : watched_snapshot_;
}

HttpServer::RomInfo HttpServer::ReadRomInfoSafe() {
  (void)RefreshWatchedRom();
  {
    std::lock_guard<std::mutex> lock(watched_rom_mutex_);
    if (!watched_rom_path_.empty()) {
      RomInfo info;
      if (watched_snapshot_) {
        info.title = watched_snapshot_->title;
        info.sha1 = watched_snapshot_->sha1;
        info.mtime = watched_snapshot_->mtime_iso;
      } else {
        info.mtime = ReadFileMtimeIso(watched_rom_path_);
      }
      info.stale = watched_stale_;
      return info;
    }
  }

  RomInfo info;
  auto read_now = [&]() {
    if (rom_info_source_) {
      info = rom_info_source_();
      return;
    }
    if (rom_source_) {
      if (const Rom* rom = rom_source_(); rom && rom->is_loaded()) {
        info.title = rom->title();
        info.sha1 = ::yaze::util::ComputeSha1Hex(rom->data(), rom->size());
        info.mtime = ReadFileMtimeIso(rom->filename());
      }
    }
  };
  if (ui_dispatch_) {
    (void)ui_dispatch_(read_now);
  } else {
    read_now();
  }
  return info;
}

HttpServer::HttpServer() : server_(std::make_unique<httplib::Server>()) {}

HttpServer::~HttpServer() {
  Stop();
}

absl::Status HttpServer::Start(int port, bool loopback_only) {
  if (is_running_) {
    return absl::AlreadyExistsError("Server is already running");
  }

  if (!server_->is_valid()) {
    return absl::InternalError("HttpServer is not valid");
  }

  editor_control_only_ = loopback_only && static_cast<bool>(editor_control_) &&
                         !remote_api_enabled_;
  RegisterRoutes();

  const std::string address = loopback_only ? "127.0.0.1" : bind_address_;
  int bound_port = port;
  if (port == 0) {
    bound_port = server_->bind_to_any_port(address);
    if (bound_port <= 0) {
      return absl::UnavailableError("Failed to bind ephemeral HTTP API port");
    }
  } else if (!server_->bind_to_port(address, port)) {
    return absl::UnavailableError("HTTP API port is already in use");
  }

  port_ = bound_port;
  is_running_ = true;
  server_thread_ = std::make_unique<std::thread>([this, bound_port]() {
    LOG_INFO("HttpServer", "Starting API server on port %d", bound_port);
    bool ret = server_->listen_after_bind();
    if (!ret) {
      LOG_ERROR("HttpServer", "Failed to listen on port %d", bound_port);
    }
    is_running_ = false;
  });

  if (instance_registry_enabled_) {
    if (!instance_registry_) {
      instance_registry_ =
          std::make_unique<core::InstanceRegistry>(instance_registry_dir_);
    }
    const absl::Status reg_status =
        instance_registry_->Register(bound_port, instance_channel_);
    if (!reg_status.ok()) {
      LOG_WARN("HttpServer", "Failed to register Yaze instance: %s",
               std::string(reg_status.message()).c_str());
    }
  }

  // Publish Bonjour service for LAN discovery by iOS clients.
  if (loopback_only) {
    return absl::OkStatus();
  }
  std::string rom_title;
  if (rom_info_source_ && !ui_dispatch_) {
    rom_title = rom_info_source_().title;
  } else if (rom_source_ && !ui_dispatch_) {
    if (const Rom* rom = rom_source_(); rom && rom->is_loaded()) {
      rom_title = rom->title();
    }
  }
  const std::string caps_str = absl::StrJoin(CapabilitiesList(), ",");
  bonjour_.Publish(bound_port, rom_title, version_, caps_str);
  if (bonjour_.IsAvailable()) {
    if (bonjour_.IsPublished()) {
      LOG_INFO("HttpServer", "Bonjour discovery published on port %d",
               bound_port);
    } else {
      LOG_ERROR("HttpServer", "Bonjour discovery failed to publish on port %d",
                bound_port);
    }
  } else {
    LOG_INFO("HttpServer",
             "Bonjour discovery not available on this platform, skipping");
  }

  return absl::OkStatus();
}

void HttpServer::Stop() {
  if (instance_registry_) {
    instance_registry_->Unregister();
  }
  bonjour_.Unpublish();
  server_->stop();
  if (server_thread_ && server_thread_->joinable()) {
    server_thread_->join();
  }
  is_running_ = false;
}

bool HttpServer::IsRunning() const {
  return is_running_;
}

void HttpServer::RegisterRoutes() {
  if (editor_control_) {
    server_->Post("/api/v1/editor/control",
                  [this](const httplib::Request& req, httplib::Response& res) {
                    HandleEditorControl(req, res, editor_control_);
                  });
    server_->Get("/api/v1/editor/control/schema",
                 [](const httplib::Request&, httplib::Response& res) {
                   res.set_content(yaze::editor::EditorControlSchemaJson(),
                                   "application/json");
                 });
  }
  if (editor_control_only_) {
    // Do not expose the offline CLI/ROM handlers in a live editor session.
    // They are not marshalled to the UI thread and may retain stale ROM data.
    server_->Get("/api/v1/health",
                 [this](const httplib::Request& req, httplib::Response& res) {
                   const RomInfo rom_info = ReadRomInfoSafe();
                   HealthContext ctx;
                   ctx.bonjour = &bonjour_;
                   ctx.version = version_;
                   ctx.service = "yaze-editor-control/v1";
                   ctx.rom_sha1 = rom_info.sha1;
                   ctx.rom_mtime = rom_info.mtime;
                   ctx.stale = rom_info.stale;
                   ctx.capabilities = {"editor_control"};
                   HandleHealth(req, res, ctx);
                 });
    return;
  }

  server_->set_pre_routing_handler(
      [this](const httplib::Request& req,
             httplib::Response& res) -> httplib::Server::HandlerResponse {
        if (auth_token_.empty()) {
          return httplib::Server::HandlerResponse::Unhandled;
        }
        if (req.method == "OPTIONS") {
          return httplib::Server::HandlerResponse::Unhandled;
        }
        if (req.method == "GET" && req.path == "/api/v1/health") {
          return httplib::Server::HandlerResponse::Unhandled;
        }
        const bool is_loopback = req.remote_addr == "127.0.0.1" ||
                                 req.remote_addr == "::1" ||
                                 req.remote_addr == "::ffff:127.0.0.1";
        if (req.method == "POST" && req.path == "/api/v1/editor/control" &&
            is_loopback) {
          return httplib::Server::HandlerResponse::Unhandled;
        }
        if (req.method == "GET" &&
            req.path == "/api/v1/editor/control/schema" && is_loopback) {
          return httplib::Server::HandlerResponse::Unhandled;
        }
        if (req.path.rfind("/api/v1/", 0) == 0 &&
            !ValidateBearerAuth(req, auth_token_)) {
          if (req.path != "/api/v1/editor/control") {
            ApplyCorsHeaders(res);
          }
          res.status = 401;
          res.set_content(R"({"error":"unauthorized"})", "application/json");
          res.set_header("Connection", "close");
          return httplib::Server::HandlerResponse::Handled;
        }
        return httplib::Server::HandlerResponse::Unhandled;
      });

  server_->set_error_handler(
      [](const httplib::Request& req, httplib::Response& res) {
        if (req.path != "/api/v1/editor/control") {
          ApplyCorsHeaders(res);
        }
        if (!res.body.empty()) {
          return;
        }
        const char* message = "Request failed";
        switch (res.status) {
          case 400:
            message = "Bad request";
            break;
          case 401:
            message = "Unauthorized";
            break;
          case 403:
            message = "Forbidden";
            break;
          case 404:
            message = "Not found";
            break;
          case 405:
            message = "Method not allowed";
            break;
          case 501:
            message = "Not implemented";
            break;
          case 502:
            message = "Bad gateway";
            break;
          case 503:
            message = "Service unavailable";
            break;
          case 500:
            message = "Internal server error";
            break;
          default:
            break;
        }
        std::string body = std::string("{\"error\":\"") + message + "\"}";
        res.set_content(body, "application/json");
      });

  auto run_ui = [this](const std::function<void()>& fn,
                       httplib::Response& res) -> bool {
    if (!ui_dispatch_) {
      fn();
      return true;
    }
    const absl::Status status = ui_dispatch_(fn);
    if (!status.ok()) {
      ApplyCorsHeaders(res);
      res.status = absl::IsDeadlineExceeded(status) ? 504 : 503;
      res.set_content(
          std::string("{\"error\":\"") + std::string(status.message()) + "\"}",
          "application/json");
      return false;
    }
    return true;
  };

  auto get_project_path = [this, run_ui](httplib::Response& res,
                                         std::string* out) -> bool {
    return run_ui(
        [this, out]() {
          *out = project_path_source_ ? project_path_source_() : std::string();
        },
        res);
  };

  server_->Get("/api/v1/health",
               [this](const httplib::Request& req, httplib::Response& res) {
                 const RomInfo rom_info = ReadRomInfoSafe();
                 HealthContext ctx;
                 ctx.bonjour = &bonjour_;
                 ctx.version = version_;
                 ctx.service = service_name_;
                 ctx.rom_sha1 = rom_info.sha1;
                 ctx.rom_mtime = rom_info.mtime;
                 ctx.stale = rom_info.stale;
                 ctx.auth_required = !auth_token_.empty();
                 ctx.board_proxy = !board_proxy_url_.empty();
                 ctx.safe_commands_enabled = safe_commands_enabled_;
                 ctx.capabilities = CapabilitiesList();
                 HandleHealth(req, res, ctx);
               });
  server_->Get("/api/v1/models", HandleListModels);
  server_->Options("/api/v1/health", HandleCorsPreflight);
  server_->Options("/api/v1/models", HandleCorsPreflight);

  server_->Get("/api/v1/symbols", [this, run_ui](const httplib::Request& req,
                                                 httplib::Response& res) {
    (void)run_ui(
        [this, &req, &res]() {
          emu::debug::SymbolProvider* symbols =
              symbol_source_ ? symbol_source_() : nullptr;
          HandleGetSymbols(req, res, symbols);
        },
        res);
  });
  server_->Options("/api/v1/symbols", HandleCorsPreflight);

  server_->Post("/api/v1/navigate", HandleNavigate);
  server_->Post("/api/v1/breakpoint/hit", HandleBreakpointHit);
  server_->Post("/api/v1/state/update", HandleStateUpdate);
  server_->Options("/api/v1/navigate", HandleCorsPreflight);
  server_->Options("/api/v1/breakpoint/hit", HandleCorsPreflight);
  server_->Options("/api/v1/state/update", HandleCorsPreflight);

  server_->Post("/api/v1/window/show",
                [this](const httplib::Request& req, httplib::Response& res) {
                  HandleWindowShow(req, res, window_show_);
                });
  server_->Options("/api/v1/window/show", HandleCorsPreflight);

  server_->Post("/api/v1/window/hide",
                [this](const httplib::Request& req, httplib::Response& res) {
                  HandleWindowHide(req, res, window_hide_);
                });
  server_->Options("/api/v1/window/hide", HandleCorsPreflight);

  server_->Get(
      "/api/v1/render/dungeon",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
        if (auto snap = AcquireWatchedSnapshot()) {
          const std::string project_path =
              project_path_source_ ? project_path_source_() : std::string();
          HandleRenderDungeon(req, res, snap->render_service.get(),
                              project_path, snap->rom.get());
          return;
        }
        (void)run_ui(
            [this, &req, &res]() {
              app::service::RenderService* rs =
                  render_source_ ? render_source_() : nullptr;
              const std::string project_path =
                  project_path_source_ ? project_path_source_() : std::string();
              HandleRenderDungeon(req, res, rs, project_path,
                                  rom_source_ ? rom_source_() : nullptr);
            },
            res);
      });
  server_->Options("/api/v1/render/dungeon", HandleCorsPreflight);

  server_->Get(
      "/api/v1/render/dungeon/metadata",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
        if (auto snap = AcquireWatchedSnapshot()) {
          HandleRenderDungeonMetadata(req, res, snap->render_service.get());
          return;
        }
        (void)run_ui(
            [this, &req, &res]() {
              app::service::RenderService* rs =
                  render_source_ ? render_source_() : nullptr;
              HandleRenderDungeonMetadata(req, res, rs);
            },
            res);
      });
  server_->Options("/api/v1/render/dungeon/metadata", HandleCorsPreflight);

  server_->Get("/api/v1/render/overworld", [this, run_ui](
                                               const httplib::Request& req,
                                               httplib::Response& res) {
    if (auto snap = AcquireWatchedSnapshot()) {
      HandleRenderOverworld(req, res, snap->render_service.get(),
                            &snap->preview, &snap->display_overrides);
      return;
    }
    (void)run_ui(
        [this, &req, &res]() {
          app::service::RenderService* rs =
              render_source_ ? render_source_() : nullptr;
          const auto path =
              project_path_source_ ? project_path_source_() : std::string();
          zelda3::OverworldGraphicsPreview preview;
          zelda3::OverworldGraphicsDisplayOverrides display_overrides;
          if (!path.empty()) {
            project::YazeProject project;
            auto status = project.Open(path);
            if (status.ok() && !project.overworld_graphics_preview.empty()) {
              auto data = core::LoadOverworldGraphicsPreview(
                  project.GetAbsolutePath(project.overworld_graphics_preview),
                  nullptr, &display_overrides);
              status = data.status();
              if (data.ok())
                preview = std::move(*data);
            }
            if (!status.ok()) {
              res.status = 503;
              res.set_content(status.ToString(), "text/plain");
              return;
            }
          }
          HandleRenderOverworld(req, res, rs, &preview, &display_overrides);
        },
        res);
  });
  server_->Options("/api/v1/render/overworld", HandleCorsPreflight);

  server_->Get(
      "/api/v1/render/sheet",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
        if (auto snap = AcquireWatchedSnapshot()) {
          HandleRenderSheet(req, res, snap->rom.get());
          return;
        }
        (void)run_ui(
            [this, &req, &res]() {
              const Rom* rom = rom_source_ ? rom_source_() : nullptr;
              HandleRenderSheet(req, res, rom);
            },
            res);
      });
  server_->Options("/api/v1/render/sheet", HandleCorsPreflight);

  // Command execution endpoints (Phase 3)
  if (command_execution_enabled_) {
    server_->Post(
        "/api/v1/command/execute",
        [this, run_ui](const httplib::Request& req, httplib::Response& res) {
          if (auto snap = AcquireWatchedSnapshot()) {
            std::lock_guard<std::mutex> exec_lock(command_rom_mutex_);
            HandleCommandExecute(req, res, snap->rom.get());
            return;
          }
          (void)run_ui(
              [this, &req, &res]() {
                std::lock_guard<std::mutex> exec_lock(command_rom_mutex_);
                Rom* rom = rom_source_ ? rom_source_() : nullptr;
                HandleCommandExecute(req, res, rom);
              },
              res);
        });
  } else if (safe_commands_enabled_) {
    server_->Post("/api/v1/command/execute", [this, run_ui](
                                                 const httplib::Request& req,
                                                 httplib::Response& res) {
      if (auto snap = AcquireWatchedSnapshot()) {
        std::lock_guard<std::mutex> exec_lock(command_rom_mutex_);
        HandleCommandExecuteSafe(req, res, snap->rom.get(), command_allowlist_);
        return;
      }
      (void)run_ui(
          [this, &req, &res]() {
            std::lock_guard<std::mutex> exec_lock(command_rom_mutex_);
            Rom* rom = rom_source_ ? rom_source_() : nullptr;
            HandleCommandExecuteSafe(req, res, rom, command_allowlist_);
          },
          res);
    });
  } else {
    server_->Post("/api/v1/command/execute", HandleCommandExecuteDisabled);
  }
  server_->Get("/api/v1/command/list", HandleCommandList);
  server_->Options("/api/v1/command/execute", HandleCorsPreflight);
  server_->Options("/api/v1/command/list", HandleCorsPreflight);

  // Canvas Annotation v1 CRUD & Replies endpoints
  server_->Get(
      "/api/v1/annotations",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleCanvasAnnotationList(req, res, project_path);
      });
  server_->Post("/api/v1/annotations",
                [this, get_project_path](const httplib::Request& req,
                                         httplib::Response& res) {
                  std::string project_path;
                  if (!get_project_path(res, &project_path))
                    return;
                  HandleCanvasAnnotationCreate(req, res, project_path,
                                               ReadRomInfoSafe().sha1);
                });
  server_->Post(
      R"(/api/v1/annotations/([^/]+)/replies)",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleCanvasAnnotationReply(req, res, project_path);
      });
  server_->Put(
      R"(/api/v1/annotations/([^/]+))",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleCanvasAnnotationUpdate(req, res, project_path);
      });
  server_->Delete(
      R"(/api/v1/annotations/([^/]+))",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleCanvasAnnotationDelete(req, res, project_path);
      });
  server_->Options("/api/v1/annotations", HandleCorsPreflight);
  server_->Options(R"(/api/v1/annotations/(.+))", HandleCorsPreflight);

  // Proposal Queue & Feedback endpoints
  server_->Get(
      "/api/v1/proposals",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleProposalList(req, res, project_path);
      });
  server_->Patch(
      R"(/api/v1/proposals/([^/]+)/([^/]+)/state)",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleProposalStateUpdate(req, res, project_path);
      });
  server_->Post(
      R"(/api/v1/proposals/([^/]+)/([^/]+)/feedback)",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        std::string rom_path;
        if (auto snap = AcquireWatchedSnapshot()) {
          project_path =
              project_path_source_ ? project_path_source_() : std::string();
          if (snap->rom) {
            rom_path = snap->rom->filename();
          }
        } else if (!run_ui(
                       [this, &project_path, &rom_path]() {
                         project_path = project_path_source_
                                            ? project_path_source_()
                                            : std::string();
                         if (rom_source_) {
                           if (const Rom* rom = rom_source_()) {
                             rom_path = rom->filename();
                           }
                         }
                       },
                       res)) {
          return;
        }
        HandleProposalFeedback(req, res, project_path, rom_path);
      });
  server_->Get(
      R"(/api/v1/proposals/([^/]+)/([^/]+)/previews/(\d+))",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleProposalPreview(req, res, project_path);
      });
  server_->Get(
      R"(/api/v1/proposals/([^/]+)/([^/]+))",
      [get_project_path](const httplib::Request& req, httplib::Response& res) {
        std::string project_path;
        if (!get_project_path(res, &project_path))
          return;
        HandleProposalDetail(req, res, project_path);
      });
  server_->Options("/api/v1/proposals", HandleCorsPreflight);
  server_->Options(R"(/api/v1/proposals/(.+))", HandleCorsPreflight);

  // Planning Board Reverse Proxy
  auto board_handler = [this](const httplib::Request& req,
                              httplib::Response& res) {
    HandleBoardProxy(req, res, board_proxy_url_);
  };
  server_->Get(R"(/api/v1/board(?:/(.*))?)", board_handler);
  server_->Post(R"(/api/v1/board(?:/(.*))?)", board_handler);
  server_->Put(R"(/api/v1/board(?:/(.*))?)", board_handler);
  server_->Patch(R"(/api/v1/board(?:/(.*))?)", board_handler);
  server_->Delete(R"(/api/v1/board(?:/(.*))?)", board_handler);
  server_->Options(R"(/api/v1/board(?:/(.*))?)", HandleCorsPreflight);
}

}  // namespace api
}  // namespace cli
}  // namespace yaze
