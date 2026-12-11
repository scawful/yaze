// Unit tests for the 0.7.0 HTTP API endpoints:
//   POST /api/v1/command/execute
//   GET  /api/v1/command/list
//   GET  /api/v1/annotations[?room=X]
//   POST /api/v1/annotations
//   PUT  /api/v1/annotations/<id>   (requires req.matches[1])
//   DELETE /api/v1/annotations/<id> (requires req.matches[1])
//
// Test strategy:
//   - Command tests rely solely on the real CommandRegistry singleton (no ROM
//     needed; "test-list" and "test-status" are both requires_rom=false).
//   - Annotation tests use a per-test temporary directory so every test is
//     isolated and leaves no permanent state on disk.
//   - httplib::Request::matches is std::smatch. To simulate capture-group
//     routing we use std::regex_match against the same pattern the server
//     registers: R"(/api/v1/annotations/(.+))".

#include "cli/service/api/api_handlers.h"
#include "cli/handlers/rom/review_proposal_commands.h"
#include "cli/service/api/http_server.h"
#include "cli/service/command_registry.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "httplib.h"
#include "nlohmann/json.hpp"

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace yaze::cli::api {
namespace {

using json = nlohmann::json;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Populate req.matches as httplib does when a regex route matches.
// The server pattern for annotation update/delete is "/api/v1/annotations/(.+)".
static const std::regex kAnnotationPathRegex(R"(/api/v1/annotations/(.+))");

void SetAnnotationPathMatch(httplib::Request& req, const std::string& path) {
  req.path = path;
  std::regex_match(req.path, req.matches, kAnnotationPathRegex);
}

// Write a minimal annotations JSON file to disk so tests can seed state.
void WriteAnnotationsFile(const std::string& dir, const json& data) {
  std::filesystem::create_directories(dir + "/Docs/Dev/Planning");
  std::ofstream f(dir + "/Docs/Dev/Planning/annotations.json");
  f << data.dump(2);
}

// Read the annotations file that the handler writes.
json ReadAnnotationsFile(const std::string& dir) {
  std::ifstream f(dir + "/Docs/Dev/Planning/annotations.json");
  if (!f.is_open())
    return json::object();
  try {
    return json::parse(f);
  } catch (...) {
    return json::object();
  }
}

// ---------------------------------------------------------------------------
// Test fixture: creates and removes a unique temp directory per test.
// ---------------------------------------------------------------------------

class AnnotationHandlerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* test_info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    const std::string test_name =
        test_info ? test_info->name() : std::to_string(test_counter_++);
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    project_dir_ = (std::filesystem::temp_directory_path() /
                    ("yaze_ann_test_" + std::to_string(pid) + "_" + test_name))
                       .string();
    std::filesystem::create_directories(project_dir_);
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(project_dir_, ec);
  }

  // Seed the annotations file with a pre-built JSON object.
  void SeedAnnotations(const json& file_data) {
    WriteAnnotationsFile(project_dir_, file_data);
  }

  // Build a simple annotation JSON value.
  static json MakeAnnotation(const std::string& id, int room_id,
                             const std::string& text) {
    json ann;
    ann["id"] = id;
    ann["room_id"] = room_id;
    ann["text"] = text;
    return ann;
  }

  std::string project_dir_;

 private:
  static int test_counter_;
};

int AnnotationHandlerTest::test_counter_ = 0;

// ---------------------------------------------------------------------------
// HandleCommandList tests
// ---------------------------------------------------------------------------

TEST(CommandListHandlerTest, ReturnsStatus200) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  EXPECT_EQ(res.status, 200);
}

TEST(CommandListHandlerTest, ResponseContainsCommandsArray) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  ASSERT_TRUE(body.contains("commands"));
  EXPECT_TRUE(body["commands"].is_array());
}

TEST(CommandListHandlerTest, ResponseContainsCount) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  ASSERT_TRUE(body.contains("count"));
  EXPECT_TRUE(body["count"].is_number());
}

TEST(CommandListHandlerTest, CountMatchesCommandsArrayLength) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  EXPECT_EQ(body["count"], body["commands"].size());
}

TEST(CommandListHandlerTest, CountIsPositive) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  EXPECT_GT(body["count"].get<int>(), 0);
}

TEST(CommandListHandlerTest, EachCommandEntryHasRequiredFields) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  ASSERT_TRUE(body["commands"].is_array());
  ASSERT_FALSE(body["commands"].empty());

  for (const auto& cmd : body["commands"]) {
    EXPECT_TRUE(cmd.contains("name")) << "Missing 'name' in: " << cmd.dump();
    EXPECT_TRUE(cmd.contains("category"))
        << "Missing 'category' in: " << cmd.dump();
    EXPECT_TRUE(cmd.contains("description"))
        << "Missing 'description' in: " << cmd.dump();
    EXPECT_TRUE(cmd.contains("usage")) << "Missing 'usage' in: " << cmd.dump();
    EXPECT_TRUE(cmd.contains("requires_rom"))
        << "Missing 'requires_rom' in: " << cmd.dump();
  }
}

TEST(CommandListHandlerTest, ContainsKnownCommand) {
  // "test-list" is a stable, requires_rom=false command in the "test" category.
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  bool found = false;
  for (const auto& cmd : body["commands"]) {
    if (cmd["name"] == "test-list") {
      found = true;
      EXPECT_EQ(cmd["category"], "test");
      EXPECT_FALSE(cmd["requires_rom"].get<bool>());
      break;
    }
  }
  EXPECT_TRUE(found) << "Expected 'test-list' in command catalog";
}

TEST(CommandListHandlerTest, ContainsRomCategory) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto body = json::parse(res.body);
  bool found_rom_category = false;
  for (const auto& cmd : body["commands"]) {
    if (cmd["category"] == "rom") {
      found_rom_category = true;
      break;
    }
  }
  EXPECT_TRUE(found_rom_category)
      << "Expected at least one command in the 'rom' category";
}

TEST(CommandListHandlerTest, SetsCorsHeader) {
  httplib::Request req;
  httplib::Response res;

  HandleCommandList(req, res);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

// ---------------------------------------------------------------------------
// HandleCommandExecute tests
// ---------------------------------------------------------------------------

TEST(CommandExecuteHandlerTest, MissingCommandFieldReturns400) {
  httplib::Request req;
  req.body = R"({})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST(CommandExecuteHandlerTest, EmptyCommandFieldReturns400) {
  httplib::Request req;
  req.body = R"({"command":""})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST(CommandExecuteHandlerTest, UnknownCommandReturns404) {
  httplib::Request req;
  req.body = R"({"command":"no-such-command-xyz"})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  EXPECT_EQ(res.status, 404);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
  EXPECT_NE(body["error"].get<std::string>().find("no-such-command-xyz"),
            std::string::npos);
}

TEST(CommandExecuteHandlerTest, InvalidJsonBodyReturns400) {
  httplib::Request req;
  req.body = "not-json{{{";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST(CommandExecuteHandlerTest, ValidNoRomCommandReturns200) {
  // "test-list" does not require a ROM and should succeed with rom=nullptr.
  httplib::Request req;
  req.body = R"({"command":"test-list","args":[]})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["command"], "test-list");
}

TEST(CommandExecuteHandlerTest, DisabledHandlerReturns403) {
  httplib::Request req;
  req.body = R"({"command":"test-list","args":[]})";
  httplib::Response res;

  HandleCommandExecuteDisabled(req, res);

  EXPECT_EQ(res.status, 403);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "error");
  EXPECT_TRUE(body.contains("error"));
  EXPECT_EQ(res.get_header_value("Access-Control-Allow-Origin"), "*");
}

TEST(CommandExecuteSafeHandlerTest, AllowsAllowlistedReadOnlyCommand) {
  httplib::Request req;
  req.body = R"({"command":"test-list","args":["--format=json"]})";
  httplib::Response res;

  HandleCommandExecuteSafe(req, res, nullptr, {"test-list"});

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["command"], "test-list");
}

TEST(CommandExecuteSafeHandlerTest, RejectsUnallowlistedCommand) {
  httplib::Request req;
  req.body = R"({"command":"test-status","args":[]})";
  httplib::Response res;

  HandleCommandExecuteSafe(req, res, nullptr, {"test-list"});

  EXPECT_EQ(res.status, 403);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "error");
  EXPECT_NE(body["error"].get<std::string>().find("not permitted"),
            std::string::npos);
}

TEST(CommandExecuteSafeHandlerTest, RejectsMutatingFlags) {
  for (const std::string& arg :
       {"--write", "--apply", "--save", "--in-place", "--write=true",
        "--in_place", "-w", "--out=/tmp/x"}) {
    httplib::Request req;
    req.body = json({{"command", "test-list"}, {"args", {arg}}}).dump();
    httplib::Response res;

    HandleCommandExecuteSafe(req, res, nullptr, {"test-list"});

    EXPECT_EQ(res.status, 403) << "arg=" << arg;
    auto body = json::parse(res.body);
    EXPECT_EQ(body["status"], "error") << "arg=" << arg;
    EXPECT_NE(body["error"].get<std::string>().find("forbidden"),
              std::string::npos)
        << "arg=" << arg;
  }
}

// Starts `server` on loopback and returns its port, or 0 if no port in the
// probed range was free.
int StartOnLoopback(HttpServer& server) {
#ifdef _WIN32
  const int base = 41000 + _getpid() % 500;
#else
  const int base = 41000 + static_cast<int>(getpid()) % 500;
#endif
  for (int port = base; port < base + 50; ++port) {
    if (server.Start(port, /*loopback_only=*/true).ok()) {
      return port;
    }
  }
  return 0;
}

httplib::Result PostExecute(int port, const std::string& body) {
  httplib::Client client("127.0.0.1", port);
  client.set_connection_timeout(5);
  client.set_read_timeout(5);
  return client.Post("/api/v1/command/execute", body, "application/json");
}

TEST(CommandExecuteRouteTest, DisabledServerRefusesCommands) {
  HttpServer server;
  server.SetCommandExecutionEnabled(false);
  const int port = StartOnLoopback(server);
  ASSERT_NE(port, 0);

  auto result = PostExecute(port, R"({"command":"test-list","args":[]})");

  ASSERT_TRUE(result);
  EXPECT_EQ(result->status, 403);
  server.Stop();
}

TEST(CommandExecuteRouteTest, EnabledServerDispatchesCommands) {
  HttpServer server;
  const int port = StartOnLoopback(server);
  ASSERT_NE(port, 0);

  auto result = PostExecute(port, R"({"command":"no-such-command-xyz"})");

  ASSERT_TRUE(result);
  EXPECT_EQ(result->status, 404);
  server.Stop();
}

TEST(HealthHandlerTest, EmitsSafeCommandsFlagAndCapability) {
  HttpServer server;
  server.SetCommandExecutionEnabled(false);
  server.SetSafeCommandsEnabled(true);
  server.SetCommandAllowlist({"test-list"});
  const int port = StartOnLoopback(server);
  ASSERT_NE(port, 0);

  httplib::Client client("127.0.0.1", port);
  auto health = client.Get("/api/v1/health");
  ASSERT_TRUE(health);
  EXPECT_EQ(health->status, 200);
  auto hjson = json::parse(health->body);
  EXPECT_TRUE(hjson["safe_commands_enabled"].get<bool>());
  auto caps = hjson["capabilities"].get<std::vector<std::string>>();
  EXPECT_NE(std::find(caps.begin(), caps.end(), "safe_commands"), caps.end());
  EXPECT_EQ(std::find(caps.begin(), caps.end(), "commands"), caps.end());

  auto allowed = PostExecute(port, R"({"command":"test-list","args":[]})");
  ASSERT_TRUE(allowed);
  EXPECT_EQ(allowed->status, 200);

  auto blocked = PostExecute(port, R"({"command":"test-status","args":[]})");
  ASSERT_TRUE(blocked);
  EXPECT_EQ(blocked->status, 403);
  server.Stop();
}

TEST(CommandExecuteHandlerTest, SuccessfulResponseContainsResultField) {
  httplib::Request req;
  req.body = R"({"command":"test-list","args":[]})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("result"));
}

TEST(CommandExecuteHandlerTest, SuccessfulResponseEchoesCommandName) {
  httplib::Request req;
  req.body = R"({"command":"test-list"})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  auto body = json::parse(res.body);
  EXPECT_EQ(body["command"], "test-list");
}

TEST(CommandExecuteHandlerTest, SetsCorsHeaderOnSuccess) {
  httplib::Request req;
  req.body = R"({"command":"test-list"})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

TEST(CommandExecuteHandlerTest, SetsCorsHeaderOnError) {
  httplib::Request req;
  req.body = R"({"command":"nonexistent-command"})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

TEST(CommandExecuteHandlerTest, ArgsArrayPassedToCommand) {
  // "test-status" is requires_rom=false; passing --format=json exercises the
  // args forwarding path without a ROM.
  httplib::Request req;
  req.body = R"({"command":"test-status","args":["--format=json"]})";
  httplib::Response res;

  HandleCommandExecute(req, res, nullptr);

  // The command may succeed or fail depending on build configuration, but it
  // must not return 404 (unknown) or 400 (bad JSON parse).
  EXPECT_NE(res.status, 404);
  EXPECT_NE(res.status, 400);
}

// ---------------------------------------------------------------------------
// HandleAnnotationList tests
// ---------------------------------------------------------------------------

TEST_F(AnnotationHandlerTest, EmptyProjectPathReturns503) {
  httplib::Request req;
  httplib::Response res;

  HandleAnnotationList(req, res, "");

  EXPECT_EQ(res.status, 503);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST_F(AnnotationHandlerTest, NoFileYieldsEmptyAnnotationsArray) {
  httplib::Request req;
  httplib::Response res;

  HandleAnnotationList(req, res, project_dir_);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  ASSERT_TRUE(body.contains("annotations"));
  EXPECT_TRUE(body["annotations"].is_array());
  EXPECT_TRUE(body["annotations"].empty());
}

TEST_F(AnnotationHandlerTest, ListReturnsAllAnnotations) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-1", 10, "note one"),
                   MakeAnnotation("ann-2", 11, "note two")});
  SeedAnnotations(file_data);

  httplib::Request req;
  httplib::Response res;

  HandleAnnotationList(req, res, project_dir_);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["annotations"].size(), 2u);
}

TEST_F(AnnotationHandlerTest, RoomFilterReturnsonlyMatchingAnnotations) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-1", 10, "room 10 note"),
                   MakeAnnotation("ann-2", 11, "room 11 note"),
                   MakeAnnotation("ann-3", 10, "another room 10 note")});
  SeedAnnotations(file_data);

  httplib::Request req;
  req.params.emplace("room", "10");
  httplib::Response res;

  HandleAnnotationList(req, res, project_dir_);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  ASSERT_EQ(body["annotations"].size(), 2u);
  for (const auto& ann : body["annotations"]) {
    EXPECT_EQ(ann["room_id"].get<int>(), 10);
  }
}

TEST_F(AnnotationHandlerTest, RoomFilterWithNoMatchesReturnsEmptyArray) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-1", 5, "room 5")});
  SeedAnnotations(file_data);

  httplib::Request req;
  req.params.emplace("room", "99");
  httplib::Response res;

  HandleAnnotationList(req, res, project_dir_);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body["annotations"].empty());
}

TEST_F(AnnotationHandlerTest, InvalidRoomParamReturns400) {
  httplib::Request req;
  req.params.emplace("room", "not-a-number");
  httplib::Response res;

  HandleAnnotationList(req, res, project_dir_);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST_F(AnnotationHandlerTest, ListSetsCorsHeader) {
  httplib::Request req;
  httplib::Response res;

  HandleAnnotationList(req, res, project_dir_);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

// ---------------------------------------------------------------------------
// HandleAnnotationCreate tests
// ---------------------------------------------------------------------------

TEST_F(AnnotationHandlerTest, CreateEmptyProjectPathReturns503) {
  httplib::Request req;
  req.body = MakeAnnotation("ann-1", 1, "hello").dump();
  httplib::Response res;

  HandleAnnotationCreate(req, res, "");

  EXPECT_EQ(res.status, 503);
}

TEST_F(AnnotationHandlerTest, CreateValidAnnotationReturns201) {
  httplib::Request req;
  req.body = MakeAnnotation("ann-1", 10, "first note").dump();
  httplib::Response res;

  HandleAnnotationCreate(req, res, project_dir_);

  EXPECT_EQ(res.status, 201);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
}

TEST_F(AnnotationHandlerTest, CreateResponseContainsId) {
  httplib::Request req;
  req.body = MakeAnnotation("ann-42", 10, "with id").dump();
  httplib::Response res;

  HandleAnnotationCreate(req, res, project_dir_);

  EXPECT_EQ(res.status, 201);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["id"], "ann-42");
}

TEST_F(AnnotationHandlerTest, CreatePersistsAnnotationToDisk) {
  httplib::Request req;
  req.body = MakeAnnotation("ann-persist", 7, "persisted").dump();
  httplib::Response res;

  HandleAnnotationCreate(req, res, project_dir_);

  ASSERT_EQ(res.status, 201);
  json on_disk = ReadAnnotationsFile(project_dir_);
  ASSERT_TRUE(on_disk.contains("annotations"));
  bool found = false;
  for (const auto& ann : on_disk["annotations"]) {
    if (ann.value("id", "") == "ann-persist") {
      found = true;
      EXPECT_EQ(ann["room_id"].get<int>(), 7);
      EXPECT_EQ(ann["text"], "persisted");
    }
  }
  EXPECT_TRUE(found) << "Created annotation not found on disk";
}

TEST_F(AnnotationHandlerTest, CreateMultipleAnnotationsAccumulates) {
  for (int i = 0; i < 3; ++i) {
    httplib::Request req;
    req.body = MakeAnnotation("ann-" + std::to_string(i), i, "note").dump();
    httplib::Response res;
    HandleAnnotationCreate(req, res, project_dir_);
    ASSERT_EQ(res.status, 201) << "Failed on iteration " << i;
  }

  json on_disk = ReadAnnotationsFile(project_dir_);
  EXPECT_EQ(on_disk["annotations"].size(), 3u);
}

TEST_F(AnnotationHandlerTest, CreateInvalidJsonBodyReturns400) {
  httplib::Request req;
  req.body = "not-json";
  httplib::Response res;

  HandleAnnotationCreate(req, res, project_dir_);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST_F(AnnotationHandlerTest, CreateSetsCorsHeader) {
  httplib::Request req;
  req.body = MakeAnnotation("c1", 1, "cors test").dump();
  httplib::Response res;

  HandleAnnotationCreate(req, res, project_dir_);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

// ---------------------------------------------------------------------------
// HandleAnnotationUpdate tests
// ---------------------------------------------------------------------------

TEST_F(AnnotationHandlerTest, UpdateEmptyProjectPathReturns503) {
  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-1");
  req.body = R"({"text":"updated"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, "");

  EXPECT_EQ(res.status, 503);
}

TEST_F(AnnotationHandlerTest, UpdateMissingIdInPathReturns400) {
  // req.matches is empty (no regex match performed).
  httplib::Request req;
  req.body = R"({"text":"updated"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST_F(AnnotationHandlerTest, UpdateNonexistentAnnotationReturns404) {
  // No annotations file at all — any ID will be "not found".
  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ghost-id");
  req.body = R"({"text":"will not apply"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  EXPECT_EQ(res.status, 404);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
  EXPECT_NE(body["error"].get<std::string>().find("ghost-id"),
            std::string::npos);
}

TEST_F(AnnotationHandlerTest, UpdateExistingAnnotationReturns200) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-upd", 3, "original text")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-upd");
  req.body = R"({"text":"updated text"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["id"], "ann-upd");
}

TEST_F(AnnotationHandlerTest, UpdateMergesFieldsOnDisk) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-merge", 5, "original")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-merge");
  req.body = R"({"text":"merged","extra":"new-field"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  ASSERT_EQ(res.status, 200);
  json on_disk = ReadAnnotationsFile(project_dir_);
  bool found = false;
  for (const auto& ann : on_disk["annotations"]) {
    if (ann.value("id", "") == "ann-merge") {
      found = true;
      EXPECT_EQ(ann["text"], "merged");
      EXPECT_EQ(ann["extra"], "new-field");
      // Pre-existing field not mentioned in update must be preserved.
      EXPECT_EQ(ann["room_id"].get<int>(), 5);
    }
  }
  EXPECT_TRUE(found) << "Updated annotation not found on disk";
}

TEST_F(AnnotationHandlerTest, UpdateOnlyModifiesTargetAnnotation) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-a", 1, "note a"),
                   MakeAnnotation("ann-b", 2, "note b")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-a");
  req.body = R"({"text":"modified a"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  ASSERT_EQ(res.status, 200);
  json on_disk = ReadAnnotationsFile(project_dir_);
  for (const auto& ann : on_disk["annotations"]) {
    if (ann.value("id", "") == "ann-b") {
      EXPECT_EQ(ann["text"], "note b") << "Untargeted annotation was modified";
    }
  }
}

TEST_F(AnnotationHandlerTest, UpdateInvalidJsonBodyReturns400) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-bad", 1, "text")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-bad");
  req.body = "not-json{{";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  EXPECT_EQ(res.status, 400);
}

TEST_F(AnnotationHandlerTest, UpdateSetsCorsHeader) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-cors", 1, "cors")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-cors");
  req.body = R"({"text":"x"})";
  httplib::Response res;

  HandleAnnotationUpdate(req, res, project_dir_);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

// ---------------------------------------------------------------------------
// HandleAnnotationDelete tests
// ---------------------------------------------------------------------------

TEST_F(AnnotationHandlerTest, DeleteEmptyProjectPathReturns503) {
  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-1");
  httplib::Response res;

  HandleAnnotationDelete(req, res, "");

  EXPECT_EQ(res.status, 503);
}

TEST_F(AnnotationHandlerTest, DeleteMissingIdInPathReturns400) {
  httplib::Request req;
  httplib::Response res;

  HandleAnnotationDelete(req, res, project_dir_);

  EXPECT_EQ(res.status, 400);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
}

TEST_F(AnnotationHandlerTest, DeleteNonexistentAnnotationReturns404) {
  // Annotations file exists but does not contain this ID.
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-x", 1, "exists")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/does-not-exist");
  httplib::Response res;

  HandleAnnotationDelete(req, res, project_dir_);

  EXPECT_EQ(res.status, 404);
  auto body = json::parse(res.body);
  EXPECT_TRUE(body.contains("error"));
  EXPECT_NE(body["error"].get<std::string>().find("does-not-exist"),
            std::string::npos);
}

TEST_F(AnnotationHandlerTest, DeleteExistingAnnotationReturns200) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-del", 2, "to delete")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-del");
  httplib::Response res;

  HandleAnnotationDelete(req, res, project_dir_);

  EXPECT_EQ(res.status, 200);
  auto body = json::parse(res.body);
  EXPECT_EQ(body["status"], "ok");
  EXPECT_EQ(body["id"], "ann-del");
}

TEST_F(AnnotationHandlerTest, DeleteRemovesAnnotationFromDisk) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-gone", 4, "to remove"),
                   MakeAnnotation("ann-stay", 4, "to keep")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-gone");
  httplib::Response res;

  HandleAnnotationDelete(req, res, project_dir_);

  ASSERT_EQ(res.status, 200);
  json on_disk = ReadAnnotationsFile(project_dir_);
  ASSERT_EQ(on_disk["annotations"].size(), 1u);
  EXPECT_EQ(on_disk["annotations"][0]["id"], "ann-stay");
}

TEST_F(AnnotationHandlerTest, DeleteOnlyOneAnnotationWhenMultipleExist) {
  json file_data;
  file_data["annotations"] = json::array({MakeAnnotation("ann-1", 1, "one"),
                                          MakeAnnotation("ann-2", 2, "two"),
                                          MakeAnnotation("ann-3", 3, "three")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-2");
  httplib::Response res;

  HandleAnnotationDelete(req, res, project_dir_);

  ASSERT_EQ(res.status, 200);
  json on_disk = ReadAnnotationsFile(project_dir_);
  EXPECT_EQ(on_disk["annotations"].size(), 2u);
  for (const auto& ann : on_disk["annotations"]) {
    EXPECT_NE(ann["id"], "ann-2") << "Deleted annotation still present on disk";
  }
}

TEST_F(AnnotationHandlerTest, DeleteIdempotentSecondDeleteReturns404) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-idem", 1, "once")});
  SeedAnnotations(file_data);

  // First delete — must succeed.
  {
    httplib::Request req;
    SetAnnotationPathMatch(req, "/api/v1/annotations/ann-idem");
    httplib::Response res;
    HandleAnnotationDelete(req, res, project_dir_);
    ASSERT_EQ(res.status, 200);
  }

  // Second delete of the same ID — must return 404.
  {
    httplib::Request req;
    SetAnnotationPathMatch(req, "/api/v1/annotations/ann-idem");
    httplib::Response res;
    HandleAnnotationDelete(req, res, project_dir_);
    EXPECT_EQ(res.status, 404);
  }
}

TEST_F(AnnotationHandlerTest, DeleteSetsCorsHeader) {
  json file_data;
  file_data["annotations"] =
      json::array({MakeAnnotation("ann-hdr", 1, "cors")});
  SeedAnnotations(file_data);

  httplib::Request req;
  SetAnnotationPathMatch(req, "/api/v1/annotations/ann-hdr");
  httplib::Response res;

  HandleAnnotationDelete(req, res, project_dir_);

  auto it = res.headers.find("Access-Control-Allow-Origin");
  ASSERT_NE(it, res.headers.end());
  EXPECT_EQ(it->second, "*");
}

// ---------------------------------------------------------------------------
// Round-trip: create -> list -> update -> delete
// ---------------------------------------------------------------------------

TEST_F(AnnotationHandlerTest, FullCrudRoundTrip) {
  // 1. Create
  {
    httplib::Request req;
    req.body = MakeAnnotation("rt-1", 20, "initial text").dump();
    httplib::Response res;
    HandleAnnotationCreate(req, res, project_dir_);
    ASSERT_EQ(res.status, 201);
  }

  // 2. List — should contain the new annotation
  {
    httplib::Request req;
    httplib::Response res;
    HandleAnnotationList(req, res, project_dir_);
    ASSERT_EQ(res.status, 200);
    auto body = json::parse(res.body);
    ASSERT_EQ(body["annotations"].size(), 1u);
    EXPECT_EQ(body["annotations"][0]["id"], "rt-1");
    EXPECT_EQ(body["annotations"][0]["text"], "initial text");
  }

  // 3. Update
  {
    httplib::Request req;
    SetAnnotationPathMatch(req, "/api/v1/annotations/rt-1");
    req.body = R"({"text":"updated text"})";
    httplib::Response res;
    HandleAnnotationUpdate(req, res, project_dir_);
    ASSERT_EQ(res.status, 200);
  }

  // 4. List again — text must reflect update
  {
    httplib::Request req;
    httplib::Response res;
    HandleAnnotationList(req, res, project_dir_);
    ASSERT_EQ(res.status, 200);
    auto body = json::parse(res.body);
    ASSERT_EQ(body["annotations"].size(), 1u);
    EXPECT_EQ(body["annotations"][0]["text"], "updated text");
  }

  // 5. Delete
  {
    httplib::Request req;
    SetAnnotationPathMatch(req, "/api/v1/annotations/rt-1");
    httplib::Response res;
    HandleAnnotationDelete(req, res, project_dir_);
    ASSERT_EQ(res.status, 200);
  }

  // 6. List — must be empty
  {
    httplib::Request req;
    httplib::Response res;
    HandleAnnotationList(req, res, project_dir_);
    ASSERT_EQ(res.status, 200);
    auto body = json::parse(res.body);
    EXPECT_TRUE(body["annotations"].empty());
  }
}

TEST(ProposalOpenCommandTest, RegisteredInCommandRegistryWithoutRom) {
  EXPECT_TRUE(CommandRegistry::Instance().HasCommand("proposal-open"));
  const auto* metadata =
      CommandRegistry::Instance().GetMetadata("proposal-open");
  ASSERT_NE(metadata, nullptr);
  EXPECT_EQ(metadata->category, "project");
  EXPECT_FALSE(metadata->requires_rom);
}

TEST(ProposalOpenCommandTest, PostsWithControlHeaderToRunningEditor) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tmp_dir = std::filesystem::temp_directory_path() /
                       ("yaze_prop_open_http_" + std::to_string(stamp));
  std::filesystem::create_directories(tmp_dir);
  const auto proposal_file = tmp_dir / "proposal.json";
  {
    std::ofstream out(proposal_file, std::ios::binary);
    out << R"({"schema":"yaze.proposal-workbench.v1","id":"room-36"})";
  }

  httplib::Server mock_editor;
  std::string seen_header;
  json seen_body;
  std::atomic<int> calls{0};
  mock_editor.Post("/api/v1/editor/control", [&](const httplib::Request& req,
                                                 httplib::Response& res) {
    seen_header = req.get_header_value("X-Yaze-Control");
    seen_body = json::parse(req.body);
    if (++calls == 1) {
      res.status = 504;
      res.set_content(
          R"({"protocol":"yaze-editor-control/v1","status":"error","error":"Editor did not process the command; cancelled without execution"})",
          "application/json");
      return;
    }
    res.status = 200;
    res.set_content(R"({"protocol":"yaze-editor-control/v1","status":"ok"})",
                    "application/json");
  });
  const int port = mock_editor.bind_to_any_port("127.0.0.1");
  ASSERT_GT(port, 0);
  std::thread server_thread([&]() { mock_editor.listen_after_bind(); });

  handlers::ProposalOpenCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--packet=" + proposal_file.string(),
                   "--port=" + std::to_string(port), "--format=json"},
                  nullptr, &output);

  mock_editor.stop();
  server_thread.join();

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(calls.load(), 2);
  EXPECT_EQ(seen_header, "1");
  EXPECT_EQ(seen_body["command"], "proposal.open_draft");
  const json out_doc = json::parse(output);
  EXPECT_EQ(out_doc["opened"], true);
  EXPECT_EQ(out_doc["transport"], "http_control");
  EXPECT_EQ(out_doc["launched"], false);

  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
}

TEST(ProposalOpenCommandTest, OfferCarriesIdentityFromRealStatusStateEnvelope) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tmp_dir = std::filesystem::temp_directory_path() /
                       ("yaze_prop_open_offer_" + std::to_string(stamp));
  std::filesystem::create_directories(tmp_dir);
  const auto proposal_file = tmp_dir / "proposal.json";
  {
    std::ofstream out(proposal_file, std::ios::binary);
    out << R"({"schema":"yaze.actor_proposal.v1","id":"actor-1"})";
  }

  // The real EditorManager::HandleControlCommand("status") reply nests the
  // session identity under "state".
  const std::string status_reply =
      R"({"status":"ok","state":{"pid":4242,"session_id":7,)"
      R"("project_path":"/tmp/oos.yazeproj","rom_path":"/tmp/oos.sfc",)"
      R"("rom_sha256":"abc123"}})";
  std::vector<json> seen_commands;
  json offer_body;
  handlers::ProposalOpenCommandHandler handler(
      [&](int /*port*/, const std::string& /*path*/,
          const std::string& json_body,
          const std::vector<std::pair<std::string, std::string>>&)
          -> absl::StatusOr<std::string> {
        const json body = json::parse(json_body);
        seen_commands.push_back(body);
        if (body.value("command", "") == "status") {
          return status_reply;
        }
        offer_body = body;
        return std::string(R"({"status":"ok"})");
      },
      [](const std::string&) { return false; },
      [](const handlers::ProposalOpenLaunchSpec&) {
        return handlers::ProposalOpenLaunchResult{};
      });

  std::string output;
  const absl::Status status =
      handler.Run({"--packet=" + proposal_file.string(), "--format=json"},
                  nullptr, &output);
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_EQ(seen_commands.size(), 2u);
  EXPECT_EQ(offer_body["command"], "proposal.offer");
  ASSERT_TRUE(offer_body.contains("expected"));
  const json& expected = offer_body["expected"];
  ASSERT_TRUE(expected.is_object());
  EXPECT_FALSE(expected.empty());
  EXPECT_EQ(expected.value("pid", -1), 4242);
  EXPECT_EQ(expected.value("session_id", -1), 7);
  EXPECT_EQ(expected.value("project_path", ""), "/tmp/oos.yazeproj");
  EXPECT_EQ(expected.value("rom_path", ""), "/tmp/oos.sfc");
  EXPECT_EQ(expected.value("rom_sha256", ""), "abc123");

  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
}

TEST(ProposalOpenCommandTest, FallsBackToBackgroundLaunchWhenUnreachable) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tmp_dir = std::filesystem::temp_directory_path() /
                       ("yaze_prop_open_launch_" + std::to_string(stamp));
  std::filesystem::create_directories(tmp_dir);
  const auto proposal_dir = tmp_dir / "room_36_draft";
  std::filesystem::create_directories(proposal_dir);
  {
    std::ofstream out(proposal_dir / "proposal.json", std::ios::binary);
    out << R"({"schema":"yaze.proposal-workbench.v1","id":"room-36"})";
  }

  std::string seen_control_header;
  handlers::ProposalOpenLaunchSpec captured_spec;
  int launch_calls = 0;

  handlers::ProposalOpenCommandHandler handler(
      [&](int /*port*/, const std::string& path,
          const std::string& /*json_body*/,
          const std::vector<std::pair<std::string, std::string>>& headers)
          -> absl::StatusOr<std::string> {
        EXPECT_EQ(path, "/api/v1/editor/control");
        for (const auto& [k, v] : headers) {
          if (k == "X-Yaze-Control") {
            seen_control_header = v;
          }
        }
        return absl::UnavailableError("connection refused");
      },
      [](const std::string&) { return false; },
      [&](const handlers::ProposalOpenLaunchSpec& spec) {
        ++launch_calls;
        captured_spec = spec;
        handlers::ProposalOpenLaunchResult r;
        r.launched = true;
        r.method = "mock_background";
        return r;
      });

  std::string output;
  const absl::Status status =
      handler.Run({"--packet=" + proposal_dir.string(),
                   "--app-path=/Applications/yaze.app", "--format=json"},
                  nullptr, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(seen_control_header, "1");
  EXPECT_EQ(launch_calls, 1);
  EXPECT_TRUE(captured_spec.background);
  EXPECT_TRUE(captured_spec.single_instance);
#if defined(__APPLE__)
  EXPECT_EQ(captured_spec.executable, "/usr/bin/open");
  ASSERT_GE(captured_spec.args.size(), 7u);
  EXPECT_EQ(captured_spec.args[0], "-g");
  EXPECT_EQ(captured_spec.args[1], "-a");
  EXPECT_EQ(captured_spec.args[2], "/Applications/yaze.app");
  EXPECT_EQ(captured_spec.args[3], "--env");
  EXPECT_EQ(captured_spec.args[4], "SDL_MAC_BACKGROUND_APP=1");
  EXPECT_EQ(captured_spec.args[5], "--args");
#else
  EXPECT_FALSE(captured_spec.executable.empty());
#endif

  const json out_doc = json::parse(output);
  EXPECT_EQ(out_doc["opened"], true);
  EXPECT_EQ(out_doc["transport"], "background_launch");
  EXPECT_EQ(out_doc["launched"], true);

  // Verify --no-launch rejects without calling launch callback.
  std::string no_launch_out;
  const absl::Status no_launch_status =
      handler.Run({"--packet=" + proposal_dir.string(), "--no-launch"}, nullptr,
                  &no_launch_out);
  EXPECT_TRUE(absl::IsUnavailable(no_launch_status));
  EXPECT_EQ(launch_calls, 1);

  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
}

TEST(ProposalOpenCommandTest,
     ColdFallbackMapsNonWorkbenchPacketsWithoutInvalidProposalOrProjectFlags) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tmp_dir = std::filesystem::temp_directory_path() /
                       ("yaze_prop_open_cold_" + std::to_string(stamp));
  std::filesystem::create_directories(tmp_dir);

  const auto project_file = tmp_dir / "oracle.yaze";
  {
    std::ofstream out(project_file, std::ios::binary);
    out << "[project]\nname=Test\n";
  }

  const auto overlay_file = tmp_dir / "dungeon_overlay.json";
  {
    std::ofstream out(overlay_file, std::ios::binary);
    out << R"({"format":"yaze-dungeon-proposal-overlay","version":1,"rooms":[18,"0x59"],"layers":[]})";
  }

  const auto live_ow_file = tmp_dir / "live_ow.json";
  {
    std::ofstream out(live_ow_file, std::ios::binary);
    out << R"({"schema":"yaze.overworld_live_proposal.v2","id":"ow-1","title":"Coast","map_id":"0x20"})";
  }

  const auto actor_file = tmp_dir / "actor.json";
  {
    std::ofstream out(actor_file, std::ios::binary);
    out << R"({"schema":"yaze.actor_proposal.v1","id":"actor-1","domain":"dungeon","target":287})";
  }

  const auto draft_dir = tmp_dir / "workbench_draft";
  std::filesystem::create_directories(draft_dir);
  {
    std::ofstream out(draft_dir / "proposal.json", std::ios::binary);
    out << R"({"schema":"yaze.proposal-workbench.v1","id":"room-36"})";
  }

  auto extract_app_args = [](const handlers::ProposalOpenLaunchSpec& spec) {
#if defined(__APPLE__)
    auto it = std::find(spec.args.begin(), spec.args.end(), "--args");
    if (it != spec.args.end()) {
      return std::vector<std::string>(std::next(it), spec.args.end());
    }
#endif
    return spec.args;
  };
  auto has_prefix = [](const std::vector<std::string>& args,
                       const std::string& prefix) {
    return std::any_of(args.begin(), args.end(), [&](const std::string& arg) {
      return arg.rfind(prefix, 0) == 0;
    });
  };
  auto has_exact = [](const std::vector<std::string>& args,
                      const std::string& exact) {
    return std::find(args.begin(), args.end(), exact) != args.end();
  };

  handlers::ProposalOpenLaunchSpec captured_spec;
  handlers::ProposalOpenCommandHandler handler(
      [](int /*port*/, const std::string& /*path*/,
         const std::string& /*json_body*/,
         const std::vector<std::pair<std::string, std::string>>&)
          -> absl::StatusOr<std::string> {
        return absl::UnavailableError("connection refused");
      },
      [](const std::string&) { return false; },
      [&](const handlers::ProposalOpenLaunchSpec& spec) {
        captured_spec = spec;
        handlers::ProposalOpenLaunchResult r;
        r.launched = true;
        r.method = "mock_background";
        return r;
      });

  // 1. Dungeon proposal overlay cold fallback uses --rom_file and scene flags.
  {
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--packet=" + overlay_file.string(),
                          "--project=" + project_file.string(),
                          "--app-path=/Applications/yaze.app", "--format=json"},
                         nullptr, &output)
                    .ok());
    const json out_doc = json::parse(output);
    EXPECT_EQ(out_doc["command"], "proposal.load");
    EXPECT_EQ(out_doc["cold_fallback"], "scene_overlay_fallback");
    const auto app_args = extract_app_args(captured_spec);
    EXPECT_FALSE(has_prefix(app_args, "--proposal="));
    EXPECT_FALSE(has_prefix(app_args, "--project="));
    EXPECT_TRUE(has_prefix(app_args, "--rom_file="));
    EXPECT_TRUE(has_exact(app_args, "--editor=Dungeon"));
    EXPECT_TRUE(has_exact(app_args, "--rooms=18,89"));
    EXPECT_TRUE(has_exact(app_args, "--open_panels=dungeon.workbench"));
  }

  // 2. Live overworld proposal cold fallback uses --editor=Overworld & --map.
  {
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--packet=" + live_ow_file.string(),
                          "--project=" + project_file.string(),
                          "--app-path=/Applications/yaze.app", "--format=json"},
                         nullptr, &output)
                    .ok());
    const json out_doc = json::parse(output);
    EXPECT_EQ(out_doc["command"], "proposal.offer");
    EXPECT_EQ(out_doc["cold_fallback"], "scene_live_overworld_fallback");
    const auto app_args = extract_app_args(captured_spec);
    EXPECT_FALSE(has_prefix(app_args, "--proposal="));
    EXPECT_FALSE(has_prefix(app_args, "--project="));
    EXPECT_TRUE(has_prefix(app_args, "--rom_file="));
    EXPECT_TRUE(has_exact(app_args, "--editor=Overworld"));
    EXPECT_TRUE(has_exact(app_args, "--map=32"));
    EXPECT_TRUE(has_exact(app_args, "--open_panels=overworld.proposals"));
  }

  // 3. Actor proposal cold fallback targets scene editor without --proposal=.
  {
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--packet=" + actor_file.string(),
                          "--app-path=/Applications/yaze.app", "--format=json"},
                         nullptr, &output)
                    .ok());
    const json out_doc = json::parse(output);
    EXPECT_EQ(out_doc["command"], "proposal.offer");
    EXPECT_EQ(out_doc["cold_fallback"], "scene_actor_fallback");
    const auto app_args = extract_app_args(captured_spec);
    EXPECT_FALSE(has_prefix(app_args, "--proposal="));
    EXPECT_FALSE(has_prefix(app_args, "--project="));
    EXPECT_TRUE(has_exact(app_args, "--editor=Dungeon"));
    EXPECT_TRUE(has_exact(app_args, "--room=287"));
    EXPECT_TRUE(has_exact(app_args, "--open_panels=proposal.workbench"));
  }

  // 4. Workbench draft preserves --proposal= and never passes invalid --project=.
  {
    std::string output;
    ASSERT_TRUE(handler
                    .Run({"--packet=" + draft_dir.string(),
                          "--project=" + project_file.string(),
                          "--app-path=/Applications/yaze.app", "--format=json"},
                         nullptr, &output)
                    .ok());
    const json out_doc = json::parse(output);
    EXPECT_EQ(out_doc["command"], "proposal.open_draft");
    EXPECT_EQ(out_doc["cold_fallback"], "proposal_workbench");
    const auto app_args = extract_app_args(captured_spec);
    EXPECT_TRUE(has_prefix(app_args, "--proposal="));
    EXPECT_FALSE(has_prefix(app_args, "--project="));
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
}

}  // namespace
}  // namespace yaze::cli::api
