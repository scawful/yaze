// Unit tests for ProjectBundleVerifyCommandHandler.
//
// Uses temp directories with synthetic .yazeproj bundles and .yaze files.
// No ROM fixture required.

#include "cli/handlers/rom/project_bundle_verify_commands.h"
#include "cli/handlers/rom/project_commands.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "core/project_editor_lock.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"
#include "util/rom_hash.h"

ABSL_DECLARE_FLAG(std::string, rom);

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

// RAII temp directory.
struct ScopedTempDir {
  fs::path path;
  ScopedTempDir() {
    path = ::yaze::test::UniqueTempPath("yaze_pbv_test");
    fs::create_directories(path);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string MakeProjectYaze(const std::string& name,
                            const std::string& rom = "rom") {
  return "[project]\nname=" + name + "\n\n[files]\nrom_filename=" + rom + "\n";
}

void CreateFullBundle(const fs::path& bundle_dir,
                      const std::string& name = "TestBundle") {
  fs::create_directories(bundle_dir);
  fs::create_directories(bundle_dir / "project");
  fs::create_directories(bundle_dir / "backups");
  fs::create_directories(bundle_dir / "output");

  // project.yaze
  {
    std::ofstream f(bundle_dir / "project.yaze",
                    std::ios::out | std::ios::binary);
    f << MakeProjectYaze(name);
  }

  // ROM file (minimal)
  {
    std::ofstream f(bundle_dir / "rom", std::ios::out | std::ios::binary);
    std::vector<char> rom_data(0x8000, 0);
    f.write(rom_data.data(), static_cast<std::streamsize>(rom_data.size()));
  }
}

// The formatter at depth 0 emits fields directly (no wrapping key).
const json& GetVerify(const json& doc) {
  return doc;
}

// ============================================================================
// Argument validation
// ============================================================================

TEST(ProjectBundleVerifyTest, MissingProjectArgFails) {
  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--format=json"}, nullptr, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(ProjectBundleVerifyTest, EmptyProjectArgFails) {
  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=", "--format=json"}, nullptr, &out);
  EXPECT_FALSE(status.ok());
}

// ============================================================================
// .yazeproj bundle verification
// ============================================================================

TEST(ProjectBundleVerifyTest, ValidBundlePasses) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "Test.yazeproj";
  CreateFullBundle(bundle);

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=" + bundle.string(), "--format=json"},
                            nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  const auto& verify = GetVerify(doc);
  EXPECT_TRUE(verify.value("ok", false));
  EXPECT_EQ(verify.value("status", ""), "pass");
  EXPECT_TRUE(verify.value("is_bundle", false));
  EXPECT_EQ(verify.value("fail_count", -1), 0);
}

TEST(ProjectBundleVerifyTest, BundleWithoutProjectYazeWarns) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "Bare.yazeproj";
  fs::create_directories(bundle);
  // No project.yaze — Open() auto-creates one

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=" + bundle.string(), "--format=json"},
                            nullptr, &out);
  // Should pass (auto-creation) or at least not fail hard
  auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  const auto& verify = GetVerify(doc);
  // The bundle_project_yaze check should be "warn"
  bool found_warn = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "bundle_project_yaze" &&
        chk.value("status", "") == "warn") {
      found_warn = true;
    }
  }
  EXPECT_TRUE(found_warn) << "Expected bundle_project_yaze warn\n" << out;
}

TEST(ProjectBundleVerifyTest, NonexistentPathFails) {
  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=/tmp/does_not_exist_xyzzy.yazeproj", "--format=json"},
      nullptr, &out);
  EXPECT_FALSE(status.ok());

  auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded());
  const auto& verify = GetVerify(doc);
  EXPECT_FALSE(verify.value("ok", true));
  EXPECT_GT(verify.value("fail_count", 0), 0);
}

TEST(ProjectBundleVerifyTest, UnrecognizedFormatFails) {
  ScopedTempDir tmp;
  fs::path bad_file = tmp.path / "test.bin";
  {
    std::ofstream f(bad_file);
    f << "data";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=" + bad_file.string(), "--format=json"},
                            nullptr, &out);
  EXPECT_FALSE(status.ok());

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  EXPECT_FALSE(verify.value("ok", true));
}

// ============================================================================
// .yaze file verification
// ============================================================================

TEST(ProjectBundleVerifyTest, ValidYazeFilePasses) {
  ScopedTempDir tmp;
  fs::path yaze_file = tmp.path / "test.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    f << MakeProjectYaze("TestProject", "myrom.sfc");
  }
  // Create the ROM file so the rom_accessible check passes
  {
    std::ofstream f(tmp.path / "myrom.sfc", std::ios::out | std::ios::binary);
    std::vector<char> rom_data(0x8000, 0);
    f.write(rom_data.data(), static_cast<std::streamsize>(rom_data.size()));
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  EXPECT_TRUE(verify.value("ok", false));
  EXPECT_FALSE(verify.value("is_bundle", true));
  EXPECT_EQ(verify.value("warn_count", -1), 0) << out;

  bool found_portability_pass = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "path_portability" &&
        chk.value("status", "") == "pass") {
      found_portability_pass = true;
    }
  }
  EXPECT_TRUE(found_portability_pass) << out;
}

TEST(ProjectBundleVerifyTest, MissingRomFails) {
  ScopedTempDir tmp;
  fs::path yaze_file = tmp.path / "test.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    f << MakeProjectYaze("TestProject", "nonexistent.sfc");
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  EXPECT_FALSE(status.ok());

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  EXPECT_FALSE(verify.value("ok", true));

  bool found_rom_fail = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "rom_accessible" &&
        chk.value("status", "") == "fail") {
      found_rom_fail = true;
    }
  }
  EXPECT_TRUE(found_rom_fail) << "Expected rom_accessible fail\n" << out;
}

TEST(ProjectBundleVerifyTest, ExplicitMissingHackManifestFails) {
  ScopedTempDir tmp;
  fs::path yaze_file = tmp.path / "test.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    f << MakeProjectYaze("TestProject", "rom.sfc")
      << "hack_manifest_file=manifests/missing.json\n";
  }
  {
    std::ofstream f(tmp.path / "rom.sfc", std::ios::out | std::ios::binary);
    std::vector<char> rom_data(0x8000, 0);
    f.write(rom_data.data(), static_cast<std::streamsize>(rom_data.size()));
  }
  // A conventional fallback must not mask a broken explicit reference.
  {
    std::ofstream f(tmp.path / "hack_manifest.json");
    f << "{}";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  EXPECT_FALSE(status.ok());

  auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  const auto& verify = GetVerify(doc);
  EXPECT_FALSE(verify.value("ok", true));

  bool found_manifest_fail = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "hack_manifest_ready" &&
        chk.value("status", "") == "fail") {
      found_manifest_fail = true;
    }
  }
  EXPECT_TRUE(found_manifest_fail) << "Expected hack_manifest_ready fail\n"
                                   << out;
}

TEST(ProjectBundleVerifyTest, ExplicitMalformedHackManifestFails) {
  ScopedTempDir tmp;
  fs::path yaze_file = tmp.path / "test.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    f << MakeProjectYaze("TestProject", "rom.sfc")
      << "hack_manifest_file=manifests/broken.json\n";
  }
  {
    std::ofstream f(tmp.path / "rom.sfc", std::ios::out | std::ios::binary);
    std::vector<char> rom_data(0x8000, 0);
    f.write(rom_data.data(), static_cast<std::streamsize>(rom_data.size()));
  }
  fs::create_directories(tmp.path / "manifests");
  {
    std::ofstream f(tmp.path / "manifests" / "broken.json");
    f << "{not-json";
  }
  // A valid conventional fallback must not mask the malformed explicit file.
  {
    std::ofstream f(tmp.path / "hack_manifest.json");
    f << "{}";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  EXPECT_FALSE(status.ok());

  auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  const auto& verify = GetVerify(doc);
  bool found_manifest_fail = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "hack_manifest_ready" &&
        chk.value("status", "") == "fail") {
      found_manifest_fail = true;
    }
  }
  EXPECT_TRUE(found_manifest_fail) << "Expected hack_manifest_ready fail\n"
                                   << out;
}

// ============================================================================
// Report file
// ============================================================================

TEST(ProjectBundleVerifyTest, ReportWritesJsonFile) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "Report.yazeproj";
  CreateFullBundle(bundle);
  fs::path report = tmp.path / "report.json";

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=" + bundle.string(),
                             "--report=" + report.string(), "--format=json"},
                            nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message();

  // Report file should exist and be valid JSON
  std::ifstream rf(report);
  ASSERT_TRUE(rf.is_open());
  std::string report_content((std::istreambuf_iterator<char>(rf)),
                             std::istreambuf_iterator<char>());
  auto report_doc = json::parse(report_content, nullptr, false);
  ASSERT_FALSE(report_doc.is_discarded()) << report_content;
  EXPECT_TRUE(report_doc.value("ok", false));
  EXPECT_TRUE(report_doc.contains("checks"));
}

TEST(ProjectBundleVerifyTest, AbsolutePathsWarn) {
  ScopedTempDir tmp;
  fs::path yaze_file = tmp.path / "abs.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    // Use an absolute ROM path to trigger portability warning
    f << "[project]\nname=AbsTest\n\n[files]\nrom_filename=/absolute/path/"
         "rom.sfc\n";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  // ROM not found → fail. But portability warning should still appear.

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);

  bool found_portability_warn = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "path_portability" &&
        chk.value("status", "") == "warn") {
      found_portability_warn = true;
    }
  }
  EXPECT_TRUE(found_portability_warn) << "Expected path_portability warn\n"
                                      << out;
}

TEST(ProjectBundleVerifyTest, AdditionalRomsNonFirstAbsolutePathWarns) {
  ScopedTempDir tmp;
  const fs::path yaze_file = tmp.path / "additional_roms.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    f << MakeProjectYaze("AdditionalRoms", "rom.sfc")
      << "additional_roms=relative.sfc,/absolute/second.sfc\n";
  }
  {
    std::ofstream rom(tmp.path / "rom.sfc", std::ios::out | std::ios::binary);
    const std::vector<char> data(0x8000, 0);
    rom.write(data.data(), static_cast<std::streamsize>(data.size()));
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_absolute_entry = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    if (chk.value("name", "") == "path_portability" &&
        chk.value("status", "") == "warn") {
      found_absolute_entry =
          chk.value("detail", "").find("/absolute/second.sfc") !=
          std::string::npos;
    }
  }
  EXPECT_TRUE(found_absolute_entry) << out;
}

TEST(ProjectBundleVerifyTest, WindowsDriveAndUncPathsWarnOnAnyHost) {
  ScopedTempDir tmp;
  const fs::path yaze_file = tmp.path / "windows_paths.yaze";
  {
    std::ofstream f(yaze_file, std::ios::out | std::ios::binary);
    f << MakeProjectYaze("WindowsPaths", "rom.sfc")
      << "code_folder=C:\\Oracle\\asm\n"
      << "assets_folder=\\\\server\\share\\assets\n";
  }
  {
    std::ofstream rom(tmp.path / "rom.sfc", std::ios::out | std::ios::binary);
    const std::vector<char> data(0x8000, 0);
    rom.write(data.data(), static_cast<std::streamsize>(data.size()));
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--project=" + yaze_file.string(), "--format=json"}, nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_drive_path = false;
  bool found_unc_path = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    if (chk.value("name", "") != "path_portability" ||
        chk.value("status", "") != "warn") {
      continue;
    }
    const std::string detail = chk.value("detail", "");
    found_drive_path = detail.find("C:\\Oracle\\asm") != std::string::npos;
    found_unc_path =
        detail.find("\\\\server\\share\\assets") != std::string::npos;
  }
  EXPECT_TRUE(found_drive_path) << out;
  EXPECT_TRUE(found_unc_path) << out;
}

// ============================================================================
// Nested path resolution (P0-01 integration)
// ============================================================================

TEST(ProjectBundleVerifyTest, NestedPathResolvesToBundleRoot) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "Nested.yazeproj";
  CreateFullBundle(bundle);

  // Point at a file INSIDE the bundle
  fs::path nested = bundle / "project.yaze";

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=" + nested.string(), "--format=json"},
                            nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  EXPECT_TRUE(verify.value("ok", false));
  EXPECT_TRUE(verify.value("is_bundle", false));
}

// ============================================================================
// --check-rom-hash tests
// ============================================================================

TEST(ProjectBundleVerifyTest,
     LegacyCrc32RequiresExactLoadedBytesAndNeverRewrites) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "rom.sfc";
  std::vector<uint8_t> data(0x8000, 0x2a);
  const auto identity =
      util::ComputeRomIdentityHashes(data.data(), data.size());
  ASSERT_NE(identity.crc32, identity.legacy_crc32);
  const fs::path project_path = tmp.path / "legacy.yaze";
  {
    std::ofstream project(project_path);
    project << MakeProjectYaze("Legacy", "rom.sfc")
            << "\n[rom]\nexpected_hash=" << identity.legacy_crc32 << "\n";
  }
  const auto project_hash = util::ComputeFileSha1Hex(project_path.string());
  handlers::ProjectBundleVerifyCommandHandler handler;
  for (bool wrong_rom : {false, true}) {
    data[0] = wrong_rom ? 0x2b : 0x2a;
    {
      std::ofstream rom(rom_path, std::ios::binary);
      rom.write(reinterpret_cast<const char*>(data.data()), data.size());
    }
    const auto rom_hash = util::ComputeFileSha1Hex(rom_path.string());
    std::string out;
    const auto status = handler.Run({"--project=" + project_path.string(),
                                     "--check-rom-hash", "--format=json"},
                                    nullptr, &out);
    EXPECT_EQ(status.ok(), !wrong_rom) << out;
    EXPECT_NE(
        out.find(wrong_rom ? "CRC32 mismatch" : "Legacy Yaze CRC32 match"),
        std::string::npos);
    EXPECT_EQ(util::ComputeFileSha1Hex(project_path.string()), project_hash);
    EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), rom_hash);
  }
}

TEST(ProjectBundleVerifyTest, CheckStandaloneCrc32HashUsesLoadedRomBytes) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "rom.sfc";
  const std::vector<uint8_t> data(0x8000, 0x2A);
  {
    std::ofstream rom(rom_path, std::ios::out | std::ios::binary);
    rom.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
  const std::string crc32 =
      yaze::util::ComputeRomHash(data.data(), data.size());
  ASSERT_EQ(crc32.size(), 8);

  const fs::path project_path = tmp.path / "standalone.yaze";
  {
    std::ofstream project(project_path);
    project << MakeProjectYaze("Standalone", "rom.sfc")
            << "\n[rom]\nexpected_hash=" << crc32 << "\n";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--project=" + project_path.string(),
                                   "--check-rom-hash", "--format=json"},
                                  nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_crc32_pass = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_crc32_pass |=
        chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "pass" &&
        chk.value("detail", "").find("CRC32 match") != std::string::npos;
  }
  EXPECT_TRUE(found_crc32_pass) << out;
}

TEST(ProjectBundleVerifyTest, CheckStandaloneSha1HashUsesLoadedRomBytes) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "rom.sfc";
  const std::vector<uint8_t> data(0x8000, 0x2A);
  {
    std::ofstream rom(rom_path, std::ios::out | std::ios::binary);
    rom.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
  const std::string sha1 = yaze::util::ComputeSha1Hex(data.data(), data.size());
  ASSERT_FALSE(sha1.empty());

  const fs::path project_path = tmp.path / "standalone.yaze";
  {
    std::ofstream project(project_path);
    project << MakeProjectYaze("Standalone", "rom.sfc")
            << "\n[rom]\nexpected_hash=" << sha1 << "\n";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--project=" + project_path.string(),
                                   "--check-rom-hash", "--format=json"},
                                  nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_pass = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_pass |= chk.value("name", "") == "rom_hash_check" &&
                  chk.value("status", "") == "pass";
  }
  EXPECT_TRUE(found_pass) << out;
}

TEST(ProjectBundleVerifyTest, CheckStandaloneHashStripsSmcHeader) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "headered.sfc";
  const std::vector<uint8_t> header(0x200, 0x7E);
  const std::vector<uint8_t> data(0x100000, 0x2A);
  {
    std::ofstream rom(rom_path, std::ios::out | std::ios::binary);
    rom.write(reinterpret_cast<const char*>(header.data()),
              static_cast<std::streamsize>(header.size()));
    rom.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
  const std::string crc32 =
      yaze::util::ComputeRomHash(data.data(), data.size());

  const fs::path project_path = tmp.path / "standalone.yaze";
  {
    std::ofstream project(project_path);
    project << MakeProjectYaze("Standalone", "headered.sfc")
            << "\n[rom]\nexpected_hash=" << crc32 << "\n";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--project=" + project_path.string(),
                                   "--check-rom-hash", "--format=json"},
                                  nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_pass = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_pass |= chk.value("name", "") == "rom_hash_check" &&
                  chk.value("status", "") == "pass";
  }
  EXPECT_TRUE(found_pass) << out;
}

TEST(ProjectBundleVerifyTest, CheckStandaloneHashRejectsEmbeddedWhitespace) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "rom.sfc";
  {
    std::ofstream rom(rom_path, std::ios::out | std::ios::binary);
    const std::vector<char> data(0x8000, 0x2A);
    rom.write(data.data(), static_cast<std::streamsize>(data.size()));
  }
  const fs::path project_path = tmp.path / "standalone.yaze";
  {
    std::ofstream project(project_path);
    project << MakeProjectYaze("Standalone", "rom.sfc")
            << "\n[rom]\nexpected_hash=" << std::string(20, '0') << " "
            << std::string(20, '0') << "\n";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--project=" + project_path.string(),
                                   "--check-rom-hash", "--format=json"},
                                  nullptr, &out);
  EXPECT_FALSE(status.ok());

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_metadata_fail = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_metadata_fail |=
        chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "fail" &&
        chk.value("detail", "").find("expected_hash") != std::string::npos;
  }
  EXPECT_TRUE(found_metadata_fail) << out;
}

TEST(ProjectBundleVerifyTest, CheckStandaloneRomHashMismatchFails) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "rom.sfc";
  {
    std::ofstream rom(rom_path, std::ios::out | std::ios::binary);
    const std::vector<char> data(0x8000, 0x2A);
    rom.write(data.data(), static_cast<std::streamsize>(data.size()));
  }
  const fs::path project_path = tmp.path / "standalone.yaze";
  {
    std::ofstream project(project_path);
    project << MakeProjectYaze("Standalone", "rom.sfc")
            << "\n[rom]\nexpected_hash="
            << "0000000000000000000000000000000000000000\n";
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--project=" + project_path.string(),
                                   "--check-rom-hash", "--format=json"},
                                  nullptr, &out);
  EXPECT_FALSE(status.ok());

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_fail = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_fail |= chk.value("name", "") == "rom_hash_check" &&
                  chk.value("status", "") == "fail";
  }
  EXPECT_TRUE(found_fail) << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashSkippedByDefault) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "HashSkip.yazeproj";
  CreateFullBundle(bundle);

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run({"--project=" + bundle.string(), "--format=json"},
                            nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message();

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  // No rom_hash_check should appear when flag not set
  bool found_hash_check = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "rom_hash_check") {
      found_hash_check = true;
    }
  }
  EXPECT_FALSE(found_hash_check) << "hash check should not run without flag";
}

TEST(ProjectBundleVerifyTest, CheckRomHashNoManifestWarns) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "NoManifest.yazeproj";
  CreateFullBundle(bundle);
  // Bundle has no manifest.json by default

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  // Should still pass overall (warn, not fail)
  EXPECT_TRUE(status.ok()) << status.message();

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  bool found_warn = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "warn") {
      found_warn = true;
    }
  }
  EXPECT_TRUE(found_warn) << "Expected rom_hash_check warn\n" << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashMatchPasses) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "HashMatch.yazeproj";
  CreateFullBundle(bundle);

  // Compute actual SHA1 of the rom file
  fs::path rom_path = bundle / "rom";
  std::string actual_sha1 = yaze::util::ComputeFileSha1Hex(rom_path.string());
  ASSERT_FALSE(actual_sha1.empty());

  // Write manifest.json with correct hash
  {
    nlohmann::json manifest;
    manifest["rom_sha1"] = actual_sha1;
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  bool found_pass = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "pass") {
      found_pass = true;
    }
  }
  EXPECT_TRUE(found_pass) << "Expected rom_hash_check pass\n" << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashAcceptsIosRomChecksum) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "IosHash.yazeproj";
  CreateFullBundle(bundle);

  const std::string actual_sha1 =
      yaze::util::ComputeFileSha1Hex((bundle / "rom").string());
  ASSERT_FALSE(actual_sha1.empty());
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = actual_sha1;
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_pass = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_pass |=
        chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "pass" &&
        chk.value("detail", "").find("romChecksum") != std::string::npos;
  }
  EXPECT_TRUE(found_pass) << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashAcceptsMatchingSchemaFields) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "DualHash.yazeproj";
  CreateFullBundle(bundle);

  const std::string actual_sha1 =
      yaze::util::ComputeFileSha1Hex((bundle / "rom").string());
  ASSERT_FALSE(actual_sha1.empty());
  std::string uppercase_sha1 = actual_sha1;
  for (char& ch : uppercase_sha1) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = actual_sha1;
    manifest["rom_sha1"] = "  " + uppercase_sha1 + "\n";
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_dual_field_pass = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_dual_field_pass |=
        chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "pass" &&
        chk.value("detail", "").find("romChecksum/rom_sha1") !=
            std::string::npos;
  }
  EXPECT_TRUE(found_dual_field_pass) << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashRejectsSchemaFieldDisagreement) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "ConflictingHash.yazeproj";
  CreateFullBundle(bundle);

  const std::string actual_sha1 =
      yaze::util::ComputeFileSha1Hex((bundle / "rom").string());
  ASSERT_FALSE(actual_sha1.empty());
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = actual_sha1;
    manifest["rom_sha1"] = "0000000000000000000000000000000000000000";
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_FALSE(status.ok());

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_disagreement = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_disagreement |=
        chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "fail" &&
        chk.value("detail", "").find("disagree") != std::string::npos;
  }
  EXPECT_TRUE(found_disagreement) << out;
}

// Exhaustive matrix over the two recognized manifest hash fields. Covers the
// contract that a recognized field whose trimmed string value is empty means
// "no digest recorded" rather than "malformed manifest".

// Placeholder replaced with the bundled ROM's real SHA1 before the manifest is
// written, so the table can stay declarative.
constexpr const char* kActualSha1Token = "<actual-sha1>";
constexpr const char* kOtherSha1 = "0000000000000000000000000000000000000000";

enum class HashOutcome { kPass, kWarn, kFail };

struct BundleHashFieldCase {
  const char* name;
  // nullopt means the key is absent from manifest.json entirely.
  std::optional<json> rom_checksum;
  std::optional<json> rom_sha1;
  HashOutcome outcome;
  // Substring the rom_hash_check detail must contain.
  const char* detail_substring;
};

json ResolveFieldValue(const json& value, const std::string& actual_sha1) {
  if (value.is_string() && value.get<std::string>() == kActualSha1Token) {
    return actual_sha1;
  }
  return value;
}

TEST(ProjectBundleVerifyTest, BundleManifestHashFieldMatrix) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "HashMatrix.yazeproj";
  CreateFullBundle(bundle);
  const std::string actual_sha1 =
      yaze::util::ComputeFileSha1Hex((bundle / "rom").string());
  ASSERT_EQ(actual_sha1.size(), 40u);
  ASSERT_NE(actual_sha1, kOtherSha1);

  const std::vector<BundleHashFieldCase> cases = {
      // --- Absent / empty: unavailable, not malformed. ---
      {"BothAbsent", std::nullopt, std::nullopt, HashOutcome::kWarn,
       "No usable romChecksum or rom_sha1 digest"},
      {"RomChecksumEmptyOnly", json(""), std::nullopt, HashOutcome::kWarn,
       "No usable romChecksum or rom_sha1 digest"},
      {"RomChecksumWhitespaceOnly", json("  \n\t "), std::nullopt,
       HashOutcome::kWarn, "No usable romChecksum or rom_sha1 digest"},
      {"RomSha1EmptyOnly", std::nullopt, json(""), HashOutcome::kWarn,
       "No usable romChecksum or rom_sha1 digest"},
      {"RomSha1WhitespaceOnly", std::nullopt, json("\t"), HashOutcome::kWarn,
       "No usable romChecksum or rom_sha1 digest"},
      {"BothEmpty", json(""), json(""), HashOutcome::kWarn,
       "No usable romChecksum or rom_sha1 digest"},
      {"BothWhitespace", json(" "), json("\n"), HashOutcome::kWarn,
       "No usable romChecksum or rom_sha1 digest"},

      // --- One valid field, sibling empty: the valid field is used. ---
      {"RomChecksumValidRomSha1Empty", json(kActualSha1Token), json(""),
       HashOutcome::kPass, "SHA1 match (romChecksum)"},
      {"RomChecksumValidRomSha1Whitespace", json(kActualSha1Token),
       json("   \n"), HashOutcome::kPass, "SHA1 match (romChecksum)"},
      {"RomSha1ValidRomChecksumEmpty", json(""), json(kActualSha1Token),
       HashOutcome::kPass, "SHA1 match (rom_sha1)"},
      {"RomSha1ValidRomChecksumWhitespace", json(" \t "),
       json(kActualSha1Token), HashOutcome::kPass, "SHA1 match (rom_sha1)"},

      // --- Single populated field, sibling absent. ---
      {"RomChecksumValidOnly", json(kActualSha1Token), std::nullopt,
       HashOutcome::kPass, "SHA1 match (romChecksum)"},
      {"RomSha1ValidOnly", std::nullopt, json(kActualSha1Token),
       HashOutcome::kPass, "SHA1 match (rom_sha1)"},

      // --- Both populated and in agreement. ---
      {"MatchingValidPair", json(kActualSha1Token), json(kActualSha1Token),
       HashOutcome::kPass, "SHA1 match (romChecksum/rom_sha1)"},

      // --- Non-string values still fail, even when the sibling is usable. ---
      {"RomChecksumNumberFails", json(1234), std::nullopt, HashOutcome::kFail,
       "manifest.json romChecksum must be a string"},
      {"RomChecksumNullFails", json(nullptr), json(kActualSha1Token),
       HashOutcome::kFail, "manifest.json romChecksum must be a string"},
      {"RomChecksumObjectFails", json::object({{"sha1", "x"}}), json(""),
       HashOutcome::kFail, "manifest.json romChecksum must be a string"},
      {"RomSha1NumberFails", std::nullopt, json(1234), HashOutcome::kFail,
       "manifest.json rom_sha1 must be a string"},
      {"RomSha1ArrayFails", json(""), json::array({"x"}), HashOutcome::kFail,
       "manifest.json rom_sha1 must be a string"},
      {"RomSha1BoolFails", json(kActualSha1Token), json(true),
       HashOutcome::kFail, "manifest.json rom_sha1 must be a string"},

      // --- Non-empty invalid values still fail. ---
      {"RomChecksumNonHexFails", json("not-a-sha1"), std::nullopt,
       HashOutcome::kFail,
       "manifest.json romChecksum must be 40 hexadecimal characters"},
      {"RomChecksumShortFails", json(std::string(39, 'a')), json(""),
       HashOutcome::kFail,
       "manifest.json romChecksum must be 40 hexadecimal characters"},
      {"RomSha1LongFails", std::nullopt, json(std::string(41, 'a')),
       HashOutcome::kFail,
       "manifest.json rom_sha1 must be 40 hexadecimal characters"},
      {"RomSha1EmbeddedSpaceFails", json(""),
       json(std::string(20, 'a') + " " + std::string(19, 'a')),
       HashOutcome::kFail,
       "manifest.json rom_sha1 must be 40 hexadecimal characters"},

      // --- Two populated valid fields that disagree. ---
      {"DisagreementFails", json(kActualSha1Token), json(kOtherSha1),
       HashOutcome::kFail,
       "manifest.json romChecksum and rom_sha1 fields disagree"},
      {"DisagreementReversedFails", json(kOtherSha1), json(kActualSha1Token),
       HashOutcome::kFail,
       "manifest.json romChecksum and rom_sha1 fields disagree"},

      // --- Empty sibling must not mask a genuine ROM mismatch. ---
      {"MismatchWithEmptySiblingFails", json(kOtherSha1), json(""),
       HashOutcome::kFail, "SHA1 mismatch"},
  };

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    json manifest = json::object();
    if (test_case.rom_checksum.has_value()) {
      manifest["romChecksum"] =
          ResolveFieldValue(*test_case.rom_checksum, actual_sha1);
    }
    if (test_case.rom_sha1.has_value()) {
      manifest["rom_sha1"] =
          ResolveFieldValue(*test_case.rom_sha1, actual_sha1);
    }
    {
      std::ofstream mf(bundle / "manifest.json",
                       std::ios::out | std::ios::binary | std::ios::trunc);
      mf << manifest.dump(2);
    }

    handlers::ProjectBundleVerifyCommandHandler handler;
    std::string out;
    const auto status = handler.Run(
        {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
        nullptr, &out);
    if (test_case.outcome == HashOutcome::kFail) {
      EXPECT_FALSE(status.ok()) << out;
    } else {
      EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;
    }

    const auto doc = json::parse(out, nullptr, false);
    ASSERT_FALSE(doc.is_discarded()) << out;
    const char* expected_status =
        test_case.outcome == HashOutcome::kPass
            ? "pass"
            : (test_case.outcome == HashOutcome::kWarn ? "warn" : "fail");
    bool found_expected_check = false;
    for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
      if (chk.value("name", "") != "rom_hash_check") {
        continue;
      }
      found_expected_check |=
          chk.value("status", "") == expected_status &&
          chk.value("detail", "").find(test_case.detail_substring) !=
              std::string::npos;
    }
    EXPECT_TRUE(found_expected_check)
        << "expected rom_hash_check " << expected_status << " containing \""
        << test_case.detail_substring << "\"\n"
        << out;
  }
}

TEST(ProjectBundleVerifyTest, CheckBundleHashIncludesSmcHeader) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "HeaderedHash.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  const std::vector<uint8_t> header(0x200, 0x7E);
  const std::vector<uint8_t> data(0x100000, 0x2A);
  {
    std::ofstream rom(rom_path,
                      std::ios::out | std::ios::binary | std::ios::trunc);
    rom.write(reinterpret_cast<const char*>(header.data()),
              static_cast<std::streamsize>(header.size()));
    rom.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }

  const std::string raw_file_sha1 =
      yaze::util::ComputeFileSha1Hex(rom_path.string());
  const std::string loaded_bytes_sha1 =
      yaze::util::ComputeSha1Hex(data.data(), data.size());
  ASSERT_FALSE(raw_file_sha1.empty());
  ASSERT_NE(raw_file_sha1, loaded_bytes_sha1);
  {
    nlohmann::json manifest;
    manifest["rom_sha1"] = raw_file_sha1;
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found_pass = false;
  for (const auto& chk : GetVerify(doc).value("checks", json::array())) {
    found_pass |=
        chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "pass" &&
        chk.value("detail", "").find("SHA1 match") != std::string::npos;
  }
  EXPECT_TRUE(found_pass) << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashMatchNormalizesCaseAndWhitespace) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "HashNormalize.yazeproj";
  CreateFullBundle(bundle);

  fs::path rom_path = bundle / "rom";
  std::string actual_sha1 = yaze::util::ComputeFileSha1Hex(rom_path.string());
  ASSERT_FALSE(actual_sha1.empty());

  // Manifest hash intentionally uppercased and padded with whitespace.
  std::string normalized = actual_sha1;
  for (char& ch : normalized) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  {
    nlohmann::json manifest;
    manifest["rom_sha1"] =
        std::string("  \n\t") + normalized + std::string("  ");
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  bool found_pass = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "pass") {
      found_pass = true;
    }
  }
  EXPECT_TRUE(found_pass) << "Expected normalized rom_hash_check pass\n" << out;
}

TEST(ProjectBundleVerifyTest, CheckRomHashMismatchFails) {
  ScopedTempDir tmp;
  fs::path bundle = tmp.path / "HashBad.yazeproj";
  CreateFullBundle(bundle);

  // Write manifest with wrong hash
  {
    nlohmann::json manifest;
    manifest["rom_sha1"] = "0000000000000000000000000000000000000000";
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary);
    mf << manifest.dump(2);
  }

  handlers::ProjectBundleVerifyCommandHandler handler;
  std::string out;
  auto status = handler.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &out);
  EXPECT_FALSE(status.ok());

  auto doc = json::parse(out, nullptr, false);
  const auto& verify = GetVerify(doc);
  bool found_fail = false;
  for (const auto& chk : verify.value("checks", json::array())) {
    if (chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "fail") {
      found_fail = true;
    }
  }
  EXPECT_TRUE(found_fail) << "Expected rom_hash_check fail\n" << out;
}

// ============================================================================
// project-adopt-rom tests
// ============================================================================

std::string ReadTextFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

void WriteRomFill(const fs::path& path, size_t size, uint8_t fill) {
  std::vector<uint8_t> data(size, fill);
  std::ofstream out(path, std::ios::out | std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
}

struct ScopedGlobalRomFlag {
  std::string previous;
  explicit ScopedGlobalRomFlag(const std::string& value)
      : previous(absl::GetFlag(FLAGS_rom)) {
    absl::SetFlag(&FLAGS_rom, value);
  }
  ~ScopedGlobalRomFlag() { absl::SetFlag(&FLAGS_rom, previous); }
};

TEST(ProjectAdoptRomTest,
     IdentityMismatchAdoptedUpdatesDescriptorManifestAndLedger) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "Adopt.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x11);
  const std::string rom_v1_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto rom_v1_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_v1_sha256_or.ok());

  // Seed project.yaze and manifest.json with stale hashes.
  {
    std::ofstream pf(bundle / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("AdoptTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=reconcile after promote_live_rom", "--format=json"},
                nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("status", ""), "adopted");
  EXPECT_TRUE(doc.value("changed", false));
  EXPECT_FALSE(doc.value("dry_run", true));
  EXPECT_EQ(doc.value("old_expected_hash", ""), kOtherSha1);
  EXPECT_EQ(doc.value("new_expected_hash", ""), rom_v1_sha1);
  EXPECT_EQ(doc.value("old_sha256", ""), "");
  EXPECT_EQ(doc.value("new_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(doc.value("reason", ""), "reconcile after promote_live_rom");
  EXPECT_TRUE(doc.value("descriptor_updated", false));
  EXPECT_TRUE(doc.value("manifest_updated", false));
  EXPECT_TRUE(doc.value("record_written", false));

  // Bundle verification with --check-rom-hash must now pass.
  handlers::ProjectBundleVerifyCommandHandler verify;
  std::string verify_out;
  auto verify_status = verify.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &verify_out);
  EXPECT_TRUE(verify_status.ok()) << verify_status.message() << "\n"
                                  << verify_out;

  // Second out-of-band ROM write -> adopting again records BOTH old and new SHA-256.
  WriteRomFill(rom_path, 0x8000, 0x22);
  const std::string rom_v2_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto rom_v2_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_v2_sha256_or.ok());
  ASSERT_NE(*rom_v1_sha256_or, *rom_v2_sha256_or);

  std::string out2;
  auto status2 =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=restore from backup", "--format=json"},
                nullptr, &out2);
  ASSERT_TRUE(status2.ok()) << status2.message() << "\n" << out2;

  const auto doc2 = json::parse(out2, nullptr, false);
  ASSERT_FALSE(doc2.is_discarded()) << out2;
  EXPECT_EQ(doc2.value("status", ""), "adopted");
  EXPECT_EQ(doc2.value("old_expected_hash", ""), rom_v1_sha1);
  EXPECT_EQ(doc2.value("new_expected_hash", ""), rom_v2_sha1);
  EXPECT_EQ(doc2.value("old_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(doc2.value("new_sha256", ""), *rom_v2_sha256_or);
  EXPECT_EQ(doc2.value("reason", ""), "restore from backup");

  const fs::path ledger = bundle / ".workspace" / "rom-adoptions.jsonl";
  ASSERT_TRUE(fs::exists(ledger));
  std::istringstream lines(ReadTextFile(ledger));
  std::vector<json> entries;
  for (std::string line; std::getline(lines, line);) {
    if (!line.empty()) {
      auto parsed = json::parse(line, nullptr, false);
      ASSERT_FALSE(parsed.is_discarded()) << line;
      entries.push_back(std::move(parsed));
    }
  }
  ASSERT_EQ(entries.size(), 2u);
  EXPECT_EQ(entries[0].value("new_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(entries[1].value("old_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(entries[1].value("new_sha256", ""), *rom_v2_sha256_or);
  EXPECT_EQ(entries[1].value("reason", ""), "restore from backup");
}

TEST(ProjectAdoptRomTest, UnchangedRomIsNoOp) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "Unchanged.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x33);
  const std::string actual_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto actual_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(actual_sha256_or.ok());

  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("UnchangedTest")
       << "\n[rom]\nexpected_hash=" << actual_sha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = actual_sha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);
  const std::string manifest_before = ReadTextFile(manifest_file);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=noop check", "--format=json"},
                nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("status", ""), "noop");
  EXPECT_FALSE(doc.value("changed", true));
  EXPECT_FALSE(doc.value("descriptor_updated", true));
  EXPECT_FALSE(doc.value("manifest_updated", true));
  EXPECT_FALSE(doc.value("record_written", true));
  EXPECT_EQ(doc.value("new_sha256", ""), *actual_sha256_or);
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_EQ(ReadTextFile(manifest_file), manifest_before);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

TEST(ProjectAdoptRomTest, DryRunDoesNotMutateProjectManifestOrLedger) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "DryRun.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x44);
  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("DryRunTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);
  const std::string manifest_before = ReadTextFile(manifest_file);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=preview", "--dry-run", "--format=json"},
                nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("status", ""), "dry_run");
  EXPECT_TRUE(doc.value("changed", false));
  EXPECT_TRUE(doc.value("dry_run", false));
  EXPECT_FALSE(doc.value("descriptor_updated", true));
  EXPECT_FALSE(doc.value("manifest_updated", true));
  EXPECT_FALSE(doc.value("record_written", true));
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_EQ(ReadTextFile(manifest_file), manifest_before);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

TEST(ProjectAdoptRomTest, RefusesWhenEditorLockIsLive) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "Locked.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x55);
  const fs::path project_file = bundle / "project.yaze";
  const fs::path lock_file = tmp.path / ".rom-editor.lock";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("LockedTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1
       << "\neditor_lock_file=../.rom-editor.lock\n";
  }
  // pid=0 is treated as live across all platforms by InspectEditorLockFile.
  {
    core::EditorLockRecord rec;
    rec.owner = "yaze-editor";
    rec.pid = 0;
    rec.since = "2026-12-13T12:00:00+00:00";
    std::ofstream lf(lock_file, std::ios::out | std::ios::binary);
    lf << core::SerializeEditorLock(rec);
  }
  const std::string project_before = ReadTextFile(project_file);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=should fail", "--format=json"},
                nullptr, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("yaze-editor"),
            std::string::npos);
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

TEST(ProjectAdoptRomTest, RefusesWhenEditorLockIsUnreadable) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "CorruptLock.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x56);
  const fs::path project_file = bundle / "project.yaze";
  const fs::path lock_file = tmp.path / ".rom-editor.lock";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("CorruptLockTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1
       << "\neditor_lock_file=../.rom-editor.lock\n";
  }
  {
    std::ofstream lf(lock_file, std::ios::out | std::ios::binary);
    lf << "{not valid json";
  }
  const std::string project_before = ReadTextFile(project_file);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status = adopt.Run({"--project=" + bundle.string(),
                           "--rom=" + rom_path.string(), "--format=json"},
                          nullptr, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReadTextFile(project_file), project_before);
}

#if defined(__APPLE__) || defined(__linux__)
TEST(ProjectAdoptRomTest, AllowsStaleEditorLockOnPosix) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "StaleLock.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x57);
  const fs::path project_file = bundle / "project.yaze";
  const fs::path lock_file = tmp.path / ".rom-editor.lock";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("StaleLockTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1
       << "\neditor_lock_file=../.rom-editor.lock\n";
  }
  {
    core::EditorLockRecord rec;
    rec.owner = "crashed-yaze";
    rec.pid = static_cast<long>(::getpid());
    rec.start = "Mon Jan  1 00:00:00 1970";
    rec.since = "2026-12-13T12:00:00+00:00";
    std::ofstream lf(lock_file, std::ios::out | std::ios::binary);
    lf << core::SerializeEditorLock(rec);
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=stale lock recovery", "--format=json"},
                nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("status", ""), "adopted");
}
#endif

TEST(ProjectAdoptRomTest, RejectsUnrelatedRomPath) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "MismatchPath.yazeproj";
  CreateFullBundle(bundle);

  const fs::path other_rom = tmp.path / "other.sfc";
  WriteRomFill(other_rom, 0x8000, 0x66);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status = adopt.Run({"--project=" + bundle.string(),
                           "--rom=" + other_rom.string(), "--format=json"},
                          nullptr, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
}

TEST(ProjectAdoptRomTest, UpdatesDualManifestHashFieldsWithoutDisagreement) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "DualManifest.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x77);
  {
    std::ofstream pf(bundle / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("DualManifestTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    manifest["rom_sha1"] = kOtherSha1;
    std::ofstream mf(bundle / "manifest.json",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status = adopt.Run({"--project=" + bundle.string(),
                           "--rom=" + rom_path.string(), "--format=json"},
                          nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;

  handlers::ProjectBundleVerifyCommandHandler verify;
  std::string verify_out;
  auto verify_status = verify.Run(
      {"--project=" + bundle.string(), "--check-rom-hash", "--format=json"},
      nullptr, &verify_out);
  EXPECT_TRUE(verify_status.ok()) << verify_status.message() << "\n"
                                  << verify_out;
}

TEST(ProjectAdoptRomTest, StandaloneHeaderedRomStripsSmcForExpectedHash) {
  ScopedTempDir tmp;
  const fs::path rom_path = tmp.path / "headered.sfc";
  const std::vector<uint8_t> header(0x200, 0x7E);
  const std::vector<uint8_t> body(0x100000, 0x2A);
  {
    std::ofstream rom(rom_path, std::ios::out | std::ios::binary);
    rom.write(reinterpret_cast<const char*>(header.data()),
              static_cast<std::streamsize>(header.size()));
    rom.write(reinterpret_cast<const char*>(body.data()),
              static_cast<std::streamsize>(body.size()));
  }
  const std::string body_sha1 = util::ComputeSha1Hex(body.data(), body.size());
  const std::string raw_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  ASSERT_NE(body_sha1, raw_sha1);

  const fs::path project_path = tmp.path / "standalone.yaze";
  {
    std::ofstream pf(project_path, std::ios::out | std::ios::binary);
    pf << MakeProjectYaze("StandaloneHeadered", "headered.sfc")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status = adopt.Run(
      {"--project=" + project_path.string(), "--rom=" + rom_path.string(),
       "--reason=headered rom adoption", "--format=json"},
      nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("new_expected_hash", ""), body_sha1);
  EXPECT_EQ(doc.value("new_file_sha1", ""), raw_sha1);

  handlers::ProjectBundleVerifyCommandHandler verify;
  std::string verify_out;
  auto verify_status = verify.Run({"--project=" + project_path.string(),
                                   "--check-rom-hash", "--format=json"},
                                  nullptr, &verify_out);
  EXPECT_TRUE(verify_status.ok()) << verify_status.message() << "\n"
                                  << verify_out;
}

TEST(ProjectAdoptRomTest, ResolvesGlobalRomFlagFallback) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "GlobalFlag.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x88);
  {
    std::ofstream pf(bundle / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("GlobalFlagTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }

  // Simulates z3ed ParseGlobalFlags consuming --rom into FLAGS_rom.
  ScopedGlobalRomFlag rom_flag(rom_path.string());
  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status = adopt.Run(
      {"--project=" + bundle.string(), "--reason=global flag", "--format=json"},
      nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("status", ""), "adopted");
}

TEST(ProjectAdoptRomTest, DryRunDoesNotCreateMissingBundleProjectYaze) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "BareBundle.yazeproj";
  fs::create_directories(bundle);
  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0x99);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--dry-run", "--format=json"},
                nullptr, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(fs::exists(bundle / "project.yaze"));
}

TEST(ProjectAdoptRomTest,
     LedgerAppendFailureRollsBackDescriptorAndManifestAndAllowsRerun) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "RollbackLedgerDir.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xA1);
  const std::string rom_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto rom_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_sha256_or.ok());

  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("RollbackTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);
  const std::string manifest_before = ReadTextFile(manifest_file);

  // Block ledger append portably (even as root / on Windows) by placing a
  // directory at the ledger file path.
  const fs::path ledger_path = bundle / ".workspace" / "rom-adoptions.jsonl";
  fs::create_directories(ledger_path);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=should roll back", "--format=json"},
                nullptr, &out);
  EXPECT_FALSE(status.ok()) << out;
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_EQ(ReadTextFile(manifest_file), manifest_before);

  // After clearing the ledger failure, rerunning must adopt (not no-op) and
  // write the ledger record.
  fs::remove(ledger_path);
  std::string rerun_out;
  auto rerun_status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=retry after fix", "--format=json"},
                nullptr, &rerun_out);
  ASSERT_TRUE(rerun_status.ok()) << rerun_status.message() << "\n" << rerun_out;

  const auto doc = json::parse(rerun_out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << rerun_out;
  EXPECT_EQ(doc.value("status", ""), "adopted");
  EXPECT_TRUE(doc.value("record_written", false));
  EXPECT_EQ(doc.value("new_expected_hash", ""), rom_sha1);
  EXPECT_EQ(doc.value("new_sha256", ""), *rom_sha256_or);
  ASSERT_TRUE(fs::is_regular_file(ledger_path));
  std::istringstream lines(ReadTextFile(ledger_path));
  std::string line;
  ASSERT_TRUE(std::getline(lines, line));
  const auto entry = json::parse(line, nullptr, false);
  ASSERT_FALSE(entry.is_discarded()) << line;
  EXPECT_EQ(entry.value("new_sha256", ""), *rom_sha256_or);
  EXPECT_EQ(entry.value("reason", ""), "retry after fix");
}

TEST(ProjectAdoptRomTest, LedgerParentCollisionRollsBackDescriptorAndManifest) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "RollbackParentFile.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xA2);
  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("ParentCollisionTest")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);
  const std::string manifest_before = ReadTextFile(manifest_file);

  // Placing a regular file at .workspace prevents creating the ledger dir.
  {
    std::ofstream blocker(bundle / ".workspace",
                          std::ios::out | std::ios::binary);
    blocker << "not a directory";
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=parent collision", "--format=json"},
                nullptr, &out);
  EXPECT_FALSE(status.ok()) << out;
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_EQ(ReadTextFile(manifest_file), manifest_before);
}

TEST(ProjectAdoptRomTest,
     FirstAdoptionUsesOptionalOldSha256AndIgnoresOverrideOnceLedgerHasEntries) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "OldSha256Override.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xB1);
  const auto rom_v1_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_v1_sha256_or.ok());
  {
    std::ofstream pf(bundle / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("OldSha256Test")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }

  const std::string kUpperBlock = "ABCDEF0123456789";
  const std::string kLowerBlock = "abcdef0123456789";
  const std::string prior_upper =
      kUpperBlock + kUpperBlock + kUpperBlock + kUpperBlock;
  const std::string prior_lower =
      kLowerBlock + kLowerBlock + kLowerBlock + kLowerBlock;
  ASSERT_EQ(prior_upper.size(), 64u);
  ASSERT_EQ(prior_lower.size(), 64u);

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out1;
  auto status1 =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--old-sha256=" + prior_upper, "--reason=reconcile initial",
                 "--format=json"},
                nullptr, &out1);
  ASSERT_TRUE(status1.ok()) << status1.message() << "\n" << out1;

  const auto doc1 = json::parse(out1, nullptr, false);
  ASSERT_FALSE(doc1.is_discarded()) << out1;
  EXPECT_EQ(doc1.value("status", ""), "adopted");
  EXPECT_EQ(doc1.value("old_sha256", ""), prior_lower);
  EXPECT_EQ(doc1.value("new_sha256", ""), *rom_v1_sha256_or);

  // Second adoption with a non-empty ledger must record the prior ledger entry
  // and ignore --old-sha256.
  WriteRomFill(rom_path, 0x8000, 0xB2);
  const auto rom_v2_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_v2_sha256_or.ok());
  const std::string ignored_sha256(64, '1');
  ASSERT_NE(ignored_sha256, *rom_v1_sha256_or);

  std::string out2;
  auto status2 =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--old-sha256=" + ignored_sha256, "--reason=second adoption",
                 "--format=json"},
                nullptr, &out2);
  ASSERT_TRUE(status2.ok()) << status2.message() << "\n" << out2;

  const auto doc2 = json::parse(out2, nullptr, false);
  ASSERT_FALSE(doc2.is_discarded()) << out2;
  EXPECT_EQ(doc2.value("status", ""), "adopted");
  EXPECT_EQ(doc2.value("old_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(doc2.value("new_sha256", ""), *rom_v2_sha256_or);

  const fs::path ledger = bundle / ".workspace" / "rom-adoptions.jsonl";
  std::istringstream lines(ReadTextFile(ledger));
  std::vector<json> entries;
  for (std::string line; std::getline(lines, line);) {
    if (!line.empty()) {
      auto parsed = json::parse(line, nullptr, false);
      ASSERT_FALSE(parsed.is_discarded()) << line;
      entries.push_back(std::move(parsed));
    }
  }
  ASSERT_EQ(entries.size(), 2u);
  EXPECT_EQ(entries[0].value("old_sha256", ""), prior_lower);
  EXPECT_EQ(entries[0].value("new_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(entries[1].value("old_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(entries[1].value("new_sha256", ""), *rom_v2_sha256_or);
}

TEST(ProjectAdoptRomTest, FirstAdoptionWithoutOldSha256AndWithEmptyLedgerFile) {
  ScopedTempDir tmp;

  // Control: first adoption without --old-sha256 records empty old_sha256.
  const fs::path bundle_a = tmp.path / "WithoutOldSha.yazeproj";
  CreateFullBundle(bundle_a);
  const fs::path rom_a = bundle_a / "rom";
  WriteRomFill(rom_a, 0x8000, 0xB3);
  {
    std::ofstream pf(bundle_a / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("WithoutOldSha")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  std::string out_a;
  auto status_a = adopt.Run({"--project=" + bundle_a.string(),
                             "--rom=" + rom_a.string(), "--format=json"},
                            nullptr, &out_a);
  ASSERT_TRUE(status_a.ok()) << status_a.message() << "\n" << out_a;
  const auto doc_a = json::parse(out_a, nullptr, false);
  ASSERT_FALSE(doc_a.is_discarded()) << out_a;
  EXPECT_EQ(doc_a.value("old_sha256", "unexpected"), "");

  // Pre-existing 0-byte ledger file still counts as empty -> uses --old-sha256.
  const fs::path bundle_b = tmp.path / "EmptyLedgerFile.yazeproj";
  CreateFullBundle(bundle_b);
  const fs::path rom_b = bundle_b / "rom";
  WriteRomFill(rom_b, 0x8000, 0xB4);
  {
    std::ofstream pf(bundle_b / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("EmptyLedgerFile")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  fs::create_directories(bundle_b / ".workspace");
  {
    std::ofstream empty_ledger(
        bundle_b / ".workspace" / "rom-adoptions.jsonl",
        std::ios::out | std::ios::binary | std::ios::trunc);
  }

  const std::string prior_sha256(64, 'a');
  std::string out_b;
  auto status_b =
      adopt.Run({"--project=" + bundle_b.string(), "--rom=" + rom_b.string(),
                 "--old-sha256=" + prior_sha256, "--format=json"},
                nullptr, &out_b);
  ASSERT_TRUE(status_b.ok()) << status_b.message() << "\n" << out_b;
  const auto doc_b = json::parse(out_b, nullptr, false);
  ASSERT_FALSE(doc_b.is_discarded()) << out_b;
  EXPECT_EQ(doc_b.value("old_sha256", ""), prior_sha256);
}

TEST(ProjectAdoptRomTest, RejectsInvalidOldSha256Values) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "InvalidOldSha.yazeproj";
  CreateFullBundle(bundle);
  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xB5);
  const fs::path project_file = bundle / "project.yaze";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("InvalidOldSha")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);

  const std::vector<std::vector<std::string>> bad_invocations = {
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--old-sha256=deadbeef", "--format=json"},
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--old-sha256=" + std::string(63, 'a'), "--format=json"},
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--old-sha256=" + std::string(65, 'a'), "--format=json"},
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--old-sha256=0x" + std::string(64, 'a'), "--format=json"},
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--old-sha256=" + std::string(64, 'g'), "--format=json"},
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--old-sha256=", "--format=json"},
      {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
       "--format=json", "--old-sha256"},
  };

  handlers::ProjectAdoptRomCommandHandler adopt;
  for (const auto& args : bad_invocations) {
    std::string out;
    auto status = adopt.Run(args, nullptr, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << out;
  }
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

struct ScopedCerrCapture {
  std::ostringstream buffer;
  std::streambuf* previous = nullptr;
  ScopedCerrCapture() : previous(std::cerr.rdbuf(buffer.rdbuf())) {}
  ~ScopedCerrCapture() { std::cerr.rdbuf(previous); }
  std::string str() const { return buffer.str(); }
};

TEST(ProjectAdoptRomTest,
     OldSha256SourceAndWarningWhenFlagIgnoredByExistingLedger) {
  ScopedTempDir tmp;
  handlers::ProjectAdoptRomCommandHandler adopt;

  // Control 1: empty ledger without --old-sha256 -> source="none", no warning.
  const fs::path bundle_none = tmp.path / "SourceNone.yazeproj";
  CreateFullBundle(bundle_none);
  const fs::path rom_none = bundle_none / "rom";
  WriteRomFill(rom_none, 0x8000, 0xC1);
  {
    std::ofstream pf(bundle_none / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("SourceNone")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    ScopedCerrCapture cerr_capture;
    std::string out;
    auto status = adopt.Run({"--project=" + bundle_none.string(),
                             "--rom=" + rom_none.string(), "--format=json"},
                            nullptr, &out);
    ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
    const auto doc = json::parse(out, nullptr, false);
    ASSERT_FALSE(doc.is_discarded()) << out;
    EXPECT_EQ(doc.value("old_sha256", "unexpected"), "");
    EXPECT_EQ(doc.value("old_sha256_source", ""), "none");
    ASSERT_TRUE(doc.contains("warnings") && doc["warnings"].is_array());
    EXPECT_TRUE(doc["warnings"].empty()) << out;
    EXPECT_TRUE(cerr_capture.str().empty()) << cerr_capture.str();
  }

  // Control 2: empty ledger with --old-sha256 -> source="flag", no warning.
  const fs::path bundle = tmp.path / "SourceFlagLedger.yazeproj";
  CreateFullBundle(bundle);
  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xC2);
  const auto rom_v1_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_v1_sha256_or.ok());
  {
    std::ofstream pf(bundle / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("SourceFlagLedger")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  const std::string seed_sha256(64, 'c');
  {
    ScopedCerrCapture cerr_capture;
    std::string out;
    auto status = adopt.Run(
        {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
         "--old-sha256=" + seed_sha256, "--reason=initial", "--format=json"},
        nullptr, &out);
    ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
    const auto doc = json::parse(out, nullptr, false);
    ASSERT_FALSE(doc.is_discarded()) << out;
    EXPECT_EQ(doc.value("old_sha256", ""), seed_sha256);
    EXPECT_EQ(doc.value("old_sha256_source", ""), "flag");
    ASSERT_TRUE(doc.contains("warnings") && doc["warnings"].is_array());
    EXPECT_TRUE(doc["warnings"].empty()) << out;
    EXPECT_TRUE(cerr_capture.str().empty()) << cerr_capture.str();
  }

  // Example: ledger already has entries + --old-sha256 passed -> flag ignored,
  // old_sha256_source="ledger", warning in output and on stderr.
  WriteRomFill(rom_path, 0x8000, 0xC3);
  const auto rom_v2_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_v2_sha256_or.ok());
  const std::string ignored_sha256(64, 'd');
  {
    ScopedCerrCapture cerr_capture;
    std::string out;
    auto status = adopt.Run(
        {"--project=" + bundle.string(), "--rom=" + rom_path.string(),
         "--old-sha256=" + ignored_sha256, "--reason=second", "--format=json"},
        nullptr, &out);
    ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
    const auto doc = json::parse(out, nullptr, false);
    ASSERT_FALSE(doc.is_discarded()) << out;
    EXPECT_EQ(doc.value("old_sha256", ""), *rom_v1_sha256_or);
    EXPECT_EQ(doc.value("old_sha256_source", ""), "ledger");
    ASSERT_TRUE(doc.contains("warnings") && doc["warnings"].is_array());
    ASSERT_EQ(doc["warnings"].size(), 1u) << out;
    const std::string warning = doc["warnings"][0].get<std::string>();
    EXPECT_NE(warning.find("Ignoring --old-sha256"), std::string::npos)
        << warning;
    EXPECT_NE(warning.find(*rom_v1_sha256_or), std::string::npos) << warning;
    EXPECT_NE(cerr_capture.str().find("Warning: Ignoring --old-sha256"),
              std::string::npos)
        << cerr_capture.str();
  }

  // Verify text output also surfaces old_sha256_source and warning line (noop).
  {
    ScopedCerrCapture cerr_capture;
    std::string text_out;
    auto status =
        adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                   "--old-sha256=" + ignored_sha256, "--format=text"},
                  nullptr, &text_out);
    ASSERT_TRUE(status.ok()) << status.message() << "\n" << text_out;
    EXPECT_NE(text_out.find("old_sha256_source"), std::string::npos)
        << text_out;
    EXPECT_NE(text_out.find("ledger"), std::string::npos) << text_out;
    EXPECT_NE(text_out.find("Ignoring --old-sha256"), std::string::npos)
        << text_out;
    EXPECT_NE(cerr_capture.str().find("Warning: Ignoring --old-sha256"),
              std::string::npos)
        << cerr_capture.str();
  }

  // Control 3: existing ledger without --old-sha256 -> source="ledger",
  // no warning emitted.
  WriteRomFill(rom_path, 0x8000, 0xC4);
  {
    ScopedCerrCapture cerr_capture;
    std::string out;
    auto status =
        adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                   "--reason=third", "--format=json"},
                  nullptr, &out);
    ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
    const auto doc = json::parse(out, nullptr, false);
    ASSERT_FALSE(doc.is_discarded()) << out;
    EXPECT_EQ(doc.value("old_sha256", ""), *rom_v2_sha256_or);
    EXPECT_EQ(doc.value("old_sha256_source", ""), "ledger");
    ASSERT_TRUE(doc.contains("warnings") && doc["warnings"].is_array());
    EXPECT_TRUE(doc["warnings"].empty()) << out;
    EXPECT_TRUE(cerr_capture.str().empty()) << cerr_capture.str();
  }
}

TEST(ProjectAdoptRomTest,
     OldSha256IgnoredWarningWhenNonEmptyLedgerHasNoValidHash) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "LegacyLedger.yazeproj";
  CreateFullBundle(bundle);
  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xC5);
  {
    std::ofstream pf(bundle / "project.yaze",
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("LegacyLedger")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  fs::create_directories(bundle / ".workspace");
  {
    std::ofstream ledger(bundle / ".workspace" / "rom-adoptions.jsonl",
                         std::ios::out | std::ios::binary | std::ios::trunc);
    ledger << "{\"legacy\": true}\n";
  }

  handlers::ProjectAdoptRomCommandHandler adopt;
  ScopedCerrCapture cerr_capture;
  std::string out;
  const std::string ignored_sha256(64, 'e');
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--old-sha256=" + ignored_sha256, "--format=json"},
                nullptr, &out);
  ASSERT_TRUE(status.ok()) << status.message() << "\n" << out;
  const auto doc = json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc.value("old_sha256", "unexpected"), "");
  EXPECT_EQ(doc.value("old_sha256_source", ""), "none");
  ASSERT_TRUE(doc.contains("warnings") && doc["warnings"].is_array());
  ASSERT_EQ(doc["warnings"].size(), 1u) << out;
  EXPECT_NE(doc["warnings"][0].get<std::string>().find("Ignoring --old-sha256"),
            std::string::npos);
  EXPECT_NE(cerr_capture.str().find("Warning: Ignoring --old-sha256"),
            std::string::npos);
}

TEST(ProjectAdoptRomTest,
     CorruptedRollbackCopyRefusesRestoreAndPreservesDiskFile) {
  ScopedTempDir tmp;
  const fs::path project_file = tmp.path / "project.yaze";
  const std::string original = MakeProjectYaze("RollbackVerify") +
                               "\n[rom]\nexpected_hash=" + kOtherSha1 + "\n";
  const std::string updated = MakeProjectYaze("RollbackVerify") +
                              "\n[rom]\nexpected_hash=" + std::string(40, 'f') +
                              "\n";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << original;
  }

  auto copy_or = handlers::ProjectAdoptRomCommandHandler::CaptureRollbackCopy(
      project_file);
  ASSERT_TRUE(copy_or.ok()) << copy_or.status().message();
  EXPECT_EQ(copy_or->expected_size, original.size());
  EXPECT_EQ(copy_or->expected_sha256,
            core::ComputeSourceArtifactSha256(original));

  // Simulate adoption write + post-write digest capture.
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << updated;
  }
  ASSERT_TRUE(handlers::ProjectAdoptRomCommandHandler::RecordPostWriteIdentity(
                  &(*copy_or))
                  .ok());

  // Same-size byte corruption (SHA-256 mismatch): must refuse and not write.
  auto flipped = *copy_or;
  ASSERT_FALSE(flipped.contents.empty());
  flipped.contents[0] ^= 0x01;
  auto flip_status =
      handlers::ProjectAdoptRomCommandHandler::RestoreVerifiedRollbackCopy(
          flipped);
  EXPECT_EQ(flip_status.code(), absl::StatusCode::kDataLoss);
  EXPECT_NE(std::string(flip_status.message()).find("failed integrity check"),
            std::string::npos);
  EXPECT_NE(std::string(flip_status.message()).find("sha256="),
            std::string::npos);
  EXPECT_EQ(ReadTextFile(project_file), updated);

  // Truncated copy (size + SHA-256 mismatch): must refuse and not write.
  auto truncated = *copy_or;
  truncated.contents.pop_back();
  auto trunc_status =
      handlers::ProjectAdoptRomCommandHandler::RestoreVerifiedRollbackCopy(
          truncated);
  EXPECT_EQ(trunc_status.code(), absl::StatusCode::kDataLoss);
  EXPECT_NE(std::string(trunc_status.message()).find("failed integrity check"),
            std::string::npos);
  EXPECT_NE(std::string(trunc_status.message()).find("size="),
            std::string::npos);
  EXPECT_EQ(ReadTextFile(project_file), updated);

  // Malformed expected digest: must refuse and not write.
  auto bad_digest = *copy_or;
  bad_digest.expected_sha256 = "not-a-sha256";
  auto bad_digest_status =
      handlers::ProjectAdoptRomCommandHandler::RestoreVerifiedRollbackCopy(
          bad_digest);
  EXPECT_EQ(bad_digest_status.code(), absl::StatusCode::kDataLoss);
  EXPECT_NE(
      std::string(bad_digest_status.message()).find("invalid expected SHA-256"),
      std::string::npos);
  EXPECT_EQ(ReadTextFile(project_file), updated);

  // Control: intact rollback copy restores original bytes exactly.
  auto ok_status =
      handlers::ProjectAdoptRomCommandHandler::RestoreVerifiedRollbackCopy(
          *copy_or);
  ASSERT_TRUE(ok_status.ok()) << ok_status.message();
  EXPECT_EQ(ReadTextFile(project_file), original);
}

TEST(ProjectAdoptRomTest, RollbackRefusesToOverwriteConcurrentExternalEdit) {
  ScopedTempDir tmp;
  const fs::path project_file = tmp.path / "project.yaze";
  const std::string original = MakeProjectYaze("ConcurrentEdit") +
                               "\n[rom]\nexpected_hash=" + kOtherSha1 + "\n";
  const std::string updated = MakeProjectYaze("ConcurrentEdit") +
                              "\n[rom]\nexpected_hash=" + std::string(40, '9') +
                              "\n";
  const std::string external_edit =
      MakeProjectYaze("ConcurrentEdit") +
      "\n[rom]\nexpected_hash=" + std::string(40, '8') +
      "\n# edited by another tool\n";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << original;
  }

  auto copy_or = handlers::ProjectAdoptRomCommandHandler::CaptureRollbackCopy(
      project_file);
  ASSERT_TRUE(copy_or.ok()) << copy_or.status().message();

  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << updated;
  }
  ASSERT_TRUE(handlers::ProjectAdoptRomCommandHandler::RecordPostWriteIdentity(
                  &(*copy_or))
                  .ok());

  // Simulate an external edit landing between our write and rollback.
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << external_edit;
  }

  auto status =
      handlers::ProjectAdoptRomCommandHandler::RestoreVerifiedRollbackCopy(
          *copy_or);
  EXPECT_EQ(status.code(), absl::StatusCode::kAborted);
  EXPECT_NE(std::string(status.message())
                .find("changed on disk after adoption write"),
            std::string::npos);
  EXPECT_EQ(ReadTextFile(project_file), external_edit);
}

TEST(ProjectAdoptRomTest,
     EndToEndLedgerAppendFailureWithExternalProjectEditRefusesRollback) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "EndToEndRefusedDesc.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xD1);
  const std::string rom_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto rom_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_sha256_or.ok());

  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("EndToEndRefusedDesc")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);
  const std::string manifest_before = ReadTextFile(manifest_file);
  const std::string external_project_edit =
      MakeProjectYaze("EndToEndRefusedDesc") +
      "\n[rom]\nexpected_hash=" + std::string(40, '7') +
      "\n# edited concurrently by another tool\n";

  int hook_calls = 0;
  fs::path captured_ledger_path;
  std::string captured_record_json;
  std::string project_during_hook;
  std::string manifest_during_hook;

  handlers::ProjectAdoptRomCommandHandler adopt;
  adopt.SetLedgerAppendHookForTest(
      [&](const fs::path& hook_ledger_path,
          const std::string& record_json) -> absl::Status {
        ++hook_calls;
        captured_ledger_path = hook_ledger_path;
        captured_record_json = record_json;
        project_during_hook = ReadTextFile(project_file);
        manifest_during_hook = ReadTextFile(manifest_file);
        {
          std::ofstream pf(project_file,
                           std::ios::out | std::ios::binary | std::ios::trunc);
          pf << external_project_edit;
        }
        return absl::InternalError("injected ledger append failure");
      });

  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=end-to-end refused rollback", "--format=json"},
                nullptr, &out);

  ASSERT_EQ(hook_calls, 1);
  EXPECT_EQ(captured_ledger_path, fs::absolute(bundle).lexically_normal() /
                                      ".workspace" / "rom-adoptions.jsonl");
  const auto record = json::parse(captured_record_json, nullptr, false);
  ASSERT_FALSE(record.is_discarded()) << captured_record_json;
  EXPECT_EQ(record.value("new_sha256", ""), *rom_sha256_or);
  EXPECT_EQ(record.value("reason", ""), "end-to-end refused rollback");

  // Confirm adoption wrote both descriptor and manifest before the hook ran.
  EXPECT_NE(project_during_hook, project_before);
  EXPECT_NE(project_during_hook.find(rom_sha1), std::string::npos)
      << project_during_hook;
  EXPECT_NE(manifest_during_hook, manifest_before);
  EXPECT_NE(manifest_during_hook.find(rom_sha1), std::string::npos)
      << manifest_during_hook;

  // Rollback must refuse to overwrite the external edit to project.yaze while
  // still restoring the untouched manifest.json byte-identical.
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
  const std::string msg(status.message());
  EXPECT_NE(msg.find("injected ledger append failure"), std::string::npos)
      << msg;
  EXPECT_NE(msg.find("descriptor rollback failed"), std::string::npos) << msg;
  EXPECT_NE(msg.find("Refusing to restore"), std::string::npos) << msg;
  EXPECT_NE(msg.find("file changed on disk after adoption write"),
            std::string::npos)
      << msg;
  EXPECT_EQ(msg.find("manifest rollback failed"), std::string::npos) << msg;
  EXPECT_EQ(ReadTextFile(project_file), external_project_edit);
  EXPECT_EQ(ReadTextFile(manifest_file), manifest_before);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

TEST(
    ProjectAdoptRomTest,
    EndToEndLedgerAppendFailureWithExternalDescriptorAndManifestEditsRefusesBoth) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "EndToEndRefusedBoth.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xD2);
  const std::string rom_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  ASSERT_NE(rom_sha1, std::string(40, '6'));

  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("EndToEndRefusedBoth")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string external_project_edit =
      MakeProjectYaze("EndToEndRefusedBoth") +
      "\n[rom]\nexpected_hash=" + std::string(40, '8') +
      "\n# external descriptor edit\n";
  nlohmann::json external_manifest_json;
  external_manifest_json["romChecksum"] = std::string(40, '6');
  const std::string external_manifest_edit =
      external_manifest_json.dump(2) + "\n";

  int hook_calls = 0;
  std::string manifest_during_hook;

  handlers::ProjectAdoptRomCommandHandler adopt;
  adopt.SetLedgerAppendHookForTest(
      [&](const fs::path&, const std::string&) -> absl::Status {
        ++hook_calls;
        manifest_during_hook = ReadTextFile(manifest_file);
        {
          std::ofstream pf(project_file,
                           std::ios::out | std::ios::binary | std::ios::trunc);
          pf << external_project_edit;
        }
        {
          std::ofstream mf(manifest_file,
                           std::ios::out | std::ios::binary | std::ios::trunc);
          mf << external_manifest_edit;
        }
        return absl::InternalError("injected ledger append failure");
      });

  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=end-to-end refused both", "--format=json"},
                nullptr, &out);

  ASSERT_EQ(hook_calls, 1);
  // Same-size edit on manifest.json exercises the post-write SHA-256 check.
  EXPECT_EQ(external_manifest_edit.size(), manifest_during_hook.size());
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
  const std::string msg(status.message());
  EXPECT_NE(msg.find("injected ledger append failure; descriptor rollback "
                     "failed (Refusing to restore "),
            std::string::npos)
      << msg;
  EXPECT_NE(msg.find("); manifest rollback failed (Refusing to restore "),
            std::string::npos)
      << msg;
  EXPECT_NE(msg.find("file changed on disk after adoption write"),
            std::string::npos)
      << msg;
  EXPECT_EQ(ReadTextFile(project_file), external_project_edit);
  EXPECT_EQ(ReadTextFile(manifest_file), external_manifest_edit);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

TEST(ProjectAdoptRomTest,
     EndToEndLedgerAppendFailureWithoutExternalEditRestoresByteIdentical) {
  ScopedTempDir tmp;
  const fs::path bundle = tmp.path / "EndToEndControlRollback.yazeproj";
  CreateFullBundle(bundle);

  const fs::path rom_path = bundle / "rom";
  WriteRomFill(rom_path, 0x8000, 0xD3);
  const std::string rom_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto rom_sha256_or = core::ComputeSourceArtifactFileSha256(rom_path);
  ASSERT_TRUE(rom_sha256_or.ok());

  const fs::path project_file = bundle / "project.yaze";
  const fs::path manifest_file = bundle / "manifest.json";
  {
    std::ofstream pf(project_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    pf << MakeProjectYaze("EndToEndControlRollback")
       << "\n[rom]\nexpected_hash=" << kOtherSha1 << "\n";
  }
  {
    nlohmann::json manifest;
    manifest["romChecksum"] = kOtherSha1;
    std::ofstream mf(manifest_file,
                     std::ios::out | std::ios::binary | std::ios::trunc);
    mf << manifest.dump(2) << "\n";
  }
  const std::string project_before = ReadTextFile(project_file);
  const std::string manifest_before = ReadTextFile(manifest_file);

  int hook_calls = 0;
  std::string project_during_hook;
  std::string manifest_during_hook;

  handlers::ProjectAdoptRomCommandHandler adopt;
  adopt.SetLedgerAppendHookForTest(
      [&](const fs::path&, const std::string&) -> absl::Status {
        ++hook_calls;
        project_during_hook = ReadTextFile(project_file);
        manifest_during_hook = ReadTextFile(manifest_file);
        return absl::InternalError("injected ledger append failure");
      });

  std::string out;
  auto status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=control clean rollback", "--format=json"},
                nullptr, &out);

  ASSERT_EQ(hook_calls, 1);
  EXPECT_NE(project_during_hook, project_before);
  EXPECT_NE(project_during_hook.find(rom_sha1), std::string::npos)
      << project_during_hook;
  EXPECT_NE(manifest_during_hook, manifest_before);
  EXPECT_NE(manifest_during_hook.find(rom_sha1), std::string::npos)
      << manifest_during_hook;

  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
  EXPECT_EQ(std::string(status.message()), "injected ledger append failure");
  EXPECT_EQ(ReadTextFile(project_file), project_before);
  EXPECT_EQ(ReadTextFile(manifest_file), manifest_before);
  EXPECT_FALSE(fs::exists(bundle / ".workspace" / "rom-adoptions.jsonl"));

  // Clearing the test hook restores standard adoption and ledger persistence.
  adopt.SetLedgerAppendHookForTest(nullptr);
  std::string rerun_out;
  auto rerun_status =
      adopt.Run({"--project=" + bundle.string(), "--rom=" + rom_path.string(),
                 "--reason=after clearing test hook", "--format=json"},
                nullptr, &rerun_out);
  ASSERT_TRUE(rerun_status.ok()) << rerun_status.message() << "\n" << rerun_out;
  const auto doc = json::parse(rerun_out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << rerun_out;
  EXPECT_EQ(doc.value("status", ""), "adopted");
  EXPECT_TRUE(doc.value("record_written", false));
  EXPECT_EQ(doc.value("new_sha256", ""), *rom_sha256_or);
  EXPECT_TRUE(
      fs::is_regular_file(bundle / ".workspace" / "rom-adoptions.jsonl"));
}

}  // namespace
}  // namespace yaze::cli
