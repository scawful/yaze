#ifndef YAZE_SRC_CLI_SERVICE_API_API_HANDLERS_H_
#define YAZE_SRC_CLI_SERVICE_API_API_HANDLERS_H_

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

// Forward declarations to avoid exposing httplib headers everywhere
#include "zelda3/overworld/graphics_preview.h"

namespace httplib {
struct Request;
struct Response;
}  // namespace httplib

namespace yaze {
namespace cli {
namespace api {
class BonjourPublisher;
}
}  // namespace cli
}  // namespace yaze

namespace yaze {
class Rom;

namespace emu {
namespace debug {
class SymbolProvider;
}
}  // namespace emu

namespace app {
namespace service {
class RenderService;
}
}  // namespace app

namespace cli {
namespace api {

struct HealthContext {
  const BonjourPublisher* bonjour = nullptr;
  std::string version = "1.0";
  std::string service = "z3ed";
  std::string rom_sha1;
  std::string rom_mtime;
  bool stale = false;
  std::string git_sha;
  std::string build_channel;
  std::string build_timestamp;
  std::string build_identity;
  bool auth_required = false;
  bool board_proxy = false;
  bool safe_commands_enabled = false;
  std::vector<std::string> capabilities = {"proposals", "annotations", "render",
                                           "board", "commands"};
};

// Health check endpoint.  The optional |bonjour| pointer is used to report
// discovery availability in the response JSON.
void HandleHealth(const httplib::Request& req, httplib::Response& res,
                  const BonjourPublisher* bonjour = nullptr);
void HandleHealth(const httplib::Request& req, httplib::Response& res,
                  const HealthContext& ctx);

// Token helpers for remote Bearer authentication (cross-platform; default
// token location is `~/.yaze/remote-api.token`).
std::string DefaultRemoteApiTokenPath();
absl::StatusOr<std::string> LoadOrCreateAuthToken(const std::string& path = "");
bool ValidateBearerAuth(const httplib::Request& req,
                        std::string_view expected_token);

// List available models
void HandleListModels(const httplib::Request& req, httplib::Response& res);

// Get current symbol table
void HandleGetSymbols(const httplib::Request& req, httplib::Response& res,
                      yaze::emu::debug::SymbolProvider* symbols);

// Mesen2 bridge endpoints
void HandleNavigate(const httplib::Request& req, httplib::Response& res);
void HandleBreakpointHit(const httplib::Request& req, httplib::Response& res);
void HandleStateUpdate(const httplib::Request& req, httplib::Response& res);

// Window control endpoints
void HandleWindowShow(const httplib::Request& req, httplib::Response& res,
                      const std::function<bool()>& action);
void HandleWindowHide(const httplib::Request& req, httplib::Response& res,
                      const std::function<bool()>& action);

// Local semantic editor commands. This endpoint never enables browser CORS.
void HandleEditorControl(
    const httplib::Request& req, httplib::Response& res,
    const std::function<absl::StatusOr<std::string>(const std::string&)>&
        action);

// Apply common CORS headers to a response.
void ApplyCorsHeaders(httplib::Response& res);

// Render dungeon room to PNG image.
// GET /api/v1/render/dungeon?room=<id>[&overlays=collision,sprites,...][&scale=<f>]
void HandleRenderDungeon(const httplib::Request& req, httplib::Response& res,
                         yaze::app::service::RenderService* render_service,
                         const std::string& project_path = "",
                         Rom* rom = nullptr);

// Return JSON metadata for a dungeon room (no rendering).
// GET /api/v1/render/dungeon/metadata?room=<id>
void HandleRenderDungeonMetadata(
    const httplib::Request& req, httplib::Response& res,
    yaze::app::service::RenderService* render_service);

// Render an overworld area to PNG image.
// GET /api/v1/render/overworld?screen=<id>[&overlays=...][&scale=<f>][&phase=<-1|0..2>]
void HandleRenderOverworld(
    const httplib::Request& req, httplib::Response& res,
    yaze::app::service::RenderService* render_service,
    const yaze::zelda3::OverworldGraphicsPreview* preview = nullptr,
    const yaze::zelda3::OverworldGraphicsDisplayOverrides* display_overrides =
        nullptr);

// Render a 128x32 SNES GFX sheet to PNG image.
// GET /api/v1/render/sheet?id=<id>
void HandleRenderSheet(const httplib::Request& req, httplib::Response& res,
                       const yaze::Rom* rom);

// CORS preflight handler for OPTIONS requests.
void HandleCorsPreflight(const httplib::Request& req, httplib::Response& res);

// Execute a z3ed CLI command.
// POST /api/v1/command/execute  Body: {"command":"name","args":["--flag=val"]}
void HandleCommandExecute(const httplib::Request& req, httplib::Response& res,
                          yaze::Rom* rom);

// Execute an allowlisted read-only z3ed CLI command with mutating flags rejected.
void HandleCommandExecuteSafe(const httplib::Request& req,
                              httplib::Response& res, yaze::Rom* rom,
                              const std::vector<std::string>& allowlist);

// Responds 403 to POST /api/v1/command/execute on a server that has command
// execution turned off.
void HandleCommandExecuteDisabled(const httplib::Request& req,
                                  httplib::Response& res);

// List all registered z3ed commands.
// GET /api/v1/command/list
void HandleCommandList(const httplib::Request& req, httplib::Response& res);

// Legacy annotation CRUD endpoints (Docs/Dev/Planning/annotations.json).
// GET    /api/v1/annotations[?room=<id>]
void HandleAnnotationList(const httplib::Request& req, httplib::Response& res,
                          const std::string& project_path);

// POST   /api/v1/annotations
void HandleAnnotationCreate(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path);

// PUT    /api/v1/annotations/<id>
void HandleAnnotationUpdate(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path);

// DELETE /api/v1/annotations/<id>
void HandleAnnotationDelete(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path);

// Canvas annotation v1 endpoints (<project_dir>/annotations.json).
void HandleCanvasAnnotationList(const httplib::Request& req,
                                httplib::Response& res,
                                const std::string& project_path);
void HandleCanvasAnnotationCreate(const httplib::Request& req,
                                  httplib::Response& res,
                                  const std::string& project_path,
                                  const std::string& default_rom_sha1 = "");
void HandleCanvasAnnotationUpdate(const httplib::Request& req,
                                  httplib::Response& res,
                                  const std::string& project_path);
void HandleCanvasAnnotationDelete(const httplib::Request& req,
                                  httplib::Response& res,
                                  const std::string& project_path);
void HandleCanvasAnnotationReply(const httplib::Request& req,
                                 httplib::Response& res,
                                 const std::string& project_path);

// Proposal queue endpoints.
void HandleProposalList(const httplib::Request& req, httplib::Response& res,
                        const std::string& project_path);
void HandleProposalDetail(const httplib::Request& req, httplib::Response& res,
                          const std::string& project_path);
void HandleProposalPreview(const httplib::Request& req, httplib::Response& res,
                           const std::string& project_path);
void HandleProposalStateUpdate(const httplib::Request& req,
                               httplib::Response& res,
                               const std::string& project_path);
void HandleProposalFeedback(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path,
                            const std::string& rom_path = "");

// Loopback planning board reverse proxy.
void HandleBoardProxy(const httplib::Request& req, httplib::Response& res,
                      const std::string& target_base_url);

}  // namespace api
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_SERVICE_API_API_HANDLERS_H_
