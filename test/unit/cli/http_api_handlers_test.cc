#include "cli/service/api/api_handlers.h"

#include <cstdlib>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "app/emu/debug/symbol_provider.h"
#include "app/service/editor_control_queue.h"
#include "app/service/render_service.h"
#include "httplib.h"
#include "nlohmann/json.hpp"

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
  EXPECT_EQ(body["service"], "yaze-agent-api");
}

TEST(HttpApiHandlersTest, HealthSetsCorsHeaders) {
  httplib::Request req;
  httplib::Response res;

  HandleHealth(req, res);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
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

}  // namespace
}  // namespace yaze::cli::api
