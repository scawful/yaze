#include "cli/service/api/api_handlers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/editor/dungeon/dungeon_proposal_overlay.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/emu/debug/symbol_provider.h"
#include "app/service/dungeon_render_project.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/dungeon_abyss_gbc_commands.h"
#include "cli/service/ai/agent_backend_registry.h"
#include "cli/service/api/bonjour_publisher.h"
#include "cli/service/command_registry.h"
#include "core/canvas_annotation.h"
#include "core/project.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"
#include "hacks/oracle/room_preview_rules.h"
#include "httplib.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#ifdef ERROR
#undef ERROR
#endif
#include "util/build_identity.h"
#include "util/indexed_png.h"
#include "util/log.h"
#include "util/platform_paths.h"
#include "util/rom_hash.h"
#include "zelda3/gfx_sheet_png.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze {
namespace cli {
namespace api {

using json = nlohmann::json;

namespace {

constexpr const char* kCorsAllowOrigin = "*";
constexpr const char* kCorsAllowHeaders = "Content-Type, Authorization";
constexpr const char* kCorsAllowMethods =
    "GET, POST, PUT, PATCH, DELETE, OPTIONS";
constexpr const char* kCorsMaxAge = "86400";

}  // namespace

void ApplyCorsHeaders(httplib::Response& res) {
  res.set_header("Access-Control-Allow-Origin", kCorsAllowOrigin);
  res.set_header("Access-Control-Allow-Headers", kCorsAllowHeaders);
  res.set_header("Access-Control-Allow-Methods", kCorsAllowMethods);
  res.set_header("Access-Control-Max-Age", kCorsMaxAge);
}

namespace {

void HandleWindowAction(const std::function<bool()>& action,
                        const char* window_state, httplib::Response& res) {
  ApplyCorsHeaders(res);

  if (action) {
    if (action()) {
      json response;
      response["status"] = "ok";
      response["window"] = window_state;
      res.status = 200;
      res.set_content(response.dump(), "application/json");
      return;
    }
    res.status = 500;
    json response;
    response["status"] = "error";
    response["message"] = "window action failed";
    res.set_content(response.dump(), "application/json");
    return;
  }

  res.status = 501;
  json response;
  response["status"] = "error";
  response["message"] = "window control unavailable";
  res.set_content(response.dump(), "application/json");
}

}  // namespace

void HandleHealth(const httplib::Request& req, httplib::Response& res,
                  const BonjourPublisher* bonjour) {
  HealthContext ctx;
  ctx.bonjour = bonjour;
  HandleHealth(req, res, ctx);
}

void HandleHealth(const httplib::Request& req, httplib::Response& res,
                  const HealthContext& ctx) {
  (void)req;
  const auto build = ::yaze::util::ResolveBuildIdentity();
  const std::string git_sha = ctx.git_sha.empty() ? build.git_sha : ctx.git_sha;
  const std::string build_channel =
      ctx.build_channel.empty() ? build.channel : ctx.build_channel;
  const std::string build_timestamp =
      ctx.build_timestamp.empty() ? build.built_at : ctx.build_timestamp;
  std::string build_identity = ctx.build_identity;
  if (build_identity.empty()) {
    ::yaze::util::BuildIdentity effective = build;
    if (!ctx.version.empty() && ctx.version != "1.0") {
      effective.version = ctx.version;
    }
    effective.git_sha = git_sha;
    effective.channel = build_channel;
    effective.built_at = build_timestamp;
    build_identity = effective.FormatSummary();
  }

  json j;
  j["status"] = "ok";
  j["version"] = ctx.version.empty() ? std::string("1.0") : ctx.version;
  j["service"] = ctx.service.empty() ? std::string("z3ed") : ctx.service;
  j["git_sha"] = git_sha;
  j["build_channel"] = build_channel;
  j["build_timestamp"] = build_timestamp;
  j["build_identity"] = build_identity;
  j["rom_sha1"] = ctx.rom_sha1;
  j["rom_mtime"] = ctx.rom_mtime;
  j["stale"] = ctx.stale;
  j["auth_required"] = ctx.auth_required;
  j["board_proxy"] = ctx.board_proxy;
  j["safe_commands_enabled"] = ctx.safe_commands_enabled;
  j["capabilities"] = ctx.capabilities;

  // Report LAN discovery mechanism availability.
  if (ctx.bonjour && ctx.bonjour->IsAvailable()) {
    j["discovery"] = "bonjour";
  } else {
    j["discovery"] = "none";
  }

  res.status = 200;
  res.set_content(j.dump(), "application/json");
  ApplyCorsHeaders(res);
}

std::string DefaultRemoteApiTokenPath() {
  return (::yaze::util::PlatformPaths::GetHomeDirectory() / ".yaze" /
          "remote-api.token")
      .string();
}

absl::StatusOr<std::string> LoadOrCreateAuthToken(const std::string& path) {
  namespace fs = std::filesystem;
  const fs::path raw_path =
      path.empty() ? fs::path(DefaultRemoteApiTokenPath()) : fs::path(path);
  const fs::path abs_path = fs::absolute(raw_path);
  std::error_code ec;
  if (!abs_path.parent_path().empty()) {
    fs::create_directories(abs_path.parent_path(), ec);
    if (ec) {
      return absl::UnavailableError(
          absl::StrFormat("Cannot create auth token directory %s: %s",
                          abs_path.parent_path().string(), ec.message()));
    }
  }
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {abs_path}, {"remote api auth token", "auth token file"});
  if (!lock.ok()) {
    return lock.status();
  }
  if (fs::exists(abs_path, ec) && !ec) {
    std::ifstream in(abs_path, std::ios::binary);
    if (!in) {
      return absl::UnavailableError(
          absl::StrFormat("Cannot read auth token file %s", abs_path.string()));
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string trimmed = std::string(absl::StripAsciiWhitespace(ss.str()));
    if (!trimmed.empty()) {
      return trimmed;
    }
  }

  std::random_device rd;
  std::string token;
  token.reserve(64);
  for (int i = 0; i < 8; ++i) {
    token += absl::StrFormat("%08x", rd());
  }
  auto write_status = project::WriteProjectFileAtomically(
      abs_path.string(), token + "\n", /*replace_existing=*/true);
  if (!write_status.ok()) {
    return write_status;
  }
  fs::permissions(abs_path, fs::perms::owner_read | fs::perms::owner_write,
                  fs::perm_options::replace, ec);
  return token;
}

bool ValidateBearerAuth(const httplib::Request& req,
                        std::string_view expected_token) {
  if (expected_token.empty()) {
    return true;
  }
  const std::string header = req.get_header_value("Authorization");
  constexpr std::string_view kPrefix = "Bearer ";
  if (header.size() <= kPrefix.size() ||
      !absl::EqualsIgnoreCase(
          std::string_view(header).substr(0, kPrefix.size()), kPrefix)) {
    return false;
  }
  const std::string_view actual =
      std::string_view(header).substr(kPrefix.size());
  if (actual.size() != expected_token.size()) {
    return false;
  }
  unsigned char diff = 0;
  for (size_t i = 0; i < expected_token.size(); ++i) {
    diff |= static_cast<unsigned char>(actual[i] ^ expected_token[i]);
  }
  return diff == 0;
}

void HandleListModels(const httplib::Request& req, httplib::Response& res) {
  (void)req;
  ApplyCorsHeaders(res);
  AgentBackendProbeOptions options;
  options.timeout_ms = 250;
  const std::vector<AgentBackendStatus> backends = ProbeAgentBackends(options);
  json response;
  response["models"] = json::array();
  response["backends"] = json::array();
  for (const AgentBackendStatus& backend : backends) {
    json item;
    item["provider_id"] = backend.provider_id;
    item["display_name"] = backend.display_name;
    item["kind"] = AgentBackendKindName(backend.kind);
    item["available"] = backend.available;
    item["reachable"] = backend.reachable;
    item["endpoint_or_binary"] = backend.endpoint_or_binary;
    item["active_model"] = backend.active_model;
    item["detail"] = backend.detail;
    item["model_count"] = backend.models.size();
    response["backends"].push_back(std::move(item));
    if (!backend.available) {
      continue;
    }
    for (const ModelInfo& model : backend.models) {
      json listed;
      listed["name"] = model.name;
      listed["display_name"] = model.display_name;
      listed["provider"] =
          model.provider.empty() ? backend.provider_id : model.provider;
      listed["family"] = model.family;
      listed["parameter_size"] = model.parameter_size;
      listed["quantization"] = model.quantization;
      listed["is_local"] = model.is_local ||
                           backend.kind == AgentBackendKind::kLocalOpenAiServer;
      response["models"].push_back(std::move(listed));
    }
  }
  response["count"] = response["models"].size();
  res.status = 200;
  res.set_content(response.dump(), "application/json");
}

void HandleGetSymbols(const httplib::Request& req, httplib::Response& res,
                      yaze::emu::debug::SymbolProvider* symbols) {
  ApplyCorsHeaders(res);

  std::string format_str = req.get_param_value("format");
  if (format_str.empty())
    format_str = "mesen";

  yaze::emu::debug::SymbolFormat format =
      yaze::emu::debug::SymbolFormat::kMesen;
  if (format_str == "mesen") {
    format = yaze::emu::debug::SymbolFormat::kMesen;
  } else if (format_str == "asar") {
    format = yaze::emu::debug::SymbolFormat::kAsar;
  } else if (format_str == "wla") {
    format = yaze::emu::debug::SymbolFormat::kWlaDx;
  } else if (format_str == "bsnes") {
    format = yaze::emu::debug::SymbolFormat::kBsnes;
  } else {
    json j;
    j["error"] = "Unsupported symbol format";
    j["format"] = format_str;
    j["supported"] = {"mesen", "asar", "wla", "bsnes"};
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return;
  }

  if (!symbols) {
    json j;
    j["error"] = "Symbol provider not available";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  auto export_or = symbols->ExportSymbols(format);
  if (export_or.ok()) {
    const std::string accept = req.has_header("Accept")
                                   ? req.get_header_value("Accept")
                                   : std::string();
    const bool wants_json =
        accept.find("application/json") != std::string::npos;
    if (wants_json) {
      json j;
      j["symbols"] = *export_or;
      j["format"] = format_str;
      res.status = 200;
      res.set_content(j.dump(), "application/json");
    } else {
      res.status = 200;
      res.set_content(*export_or, "text/plain");
    }
  } else {
    json j;
    j["error"] = export_or.status().message();
    res.status = 500;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleNavigate(const httplib::Request& req, httplib::Response& res) {
  ApplyCorsHeaders(res);

  try {
    json body = json::parse(req.body);
    uint32_t address = body.value("address", 0);
    std::string source = body.value("source", "unknown");

    (void)source;  // Used in response
    // Navigate request logged via JSON response

    // TODO: Integrate with yaze's disassembly viewer to jump to address
    // For now, just acknowledge the request
    json response;
    response["status"] = "ok";
    response["address"] = address;
    response["message"] = "Navigation request received";
    res.status = 200;
    res.set_content(response.dump(), "application/json");
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleBreakpointHit(const httplib::Request& req, httplib::Response& res) {
  ApplyCorsHeaders(res);

  try {
    json body = json::parse(req.body);
    uint32_t address = body.value("address", 0);
    std::string source = body.value("source", "unknown");

    (void)source;  // Used in response

    // Log CPU state if provided (for debugging, stored in response)
    json cpu_info;
    if (body.contains("cpu_state")) {
      cpu_info = body["cpu_state"];
    }

    // TODO: Integrate with RomDebugAgent for analysis
    json response;
    response["status"] = "ok";
    response["address"] = address;
    res.status = 200;
    res.set_content(response.dump(), "application/json");
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleStateUpdate(const httplib::Request& req, httplib::Response& res) {
  ApplyCorsHeaders(res);

  try {
    json body = json::parse(req.body);

    // State update received; store for panel use
    (void)body;  // Will be used when state storage is implemented

    // TODO: Store state for use by MesenDebugPanel and RomDebugAgent
    json response;
    response["status"] = "ok";
    res.status = 200;
    res.set_content(response.dump(), "application/json");
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleWindowShow(const httplib::Request& req, httplib::Response& res,
                      const std::function<bool()>& action) {
  (void)req;
  HandleWindowAction(action, "shown", res);
}

void HandleWindowHide(const httplib::Request& req, httplib::Response& res,
                      const std::function<bool()>& action) {
  (void)req;
  HandleWindowAction(action, "hidden", res);
}

void HandleCorsPreflight(const httplib::Request& req, httplib::Response& res) {
  (void)req;
  ApplyCorsHeaders(res);
  res.status = 204;
}

// ---------------------------------------------------------------------------
// Render endpoints
// ---------------------------------------------------------------------------

namespace {

// Parse "room" query param — accepts decimal or 0x-prefixed hex.
// Returns false and sets a 400 error response on failure.
bool ParseRoomParam(const httplib::Request& req, httplib::Response& res,
                    int& room_id) {
  if (!req.has_param("room")) {
    json j;
    j["error"] = "Missing required parameter: room";
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return false;
  }
  const std::string s = req.get_param_value("room");
  try {
    room_id = std::stoi(s, nullptr, 0);
  } catch (...) {
    json j;
    j["error"] = "Invalid room parameter";
    j["value"] = s;
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return false;
  }
  return true;
}

// Parse integer query param strictly (accepts decimal or 0x-prefixed hex).
bool ParseIntQueryParam(const httplib::Request& req, httplib::Response& res,
                        const char* param_name, int& out_value) {
  if (!req.has_param(param_name)) {
    json j;
    j["error"] = std::string("Missing required parameter: ") + param_name;
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return false;
  }
  const std::string s = req.get_param_value(param_name);
  try {
    size_t pos = 0;
    out_value = std::stoi(s, &pos, 0);
    if (s.empty() || pos != s.size()) {
      throw std::invalid_argument("trailing characters");
    }
  } catch (...) {
    json j;
    j["error"] = std::string("Invalid ") + param_name + " parameter";
    j["value"] = s;
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return false;
  }
  return true;
}

std::filesystem::path ResolveBundleRootFromProjectPath(
    const std::string& project_path) {
  namespace fs = std::filesystem;
  if (project_path.empty())
    return {};
  std::error_code ec;
  fs::path p(project_path);
  if (fs::is_directory(p, ec))
    return p;
  return p.parent_path();
}

std::vector<yaze::app::service::RenderPolyline> LoadRoomAnnotationPolylines(
    const std::string& project_path, int room_id) {
  std::vector<yaze::app::service::RenderPolyline> lines;
  const auto root = ResolveBundleRootFromProjectPath(project_path);
  if (root.empty())
    return lines;
  const auto doc_or =
      core::LoadCanvasAnnotationFile(root / core::kCanvasAnnotationFileName);
  if (!doc_or.ok())
    return lines;
  constexpr double kRenderMarkTiles = 0.75;
  for (const auto& annotation : doc_or->annotations) {
    if (annotation.target.kind != core::AnnotationTargetKind::kRoom ||
        annotation.target.id != room_id ||
        annotation.status == core::AnnotationStatus::kClosed ||
        annotation.shapes.empty()) {
      continue;
    }
    for (const auto& shape : annotation.shapes) {
      for (const auto& outline :
           core::AnnotationShapeOutline(shape, kRenderMarkTiles)) {
        yaze::app::service::RenderPolyline line;
        line.reserve(outline.size());
        for (const auto& pt : outline) {
          line.emplace_back(
              static_cast<float>(pt.x * core::kAnnotationRoomTilePixels),
              static_cast<float>(pt.y * core::kAnnotationRoomTilePixels));
        }
        lines.push_back(std::move(line));
      }
    }
  }
  return lines;
}

}  // namespace

void HandleRenderDungeon(const httplib::Request& req, httplib::Response& res,
                         yaze::app::service::RenderService* render_service,
                         const std::string& project_path, Rom* rom) {
  ApplyCorsHeaders(res);

  if (!render_service) {
    json j;
    j["error"] = "Render service not available";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  int room_id = 0;
  if (!ParseRoomParam(req, res, room_id))
    return;

  // Parse overlays — comma-separated: collision, sprites, objects, track,
  // camera, grid, tiletype, items, sprite_labels, water, annotations, all.
  uint32_t overlay_flags = yaze::app::service::RenderOverlay::kNone;
  if (req.has_param("overlays")) {
    std::istringstream ss(req.get_param_value("overlays"));
    std::string tok;
    while (std::getline(ss, tok, ',')) {
      tok.erase(0, tok.find_first_not_of(" \t"));
      if (!tok.empty())
        tok.erase(tok.find_last_not_of(" \t") + 1);
      if (tok == "collision")
        overlay_flags |= yaze::app::service::RenderOverlay::kCollision;
      else if (tok == "sprites")
        overlay_flags |= yaze::app::service::RenderOverlay::kSprites;
      else if (tok == "objects")
        overlay_flags |= yaze::app::service::RenderOverlay::kObjects;
      else if (tok == "track")
        overlay_flags |= yaze::app::service::RenderOverlay::kTrack;
      else if (tok == "camera")
        overlay_flags |= yaze::app::service::RenderOverlay::kCameraQuads;
      else if (tok == "grid")
        overlay_flags |= yaze::app::service::RenderOverlay::kGrid;
      else if (tok == "tiletype")
        overlay_flags |= yaze::app::service::RenderOverlay::kTileTypes;
      else if (tok == "items")
        overlay_flags |= yaze::app::service::RenderOverlay::kItems;
      else if (tok == "sprite_labels")
        overlay_flags |= yaze::app::service::RenderOverlay::kSpriteLabels;
      else if (tok == "water")
        overlay_flags |= yaze::app::service::RenderOverlay::kWater;
      else if (tok == "annotations")
        overlay_flags |= yaze::app::service::RenderOverlay::kAnnotations;
      else if (tok == "all")
        overlay_flags |= yaze::app::service::RenderOverlay::kAll;
    }
  }

  // Parse scale strictly; malformed requests must not silently render at 1x.
  float scale = 1.0f;
  if (req.has_param("scale")) {
    const auto scale_or =
        yaze::app::service::ParseRenderScale(req.get_param_value("scale"));
    if (!scale_or.ok()) {
      json j;
      j["error"] = std::string(scale_or.status().message());
      res.status = 400;
      res.set_content(j.dump(), "application/json");
      return;
    }
    scale = *scale_or;
  }

  yaze::app::service::RenderRequest render_req;
  if (req.has_param("entrance")) {
    int entrance = 0;
    if (!ParseIntQueryParam(req, res, "entrance", entrance))
      return;
    render_req.entrance_id = entrance;
  }
  if (req.has_param("graphics_entrance")) {
    int entrance = 0;
    if (!ParseIntQueryParam(req, res, "graphics_entrance", entrance))
      return;
    render_req.graphics_entrance_id = entrance;
  }
  if (req.has_param("ignore_legacy_tile_patterns")) {
    const auto val = req.get_param_value("ignore_legacy_tile_patterns");
    render_req.ignore_legacy_tile_patterns = (val == "1" || val == "true");
  }
  render_req.room_id = room_id;
  render_req.overlay_flags = overlay_flags;
  render_req.scale = scale;
  if ((overlay_flags & yaze::app::service::RenderOverlay::kAnnotations) != 0 &&
      !project_path.empty()) {
    render_req.annotation_lines =
        LoadRoomAnnotationPolylines(project_path, room_id);
  }

  std::optional<zelda3::ExpandedEntityCatalog> catalog;
  yaze::app::service::ScopedCustomObjectProjectBinding custom_objects_binding;
  if (rom && !project_path.empty()) {
    project::YazeProject project;
    auto status = project.Open(project_path);
    if (status.ok()) {
      status = custom_objects_binding.Bind(
          project, rom, render_req.ignore_legacy_tile_patterns);
    }
    const bool abyss_gbc = req.has_param("abyss_gbc") &&
                           (req.get_param_value("abyss_gbc") == "1" ||
                            req.get_param_value("abyss_gbc") == "true");
    const std::string abyss_style =
        req.has_param("abyss_style") ? req.get_param_value("abyss_style") : "";
    if (abyss_gbc || !abyss_style.empty()) {
      render_req.abyss_world_preview = true;
    }
    if (status.ok()) {
      std::string profile, kit;
      status = app::service::BindDungeonRenderProject(
          *rom, &project,
          project.hack_manifest.loaded() ? &project.hack_manifest : nullptr,
          true, render_req, catalog, profile, kit);
    }
    if (status.ok() && render_req.abyss_world_preview &&
        !project.code_folder.empty()) {
      const auto data_dir =
          std::filesystem::path(project.GetAbsolutePath(project.code_folder)) /
          zelda3::abyss_gbc::kDataDirRelative;
      auto view_or =
          cli::handlers::LoadAbyssGbcRoomView(data_dir, room_id, abyss_style);
      if (!view_or.ok()) {
        status = view_or.status();
      } else if (view_or->has_value()) {
        auto local =
            std::make_shared<zelda3::abyss_gbc::StyleView>((*view_or)->view);
        if (room_id == 0xAC) {
          auto meta = zelda3::LoadWallKitMetadata(*rom);
          if (!meta.ok()) {
            status = meta.status();
          } else {
            const auto header = zelda3::room_preview_rules::AbyssHeader(
                room_id, rom->vector(), *meta,
                project.GetAbsolutePath(project.code_folder));
            if (header &&
                (*meta ||
                 (render_req.project_wall_profile_fallback &&
                  render_req.project_wall_profile_fallback->profile_id == 4))) {
              local->header = header;
            }
          }
        }
        render_req.abyss_style_preview = std::move(local);
      }
    }
    if (!status.ok()) {
      res.status = 503;
      res.set_content(json({{"error", std::string(status.message())}}).dump(),
                      "application/json");
      return;
    }
  }

  auto result_or = render_service->RenderDungeonRoom(render_req);
  if (!result_or.ok()) {
    const auto& s = result_or.status();
    json j;
    j["error"] = std::string(s.message());
    if (s.code() == absl::StatusCode::kInvalidArgument)
      res.status = 400;
    else if (s.code() == absl::StatusCode::kFailedPrecondition)
      res.status = 503;
    else
      res.status = 500;
    res.set_content(j.dump(), "application/json");
    return;
  }

  const auto& result = *result_or;
  res.status = 200;
  res.set_content(reinterpret_cast<const char*>(result.png_data.data()),
                  result.png_data.size(), "image/png");
  res.set_header("X-Room-Id", std::to_string(room_id));
  res.set_header("X-Room-Width", std::to_string(result.width));
  res.set_header("X-Room-Height", std::to_string(result.height));
  res.set_header("X-Room-Main-Blockset", std::to_string(result.main_blockset));
  if (!result.main_blockset_source.empty()) {
    res.set_header("X-Room-Main-Blockset-Source", result.main_blockset_source);
  }
  res.set_header("X-Room-Palette", std::to_string(result.resolved_palette_id));
}

void HandleRenderOverworld(
    const httplib::Request& req, httplib::Response& res,
    yaze::app::service::RenderService* render_service,
    const yaze::zelda3::OverworldGraphicsPreview* preview,
    const yaze::zelda3::OverworldGraphicsDisplayOverrides* display_overrides) {
  ApplyCorsHeaders(res);

  if (!render_service) {
    res.status = 503;
    res.set_content(json({{"error", "Render service not available"}}).dump(),
                    "application/json");
    return;
  }

  const char* param_key = req.has_param("screen")
                              ? "screen"
                              : (req.has_param("map") ? "map" : "screen");
  int screen_id = 0;
  if (!ParseIntQueryParam(req, res, param_key, screen_id))
    return;

  uint32_t overlay_flags = yaze::app::service::OverworldOverlay::kNone;
  if (req.has_param("overlays")) {
    std::istringstream ss(req.get_param_value("overlays"));
    std::string tok;
    while (std::getline(ss, tok, ',')) {
      tok = std::string(absl::StripAsciiWhitespace(tok));
      if (tok == "sprites")
        overlay_flags |= yaze::app::service::OverworldOverlay::kSprites;
      else if (tok == "entrances")
        overlay_flags |= yaze::app::service::OverworldOverlay::kEntrances;
      else if (tok == "exits")
        overlay_flags |= yaze::app::service::OverworldOverlay::kExits;
      else if (tok == "holes")
        overlay_flags |= yaze::app::service::OverworldOverlay::kHoles;
      else if (tok == "items")
        overlay_flags |= yaze::app::service::OverworldOverlay::kItems;
      else if (tok == "grid")
        overlay_flags |= yaze::app::service::OverworldOverlay::kGrid;
      else if (tok == "priority")
        overlay_flags |= yaze::app::service::OverworldOverlay::kPriority;
      else if (tok == "collision")
        overlay_flags |= yaze::app::service::OverworldOverlay::kCollision;
      else if (tok == "all")
        overlay_flags |= yaze::app::service::OverworldOverlay::kAll;
    }
  }

  float scale = 1.0f;
  if (req.has_param("scale")) {
    auto scale_or =
        yaze::app::service::ParseRenderScale(req.get_param_value("scale"));
    if (!scale_or.ok()) {
      res.status = 400;
      res.set_content(
          json({{"error", std::string(scale_or.status().message())}}).dump(),
          "application/json");
      return;
    }
    scale = *scale_or;
  }

  int phase = -1;
  if (req.has_param("phase")) {
    if (!ParseIntQueryParam(req, res, "phase", phase) || phase < -1 ||
        phase > 2) {
      if (res.status != 400) {
        res.status = 400;
        res.set_content(json({{"error", "phase must be -1 or 0..2"}}).dump(),
                        "application/json");
      }
      return;
    }
  }

  bool area_overlay = true;
  if (req.has_param("area_overlay")) {
    const std::string val = req.get_param_value("area_overlay");
    area_overlay = (val != "false" && val != "0");
  }

  yaze::app::service::OverworldRenderRequest ow_req;
  if (preview)
    ow_req.graphics_preview = *preview;
  if (display_overrides)
    ow_req.graphics_display_overrides = *display_overrides;
  ow_req.screen_id = screen_id;
  ow_req.overlay_flags = overlay_flags;
  ow_req.phase = phase;
  ow_req.scale = scale;
  ow_req.area_overlay = area_overlay;

  auto result_or = render_service->RenderOverworldArea(ow_req);
  if (!result_or.ok()) {
    const auto& s = result_or.status();
    if (s.code() == absl::StatusCode::kInvalidArgument ||
        s.code() == absl::StatusCode::kOutOfRange) {
      res.status = 400;
    } else if (s.code() == absl::StatusCode::kFailedPrecondition) {
      res.status = 503;
    } else {
      res.status = 500;
    }
    res.set_content(json({{"error", std::string(s.message())}}).dump(),
                    "application/json");
    return;
  }

  const auto& result = *result_or;
  res.status = 200;
  res.set_content(reinterpret_cast<const char*>(result.png_data.data()),
                  result.png_data.size(), "image/png");
  res.set_header("X-Screen-Id", std::to_string(result.requested_screen));
  res.set_header("X-Parent-Screen", std::to_string(result.parent_screen));
  res.set_header("X-Width", std::to_string(result.width));
  res.set_header("X-Height", std::to_string(result.height));
}

void HandleRenderSheet(const httplib::Request& req, httplib::Response& res,
                       const yaze::Rom* rom) {
  ApplyCorsHeaders(res);

  if (!rom || !rom->is_loaded()) {
    res.status = 503;
    res.set_content(json({{"error", "ROM not loaded"}}).dump(),
                    "application/json");
    return;
  }

  int sheet_id = 0;
  if (!ParseIntQueryParam(req, res, "id", sheet_id))
    return;
  if (sheet_id < 0 || sheet_id > 255) {
    res.status = 400;
    res.set_content(json({{"error", "Sheet id out of range"}}).dump(),
                    "application/json");
    return;
  }
  std::optional<zelda3::GfxSheetWindowWorld> world;
  if (req.has_param("world")) {
    auto parsed =
        zelda3::ParseGfxSheetWindowWorld(req.get_param_value("world"));
    if (!parsed.ok()) {
      res.status = 400;
      res.set_content(
          json({{"error", std::string(parsed.status().message())}}).dump(),
          "application/json");
      return;
    }
    world = *parsed;
  }
  auto data_or = zelda3::ReadGfxSheetDataForWorld(
      *rom, static_cast<uint16_t>(sheet_id), world);
  if (!data_or.ok()) {
    res.status = 500;
    res.set_content(
        json({{"error", std::string(data_or.status().message())}}).dump(),
        "application/json");
    return;
  }

  auto png_or = yaze::zelda3::ExportSheetBlocksPng(
      *data_or, yaze::zelda3::GrayscaleSheetPalette());
  if (!png_or.ok()) {
    res.status = 500;
    res.set_content(
        json({{"error", std::string(png_or.status().message())}}).dump(),
        "application/json");
    return;
  }

  res.status = 200;
  res.set_content(reinterpret_cast<const char*>(png_or->data()), png_or->size(),
                  "image/png");
  res.set_header("X-Sheet-Source", "rom");
  res.set_header("X-Sheet-Id", std::to_string(sheet_id));
}

void HandleRenderDungeonMetadata(
    const httplib::Request& req, httplib::Response& res,
    yaze::app::service::RenderService* render_service) {
  ApplyCorsHeaders(res);

  if (!render_service) {
    json j;
    j["error"] = "Render service not available";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  int room_id = 0;
  if (!ParseRoomParam(req, res, room_id))
    return;

  auto meta_or = render_service->GetDungeonRoomMetadata(room_id);
  if (!meta_or.ok()) {
    const auto& s = meta_or.status();
    json j;
    j["error"] = std::string(s.message());
    res.status = (s.code() == absl::StatusCode::kInvalidArgument) ? 400 : 500;
    res.set_content(j.dump(), "application/json");
    return;
  }

  const auto& meta = *meta_or;
  json j;
  j["room_id"] = meta.room_id;
  j["blockset"] = meta.blockset;
  j["spriteset"] = meta.spriteset;
  j["palette"] = meta.palette;
  j["layout_id"] = meta.layout_id;
  j["effect"] = meta.effect;
  j["collision"] = meta.collision;
  j["tag1"] = meta.tag1;
  j["tag2"] = meta.tag2;
  j["message_id"] = meta.message_id;
  j["has_custom_collision"] = meta.has_custom_collision;
  j["object_count"] = meta.object_count;
  j["sprite_count"] = meta.sprite_count;
  res.status = 200;
  res.set_content(j.dump(), "application/json");
}

// ---------------------------------------------------------------------------
// Command execution endpoints (Phase 3)
// ---------------------------------------------------------------------------

void HandleEditorControl(
    const httplib::Request& req, httplib::Response& res,
    const std::function<absl::StatusOr<std::string>(const std::string&)>&
        action) {
  // Local processes opt in explicitly. Reject browser origins even if another
  // API route grants CORS; a web page must never switch a user's project.
  if ((req.remote_addr != "127.0.0.1" && req.remote_addr != "::1") ||
      req.has_header("Origin") ||
      req.get_header_value("X-Yaze-Control") != "1") {
    res.status = 403;
    res.set_content(
        R"({"protocol":"yaze-editor-control/v1","status":"error","error":"Local editor client required"})",
        "application/json");
    return;
  }
  if (!action || req.body.size() > 16384) {
    res.status = action ? 413 : 503;
    res.set_content(
        R"({"protocol":"yaze-editor-control/v1","status":"error","error":"Editor control unavailable or request too large"})",
        "application/json");
    return;
  }
  auto result = action(req.body);
  if (!result.ok()) {
    res.status = absl::IsDeadlineExceeded(result.status()) ? 504 : 503;
    res.set_content(json({{"protocol", "yaze-editor-control/v1"},
                          {"status", "error"},
                          {"error", std::string(result.status().message())}})
                        .dump(),
                    "application/json");
    return;
  }
  const auto response = json::parse(*result, nullptr, false);
  res.status = response.is_object() ? response.value("http_status", 200) : 500;
  res.set_content(*result, "application/json");
}

void HandleCommandExecute(const httplib::Request& req, httplib::Response& res,
                          yaze::Rom* rom) {
  ApplyCorsHeaders(res);

  try {
    json body = json::parse(req.body);
    std::string command_name = body.value("command", "");
    if (command_name.empty()) {
      json j;
      j["error"] = "Missing 'command' field";
      res.status = 400;
      res.set_content(j.dump(), "application/json");
      return;
    }

    std::vector<std::string> args;
    if (body.contains("args") && body["args"].is_array()) {
      for (const auto& arg : body["args"]) {
        args.push_back(arg.get<std::string>());
      }
    }

    auto& registry = CommandRegistry::Instance();
    if (!registry.HasCommand(command_name)) {
      json j;
      j["error"] = "Unknown command: " + command_name;
      res.status = 404;
      res.set_content(j.dump(), "application/json");
      return;
    }

    std::string captured_output;
    auto status = registry.Execute(command_name, args, rom, &captured_output);

    json response;
    if (status.ok()) {
      response["status"] = "ok";
      response["command"] = command_name;
      // Try to parse output as JSON, fall back to string
      try {
        response["result"] = json::parse(captured_output);
      } catch (...) {
        response["result"] = captured_output;
      }
      res.status = 200;
    } else {
      response["status"] = "error";
      response["command"] = command_name;
      response["error"] = std::string(status.message());
      if (!captured_output.empty()) {
        response["output"] = captured_output;
      }
      res.status = 500;
    }
    res.set_content(response.dump(), "application/json");
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleCommandExecuteDisabled(const httplib::Request& req,
                                  httplib::Response& res) {
  (void)req;
  ApplyCorsHeaders(res);
  json j;
  j["status"] = "error";
  j["error"] = "Command execution is disabled on this server";
  res.status = 403;
  res.set_content(j.dump(), "application/json");
}

void HandleCommandExecuteSafe(const httplib::Request& req,
                              httplib::Response& res, yaze::Rom* rom,
                              const std::vector<std::string>& allowlist) {
  ApplyCorsHeaders(res);

  try {
    json body = json::parse(req.body);
    std::string command_name = body.value("command", "");
    if (command_name.empty()) {
      json j;
      j["error"] = "Missing 'command' field";
      res.status = 400;
      res.set_content(j.dump(), "application/json");
      return;
    }

    if (std::find(allowlist.begin(), allowlist.end(), command_name) ==
        allowlist.end()) {
      json j;
      j["status"] = "error";
      j["command"] = command_name;
      j["error"] = "Command '" + command_name +
                   "' is not permitted in safe-command mode";
      res.status = 403;
      res.set_content(j.dump(), "application/json");
      return;
    }

    static constexpr std::array<std::string_view, 18> kForbiddenFlags = {
        "--write",  "--apply",  "--save",    "--in-place", "-w",
        "--output", "--out",    "--out-rom", "--out-file", "--patch",
        "--import", "--export", "--replace", "--delete",   "--remove",
        "--set",    "--edit",   "--modify"};

    if (body.contains("args") && body["args"].is_array()) {
      for (const auto& arg_val : body["args"]) {
        if (!arg_val.is_string()) {
          continue;
        }
        const std::string arg = arg_val.get<std::string>();
        const size_t eq = arg.find('=');
        std::string flag_name = arg.substr(0, eq);
        if (flag_name.rfind("--", 0) == 0) {
          std::replace(flag_name.begin() + 2, flag_name.end(), '_', '-');
        }
        for (const auto& forbidden : kForbiddenFlags) {
          if (flag_name == forbidden) {
            json j;
            j["status"] = "error";
            j["command"] = command_name;
            j["error"] =
                "Mutating flag '" + arg + "' is forbidden in safe-command mode";
            res.status = 403;
            res.set_content(j.dump(), "application/json");
            return;
          }
        }
      }
    }

    HandleCommandExecute(req, res, rom);
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleCommandList(const httplib::Request& req, httplib::Response& res) {
  (void)req;
  ApplyCorsHeaders(res);

  auto& registry = CommandRegistry::Instance();
  json j_commands = json::array();

  for (const auto& category : registry.GetCategories()) {
    for (const auto& cmd_name : registry.GetCommandsInCategory(category)) {
      const auto* meta = registry.GetMetadata(cmd_name);
      if (!meta)
        continue;

      json j_cmd;
      j_cmd["name"] = meta->name;
      j_cmd["category"] = meta->category;
      j_cmd["description"] = meta->description;
      j_cmd["usage"] = meta->usage;
      j_cmd["requires_rom"] = meta->requires_rom;
      j_commands.push_back(j_cmd);
    }
  }

  json response;
  response["commands"] = j_commands;
  response["count"] = j_commands.size();
  res.status = 200;
  res.set_content(response.dump(), "application/json");
}

// ---------------------------------------------------------------------------
// Annotation CRUD endpoints (Phase 4)
// ---------------------------------------------------------------------------

namespace {

std::string ResolveAnnotationsPath(const std::string& project_path) {
  if (project_path.empty())
    return "";
  // Match the iOS AnnotationStore resolution logic
  return project_path + "/Docs/Dev/Planning/annotations.json";
}

json LoadAnnotationsFile(const std::string& path) {
  if (path.empty())
    return json::object();
  std::ifstream file(path);
  if (!file.is_open())
    return json::object();
  try {
    return json::parse(file);
  } catch (...) {
    return json::object();
  }
}

bool SaveAnnotationsFile(const std::string& path, const json& data) {
  if (path.empty())
    return false;

  const std::filesystem::path parent =
      std::filesystem::path(path).parent_path();
  if (!parent.empty()) {
    std::error_code error;
    std::filesystem::create_directories(parent, error);
    if (error) {
      return false;
    }
  }

  std::ofstream file(path);
  if (!file.is_open())
    return false;
  file << data.dump(2);
  return file.good();
}

}  // namespace

void HandleAnnotationList(const httplib::Request& req, httplib::Response& res,
                          const std::string& project_path) {
  ApplyCorsHeaders(res);

  std::string path = ResolveAnnotationsPath(project_path);
  if (path.empty()) {
    json j;
    j["error"] = "No project path configured";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  json file_data = LoadAnnotationsFile(path);
  json annotations = file_data.value("annotations", json::array());

  // Optional room filter
  if (req.has_param("room")) {
    int room_id = 0;
    try {
      room_id = std::stoi(req.get_param_value("room"), nullptr, 0);
    } catch (...) {
      json j;
      j["error"] = "Invalid room parameter";
      res.status = 400;
      res.set_content(j.dump(), "application/json");
      return;
    }

    json filtered = json::array();
    for (const auto& ann : annotations) {
      if (ann.value("room_id", -1) == room_id) {
        filtered.push_back(ann);
      }
    }
    annotations = filtered;
  }

  json response;
  response["annotations"] = annotations;
  res.status = 200;
  res.set_content(response.dump(), "application/json");
}

void HandleAnnotationCreate(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path) {
  ApplyCorsHeaders(res);

  std::string path = ResolveAnnotationsPath(project_path);
  if (path.empty()) {
    json j;
    j["error"] = "No project path configured";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  try {
    json new_annotation = json::parse(req.body);
    json file_data = LoadAnnotationsFile(path);

    if (!file_data.contains("annotations")) {
      file_data["annotations"] = json::array();
    }
    file_data["annotations"].push_back(new_annotation);

    if (SaveAnnotationsFile(path, file_data)) {
      json response;
      response["status"] = "ok";
      response["id"] = new_annotation.value("id", "");
      res.status = 201;
      res.set_content(response.dump(), "application/json");
    } else {
      json j;
      j["error"] = "Failed to write annotations file";
      res.status = 500;
      res.set_content(j.dump(), "application/json");
    }
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleAnnotationUpdate(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path) {
  ApplyCorsHeaders(res);

  std::string path = ResolveAnnotationsPath(project_path);
  if (path.empty()) {
    json j;
    j["error"] = "No project path configured";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  // Extract annotation ID from URL path
  std::string annotation_id;
  if (!req.matches.empty() && req.matches.size() > 1) {
    annotation_id = req.matches[1].str();
  }
  if (annotation_id.empty()) {
    json j;
    j["error"] = "Missing annotation ID in URL";
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return;
  }

  try {
    json updated = json::parse(req.body);
    json file_data = LoadAnnotationsFile(path);
    json& annotations = file_data["annotations"];

    bool found = false;
    for (auto& ann : annotations) {
      if (ann.value("id", "") == annotation_id) {
        // Merge updated fields
        for (auto it = updated.begin(); it != updated.end(); ++it) {
          ann[it.key()] = it.value();
        }
        found = true;
        break;
      }
    }

    if (!found) {
      json j;
      j["error"] = "Annotation not found: " + annotation_id;
      res.status = 404;
      res.set_content(j.dump(), "application/json");
      return;
    }

    if (SaveAnnotationsFile(path, file_data)) {
      json response;
      response["status"] = "ok";
      response["id"] = annotation_id;
      res.status = 200;
      res.set_content(response.dump(), "application/json");
    } else {
      json j;
      j["error"] = "Failed to write annotations file";
      res.status = 500;
      res.set_content(j.dump(), "application/json");
    }
  } catch (const std::exception& e) {
    json j;
    j["error"] = e.what();
    res.status = 400;
    res.set_content(j.dump(), "application/json");
  }
}

void HandleAnnotationDelete(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path) {
  ApplyCorsHeaders(res);
  (void)req;

  std::string path = ResolveAnnotationsPath(project_path);
  if (path.empty()) {
    json j;
    j["error"] = "No project path configured";
    res.status = 503;
    res.set_content(j.dump(), "application/json");
    return;
  }

  std::string annotation_id;
  if (!req.matches.empty() && req.matches.size() > 1) {
    annotation_id = req.matches[1].str();
  }
  if (annotation_id.empty()) {
    json j;
    j["error"] = "Missing annotation ID in URL";
    res.status = 400;
    res.set_content(j.dump(), "application/json");
    return;
  }

  json file_data = LoadAnnotationsFile(path);
  json& annotations = file_data["annotations"];

  size_t original_size = annotations.size();
  json filtered = json::array();
  for (const auto& ann : annotations) {
    if (ann.value("id", "") != annotation_id) {
      filtered.push_back(ann);
    }
  }

  if (filtered.size() == original_size) {
    json j;
    j["error"] = "Annotation not found: " + annotation_id;
    res.status = 404;
    res.set_content(j.dump(), "application/json");
    return;
  }

  file_data["annotations"] = filtered;
  if (SaveAnnotationsFile(path, file_data)) {
    json response;
    response["status"] = "ok";
    response["id"] = annotation_id;
    res.status = 200;
    res.set_content(response.dump(), "application/json");
  } else {
    json j;
    j["error"] = "Failed to write annotations file";
    res.status = 500;
    res.set_content(j.dump(), "application/json");
  }
}

// ---------------------------------------------------------------------------
// Canvas Annotation v1 CRUD & Replies endpoints (<project_dir>/annotations.json)
// ---------------------------------------------------------------------------

namespace {

bool OpenCanvasAnnotationStore(
    const std::string& project_path,
    std::optional<core::CanvasAnnotationStore>* store, httplib::Response& res) {
  const auto root = ResolveBundleRootFromProjectPath(project_path);
  if (root.empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Project path not configured"}}).dump(),
                    "application/json");
    return false;
  }
  store->emplace(root / core::kCanvasAnnotationFileName);
  auto status = (*store)->Load();
  if (!status.ok()) {
    res.status = 500;
    res.set_content(json({{"error", std::string(status.message())}}).dump(),
                    "application/json");
    return false;
  }
  return true;
}

void RespondStatusError(httplib::Response& res, const absl::Status& status) {
  switch (status.code()) {
    case absl::StatusCode::kInvalidArgument:
    case absl::StatusCode::kFailedPrecondition:
      res.status = 400;
      break;
    case absl::StatusCode::kNotFound:
      res.status = 404;
      break;
    case absl::StatusCode::kAlreadyExists:
    case absl::StatusCode::kAborted:
      res.status = 409;
      break;
    case absl::StatusCode::kPermissionDenied:
      res.status = 403;
      break;
    default:
      res.status = 500;
      break;
  }
  res.set_content(json({{"error", std::string(status.message())}}).dump(),
                  "application/json");
}

void CopyExtraAnnotationKeys(const json& obj,
                             std::initializer_list<std::string_view> known,
                             json* out_extra) {
  if (!out_extra->is_object()) {
    *out_extra = json::object();
  }
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    if (std::find(known.begin(), known.end(), it.key()) == known.end()) {
      (*out_extra)[it.key()] = it.value();
    }
  }
}

absl::Status ApplyCanvasAnnotationFields(const json& body, bool require_target,
                                         core::CanvasAnnotation* ann) {
  if (auto it = body.find("target"); it != body.end()) {
    if (!it->is_string()) {
      return absl::InvalidArgumentError("\"target\" must be a string");
    }
    auto target = core::ParseAnnotationTarget(it->get<std::string>());
    if (!target.ok())
      return target.status();
    ann->target = *target;
  } else if (require_target) {
    return absl::InvalidArgumentError("Missing required field: target");
  }

  auto apply_str = [&body](const char* key, std::string* dst) -> absl::Status {
    if (auto it = body.find(key); it != body.end()) {
      if (it->is_null()) {
        dst->clear();
        return absl::OkStatus();
      }
      if (!it->is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("\"%s\" must be a string", key));
      }
      *dst = it->get<std::string>();
    }
    return absl::OkStatus();
  };

  for (auto [key, ptr] :
       {std::pair{"note", &ann->note},
        std::pair{"created_at", &ann->created_at},
        std::pair{"rom_sha1", &ann->rom_sha1},
        std::pair{"category", &ann->category}, std::pair{"link", &ann->link}}) {
    if (auto st = apply_str(key, ptr); !st.ok())
      return st;
  }

  if (auto it = body.find("priority"); it != body.end()) {
    if (!it->is_string()) {
      return absl::InvalidArgumentError("\"priority\" must be a string");
    }
    auto prio = core::ParseAnnotationPriority(it->get<std::string>());
    if (!prio.ok())
      return prio.status();
    ann->priority = *prio;
  }

  if (auto it = body.find("status"); it != body.end()) {
    if (!it->is_string()) {
      return absl::InvalidArgumentError("\"status\" must be a string");
    }
    auto st = core::ParseAnnotationStatus(it->get<std::string>());
    if (!st.ok())
      return st.status();
    ann->status = *st;
  }

  if (auto it = body.find("shapes"); it != body.end()) {
    if (!it->is_array()) {
      return absl::InvalidArgumentError("\"shapes\" must be an array");
    }
    std::vector<core::AnnotationShape> parsed_shapes;
    parsed_shapes.reserve(it->size());
    for (const auto& shape_json : *it) {
      auto shape = core::ParseAnnotationShapeJson(shape_json);
      if (!shape.ok())
        return shape.status();
      parsed_shapes.push_back(std::move(*shape));
    }
    ann->shapes = std::move(parsed_shapes);
  }

  if (auto it = body.find("replies"); it != body.end()) {
    if (!it->is_array()) {
      return absl::InvalidArgumentError("\"replies\" must be an array");
    }
    std::vector<core::AnnotationReply> parsed_replies;
    parsed_replies.reserve(it->size());
    for (const auto& reply_json : *it) {
      auto reply = core::ParseAnnotationReplyJson(reply_json);
      if (!reply.ok())
        return reply.status();
      parsed_replies.push_back(std::move(*reply));
    }
    ann->replies = std::move(parsed_replies);
  }

  CopyExtraAnnotationKeys(
      body,
      {"id", "target", "status", "priority", "note", "created_at", "rom_sha1",
       "category", "link", "shapes", "replies"},
      &ann->extra);
  return absl::OkStatus();
}

}  // namespace

void HandleCanvasAnnotationList(const httplib::Request& req,
                                httplib::Response& res,
                                const std::string& project_path) {
  ApplyCorsHeaders(res);

  std::optional<core::CanvasAnnotationStore> store;
  if (!OpenCanvasAnnotationStore(project_path, &store, res))
    return;

  std::optional<core::AnnotationTarget> target_filter;
  if (req.has_param("target") && !req.get_param_value("target").empty()) {
    auto target_or = core::ParseAnnotationTarget(req.get_param_value("target"));
    if (!target_or.ok()) {
      res.status = 400;
      res.set_content(
          json({{"error", std::string(target_or.status().message())}}).dump(),
          "application/json");
      return;
    }
    target_filter = *target_or;
  } else if (req.has_param("room") && !req.get_param_value("room").empty()) {
    int room_id = 0;
    if (!ParseIntQueryParam(req, res, "room", room_id))
      return;
    target_filter =
        core::AnnotationTarget{core::AnnotationTargetKind::kRoom, room_id};
  }

  std::optional<core::AnnotationStatus> status_filter;
  if (req.has_param("status") && !req.get_param_value("status").empty()) {
    auto status_or = core::ParseAnnotationStatus(req.get_param_value("status"));
    if (!status_or.ok()) {
      res.status = 400;
      res.set_content(
          json({{"error", std::string(status_or.status().message())}}).dump(),
          "application/json");
      return;
    }
    status_filter = *status_or;
  }

  std::optional<std::string> link_filter;
  if (req.has_param("link") && !req.get_param_value("link").empty()) {
    link_filter = req.get_param_value("link");
  }

  core::CanvasAnnotationDocument filtered;
  filtered.extra = store->document().extra;
  filtered.imported_legacy_ids = store->document().imported_legacy_ids;
  for (const auto& ann : store->document().annotations) {
    if (target_filter && ann.target != *target_filter)
      continue;
    if (status_filter && ann.status != *status_filter)
      continue;
    if (link_filter && ann.link != *link_filter)
      continue;
    filtered.annotations.push_back(ann);
  }

  res.status = 200;
  res.set_content(core::CanvasAnnotationDocumentToJson(filtered).dump(),
                  "application/json");
}

void HandleCanvasAnnotationCreate(const httplib::Request& req,
                                  httplib::Response& res,
                                  const std::string& project_path,
                                  const std::string& default_rom_sha1) {
  ApplyCorsHeaders(res);

  const json body = json::parse(req.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    res.status = 400;
    res.set_content(json({{"error", "Invalid JSON body"}}).dump(),
                    "application/json");
    return;
  }

  std::optional<core::CanvasAnnotationStore> store;
  if (!OpenCanvasAnnotationStore(project_path, &store, res))
    return;

  core::CanvasAnnotation annotation;
  if (auto it = body.find("id"); it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(json({{"error", "\"id\" must be a string"}}).dump(),
                      "application/json");
      return;
    }
    annotation.id = it->get<std::string>();
  }

  if (auto st = ApplyCanvasAnnotationFields(body, /*require_target=*/true,
                                            &annotation);
      !st.ok()) {
    RespondStatusError(res, st);
    return;
  }

  if (annotation.rom_sha1.empty() && !default_rom_sha1.empty()) {
    annotation.rom_sha1 = default_rom_sha1;
  }

  auto id_or = store->Add(std::move(annotation));
  if (!id_or.ok()) {
    RespondStatusError(res, id_or.status());
    return;
  }

  const auto* created = store->Find(*id_or);
  if (!created) {
    res.status = 500;
    res.set_content(json({{"error", "Created annotation missing"}}).dump(),
                    "application/json");
    return;
  }
  res.status = 201;
  res.set_content(core::CanvasAnnotationToJson(*created).dump(),
                  "application/json");
}

void HandleCanvasAnnotationUpdate(const httplib::Request& req,
                                  httplib::Response& res,
                                  const std::string& project_path) {
  ApplyCorsHeaders(res);

  if (req.matches.size() < 2 || req.matches[1].str().empty()) {
    res.status = 400;
    res.set_content(json({{"error", "Missing annotation id"}}).dump(),
                    "application/json");
    return;
  }
  const std::string annotation_id = req.matches[1].str();

  const json body = json::parse(req.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    res.status = 400;
    res.set_content(json({{"error", "Invalid JSON body"}}).dump(),
                    "application/json");
    return;
  }

  std::optional<core::CanvasAnnotationStore> store;
  if (!OpenCanvasAnnotationStore(project_path, &store, res))
    return;

  const auto* existing = store->Find(annotation_id);
  if (!existing) {
    res.status = 404;
    res.set_content(
        json({{"error", "Annotation not found: " + annotation_id}}).dump(),
        "application/json");
    return;
  }

  core::CanvasAnnotation updated = *existing;
  if (auto st =
          ApplyCanvasAnnotationFields(body, /*require_target=*/false, &updated);
      !st.ok()) {
    RespondStatusError(res, st);
    return;
  }

  if (auto st = store->Update(updated); !st.ok()) {
    RespondStatusError(res, st);
    return;
  }

  const auto* saved = store->Find(annotation_id);
  res.status = 200;
  res.set_content(core::CanvasAnnotationToJson(saved ? *saved : updated).dump(),
                  "application/json");
}

void HandleCanvasAnnotationDelete(const httplib::Request& req,
                                  httplib::Response& res,
                                  const std::string& project_path) {
  ApplyCorsHeaders(res);

  if (req.matches.size() < 2 || req.matches[1].str().empty()) {
    res.status = 400;
    res.set_content(json({{"error", "Missing annotation id"}}).dump(),
                    "application/json");
    return;
  }
  const std::string annotation_id = req.matches[1].str();

  std::optional<core::CanvasAnnotationStore> store;
  if (!OpenCanvasAnnotationStore(project_path, &store, res))
    return;

  if (auto st = store->Remove(annotation_id); !st.ok()) {
    RespondStatusError(res, st);
    return;
  }

  res.status = 200;
  res.set_content(json({{"status", "ok"}, {"id", annotation_id}}).dump(),
                  "application/json");
}

void HandleCanvasAnnotationReply(const httplib::Request& req,
                                 httplib::Response& res,
                                 const std::string& project_path) {
  ApplyCorsHeaders(res);

  if (req.matches.size() < 2 || req.matches[1].str().empty()) {
    res.status = 400;
    res.set_content(json({{"error", "Missing annotation id"}}).dump(),
                    "application/json");
    return;
  }
  const std::string annotation_id = req.matches[1].str();

  const json body = json::parse(req.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    res.status = 400;
    res.set_content(json({{"error", "Invalid JSON body"}}).dump(),
                    "application/json");
    return;
  }

  auto text_it = body.find("text");
  if (text_it == body.end() || !text_it->is_string() ||
      absl::StripAsciiWhitespace(text_it->get<std::string>()).empty()) {
    res.status = 400;
    res.set_content(json({{"error", "Missing or empty reply \"text\""}}).dump(),
                    "application/json");
    return;
  }

  core::AnnotationReply reply;
  reply.text = text_it->get<std::string>();
  if (auto it = body.find("author"); it != body.end()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(json({{"error", "\"author\" must be a string"}}).dump(),
                      "application/json");
      return;
    }
    reply.author = it->get<std::string>();
  }
  if (reply.author.empty())
    reply.author = "remote";

  if (auto it = body.find("link"); it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(json({{"error", "\"link\" must be a string"}}).dump(),
                      "application/json");
      return;
    }
    reply.link = it->get<std::string>();
  }
  if (auto it = body.find("created_at"); it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(
          json({{"error", "\"created_at\" must be a string"}}).dump(),
          "application/json");
      return;
    }
    reply.created_at = it->get<std::string>();
  }
  if (reply.created_at.empty()) {
    reply.created_at = core::AnnotationTimestampNow();
  }

  std::optional<core::AnnotationStatus> next_status;
  if (auto it = body.find("status"); it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(json({{"error", "\"status\" must be a string"}}).dump(),
                      "application/json");
      return;
    }
    auto parsed_status = core::ParseAnnotationStatus(it->get<std::string>());
    if (!parsed_status.ok()) {
      RespondStatusError(res, parsed_status.status());
      return;
    }
    next_status = *parsed_status;
  }

  CopyExtraAnnotationKeys(
      body, {"author", "created_at", "text", "link", "status"}, &reply.extra);

  std::optional<core::CanvasAnnotationStore> store;
  if (!OpenCanvasAnnotationStore(project_path, &store, res))
    return;

  auto reply_status = store->Reply(annotation_id, std::move(reply), next_status,
                                   core::AnnotationActor::kEditorUser);
  if (!reply_status.ok()) {
    RespondStatusError(res, reply_status);
    return;
  }

  const auto* updated = store->Find(annotation_id);
  if (!updated) {
    res.status = 404;
    res.set_content(json({{"error", "Annotation not found"}}).dump(),
                    "application/json");
    return;
  }
  res.status = 200;
  res.set_content(core::CanvasAnnotationToJson(*updated).dump(),
                  "application/json");
}

// ---------------------------------------------------------------------------
// Proposal Queue & Feedback endpoints
// ---------------------------------------------------------------------------

namespace {

constexpr size_t kProposalJsonLimit = 2u << 20;
constexpr size_t kProposalImageLimit = 12u << 20;
constexpr size_t kProposalPreviewLimit = 32;

std::filesystem::path ResolveProposalsDirectory(
    const std::string& project_path) {
  namespace fs = std::filesystem;
  if (project_path.empty())
    return {};
  const fs::path input(project_path);
  const fs::path root = ResolveBundleRootFromProjectPath(project_path);
  if (root.empty())
    return {};

  std::error_code ec;
  fs::path descriptor =
      fs::is_regular_file(input, ec) ? input : (root / "project.yaze");
  if (!descriptor.empty() && fs::is_regular_file(descriptor, ec) && !ec) {
    const auto size = fs::file_size(descriptor, ec);
    if (!ec && size <= kProposalJsonLimit) {
      std::ifstream in(descriptor, std::ios::binary);
      std::string content(static_cast<size_t>(size), '\0');
      if (in && in.read(content.data(), content.size())) {
        project::YazeProject proj;
        if (proj.LoadDescriptorFromString(content, descriptor.string()).ok()) {
          const fs::path configured = core::ProposalQueueDirectory(proj);
          if (!configured.empty())
            return configured;
        }
      }
    }
  }
  return root / ".workspace" / "proposals";
}

std::optional<std::string> ReadBoundedFile(const std::filesystem::path& file,
                                           size_t limit) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!fs::is_regular_file(file, ec) || ec)
    return std::nullopt;
  const auto size = fs::file_size(file, ec);
  if (ec || size > limit)
    return std::nullopt;
  std::ifstream in(file, std::ios::binary);
  std::string bytes(static_cast<size_t>(size), '\0');
  if (!in.read(bytes.data(), bytes.size()) ||
      in.peek() != std::char_traits<char>::eof() || in.bad()) {
    return std::nullopt;
  }
  return bytes;
}

bool IsSha256Hex(std::string_view value) {
  return value.size() == 64 &&
         value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::filesystem::path ResolveContainedFile(
    const std::filesystem::path& root_dir,
    const std::filesystem::path& rel_path) {
  namespace fs = std::filesystem;
  if (root_dir.empty() || rel_path.empty() || rel_path.has_root_path())
    return {};
  std::error_code ec;
  const fs::path root = fs::canonical(root_dir, ec);
  if (ec)
    return {};
  const fs::path target = fs::canonical(root / rel_path, ec);
  if (ec)
    return {};
  const fs::path rel = target.lexically_relative(root);
  if (rel.empty() || rel.is_absolute() || *rel.begin() == "..")
    return {};
  return target;
}

struct ProposalPreviewRef {
  std::string label;
  std::filesystem::path image;
  std::string sha256;
};

void CollectImagesArray(const json& items, const std::filesystem::path& root,
                        const char* path_key, const char* label_key,
                        std::string_view default_label,
                        std::vector<ProposalPreviewRef>& out) {
  if (!items.is_array())
    return;
  for (const auto& item : items) {
    if (!item.is_object() || out.size() >= kProposalPreviewLimit)
      break;
    const std::string rel =
        item.contains(path_key) && item[path_key].is_string()
            ? item[path_key].get<std::string>()
            : "";
    const std::string hash =
        item.contains("sha256") && item["sha256"].is_string()
            ? item["sha256"].get<std::string>()
            : "";
    const auto resolved = ResolveContainedFile(root, rel);
    if ((resolved.extension() != ".png" && resolved.extension() != ".PNG") ||
        !IsSha256Hex(hash)) {
      continue;
    }
    std::string label = item.contains(label_key) && item[label_key].is_string()
                            ? item[label_key].get<std::string>()
                            : "";
    if (label.empty())
      label = std::string(default_label);
    out.push_back({std::move(label), resolved, hash});
  }
}

std::vector<ProposalPreviewRef> CollectProposalPreviews(
    const core::ProposalQueueEntry& entry,
    const std::filesystem::path& proposals_dir) {
  namespace fs = std::filesystem;
  std::vector<ProposalPreviewRef> previews;
  if (!proposals_dir.empty() && IsSha256Hex(entry.revision_sha256)) {
    const fs::path index_path = ResolveContainedFile(
        proposals_dir,
        fs::path("previews") / (entry.revision_sha256 + ".json"));
    if (auto text = ReadBoundedFile(index_path, kProposalJsonLimit)) {
      const json doc = json::parse(*text, nullptr, false);
      if (doc.is_object() &&
          doc.value("schema", "") == "yaze.proposal-preview.v1" &&
          doc.value("revision_sha256", "") == entry.revision_sha256 &&
          doc.contains("images")) {
        CollectImagesArray(doc["images"], index_path.parent_path(), "file",
                           "label", "Proposal artwork", previews);
      }
    }
  }
  if (!previews.empty())
    return previews;

  if ((entry.kind == "workbench" || entry.kind == "overworld") &&
      core::VerifyProposalQueueEntry(entry).ok()) {
    const fs::path packet(entry.packet_path);
    const bool workbench = (entry.kind == "workbench");
    const fs::path packet_json =
        workbench ? (packet / "proposal.json") : packet;
    if (auto text = ReadBoundedFile(packet_json, kProposalJsonLimit)) {
      const json doc = json::parse(*text, nullptr, false);
      const char* key = workbench ? "references" : "attachments";
      if (doc.is_object() && doc.contains(key)) {
        CollectImagesArray(doc[key], workbench ? packet : packet.parent_path(),
                           "path", workbench ? "" : "caption",
                           "Reference image", previews);
      }
    }
  }
  return previews;
}

struct ProposalLedgerBucket {
  std::string verdict = "none";
  int comment_count = 0;
  std::vector<json> entries;
};

using ProposalLedgerMap = std::unordered_map<std::string, ProposalLedgerBucket>;

std::string ProposalBucketKey(std::string_view kind, std::string_view id) {
  return std::string(kind) + "\n" + std::string(id);
}

ProposalLedgerMap LoadProposalFeedbackLedger(
    const std::filesystem::path& proposals_dir) {
  ProposalLedgerMap map;
  if (proposals_dir.empty())
    return map;
  const auto raw = ReadBoundedFile(proposals_dir / "feedback-ledger.jsonl",
                                   kProposalJsonLimit);
  if (!raw)
    return map;

  std::istringstream lines(*raw);
  std::string line;
  while (std::getline(lines, line)) {
    const auto stripped = absl::StripAsciiWhitespace(line);
    if (stripped.empty())
      continue;
    const json item = json::parse(stripped, nullptr, false);
    if (item.is_discarded() || !item.is_object())
      continue;
    const std::string kind = item.value("kind", "");
    const std::string id = item.value("id", "");
    const std::string target_id = item.value("proposal_id", id);
    if (kind.empty() || target_id.empty())
      continue;

    auto& bucket = map[ProposalBucketKey(kind, target_id)];
    const std::string decision = item.value("decision", "");
    if (decision == "approve") {
      bucket.verdict = "approved";
    } else if (decision == "needs_changes") {
      bucket.verdict = "needs_changes";
    }
    const std::string comment = item.value("comment", "");
    if (decision == "comment" || !comment.empty()) {
      ++bucket.comment_count;
    }

    json entry = {
        {"id", item.value("feedback_id", item.value("id", ""))},
        {"at", item.value("at", "")},
        {"author", item.value("author", "")},
        {"decision", decision},
        {"comment", comment},
        {"revision_sha256", item.value("revision_sha256", "")},
    };
    if (item.contains("shapes") && item["shapes"].is_array() &&
        !item["shapes"].empty()) {
      entry["shapes"] = item["shapes"];
    }
    bucket.entries.push_back(std::move(entry));
  }
  return map;
}

json ProposalSummaryToJson(const core::ProposalQueueEntry& entry,
                           size_t preview_count,
                           const ProposalLedgerBucket* bucket) {
  json out = json::object();
  if (!entry.extra_json.empty()) {
    auto extra = json::parse(entry.extra_json, nullptr, false);
    if (extra.is_object())
      out = std::move(extra);
  }
  out["id"] = entry.id;
  out["kind"] = entry.kind;
  out["title"] = entry.title;
  out["summary"] = entry.summary;
  out["author"] = entry.author;
  out["branch"] = entry.branch;
  out["target"] = entry.target;
  out["schema"] = entry.schema;
  out["state"] = core::ProposalQueueStateName(entry.state);
  out["revision"] = entry.revision;
  out["revision_sha256"] = entry.revision_sha256;
  out["offered_at"] = entry.offered_at;
  out["updated_at"] = entry.updated_at;
  out["preview_count"] = static_cast<int>(preview_count);
  out["verdict"] = bucket ? bucket->verdict : std::string("none");
  out["comment_count"] = bucket ? bucket->comment_count : 0;
  return out;
}

void WriteNativeDungeonProposalSidecar(const core::ProposalQueueEntry& entry,
                                       const std::string& decision,
                                       const std::string& comment,
                                       const json& shapes_json) {
  namespace fs = std::filesystem;
  if (entry.packet_path.empty())
    return;
  const fs::path proposal_path(entry.packet_path);
  auto proposal_raw = ReadBoundedFile(proposal_path, kProposalJsonLimit);
  if (!proposal_raw)
    return;

  const auto proposal_sha256 = core::ComputeSourceArtifactSha256(*proposal_raw);
  int default_room = 0;
  if (auto overlay = editor::ParseDungeonProposalOverlay(*proposal_raw, 0xFFFF);
      overlay.ok() && !overlay->rooms.empty()) {
    default_room = overlay->rooms.front().room_id;
  }

  const fs::path sidecar_path =
      fs::path(proposal_path.string() + ".feedback.json");
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {fs::absolute(sidecar_path)}, {"proposal markup", "proposal feedback"},
      {proposal_path});
  if (!lock.ok())
    return;

  const std::string proposal_filename = proposal_path.filename().string();
  json rows = json::array();
  uint32_t next_id = 1;
  if (auto existing_raw = ReadBoundedFile(sidecar_path, kProposalJsonLimit)) {
    const json root = json::parse(*existing_raw, nullptr, false);
    if (!root.is_object() ||
        root.value("schema", "") != "yaze.dungeon_proposal_markup.v1" ||
        root.value("proposal_file", "") != proposal_filename ||
        !root.contains("annotations") || !root["annotations"].is_array()) {
      return;
    }
    rows = root["annotations"];
    if (!rows.empty() && rows.back().is_object() &&
        rows.back().contains("id") && rows.back()["id"].is_number_unsigned()) {
      next_id = rows.back()["id"].get<uint32_t>() + 1;
    } else {
      next_id = static_cast<uint32_t>(rows.size()) + 1;
    }
  }

  std::string text = comment;
  if (text.empty() && decision != "comment") {
    text = "[" + decision + "]";
  }
  const std::string trimmed = std::string(absl::StripAsciiWhitespace(text));
  if (trimmed.empty())
    return;

  int room_id = default_room;
  int px = 256;
  int py = 256;
  if (shapes_json.is_array() && !shapes_json.empty() &&
      shapes_json.front().is_object()) {
    const auto& s0 = shapes_json.front();
    if (s0.contains("room") && s0["room"].is_number_integer()) {
      room_id = std::clamp(s0["room"].get<int>(), 0, 0xFFFF);
    }
    if (s0.contains("points") && s0["points"].is_array() &&
        !s0["points"].empty() && s0["points"].front().is_array() &&
        s0["points"].front().size() == 2 &&
        s0["points"].front()[0].is_number() &&
        s0["points"].front()[1].is_number()) {
      px = std::clamp(static_cast<int>(s0["points"].front()[0].get<double>()),
                      0, 511);
      py = std::clamp(static_cast<int>(s0["points"].front()[1].get<double>()),
                      0, 511);
    }
  }
  if (text.size() > 1024)
    text.resize(1024);

  rows.push_back({{"id", next_id},
                  {"room", room_id},
                  {"kind", "comment"},
                  {"points", json::array({json::array({px, py})})},
                  {"text", text},
                  {"proposal_sha256", proposal_sha256}});
  const std::string payload =
      json({{"schema", "yaze.dungeon_proposal_markup.v1"},
            {"proposal_file", proposal_filename},
            {"annotations", std::move(rows)}})
          .dump(2, ' ', false, json::error_handler_t::replace) +
      "\n";
  (void)project::WriteProjectFileAtomically(fs::absolute(sidecar_path).string(),
                                            payload, /*replace_existing=*/true);
}

void WriteNativeOverworldProposalSidecar(const core::ProposalQueueEntry& entry,
                                         const std::string& decision,
                                         const std::string& comment,
                                         const std::string& rom_path,
                                         const std::string& at_utc) {
  if (entry.packet_path.empty())
    return;
  auto packet_raw = ReadBoundedFile(entry.packet_path, kProposalJsonLimit);
  if (!packet_raw)
    return;
  auto live_or = editor::ParseLiveProposal(*packet_raw, 0xC0, 0x10000);
  if (!live_or.ok())
    return;
  live_or->packet_path = entry.packet_path;

  editor::LiveProposalFeedbackEntry fb;
  fb.decision = "commented";
  if (decision == "comment") {
    fb.comment = comment;
  } else if (comment.empty()) {
    fb.comment = "[" + decision + "]";
  } else {
    fb.comment = "[" + decision + "] " + comment;
  }
  fb.rom_path = rom_path;
  fb.at_utc = at_utc;
  (void)editor::WriteLiveProposalFeedback(*live_or, fb);
}

}  // namespace

void HandleProposalList(const httplib::Request& req, httplib::Response& res,
                        const std::string& project_path) {
  (void)req;
  ApplyCorsHeaders(res);

  const auto proposals_dir = ResolveProposalsDirectory(project_path);
  if (proposals_dir.empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Project path not configured"}}).dump(),
                    "application/json");
    return;
  }

  auto entries_or = core::LoadProposalQueue(proposals_dir);
  if (!entries_or.ok()) {
    res.status = 500;
    res.set_content(
        json({{"error", std::string(entries_or.status().message())}}).dump(),
        "application/json");
    return;
  }

  const auto ledger = LoadProposalFeedbackLedger(proposals_dir);
  int waiting_count = 0;
  json list = json::array();
  for (const auto& entry : *entries_or) {
    if (entry.state == core::ProposalQueueState::kQueued ||
        entry.state == core::ProposalQueueState::kInReview ||
        entry.state == core::ProposalQueueState::kLater) {
      ++waiting_count;
    }
    const auto previews = CollectProposalPreviews(entry, proposals_dir);
    auto it = ledger.find(ProposalBucketKey(entry.kind, entry.id));
    list.push_back(ProposalSummaryToJson(
        entry, previews.size(), it != ledger.end() ? &it->second : nullptr));
  }

  res.status = 200;
  res.set_content(json({{"proposals_dir", proposals_dir.string()},
                        {"total_count", static_cast<int>(entries_or->size())},
                        {"waiting_count", waiting_count},
                        {"proposals", std::move(list)}})
                      .dump(),
                  "application/json");
}

void HandleProposalDetail(const httplib::Request& req, httplib::Response& res,
                          const std::string& project_path) {
  ApplyCorsHeaders(res);

  if (req.matches.size() < 3) {
    res.status = 400;
    res.set_content(json({{"error", "Missing proposal kind or id"}}).dump(),
                    "application/json");
    return;
  }
  const std::string kind = req.matches[1].str();
  const std::string id = req.matches[2].str();

  const auto proposals_dir = ResolveProposalsDirectory(project_path);
  if (proposals_dir.empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Project path not configured"}}).dump(),
                    "application/json");
    return;
  }

  auto entries_or = core::LoadProposalQueue(proposals_dir);
  if (!entries_or.ok()) {
    res.status = 500;
    res.set_content(
        json({{"error", std::string(entries_or.status().message())}}).dump(),
        "application/json");
    return;
  }

  const core::ProposalQueueEntry* found = nullptr;
  for (const auto& entry : *entries_or) {
    if (entry.kind == kind && entry.id == id) {
      found = &entry;
      break;
    }
  }
  if (!found) {
    res.status = 404;
    res.set_content(json({{"error", "Proposal not found"}}).dump(),
                    "application/json");
    return;
  }

  const auto ledger = LoadProposalFeedbackLedger(proposals_dir);
  auto bucket_it = ledger.find(ProposalBucketKey(found->kind, found->id));
  const ProposalLedgerBucket* bucket =
      bucket_it != ledger.end() ? &bucket_it->second : nullptr;

  const auto previews = CollectProposalPreviews(*found, proposals_dir);
  json previews_json = json::array();
  for (size_t i = 0; i < previews.size(); ++i) {
    int width = 0;
    int height = 0;
    if (auto raw = ReadBoundedFile(previews[i].image, kProposalImageLimit);
        raw && core::ComputeSourceArtifactSha256(*raw) == previews[i].sha256) {
      std::vector<uint8_t> bytes(raw->begin(), raw->end());
      if (!::yaze::util::ReadPngHeaderSize(bytes, width, height)) {
        width = 0;
        height = 0;
      }
    }
    previews_json.push_back({
        {"index", static_cast<int>(i)},
        {"label", previews[i].label},
        {"sha256", previews[i].sha256},
        {"width", width},
        {"height", height},
        {"url", absl::StrFormat("/api/v1/proposals/%s/%s/previews/%zu",
                                found->kind, found->id, i)},
    });
  }

  json response = ProposalSummaryToJson(*found, previews.size(), bucket);
  response["previews"] = std::move(previews_json);
  response["feedback"] = bucket ? json(bucket->entries) : json::array();
  res.status = 200;
  res.set_content(response.dump(), "application/json");
}

void HandleProposalPreview(const httplib::Request& req, httplib::Response& res,
                           const std::string& project_path) {
  ApplyCorsHeaders(res);

  if (req.matches.size() < 4) {
    res.status = 400;
    res.set_content(json({{"error", "Missing proposal preview route"}}).dump(),
                    "application/json");
    return;
  }
  const std::string kind = req.matches[1].str();
  const std::string id = req.matches[2].str();
  const std::string idx_text = req.matches[3].str();
  size_t index = 0;
  try {
    size_t pos = 0;
    long parsed = std::stol(idx_text, &pos, 10);
    if (idx_text.empty() || pos != idx_text.size() || parsed < 0) {
      throw std::invalid_argument("invalid preview index");
    }
    index = static_cast<size_t>(parsed);
  } catch (...) {
    res.status = 404;
    res.set_content(json({{"error", "Preview not found"}}).dump(),
                    "application/json");
    return;
  }

  const auto proposals_dir = ResolveProposalsDirectory(project_path);
  if (proposals_dir.empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Project path not configured"}}).dump(),
                    "application/json");
    return;
  }

  auto entries_or = core::LoadProposalQueue(proposals_dir);
  if (!entries_or.ok()) {
    res.status = 500;
    res.set_content(
        json({{"error", std::string(entries_or.status().message())}}).dump(),
        "application/json");
    return;
  }

  const core::ProposalQueueEntry* found = nullptr;
  for (const auto& entry : *entries_or) {
    if (entry.kind == kind && entry.id == id) {
      found = &entry;
      break;
    }
  }
  if (!found) {
    res.status = 404;
    res.set_content(json({{"error", "Proposal not found"}}).dump(),
                    "application/json");
    return;
  }

  const auto previews = CollectProposalPreviews(*found, proposals_dir);
  if (index >= previews.size()) {
    res.status = 404;
    res.set_content(json({{"error", "Preview index not found"}}).dump(),
                    "application/json");
    return;
  }

  auto raw = ReadBoundedFile(previews[index].image, kProposalImageLimit);
  if (!raw ||
      core::ComputeSourceArtifactSha256(*raw) != previews[index].sha256) {
    res.status = 404;
    res.set_content(
        json({{"error", "Preview artwork missing or changed"}}).dump(),
        "application/json");
    return;
  }

  res.status = 200;
  res.set_content(*raw, "image/png");
}

void HandleProposalStateUpdate(const httplib::Request& req,
                               httplib::Response& res,
                               const std::string& project_path) {
  ApplyCorsHeaders(res);

  if (req.matches.size() < 3) {
    res.status = 400;
    res.set_content(json({{"error", "Missing proposal kind or id"}}).dump(),
                    "application/json");
    return;
  }
  const std::string kind = req.matches[1].str();
  const std::string id = req.matches[2].str();

  const json body = json::parse(req.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    res.status = 400;
    res.set_content(json({{"error", "Invalid JSON body"}}).dump(),
                    "application/json");
    return;
  }
  if (!body.contains("state") || !body["state"].is_string()) {
    res.status = 400;
    res.set_content(json({{"error", "Missing required field: state"}}).dump(),
                    "application/json");
    return;
  }
  const std::string state_name = body["state"].get<std::string>();
  if (state_name == "applied" || state_name == "landed") {
    res.status = 403;
    res.set_content(json({{"error",
                           "Remote gateway cannot mark proposals as applied or "
                           "landed; use Yaze desktop"}})
                        .dump(),
                    "application/json");
    return;
  }
  auto parsed_state = core::ParseProposalQueueState(state_name);
  if (!parsed_state.ok()) {
    RespondStatusError(res, parsed_state.status());
    return;
  }

  std::string expected_sha256;
  if (auto it = body.find("expected_revision_sha256");
      it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(
          json({{"error", "\"expected_revision_sha256\" must be a string"}})
              .dump(),
          "application/json");
      return;
    }
    expected_sha256 = it->get<std::string>();
  }

  const auto proposals_dir = ResolveProposalsDirectory(project_path);
  if (proposals_dir.empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Project path not configured"}}).dump(),
                    "application/json");
    return;
  }

  auto updated_or = core::SetProposalQueueState(proposals_dir, kind, id,
                                                *parsed_state, expected_sha256);
  if (!updated_or.ok()) {
    RespondStatusError(res, updated_or.status());
    return;
  }

  const auto ledger = LoadProposalFeedbackLedger(proposals_dir);
  auto bucket_it =
      ledger.find(ProposalBucketKey(updated_or->kind, updated_or->id));
  const auto previews = CollectProposalPreviews(*updated_or, proposals_dir);
  res.status = 200;
  res.set_content(ProposalSummaryToJson(
                      *updated_or, previews.size(),
                      bucket_it != ledger.end() ? &bucket_it->second : nullptr)
                      .dump(),
                  "application/json");
}

void HandleProposalFeedback(const httplib::Request& req, httplib::Response& res,
                            const std::string& project_path,
                            const std::string& rom_path) {
  namespace fs = std::filesystem;
  ApplyCorsHeaders(res);

  if (req.matches.size() < 3) {
    res.status = 400;
    res.set_content(json({{"error", "Missing proposal kind or id"}}).dump(),
                    "application/json");
    return;
  }
  const std::string kind = req.matches[1].str();
  const std::string id = req.matches[2].str();

  const json body = json::parse(req.body, nullptr, false);
  if (body.is_discarded() || !body.is_object()) {
    res.status = 400;
    res.set_content(json({{"error", "Invalid JSON body"}}).dump(),
                    "application/json");
    return;
  }

  if (!body.contains("decision") || !body["decision"].is_string()) {
    res.status = 400;
    res.set_content(
        json({{"error", "Missing required field: decision"}}).dump(),
        "application/json");
    return;
  }
  const std::string decision = body["decision"].get<std::string>();
  if (decision != "approve" && decision != "needs_changes" &&
      decision != "comment") {
    res.status = 400;
    res.set_content(
        json({{"error", "decision must be approve, needs_changes, or comment"}})
            .dump(),
        "application/json");
    return;
  }

  std::string author = "remote";
  if (auto it = body.find("author"); it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(json({{"error", "\"author\" must be a string"}}).dump(),
                      "application/json");
      return;
    }
    if (!it->get<std::string>().empty()) {
      author = it->get<std::string>();
    }
  }

  std::string comment;
  if (auto it = body.find("comment"); it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(json({{"error", "\"comment\" must be a string"}}).dump(),
                      "application/json");
      return;
    }
    comment = it->get<std::string>();
  }

  std::string req_rev_sha256;
  if (auto it = body.find("revision_sha256");
      it != body.end() && !it->is_null()) {
    if (!it->is_string()) {
      res.status = 400;
      res.set_content(
          json({{"error", "\"revision_sha256\" must be a string"}}).dump(),
          "application/json");
      return;
    }
    req_rev_sha256 = it->get<std::string>();
  }

  json shapes_json = json::array();
  if (auto it = body.find("shapes"); it != body.end() && !it->is_null()) {
    if (!it->is_array()) {
      res.status = 400;
      res.set_content(json({{"error", "\"shapes\" must be an array"}}).dump(),
                      "application/json");
      return;
    }
    shapes_json = *it;
  }

  const auto proposals_dir = ResolveProposalsDirectory(project_path);
  if (proposals_dir.empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Project path not configured"}}).dump(),
                    "application/json");
    return;
  }

  auto entries_or = core::LoadProposalQueue(proposals_dir);
  if (!entries_or.ok()) {
    res.status = 500;
    res.set_content(
        json({{"error", std::string(entries_or.status().message())}}).dump(),
        "application/json");
    return;
  }

  const core::ProposalQueueEntry* found = nullptr;
  for (const auto& entry : *entries_or) {
    if (entry.kind == kind && entry.id == id) {
      found = &entry;
      break;
    }
  }
  if (!found) {
    res.status = 404;
    res.set_content(json({{"error", "Proposal not found"}}).dump(),
                    "application/json");
    return;
  }

  if (!req_rev_sha256.empty() && req_rev_sha256 != found->revision_sha256) {
    res.status = 409;
    res.set_content(
        json({{"error", "Proposal revision SHA-256 mismatch"}}).dump(),
        "application/json");
    return;
  }
  const std::string effective_sha = found->revision_sha256;

  const fs::path abs_ledger =
      fs::absolute(proposals_dir / "feedback-ledger.jsonl");
  std::error_code ec;
  fs::create_directories(abs_ledger.parent_path(), ec);
  if (ec) {
    res.status = 500;
    res.set_content(
        json({{"error", "Cannot create proposals directory: " + ec.message()}})
            .dump(),
        "application/json");
    return;
  }

  const std::string at_utc = core::AnnotationTimestampNow();
  std::string feedback_id;
  {
    auto lock = core::AcquireSourceArtifactPublicationLock(
        {abs_ledger}, {"proposal feedback", "feedback ledger"});
    if (!lock.ok()) {
      RespondStatusError(res, lock.status());
      return;
    }

    std::string existing_raw;
    if (auto raw = ReadBoundedFile(abs_ledger, kProposalJsonLimit)) {
      existing_raw = *raw;
    }
    size_t line_count = 0;
    for (char c : existing_raw) {
      if (c == '\n')
        ++line_count;
    }
    if (!existing_raw.empty() && existing_raw.back() != '\n') {
      existing_raw.push_back('\n');
      ++line_count;
    }

    std::string stamp = at_utc;
    std::erase_if(stamp, [](char c) { return c == '-' || c == ':'; });
    feedback_id = absl::StrFormat("fb-%s-%zu", stamp, line_count + 1);

    json ledger_row = {
        {"feedback_id", feedback_id}, {"kind", found->kind},
        {"proposal_id", found->id},   {"at", at_utc},
        {"author", author},           {"decision", decision},
        {"comment", comment},         {"revision_sha256", effective_sha},
    };
    if (!shapes_json.empty()) {
      ledger_row["shapes"] = shapes_json;
    }

    const std::string next_raw = existing_raw + ledger_row.dump() + "\n";
    auto write_status = project::WriteProjectFileAtomically(
        abs_ledger.string(), next_raw, /*replace_existing=*/true);
    if (!write_status.ok()) {
      RespondStatusError(res, write_status);
      return;
    }
  }

  if (found->kind == "overworld") {
    WriteNativeOverworldProposalSidecar(*found, decision, comment, rom_path,
                                        at_utc);
  } else if (found->kind == "dungeon") {
    WriteNativeDungeonProposalSidecar(*found, decision, comment, shapes_json);
  }

  json created = {
      {"id", feedback_id},  {"at", at_utc},
      {"author", author},   {"decision", decision},
      {"comment", comment}, {"revision_sha256", effective_sha},
  };
  if (!shapes_json.empty()) {
    created["shapes"] = shapes_json;
  }
  res.status = 201;
  res.set_content(created.dump(), "application/json");
}

// ---------------------------------------------------------------------------
// Loopback Planning Board Reverse Proxy
// ---------------------------------------------------------------------------

namespace {

bool ParseHttpProxyTarget(const std::string& target_base_url,
                          std::string* out_host, int* out_port,
                          std::string* out_base_path,
                          std::string* out_host_header) {
  std::string_view rest(target_base_url);
  rest = absl::StripAsciiWhitespace(rest);
  if (!absl::ConsumePrefix(&rest, "http://"))
    return false;
  while (!rest.empty() && rest.back() == '/')
    rest.remove_suffix(1);
  if (rest.empty())
    return false;

  std::string_view authority = rest;
  std::string base_path;
  if (auto slash = rest.find('/'); slash != std::string_view::npos) {
    authority = rest.substr(0, slash);
    base_path = std::string(rest.substr(slash));
    while (!base_path.empty() && base_path.back() == '/')
      base_path.pop_back();
  }
  if (authority.empty())
    return false;

  std::string host;
  int port = 80;
  if (authority.front() == '[') {
    auto close = authority.find(']');
    if (close == std::string_view::npos)
      return false;
    host = std::string(authority.substr(1, close - 1));
    std::string_view suffix = authority.substr(close + 1);
    if (!suffix.empty()) {
      if (suffix.front() != ':')
        return false;
      try {
        size_t pos = 0;
        port = std::stoi(std::string(suffix.substr(1)), &pos, 10);
        if (pos == 0 || pos != suffix.size() - 1)
          return false;
      } catch (...) {
        return false;
      }
    }
  } else if (auto colon = authority.rfind(':');
             colon != std::string_view::npos) {
    host = std::string(authority.substr(0, colon));
    std::string_view port_str = authority.substr(colon + 1);
    if (port_str.empty())
      return false;
    try {
      size_t pos = 0;
      port = std::stoi(std::string(port_str), &pos, 10);
      if (pos != port_str.size())
        return false;
    } catch (...) {
      return false;
    }
  } else {
    host = std::string(authority);
  }

  if (host.empty() || port <= 0 || port > 65535)
    return false;
  *out_host = std::move(host);
  *out_port = port;
  *out_base_path = std::move(base_path);
  *out_host_header = std::string(authority);
  return true;
}

bool IsProxySkippedRequestHeader(std::string_view name) {
  return absl::EqualsIgnoreCase(name, "Host") ||
         absl::EqualsIgnoreCase(name, "Origin") ||
         absl::EqualsIgnoreCase(name, "Authorization") ||
         absl::EqualsIgnoreCase(name, "Connection") ||
         absl::EqualsIgnoreCase(name, "Content-Length") ||
         absl::EqualsIgnoreCase(name, "Transfer-Encoding");
}

bool IsProxySkippedResponseHeader(std::string_view name) {
  return absl::EqualsIgnoreCase(name, "Connection") ||
         absl::EqualsIgnoreCase(name, "Content-Length") ||
         absl::EqualsIgnoreCase(name, "Content-Type") ||
         absl::EqualsIgnoreCase(name, "Transfer-Encoding") ||
         absl::StartsWithIgnoreCase(name, "Access-Control-");
}

}  // namespace

void HandleBoardProxy(const httplib::Request& req, httplib::Response& res,
                      const std::string& target_base_url) {
  ApplyCorsHeaders(res);

  if (absl::StripAsciiWhitespace(target_base_url).empty()) {
    res.status = 503;
    res.set_content(json({{"error", "Board proxy not configured"}}).dump(),
                    "application/json");
    return;
  }

  std::string host;
  int port = 80;
  std::string base_path;
  std::string host_header;
  if (!ParseHttpProxyTarget(target_base_url, &host, &port, &base_path,
                            &host_header)) {
    res.status = 503;
    res.set_content(json({{"error", "Invalid board proxy target URL"}}).dump(),
                    "application/json");
    return;
  }

  std::string upstream_path = base_path;
  upstream_path.push_back('/');
  if (req.matches.size() > 1 && req.matches[1].matched) {
    upstream_path += req.matches[1].str();
  }
  if (auto qpos = req.target.find('?'); qpos != std::string::npos) {
    upstream_path += req.target.substr(qpos);
  }

  httplib::Headers hdrs;
  for (const auto& [key, val] : req.headers) {
    if (!IsProxySkippedRequestHeader(key)) {
      hdrs.emplace(key, val);
    }
  }
  hdrs.emplace("Host", host_header);

  httplib::Client cli(host, port);
  cli.set_connection_timeout(2, 0);
  cli.set_read_timeout(15, 0);

  std::string content_type = req.get_header_value("Content-Type");
  if (content_type.empty() && !req.body.empty()) {
    content_type = "application/json";
  }

  httplib::Result upstream_res;
  if (req.method == "GET") {
    upstream_res = cli.Get(upstream_path, hdrs);
  } else if (req.method == "POST") {
    upstream_res = cli.Post(upstream_path, hdrs, req.body, content_type);
  } else if (req.method == "PUT") {
    upstream_res = cli.Put(upstream_path, hdrs, req.body, content_type);
  } else if (req.method == "PATCH") {
    upstream_res = cli.Patch(upstream_path, hdrs, req.body, content_type);
  } else if (req.method == "DELETE") {
    upstream_res = cli.Delete(upstream_path, hdrs, req.body, content_type);
  } else if (req.method == "HEAD") {
    upstream_res = cli.Head(upstream_path, hdrs);
  } else {
    res.status = 405;
    res.set_content(json({{"error", "Method not allowed"}}).dump(),
                    "application/json");
    return;
  }

  if (!upstream_res) {
    res.status = 502;
    res.set_content(json({{"error", "Board upstream unavailable"},
                          {"detail", httplib::to_string(upstream_res.error())}})
                        .dump(),
                    "application/json");
    return;
  }

  for (const auto& [key, val] : upstream_res->headers) {
    if (!IsProxySkippedResponseHeader(key)) {
      res.set_header(key, val);
    }
  }
  res.status = upstream_res->status;
  std::string resp_ct = upstream_res->get_header_value("Content-Type");
  if (resp_ct.empty()) {
    resp_ct = "application/octet-stream";
  }
  res.set_content(upstream_res->body, resp_ct);
}

}  // namespace api
}  // namespace cli
}  // namespace yaze
