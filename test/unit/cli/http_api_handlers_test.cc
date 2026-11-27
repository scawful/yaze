#include "cli/service/api/api_handlers.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "app/emu/debug/symbol_provider.h"
#include "app/service/editor_control_queue.h"
#include "app/service/render_service.h"
#include "cli/service/api/http_server.h"
#include "core/canvas_annotation.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"
#include "httplib.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#ifdef ERROR
#undef ERROR
#endif
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/build_identity.h"
#include "util/indexed_png.h"
#include "util/rom_hash.h"

namespace yaze::cli::api {
namespace {

using json = nlohmann::json;

TEST(HttpApiHandlersTest, HealthReturnsOk) {
  httplib::Request req;
  httplib::Response res;

  HandleHealth(req, res);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["version"], "1.0");
  EXPECT_EQ(body["service"], "z3ed");
  EXPECT_TRUE(body.contains("rom_sha1"));
  EXPECT_EQ(body["auth_required"], false);
  EXPECT_EQ(body["board_proxy"], false);
  EXPECT_TRUE(body["capabilities"].is_array());
}

TEST(HttpApiHandlersTest, HealthSetsCorsHeaders) {
  httplib::Request req;
  httplib::Response res;

  HandleHealth(req, res);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
  auto methods_it = res.headers.find("Access-Control-Allow-Methods");
  ASSERT_NE(methods_it, res.headers.end());
  EXPECT_NE(methods_it->second.find("PATCH"), std::string::npos);
  EXPECT_NE(methods_it->second.find("DELETE"), std::string::npos);
  auto headers_it = res.headers.find("Access-Control-Allow-Headers");
  ASSERT_NE(headers_it, res.headers.end());
  EXPECT_NE(headers_it->second.find("Authorization"), std::string::npos);
}

TEST(HttpApiHandlersTest, CorsPreflightReturnsNoContent) {
  httplib::Request req;
  httplib::Response res;

  HandleCorsPreflight(req, res);

  EXPECT_EQ(res.status, 204);
  auto it = res.headers.find("Access-Control-Allow-Origin");
  EXPECT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

TEST(HttpApiHandlersTest, ListModelsReturnsDiscoveredBackends) {
  httplib::Request req;
  httplib::Response res;

  HandleListModels(req, res);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body["models"].is_array());
  EXPECT_TRUE(body["backends"].is_array());
  EXPECT_GE(body["backends"].size(), 8);
  EXPECT_EQ(body["count"], body["models"].size());
  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

TEST(HttpApiHandlersTest, GetSymbolsReturns503WithoutProvider) {
  httplib::Request req;
  httplib::Response res;

  HandleGetSymbols(req, res, nullptr);

  EXPECT_EQ(res.status, 503);
  auto cors_it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(cors_it, res.headers.end());
  EXPECT_EQ(cors_it->second, "*");
  auto body = json::parse(res.body);
  EXPECT_TRUE(body["error"].is_string());
}

TEST(HttpApiHandlersTest, GetSymbolsReturnsJsonWhenAcceptHeaderSet) {
  yaze::emu::debug::SymbolProvider symbols;
  symbols.AddSymbol({"TestSymbol", 0x008000});
  httplib::Request req;
  req.headers.emplace("Accept", "application/json");
  httplib::Response res;

  HandleGetSymbols(req, res, &symbols);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["format"], "mesen");
  const std::string exported = body["symbols"].get<std::string>();
  EXPECT_NE(exported.find("TestSymbol"), std::string::npos);
}

TEST(HttpApiHandlersTest, GetSymbolsReturnsJsonWhenAcceptHeaderIncludesJson) {
  yaze::emu::debug::SymbolProvider symbols;
  symbols.AddSymbol({"TestSymbol", 0x008000});
  httplib::Request req;
  req.headers.emplace("Accept", "application/json, text/plain");
  httplib::Response res;

  HandleGetSymbols(req, res, &symbols);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["format"], "mesen");
  const std::string exported = body["symbols"].get<std::string>();
  EXPECT_NE(exported.find("TestSymbol"), std::string::npos);
}

TEST(HttpApiHandlersTest, GetSymbolsUsesRequestedFormat) {
  yaze::emu::debug::SymbolProvider symbols;
  symbols.AddSymbol({"TestSymbol", 0x008000});
  httplib::Request req;
  req.params.emplace("format", "asar");
  req.headers.emplace("Accept", "application/json");
  httplib::Response res;

  HandleGetSymbols(req, res, &symbols);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["format"], "asar");
}

TEST(HttpApiHandlersTest, GetSymbolsReturns400ForInvalidFormat) {
  yaze::emu::debug::SymbolProvider symbols;
  symbols.AddSymbol({"TestSymbol", 0x008000});
  httplib::Request req;
  req.params.emplace("format", "bogus");
  httplib::Response res;

  HandleGetSymbols(req, res, &symbols);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
  EXPECT_EQ(body["format"], "bogus");
  EXPECT_TRUE(body["supported"].is_array());
  bool has_mesen = false;
  for (const auto& entry : body["supported"]) {
    if (entry == "mesen") {
      has_mesen = true;
      break;
    }
  }
  EXPECT_TRUE(has_mesen);
}

TEST(HttpApiHandlersTest, GetSymbolsReturnsPlainTextByDefault) {
  yaze::emu::debug::SymbolProvider symbols;
  symbols.AddSymbol({"TestSymbol", 0x008000});
  httplib::Request req;
  httplib::Response res;

  HandleGetSymbols(req, res, &symbols);

  EXPECT_EQ(res.status, 200);
  EXPECT_NE(res.body.find("TestSymbol"), std::string::npos);
  auto it = res.headers.find("Content-Type");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "text/plain");
}

TEST(HttpApiHandlersTest, NavigateReturnsOkForValidPayload) {
  httplib::Request req;
  req.body = R"({"address":4660,"source":"test"})";
  httplib::Response res;

  HandleNavigate(req, res);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["address"], 4660);
}

TEST(HttpApiHandlersTest, NavigateReturns400ForInvalidJson) {
  httplib::Request req;
  req.body = "not-json";
  httplib::Response res;

  HandleNavigate(req, res);

  EXPECT_EQ(res.status, 400);
  auto cors_it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(cors_it, res.headers.end());
  EXPECT_EQ(cors_it->second, "*");
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST(HttpApiHandlersTest, BreakpointHitReturnsOkForValidPayload) {
  httplib::Request req;
  req.body = R"({"address":4660,"source":"test","cpu_state":{"a":1}})";
  httplib::Response res;

  HandleBreakpointHit(req, res);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["address"], 4660);
}

TEST(HttpApiHandlersTest, BreakpointHitReturns400ForInvalidJson) {
  httplib::Request req;
  req.body = "{";
  httplib::Response res;

  HandleBreakpointHit(req, res);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST(HttpApiHandlersTest, StateUpdateReturnsOkForValidPayload) {
  httplib::Request req;
  req.body = R"({"source":"test","state":{"status":"ok"}})";
  httplib::Response res;

  HandleStateUpdate(req, res);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
}

TEST(HttpApiHandlersTest, StateUpdateReturns400ForInvalidJson) {
  httplib::Request req;
  req.body = "{";
  httplib::Response res;

  HandleStateUpdate(req, res);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST(HttpApiHandlersTest, WindowShowReturns501WhenUnavailable) {
  httplib::Request req;
  httplib::Response res;

  HandleWindowShow(req, res, {});

  EXPECT_EQ(res.status, 501);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "error");
  EXPECT_EQ(body["message"], "window control unavailable");
}

TEST(HttpApiHandlersTest, WindowShowReturnsOkWhenActionSucceeds) {
  httplib::Request req;
  httplib::Response res;

  HandleWindowShow(req, res, []() { return true; });

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["window"], "shown");
}

TEST(HttpApiHandlersTest, WindowShowReturns500WhenActionFails) {
  httplib::Request req;
  httplib::Response res;

  HandleWindowShow(req, res, []() { return false; });

  EXPECT_EQ(res.status, 500);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "error");
  EXPECT_EQ(body["message"], "window action failed");
}

TEST(HttpApiHandlersTest, WindowHideReturns501WhenUnavailable) {
  httplib::Request req;
  httplib::Response res;

  HandleWindowHide(req, res, {});

  EXPECT_EQ(res.status, 501);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "error");
  EXPECT_EQ(body["message"], "window control unavailable");
}

TEST(HttpApiHandlersTest, WindowHideReturnsOkWhenActionSucceeds) {
  httplib::Request req;
  httplib::Response res;

  HandleWindowHide(req, res, []() { return true; });

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["window"], "hidden");
}

TEST(HttpApiHandlersTest, WindowHideReturns500WhenActionFails) {
  httplib::Request req;
  httplib::Response res;

  HandleWindowHide(req, res, []() { return false; });

  EXPECT_EQ(res.status, 500);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "error");
  EXPECT_EQ(body["message"], "window action failed");
}

TEST(HttpApiHandlersTest, DungeonRenderRejectsInvalidScaleBeforeRendering) {
  app::service::RenderService service(nullptr, nullptr);
  for (const char* scale : {"", "bogus", "1junk", "nan", "inf", "-inf", "1e100",
                            "0", "-1", "0.249", "8.001"}) {
    SCOPED_TRACE(scale);
    httplib::Request req;
    req.params.emplace("room", "0");
    req.params.emplace("scale", scale);
    httplib::Response res;
    HandleRenderDungeon(req, res, &service);
    EXPECT_EQ(res.status, 400);
    EXPECT_EQ(res.get_header_value("Content-Type"), "application/json");
    const auto body = json::parse(res.body);
    EXPECT_TRUE(body.contains("error"));
  }
}

TEST(HttpApiHandlersTest, DungeonRenderValidScalePreservesUnavailableRomError) {
  app::service::RenderService service(nullptr, nullptr);
  for (const char* scale : {"0.25", "1", "8"}) {
    httplib::Request req;
    req.params.emplace("room", "0");
    req.params.emplace("scale", scale);
    httplib::Response res;
    HandleRenderDungeon(req, res, &service);
    EXPECT_EQ(res.status, 503);
    EXPECT_EQ(json::parse(res.body)["error"], "ROM not loaded");
  }
}

TEST(EditorControlHttpTest, RejectsNonlocalBrowserAndMissingClientHeader) {
  int calls = 0;
  auto action = [&](const std::string&) -> absl::StatusOr<std::string> {
    ++calls;
    return std::string(R"({"status":"ok"})");
  };
  for (int variant = 0; variant < 3; ++variant) {
    httplib::Request req;
    req.remote_addr = variant == 0 ? "192.168.1.50" : "127.0.0.1";
    if (variant != 2)
      req.headers.emplace("X-Yaze-Control", "1");
    if (variant == 1)
      req.headers.emplace("Origin", "https://example.test");
    httplib::Response res;
    HandleEditorControl(req, res, action);
    EXPECT_EQ(res.status, 403);
    EXPECT_FALSE(res.has_header("Access-Control-Allow-Origin"));
  }
  EXPECT_EQ(calls, 0);
}

TEST(EditorControlHttpTest, ReturnsCompletedGuardFailureWithActualState) {
  httplib::Request req;
  req.remote_addr = "127.0.0.1";
  req.headers.emplace("X-Yaze-Control", "1");
  req.body = R"({"command":"project.open","path":"/new.yaze"})";
  httplib::Response res;
  HandleEditorControl(
      req, res, [](const std::string&) -> absl::StatusOr<std::string> {
        return std::string(
            R"({"status":"error","http_status":409,"state":{"project_path":"/old.yaze","unsaved":true}})");
      });
  EXPECT_EQ(res.status, 409);
  EXPECT_EQ(json::parse(res.body)["state"]["project_path"], "/old.yaze");
  EXPECT_FALSE(res.has_header("Access-Control-Allow-Origin"));
}

TEST(EditorControlHttpTest, RejectsOversizeBeforeDispatch) {
  httplib::Request req;
  req.remote_addr = "127.0.0.1";
  req.headers.emplace("X-Yaze-Control", "1");
  req.body.assign(16385, 'x');
  httplib::Response res;
  bool called = false;
  HandleEditorControl(req, res,
                      [&](const std::string&) -> absl::StatusOr<std::string> {
                        called = true;
                        return std::string("{}");
                      });
  EXPECT_EQ(res.status, 413);
  EXPECT_FALSE(called);
}

TEST(EditorControlQueueTest, CancelledCommandNeverRunsOnLaterFrame) {
  app::EditorControlQueue queue;
  auto result = queue.Submit("project.open", std::chrono::milliseconds(0));
  ASSERT_FALSE(result.ok());
  EXPECT_TRUE(absl::IsDeadlineExceeded(result.status()));
  bool called = false;
  queue.ProcessOne([&](const std::string&) {
    called = true;
    return "done";
  });
  EXPECT_FALSE(called);
  EXPECT_FALSE(queue.pending());
}

TEST(EditorControlQueueTest, WorkerGetsCompletedMainThreadResult) {
  app::EditorControlQueue queue;
  auto result =
      std::async(std::launch::async, [&] { return queue.Submit("status"); });
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!queue.pending() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(queue.pending());
  const auto caller = std::this_thread::get_id();
  queue.ProcessOne([&](const std::string& request) {
    EXPECT_EQ(std::this_thread::get_id(), caller);
    EXPECT_EQ(request, "status");
    return "loaded identity";
  });
  const auto response = result.get();
  ASSERT_TRUE(response.ok());
  EXPECT_EQ(*response, "loaded identity");
}

struct ScopedTempGatewayDir {
  std::filesystem::path root;
  explicit ScopedTempGatewayDir(const char* prefix) {
    root = std::filesystem::temp_directory_path() /
           (std::string(prefix) +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    std::error_code ec;
    root = std::filesystem::canonical(root, ec);
  }
  ~ScopedTempGatewayDir() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
};

void WriteGatewayTestFile(const std::filesystem::path& path,
                          const std::string& bytes) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string ReadGatewayTestFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

TEST(HttpApiHandlersTest, BearerAuthProtectsGatewayAndExemptsHealthAndControl) {
  ScopedTempGatewayDir tmp("yaze_gw_auth_");
  const auto token_path = tmp.root / "remote-api.token";
  auto created_token = LoadOrCreateAuthToken(token_path.string());
  ASSERT_TRUE(created_token.ok()) << created_token.status().message();
  EXPECT_GE(created_token->size(), 32u);
  auto reloaded_token = LoadOrCreateAuthToken(token_path.string());
  ASSERT_TRUE(reloaded_token.ok());
  EXPECT_EQ(*reloaded_token, *created_token);

  HttpServer server;
  server.SetServiceName("yaze-desktop");
  server.SetVersion("0.9.9-test");
  server.SetRemoteApiEnabled(true);
  ASSERT_TRUE(server.LoadOrGenerateAuthToken(token_path.string()).ok());
  server.SetBoardProxyUrl("http://127.0.0.1:59999");
  server.SetProjectPathSource([p = tmp.root.string()] { return p; });
  server.SetRomInfoSource([] {
    return HttpServer::RomInfo{"Oracle",
                               "deadbeef00000000000000000000000000000001"};
  });
  server.SetEditorControl(
      [](const std::string&) -> absl::StatusOr<std::string> {
        return std::string(R"({"status":"ok","http_status":200})");
      });
  ASSERT_TRUE(server.Start(0, /*loopback_only=*/true).ok());

  httplib::Client cli("127.0.0.1", server.port());

  // 1. Health is unauthenticated and returns LOCKED WIRE CONTRACT v1 fields.
  auto health = cli.Get("/api/v1/health");
  ASSERT_TRUE(health);
  EXPECT_EQ(health->status, 200);
  auto hjson = json::parse(health->body);
  EXPECT_EQ(hjson["status"], "ok");
  EXPECT_EQ(hjson["version"], "0.9.9-test");
  EXPECT_EQ(hjson["service"], "yaze-desktop");
  EXPECT_EQ(hjson["rom_sha1"], "deadbeef00000000000000000000000000000001");
  EXPECT_EQ(hjson["auth_required"], true);
  EXPECT_EQ(hjson["board_proxy"], true);
  EXPECT_TRUE(hjson["capabilities"].is_array());

  // 2. Unauthenticated or wrong Bearer token returns 401.
  auto unauth = cli.Get("/api/v1/proposals");
  ASSERT_TRUE(unauth);
  EXPECT_EQ(unauth->status, 401);
  EXPECT_EQ(json::parse(unauth->body)["error"], "unauthorized");

  auto wrong =
      cli.Get("/api/v1/proposals", {{"Authorization", "Bearer wrong"}});
  ASSERT_TRUE(wrong);
  EXPECT_EQ(wrong->status, 401);

  // 3. OPTIONS CORS preflight succeeds without auth.
  auto preflight = cli.Options("/api/v1/proposals");
  ASSERT_TRUE(preflight);
  EXPECT_EQ(preflight->status, 204);

  // 4. Loopback editor control succeeds without Bearer token.
  httplib::Headers ctrl_hdrs{{"X-Yaze-Control", "1"}};
  auto ctrl = cli.Post("/api/v1/editor/control", ctrl_hdrs,
                       R"({"command":"status"})", "application/json");
  ASSERT_TRUE(ctrl);
  EXPECT_EQ(ctrl->status, 200);

  auto schema = cli.Get("/api/v1/editor/control/schema");
  ASSERT_TRUE(schema);
  EXPECT_EQ(schema->status, 200);
  auto schema_json = json::parse(schema->body);
  EXPECT_EQ(schema_json["protocol"], "yaze-editor-control/v1");
  ASSERT_TRUE(schema_json["commands"].is_array());
  bool schema_has_status = false;
  for (const auto& name : schema_json["commands"]) {
    schema_has_status = schema_has_status || name == "status";
    EXPECT_EQ(name.get<std::string>().find("rom-"), std::string::npos);
  }
  EXPECT_TRUE(schema_has_status);
  EXPECT_EQ(schema_json["viewport_commands"][0], "workspace.view.open");

  // 5. Valid Bearer token grants access.
  httplib::Headers auth_hdrs{{"Authorization", "Bearer " + *created_token}};
  auto authed = cli.Get("/api/v1/proposals", auth_hdrs);
  ASSERT_TRUE(authed);
  EXPECT_EQ(authed->status, 200);

  server.Stop();
}

TEST(HttpApiHandlersTest, ProposalsCrudPreviewsAndFeedbackLedgerRoundTrip) {
  ScopedTempGatewayDir tmp("yaze_gw_prop_");
  const auto proposals_dir = tmp.root / ".workspace" / "proposals";
  std::filesystem::create_directories(proposals_dir);

  const auto ow_packet = tmp.root / "packets" / "ow-fix.json";
  const std::string ow_body =
      json({
               {"schema", "yaze.overworld_live_proposal.v1"},
               {"id", "ow-fix"},
               {"map_id", 16},
               {"title", "Fix coastline bridge"},
               {"author", "agent"},
               {"cells", json::array({{{"x", 4},
                                       {"y", 5},
                                       {"expected", 0x10},
                                       {"proposed", 0x12}}})},
           })
          .dump();
  WriteGatewayTestFile(ow_packet, ow_body);
  auto offered = core::OfferProposalToQueue(proposals_dir, ow_packet);
  ASSERT_TRUE(offered.ok()) << offered.status().message();

  const auto dungeon_packet = tmp.root / "packets" / "dung-fix.json";
  const std::string dungeon_body =
      json({
               {"format", "yaze-dungeon-proposal-overlay"},
               {"version", 1},
               {"id", "dung-fix"},
               {"title", "Adjust switch"},
               {"rooms", {0x135}},
               {"layers", json::array()},
           })
          .dump();
  WriteGatewayTestFile(dungeon_packet, dungeon_body);
  auto offered_dung = core::OfferProposalToQueue(proposals_dir, dungeon_packet);
  ASSERT_TRUE(offered_dung.ok()) << offered_dung.status().message();

  // Attach a valid 4x4 PNG preview to the overworld proposal revision.
  std::vector<uint8_t> rgba(4 * 4 * 4, 0x88);
  auto png_or = ::yaze::util::EncodeRgbaPng(4, 4, rgba);
  ASSERT_TRUE(png_or.ok());
  std::string png_str(png_or->begin(), png_or->end());
  const std::string png_sha = core::ComputeSourceArtifactSha256(png_str);
  const auto preview_png = proposals_dir / "previews" / "ow-preview-0.png";
  WriteGatewayTestFile(preview_png, png_str);
  WriteGatewayTestFile(
      proposals_dir / "previews" / (offered->revision_sha256 + ".json"),
      json({
               {"schema", "yaze.proposal-preview.v1"},
               {"revision_sha256", offered->revision_sha256},
               {"images", json::array({{{"file", "ow-preview-0.png"},
                                        {"label", "Coastline"},
                                        {"sha256", png_sha}}})},
           })
          .dump());

  HttpServer server;
  server.SetRemoteApiEnabled(true);
  server.SetAuthToken("prop-token");
  server.SetProjectPathSource([p = tmp.root.string()] { return p; });
  ASSERT_TRUE(server.Start(0, /*loopback_only=*/true).ok());

  httplib::Client cli("127.0.0.1", server.port());
  httplib::Headers hdrs{{"Authorization", "Bearer prop-token"}};

  auto find_by_id = [](const json& arr, std::string_view target_id) -> json {
    for (const auto& item : arr) {
      if (item.value("id", "") == target_id)
        return item;
    }
    return json();
  };

  auto list_res = cli.Get("/api/v1/proposals", hdrs);
  ASSERT_TRUE(list_res);
  EXPECT_EQ(list_res->status, 200);
  auto list_json = json::parse(list_res->body);
  EXPECT_EQ(list_json["total_count"], 2);
  EXPECT_EQ(list_json["waiting_count"], 2);
  auto ow_summary = find_by_id(list_json["proposals"], "ow-fix");
  ASSERT_TRUE(ow_summary.is_object());
  EXPECT_EQ(ow_summary["preview_count"], 1);
  EXPECT_EQ(ow_summary["verdict"], "none");

  auto detail_res = cli.Get("/api/v1/proposals/overworld/ow-fix", hdrs);
  ASSERT_TRUE(detail_res);
  EXPECT_EQ(detail_res->status, 200);
  auto detail = json::parse(detail_res->body);
  ASSERT_EQ(detail["previews"].size(), 1u);
  EXPECT_EQ(detail["previews"][0]["width"], 4);
  EXPECT_EQ(detail["previews"][0]["height"], 4);
  EXPECT_EQ(detail["previews"][0]["url"],
            "/api/v1/proposals/overworld/ow-fix/previews/0");

  auto png_res = cli.Get("/api/v1/proposals/overworld/ow-fix/previews/0", hdrs);
  ASSERT_TRUE(png_res);
  EXPECT_EQ(png_res->status, 200);
  EXPECT_EQ(png_res->get_header_value("Content-Type"), "image/png");
  EXPECT_EQ(png_res->body, png_str);

  // Remote cannot mark applied -> 403; mismatched SHA -> 409; valid -> 200.
  auto applied_res = cli.Patch("/api/v1/proposals/overworld/ow-fix/state", hdrs,
                               R"({"state":"applied"})", "application/json");
  ASSERT_TRUE(applied_res);
  EXPECT_EQ(applied_res->status, 403);

  auto conflict_res =
      cli.Patch("/api/v1/proposals/overworld/ow-fix/state", hdrs,
                json({{"state", "in_review"},
                      {"expected_revision_sha256", std::string(64, '0')}})
                    .dump(),
                "application/json");
  ASSERT_TRUE(conflict_res);
  EXPECT_EQ(conflict_res->status, 409);

  auto state_res =
      cli.Patch("/api/v1/proposals/overworld/ow-fix/state", hdrs,
                json({{"state", "in_review"},
                      {"expected_revision_sha256", offered->revision_sha256}})
                    .dump(),
                "application/json");
  ASSERT_TRUE(state_res);
  EXPECT_EQ(state_res->status, 200);
  EXPECT_EQ(json::parse(state_res->body)["state"], "in_review");

  // Feedback ledger + native overworld feedback sidecar.
  auto ow_fb = cli.Post("/api/v1/proposals/overworld/ow-fix/feedback", hdrs,
                        json({{"decision", "approve"},
                              {"author", "scawful"},
                              {"comment", "Looks good"},
                              {"revision_sha256", offered->revision_sha256}})
                            .dump(),
                        "application/json");
  ASSERT_TRUE(ow_fb);
  EXPECT_EQ(ow_fb->status, 201);
  EXPECT_EQ(json::parse(ow_fb->body)["decision"], "approve");
  EXPECT_TRUE(std::filesystem::exists(proposals_dir / "feedback-ledger.jsonl"));
  EXPECT_TRUE(std::filesystem::exists(ow_packet.parent_path() /
                                      "feedback-ow-fix.json"));

  // Dungeon feedback sidecar (<packet>.feedback.json).
  auto dung_fb = cli.Post("/api/v1/proposals/dungeon/dung-fix/feedback", hdrs,
                          json({{"decision", "needs_changes"},
                                {"author", "scawful"},
                                {"comment", "Move one tile east"}})
                              .dump(),
                          "application/json");
  ASSERT_TRUE(dung_fb);
  EXPECT_EQ(dung_fb->status, 201);
  const auto sidecar =
      std::filesystem::path(dungeon_packet.string() + ".feedback.json");
  ASSERT_TRUE(std::filesystem::exists(sidecar));
  auto sidecar_json = json::parse(ReadGatewayTestFile(sidecar));
  EXPECT_EQ(sidecar_json["schema"], "yaze.dungeon_proposal_markup.v1");
  ASSERT_EQ(sidecar_json["annotations"].size(), 1u);
  EXPECT_EQ(sidecar_json["annotations"][0]["room"], 0x135);
  EXPECT_EQ(sidecar_json["annotations"][0]["text"], "Move one tile east");

  auto list_after = cli.Get("/api/v1/proposals", hdrs);
  ASSERT_TRUE(list_after);
  auto after_json = json::parse(list_after->body);
  auto ow_after = find_by_id(after_json["proposals"], "ow-fix");
  auto dung_after = find_by_id(after_json["proposals"], "dung-fix");
  ASSERT_TRUE(ow_after.is_object());
  ASSERT_TRUE(dung_after.is_object());
  EXPECT_EQ(ow_after["verdict"], "approved");
  EXPECT_EQ(ow_after["comment_count"], 1);
  EXPECT_EQ(dung_after["verdict"], "needs_changes");
  EXPECT_EQ(dung_after["comment_count"], 1);

  server.Stop();
}

TEST(HttpApiHandlersTest, CanvasAnnotationsCrudFiltersAndReplies) {
  ScopedTempGatewayDir tmp("yaze_gw_ann_");

  HttpServer server;
  server.SetRemoteApiEnabled(true);
  server.SetAuthToken("ann-token");
  server.SetProjectPathSource([p = tmp.root.string()] { return p; });
  server.SetRomInfoSource([] {
    return HttpServer::RomInfo{"Oracle",
                               "cafebabe00000000000000000000000000000002"};
  });
  ASSERT_TRUE(server.Start(0, /*loopback_only=*/true).ok());

  httplib::Client cli("127.0.0.1", server.port());
  httplib::Headers hdrs{{"Authorization", "Bearer ann-token"}};

  auto create1 = cli.Post(
      "/api/v1/annotations", hdrs,
      json({{"target", "room:0x1FF"},
            {"priority", "bug"},
            {"note", "Pit seam"},
            {"link", "proposal:p1#g1"},
            {"custom_tag", "ios-pin"},
            {"shapes",
             json::array({{{"type", "rect"},
                           {"points", json::array({json::array({2, 2}),
                                                   json::array({6, 6})})}}})}})
          .dump(),
      "application/json");
  ASSERT_TRUE(create1);
  EXPECT_EQ(create1->status, 201);
  auto ann1 = json::parse(create1->body);
  const std::string ann1_id = ann1["id"];
  EXPECT_EQ(ann1["target"], "room:0x1FF");
  EXPECT_EQ(ann1["rom_sha1"], "cafebabe00000000000000000000000000000002");
  EXPECT_EQ(ann1["custom_tag"], "ios-pin");

  auto create2 =
      cli.Post("/api/v1/annotations", hdrs,
               json({{"target", "map:0x20"}, {"note", "Tree line"}}).dump(),
               "application/json");
  ASSERT_TRUE(create2);
  EXPECT_EQ(create2->status, 201);

  auto filtered = cli.Get(
      "/api/v1/annotations?target=room:0x1FF&link=proposal:p1%23g1", hdrs);
  ASSERT_TRUE(filtered);
  EXPECT_EQ(filtered->status, 200);
  auto list_json = json::parse(filtered->body);
  EXPECT_EQ(list_json["format"], "yaze-canvas-annotations");
  EXPECT_EQ(list_json["version"], 1);
  ASSERT_EQ(list_json["annotations"].size(), 1u);

  auto updated =
      cli.Put("/api/v1/annotations/" + ann1_id, hdrs,
              json({{"note", "Updated pit seam"}}).dump(), "application/json");
  ASSERT_TRUE(updated);
  EXPECT_EQ(updated->status, 200);
  EXPECT_EQ(json::parse(updated->body)["note"], "Updated pit seam");
  EXPECT_EQ(json::parse(updated->body)["custom_tag"], "ios-pin");

  auto replied = cli.Post("/api/v1/annotations/" + ann1_id + "/replies", hdrs,
                          json({{"author", "scawful"},
                                {"text", "Verified fixed"},
                                {"status", "closed"}})
                              .dump(),
                          "application/json");
  ASSERT_TRUE(replied);
  EXPECT_EQ(replied->status, 200);
  auto replied_json = json::parse(replied->body);
  EXPECT_EQ(replied_json["status"], "closed");
  ASSERT_EQ(replied_json["replies"].size(), 1u);
  EXPECT_EQ(replied_json["replies"][0]["text"], "Verified fixed");

  auto closed_only = cli.Get("/api/v1/annotations?status=closed", hdrs);
  ASSERT_TRUE(closed_only);
  EXPECT_EQ(json::parse(closed_only->body)["annotations"].size(), 1u);

  auto del = cli.Delete("/api/v1/annotations/" + ann1_id, hdrs);
  ASSERT_TRUE(del);
  EXPECT_EQ(del->status, 200);

  auto del_again = cli.Delete("/api/v1/annotations/" + ann1_id, hdrs);
  ASSERT_TRUE(del_again);
  EXPECT_EQ(del_again->status, 404);

  server.Stop();
}

TEST(HttpApiHandlersTest, BoardProxyForwardsAndStripsOrigin) {
  httplib::Server upstream;
  std::string observed_host;
  bool saw_origin = true;
  bool saw_auth = true;
  std::string observed_query_val;
  std::string observed_post_body;

  upstream.Get("/status",
               [&](const httplib::Request& req, httplib::Response& res) {
                 observed_host = req.get_header_value("Host");
                 saw_origin = req.has_header("Origin");
                 saw_auth = req.has_header("Authorization");
                 observed_query_val = req.get_param_value("view");
                 res.status = 200;
                 res.set_content(R"({"board":"ok"})", "application/json");
               });
  upstream.Post(
      "/api/items", [&](const httplib::Request& req, httplib::Response& res) {
        observed_post_body = req.body;
        res.status = 201;
        res.set_content(req.body, req.get_header_value("Content-Type"));
      });
  upstream.Patch("/card/1",
                 [](const httplib::Request& req, httplib::Response& res) {
                   res.status = 200;
                   res.set_content(req.body, "application/json");
                 });
  upstream.Delete("/note/1",
                  [](const httplib::Request&, httplib::Response& res) {
                    res.status = 200;
                    res.set_content(R"({"deleted":true})", "application/json");
                  });

  const int upstream_port = upstream.bind_to_any_port("127.0.0.1");
  ASSERT_GT(upstream_port, 0);
  std::thread upstream_thread([&] { upstream.listen_after_bind(); });
  while (!upstream.is_running()) {
    std::this_thread::yield();
  }

  HttpServer server;
  server.SetRemoteApiEnabled(true);
  server.SetAuthToken("proxy-token");
  const std::string target_authority =
      "127.0.0.1:" + std::to_string(upstream_port);
  server.SetBoardProxyUrl("http://" + target_authority);
  ASSERT_TRUE(server.Start(0, /*loopback_only=*/true).ok());

  httplib::Client cli("127.0.0.1", server.port());
  httplib::Headers hdrs{{"Authorization", "Bearer proxy-token"},
                        {"Origin", "https://external.example"}};

  auto get_res = cli.Get("/api/v1/board/status?view=canon", hdrs);
  ASSERT_TRUE(get_res);
  EXPECT_EQ(get_res->status, 200);
  EXPECT_EQ(json::parse(get_res->body)["board"], "ok");
  EXPECT_EQ(observed_host, target_authority);
  EXPECT_FALSE(saw_origin);
  EXPECT_FALSE(saw_auth);
  EXPECT_EQ(observed_query_val, "canon");

  auto post_res = cli.Post("/api/v1/board/api/items", hdrs,
                           R"({"id":"hookshot"})", "application/json");
  ASSERT_TRUE(post_res);
  EXPECT_EQ(post_res->status, 201);
  EXPECT_EQ(observed_post_body, R"({"id":"hookshot"})");

  auto patch_res = cli.Patch("/api/v1/board/card/1", hdrs, R"({"x":42})",
                             "application/json");
  ASSERT_TRUE(patch_res);
  EXPECT_EQ(patch_res->status, 200);

  auto del_res = cli.Delete("/api/v1/board/note/1", hdrs);
  ASSERT_TRUE(del_res);
  EXPECT_EQ(del_res->status, 200);
  EXPECT_EQ(json::parse(del_res->body)["deleted"], true);

  upstream.stop();
  upstream_thread.join();

  // Upstream down -> 502.
  auto down_res = cli.Get("/api/v1/board/status", hdrs);
  ASSERT_TRUE(down_res);
  EXPECT_EQ(down_res->status, 502);

  // Unconfigured proxy -> 503.
  httplib::Request direct_req;
  httplib::Response direct_res;
  HandleBoardProxy(direct_req, direct_res, "");
  EXPECT_EQ(direct_res.status, 503);

  server.Stop();
}

TEST(HttpApiHandlersTest, HealthEmitsBuildIdentityAndStaleMetadata) {
  httplib::Request req;
  httplib::Response res;

  HealthContext ctx;
  ctx.version = "0.8.0";
  ctx.service = "z3ed";
  ctx.rom_sha1 = "deadbeef";
  ctx.rom_mtime = "2026-11-27T05:00:00.000Z";
  ctx.stale = true;
  ctx.git_sha = "abcdef123";
  ctx.build_channel = "nightly";
  ctx.build_timestamp = "2026-11-27T04:00:00Z";

  HandleHealth(req, res, ctx);

  ASSERT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["version"], "0.8.0");
  EXPECT_EQ(body["git_sha"], "abcdef123");
  EXPECT_EQ(body["build_channel"], "nightly");
  EXPECT_EQ(body["build_timestamp"], "2026-11-27T04:00:00Z");
  EXPECT_EQ(body["build_identity"],
            "0.8.0+gabcdef123 \xC2\xB7 nightly \xC2\xB7 2026-11-27T04:00:00Z");
  EXPECT_EQ(body["rom_sha1"], "deadbeef");
  EXPECT_EQ(body["rom_mtime"], "2026-11-27T05:00:00.000Z");
  EXPECT_EQ(body["stale"], true);
}

TEST(HttpApiHandlersTest, WatchedRomAutoReloadsOnRewriteAndMarksStaleOnError) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tmp_dir = std::filesystem::temp_directory_path() /
                       ("yaze_gateway_reload_" + std::to_string(stamp));
  std::filesystem::create_directories(tmp_dir);
  const auto rom_path = tmp_dir / "watched.sfc";

  auto rom_v1 = yaze::test::BuildGfxSheetTestRom();
  rom_v1.bytes[0x7FD9] = 1;  // US region byte for zelda3::LoadGameData
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(rom_v1.bytes.data()),
              static_cast<std::streamsize>(rom_v1.bytes.size()));
  }
  // The gateway reports the SHA-1 of the image as Rom::LoadFromFile loads it.
  auto loaded_sha1 = [](const std::filesystem::path& path) {
    Rom probe;
    EXPECT_TRUE(probe.LoadFromFile(path.string()).ok());
    return util::ComputeSha1Hex(probe.data(), probe.size());
  };
  const std::string sha1_v1 = loaded_sha1(rom_path);

  HttpServer server;
  server.SetVersion("0.8.0");
  server.SetWatchedRomPath(rom_path.string());
  ASSERT_TRUE(server.Start(0, /*loopback_only=*/true).ok());

  httplib::Client cli("127.0.0.1", server.port());
  auto res1 = cli.Get("/api/v1/health");
  ASSERT_TRUE(res1);
  ASSERT_EQ(res1->status, 200);
  const json h1 = json::parse(res1->body);
  EXPECT_EQ(h1["version"], "0.8.0");
  EXPECT_EQ(h1["rom_sha1"], sha1_v1);
  EXPECT_EQ(h1["stale"], false);
  const std::string mtime_v1 = h1["rom_mtime"].get<std::string>();
  EXPECT_FALSE(mtime_v1.empty());
  EXPECT_FALSE(h1["git_sha"].get<std::string>().empty());
  EXPECT_FALSE(h1["build_identity"].get<std::string>().empty());

  // Rewrite the temp ROM on disk and advance mtime to trigger atomic reload.
  auto rom_v2 = rom_v1;
  rom_v2.bytes[yaze::test::GfxSheetTestRom::kFreeStart + 16] ^= 0x5A;

  const auto prev_mtime = std::filesystem::last_write_time(rom_path);
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(rom_v2.bytes.data()),
              static_cast<std::streamsize>(rom_v2.bytes.size()));
  }
  const std::string sha1_v2 = loaded_sha1(rom_path);
  ASSERT_NE(sha1_v2, sha1_v1);
  std::filesystem::last_write_time(rom_path,
                                   prev_mtime + std::chrono::seconds(2));

  auto res2 = cli.Get("/api/v1/health");
  ASSERT_TRUE(res2);
  ASSERT_EQ(res2->status, 200);
  const json h2 = json::parse(res2->body);
  EXPECT_EQ(h2["rom_sha1"], sha1_v2);
  EXPECT_EQ(h2["stale"], false);
  EXPECT_NE(h2["rom_mtime"].get<std::string>(), mtime_v1);

  // Overwrite with invalid truncated bytes: keep previous snapshot, mark stale.
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out << "not-a-valid-snes-rom";
  }
  std::filesystem::last_write_time(rom_path,
                                   prev_mtime + std::chrono::seconds(4));

  auto res3 = cli.Get("/api/v1/health");
  ASSERT_TRUE(res3);
  ASSERT_EQ(res3->status, 200);
  const json h3 = json::parse(res3->body);
  EXPECT_EQ(h3["stale"], true);
  EXPECT_EQ(h3["rom_sha1"], sha1_v2);

  // Restore valid ROM bytes: stale flips back to false.
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(rom_v2.bytes.data()),
              static_cast<std::streamsize>(rom_v2.bytes.size()));
  }
  std::filesystem::last_write_time(rom_path,
                                   prev_mtime + std::chrono::seconds(6));

  auto res4 = cli.Get("/api/v1/health");
  ASSERT_TRUE(res4);
  ASSERT_EQ(res4->status, 200);
  const json h4 = json::parse(res4->body);
  EXPECT_EQ(h4["stale"], false);
  EXPECT_EQ(h4["rom_sha1"], sha1_v2);

  server.Stop();
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
}

}  // namespace
}  // namespace yaze::cli::api
