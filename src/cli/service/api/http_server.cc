#include "cli/service/api/http_server.h"
#include "app/editor/editor_control_schema.h"

#include <string>
#include <utility>

#include "absl/strings/str_join.h"
#include "cli/service/api/api_handlers.h"
#include "rom/rom.h"
#include "util/log.h"
#include "util/rom_hash.h"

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

HttpServer::RomInfo HttpServer::ReadRomInfoSafe() const {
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
    server_->Get("/api/v1/health", [](const httplib::Request&,
                                      httplib::Response& res) {
      res.set_content(R"({"status":"ok","service":"yaze-editor-control/v1"})",
                      "application/json");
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
                 HealthContext ctx;
                 ctx.bonjour = &bonjour_;
                 ctx.version = version_;
                 ctx.service = service_name_;
                 ctx.rom_sha1 = ReadRomInfoSafe().sha1;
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
        (void)run_ui(
            [this, &req, &res]() {
              app::service::RenderService* rs =
                  render_source_ ? render_source_() : nullptr;
              const std::string project_path =
                  project_path_source_ ? project_path_source_() : std::string();
              HandleRenderDungeon(req, res, rs, project_path);
            },
            res);
      });
  server_->Options("/api/v1/render/dungeon", HandleCorsPreflight);

  server_->Get(
      "/api/v1/render/dungeon/metadata",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
        (void)run_ui(
            [this, &req, &res]() {
              app::service::RenderService* rs =
                  render_source_ ? render_source_() : nullptr;
              HandleRenderDungeonMetadata(req, res, rs);
            },
            res);
      });
  server_->Options("/api/v1/render/dungeon/metadata", HandleCorsPreflight);

  server_->Get(
      "/api/v1/render/overworld",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
        (void)run_ui(
            [this, &req, &res]() {
              app::service::RenderService* rs =
                  render_source_ ? render_source_() : nullptr;
              HandleRenderOverworld(req, res, rs);
            },
            res);
      });
  server_->Options("/api/v1/render/overworld", HandleCorsPreflight);

  server_->Get(
      "/api/v1/render/sheet",
      [this, run_ui](const httplib::Request& req, httplib::Response& res) {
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
          (void)run_ui(
              [this, &req, &res]() {
                Rom* rom = rom_source_ ? rom_source_() : nullptr;
                HandleCommandExecute(req, res, rom);
              },
              res);
        });
  } else if (safe_commands_enabled_) {
    server_->Post(
        "/api/v1/command/execute",
        [this, run_ui](const httplib::Request& req, httplib::Response& res) {
          (void)run_ui(
              [this, &req, &res]() {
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
        if (!run_ui(
                [this, &project_path, &rom_path]() {
                  project_path = project_path_source_ ? project_path_source_()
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
