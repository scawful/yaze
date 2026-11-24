#include "app/editor/system/session/collision_source_pairing.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor_manager.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/gfx/backend/null_renderer.h"
#include "core/features.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/track_collision_generator.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

constexpr int kRoom = 0x25;

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void WriteFile(const fs::path& path, const std::string& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << bytes;
}

void SetCollisionTile(Rom* rom, int offset, uint8_t value) {
  zelda3::CustomCollisionMap map;
  map.has_data = true;
  map.tiles[static_cast<size_t>(offset)] = value;
  ASSERT_TRUE(zelda3::WriteTrackCollision(rom, kRoom, map).ok());
}

// A ROM file with collision in one room and the matching tracked JSON.
class CollisionSourcePairingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Nested source files gain publication temporary/backup suffixes. Keep
    // this root independent of long test names so Windows stays below MAX_PATH.
    static std::atomic<uint64_t> sequence{0};
    const auto tick = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    root_ =
        fs::temp_directory_path() /
        absl::StrFormat("yaze_pair_%016x_%016x", tick, sequence.fetch_add(1));
    rom_path_ = root_ / "rom.sfc";
    json_path_ = root_ / "Data" / "dungeons" / "custom_collision.json";
    std::error_code create_error;
    ASSERT_TRUE(fs::create_directories(json_path_.parent_path(), create_error))
        << create_error.message();

    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());
    SetCollisionTile(&rom_, 100, 0xB7);
    Rom::SaveSettings settings;
    settings.filename = rom_path_.string();
    ASSERT_TRUE(rom_.SaveToFile(settings).ok());
    rom_.set_filename(rom_path_.string());
    auto json = zelda3::DumpCustomCollisionSourceFromRom(&rom_);
    ASSERT_TRUE(json.ok());
    WriteFile(json_path_, *json);
  }

  void TearDown() override {
    std::error_code ec;
#if !defined(_WIN32)
    fs::permissions(json_path_.parent_path(), fs::perms::owner_all,
                    fs::perm_options::add, ec);
#endif
    fs::remove_all(root_, ec);
  }

  fs::path root_;
  fs::path rom_path_;
  fs::path json_path_;
  Rom rom_;
};

TEST_F(CollisionSourcePairingTest, PrepareCollisionUpdateDoesNotPublish) {
  const auto disk_rom = ReadFile(rom_path_);
  const auto disk_json = ReadFile(json_path_);
  SetCollisionTile(&rom_, 101, 0xB3);

  const auto plan = PrepareRomCollisionSourceUpdate(
      &rom_, json_path_, disk_rom, std::optional<std::string>(disk_json));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->target, json_path_);
  EXPECT_EQ(plan->before, std::optional<std::string>(disk_json));
  EXPECT_NE(plan->after, disk_json);
  EXPECT_EQ(ReadFile(rom_path_), disk_rom);
  EXPECT_EQ(ReadFile(json_path_), disk_json);
  EXPECT_TRUE(rom_.dirty());

  const auto stale = PrepareRomCollisionSourceUpdate(
      &rom_, json_path_, disk_rom,
      std::optional<std::string>("{\"rooms\": []}"));
  EXPECT_FALSE(stale.ok());
  EXPECT_EQ(ReadFile(rom_path_), disk_rom);
  EXPECT_EQ(ReadFile(json_path_), disk_json);
}

TEST_F(CollisionSourcePairingTest, StageRomAndCollisionWithoutPublishing) {
  const auto disk_rom = ReadFile(rom_path_);
  const auto disk_json = ReadFile(json_path_);
  SetCollisionTile(&rom_, 101, 0xB3);
  const auto candidate = rom_.vector();
  const auto prepared = RomFileManager::PrepareSaveArtifacts(
      &rom_, rom_path_, disk_rom, json_path_, disk_json);
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  ASSERT_EQ(prepared->updates.size(), 2u);
  EXPECT_EQ(prepared->updates[0].target, rom_path_);
  EXPECT_EQ(prepared->updates[0].before, disk_rom);
  EXPECT_EQ(prepared->updates[0].after,
            std::string(candidate.begin(), candidate.end()));
  EXPECT_EQ(prepared->updates[1].target, json_path_);
  EXPECT_NE(prepared->updates[1].after, disk_json);
  EXPECT_TRUE(prepared->warnings.empty());
  EXPECT_EQ(ReadFile(rom_path_), disk_rom);
  EXPECT_EQ(ReadFile(json_path_), disk_json);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(rom_.filename(), rom_path_.string());

  const auto stale = RomFileManager::PrepareSaveArtifacts(
      &rom_, rom_path_, disk_rom, json_path_, "{\"rooms\": []}");
  EXPECT_FALSE(stale.ok());
  EXPECT_EQ(ReadFile(rom_path_), disk_rom);
  EXPECT_EQ(ReadFile(json_path_), disk_json);
}

TEST_F(CollisionSourcePairingTest, StagedFileKeepsHeaderButIdentityHashesBody) {
  const auto disk_rom = ReadFile(rom_path_);
  const auto disk_json = ReadFile(json_path_);
  const std::string header(kCopierHeaderSize, '\x5A');
  const auto headered = header + disk_rom;
  Rom candidate;
  ASSERT_TRUE(
      candidate
          .LoadFromData(std::vector<uint8_t>(headered.begin(), headered.end()))
          .ok());
  ASSERT_TRUE(candidate.has_copier_header());
  candidate.set_filename(rom_path_.string());
  SetCollisionTile(&candidate, 101, 0xB3);

  const auto prepared = RomFileManager::PrepareSaveArtifacts(
      &candidate, rom_path_, headered, json_path_, disk_json);
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  ASSERT_EQ(prepared->updates.size(), 2u);
  const auto& file = prepared->updates[0];
  EXPECT_EQ(file.before, headered);
  EXPECT_EQ(file.after.substr(0, kCopierHeaderSize), header);
  EXPECT_EQ(file.after.substr(kCopierHeaderSize),
            std::string(candidate.vector().begin(), candidate.vector().end()));
  EXPECT_EQ(prepared->rom_identity.sha1,
            util::ComputeSha1Hex(candidate.data(), candidate.size()));
  EXPECT_NE(
      prepared->rom_identity.sha1,
      util::ComputeSha1Hex(reinterpret_cast<const uint8_t*>(file.after.data()),
                           file.after.size()));
  EXPECT_EQ(ReadFile(rom_path_), disk_rom);
  EXPECT_EQ(ReadFile(json_path_), disk_json);
  EXPECT_TRUE(candidate.dirty());
}

TEST_F(CollisionSourcePairingTest, UnchangedCollisionLeavesJsonUntouched) {
  const std::string json_before = ReadFile(json_path_);
  const auto json_time = fs::last_write_time(json_path_);
  ASSERT_TRUE(rom_.WriteByte(0x100, 0x42).ok());

  std::string drift_warning = "stale";
  const auto save =
      SaveRomWithCollisionSource(&rom_, json_path_, &drift_warning);
  ASSERT_TRUE(save.ok()) << save;

  EXPECT_TRUE(drift_warning.empty()) << drift_warning;
  EXPECT_EQ(ReadFile(json_path_), json_before);
  EXPECT_EQ(fs::last_write_time(json_path_), json_time);
  EXPECT_EQ(static_cast<uint8_t>(ReadFile(rom_path_)[0x100]), 0x42);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(CollisionSourcePairingTest,
       FormattedSourceBindsAndUnchangedSavePreservesItsBytes) {
  // Reverse both object-key orders, use compact arrays, and add whitespace
  // after the document: the room and tile data are still the fixture's data.
  const std::string formatted =
      "{\"version\": 1, \"rooms\": [\n"
      " {\"tiles\": [[100, 183]], \"room_id\": \"0x25\"}\n"
      "]}\n\n";
  WriteFile(json_path_, formatted);
  const auto json_time = fs::last_write_time(json_path_);
  const auto rom_before = ReadFile(rom_path_);

  ASSERT_TRUE(ValidateRomCollisionSourceBinding(&rom_, json_path_).ok());
  EXPECT_EQ(ReadFile(rom_path_), rom_before);
  EXPECT_EQ(ReadFile(json_path_), formatted);
  ASSERT_TRUE(rom_.WriteByte(0x100, 0x42).ok());
  const auto save = SaveRomWithCollisionSource(&rom_, json_path_);
  ASSERT_TRUE(save.ok()) << save;

  EXPECT_EQ(ReadFile(json_path_), formatted);
  EXPECT_EQ(fs::last_write_time(json_path_), json_time);
  EXPECT_EQ(static_cast<uint8_t>(ReadFile(rom_path_)[0x100]), 0x42);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(CollisionSourcePairingTest, ChangedCollisionWritesBothFiles) {
  const std::string json_before = ReadFile(json_path_);
  SetCollisionTile(&rom_, 200, 0xB0);

  const auto save = SaveRomWithCollisionSource(&rom_, json_path_);
  ASSERT_TRUE(save.ok()) << save;

  const std::string rom_bytes = ReadFile(rom_path_);
  EXPECT_EQ(rom_bytes, std::string(rom_.vector().begin(), rom_.vector().end()));
  auto expected = zelda3::DumpCustomCollisionSourceFromRom(&rom_);
  ASSERT_TRUE(expected.ok());
  EXPECT_EQ(ReadFile(json_path_), *expected);
  EXPECT_NE(ReadFile(json_path_), json_before);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(CollisionSourcePairingTest,
       ChangedCollisionAcceptsFormattedDiskBaseline) {
  WriteFile(json_path_,
            "{\"version\":1,\"rooms\":[{\"tiles\":[[100,183]],"
            "\"room_id\":\"0x25\"}]}\n");
  SetCollisionTile(&rom_, 200, 0xB0);

  const auto save = SaveRomWithCollisionSource(&rom_, json_path_);
  ASSERT_TRUE(save.ok()) << save;

  auto expected = zelda3::DumpCustomCollisionSourceFromRom(&rom_);
  ASSERT_TRUE(expected.ok());
  EXPECT_EQ(ReadFile(json_path_), *expected);
  EXPECT_EQ(ReadFile(rom_path_),
            std::string(rom_.vector().begin(), rom_.vector().end()));
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(CollisionSourcePairingTest, MissingJsonIsCreated) {
  fs::remove(json_path_);
  SetCollisionTile(&rom_, 200, 0xB0);

  const auto save = SaveRomWithCollisionSource(&rom_, json_path_);
  ASSERT_TRUE(save.ok()) << save;

  auto expected = zelda3::DumpCustomCollisionSourceFromRom(&rom_);
  ASSERT_TRUE(expected.ok());
  EXPECT_EQ(ReadFile(json_path_), *expected);
}

TEST_F(CollisionSourcePairingTest, JsonEditedOutsideYazeIsRefused) {
  // A valid source that no longer matches the ROM on disk.
  Rom other;
  ASSERT_TRUE(other.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());
  SetCollisionTile(&other, 300, 0xB8);
  auto edited = zelda3::DumpCustomCollisionSourceFromRom(&other);
  ASSERT_TRUE(edited.ok());
  WriteFile(json_path_, *edited);
  const std::string rom_before = ReadFile(rom_path_);
  SetCollisionTile(&rom_, 200, 0xB0);
  rom_.set_dirty(true);

  EXPECT_TRUE(absl::IsFailedPrecondition(
      ValidateRomCollisionSourceBinding(&rom_, json_path_)));
  const auto status = SaveRomWithCollisionSource(&rom_, json_path_);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(ReadFile(json_path_), *edited);
  EXPECT_EQ(ReadFile(rom_path_), rom_before);
  EXPECT_TRUE(rom_.dirty());
}

TEST_F(CollisionSourcePairingTest, RemovedExplicitFloorRefusesSaveAndRebind) {
  zelda3::CustomCollisionMap map;
  map.SetOverride(100, 0x00);
  map.SetOverride(200, 0xB7);
  ASSERT_TRUE(zelda3::WriteTrackCollision(&rom_, kRoom, map).ok());
  const auto save = SaveRomWithCollisionSource(&rom_, json_path_);
  ASSERT_TRUE(save.ok()) << save;
  const auto rom_before = ReadFile(rom_path_);
  // Omitting offset 100 is a real change, even though its override is zero.
  const std::string removed_floor =
      "{\"rooms\":[{\"room_id\":\"0x25\",\"tiles\":[[200,183]]}],"
      "\"version\":1}\n";
  WriteFile(json_path_, removed_floor);
  map.SetOverride(300, 0xB0);
  ASSERT_TRUE(zelda3::WriteTrackCollision(&rom_, kRoom, map).ok());

  EXPECT_TRUE(absl::IsFailedPrecondition(
      ValidateRomCollisionSourceBinding(&rom_, json_path_)));
  EXPECT_TRUE(absl::IsFailedPrecondition(
      SaveRomWithCollisionSource(&rom_, json_path_)));

  EXPECT_EQ(ReadFile(json_path_), removed_floor);
  EXPECT_EQ(ReadFile(rom_path_), rom_before);
  EXPECT_TRUE(rom_.dirty());
}

// A pair that was already out of step must not block saves that leave
// collision alone (e.g. an overworld tile edit). The JSON stays byte-identical
// and the drift stays exactly as it was.
TEST_F(CollisionSourcePairingTest,
       DriftedSourceAllowsSaveWithoutCollisionEdit) {
  Rom other;
  ASSERT_TRUE(other.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());
  SetCollisionTile(&other, 300, 0xB8);
  auto drifted = zelda3::DumpCustomCollisionSourceFromRom(&other);
  ASSERT_TRUE(drifted.ok());
  WriteFile(json_path_, *drifted);
  const auto json_time = fs::last_write_time(json_path_);
  std::string expected_rom = ReadFile(rom_path_);
  ASSERT_TRUE(rom_.WriteByte(0x100, 0x42).ok());
  expected_rom[0x100] = '\x42';

  std::string drift_warning;
  const auto save =
      SaveRomWithCollisionSource(&rom_, json_path_, &drift_warning);
  ASSERT_TRUE(save.ok()) << save;

  // The user is told the pair is out of step and how to reconcile it.
  EXPECT_THAT(drift_warning, ::testing::HasSubstr(json_path_.string()));
  EXPECT_THAT(drift_warning, ::testing::HasSubstr("out of step"));
  EXPECT_THAT(drift_warning,
              ::testing::HasSubstr("validate_custom_collision_source.py"));
  EXPECT_EQ(ReadFile(json_path_), *drifted);
  EXPECT_EQ(fs::last_write_time(json_path_), json_time);
  EXPECT_EQ(ReadFile(rom_path_), expected_rom);
  EXPECT_FALSE(rom_.dirty());

  // The staged (native) save path follows the same rule.
  const auto disk_rom = ReadFile(rom_path_);
  ASSERT_TRUE(rom_.WriteByte(0x101, 0x43).ok());
  const auto prepared = RomFileManager::PrepareSaveArtifacts(
      &rom_, rom_path_, disk_rom, json_path_, *drifted);
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  ASSERT_EQ(prepared->updates.size(), 2u);
  EXPECT_EQ(prepared->updates[1].before, std::optional<std::string>(*drifted));
  EXPECT_EQ(prepared->updates[1].after, *drifted);
  ASSERT_EQ(prepared->warnings.size(), 1u);
  EXPECT_EQ(prepared->warnings[0], drift_warning);
}

TEST_F(CollisionSourcePairingTest, MalformedSourceRefusesSaveAndRebind) {
  const auto rom_before = ReadFile(rom_path_);
  // A collision edit: a source that is not the ROM's canonical document must
  // never be overwritten. (Parseable drift without a collision edit is covered
  // by DriftedSourceAllowsSaveWithoutCollisionEdit.)
  SetCollisionTile(&rom_, 300, 0xB0);
  const std::vector<std::string> invalid_sources = {
      "{",
      ReadFile(json_path_) + '\0' + "ignored trailing data",
      // A default JSON parser keeps the last duplicate key and would falsely
      // equate this ambiguous document with the ROM's canonical version 1.
      R"({"version":2,"version":1,"rooms":[{"room_id":"0x25","tiles":[[100,183]]}]})",
      R"({"version":1,"rooms":[{"room_id":"0x25","room_id":"0x25","tiles":[[100,183]]}]})",
      R"({"version":1.0,"rooms":[{"room_id":"0x25","tiles":[[100,183]]}]})",
      // The authoring import parser skips non-object room entries and keeps
      // the last duplicate tile offset. Neither is safe for a binding guard.
      R"({"version":1,"rooms":[{"room_id":"0x25","tiles":[[100,183]]},42]})",
      R"({"version":1,"rooms":[{"room_id":"0x25","tiles":[[100,0],[100,183]]}]})",
  };
  for (const auto& source : invalid_sources) {
    SCOPED_TRACE(source);
    WriteFile(json_path_, source);

    EXPECT_TRUE(absl::IsFailedPrecondition(
        ValidateRomCollisionSourceBinding(&rom_, json_path_)));
    EXPECT_TRUE(absl::IsFailedPrecondition(
        SaveRomWithCollisionSource(&rom_, json_path_)));
    EXPECT_EQ(ReadFile(json_path_), source);
    EXPECT_EQ(ReadFile(rom_path_), rom_before);
    EXPECT_TRUE(rom_.dirty());
  }
}

TEST_F(CollisionSourcePairingTest, RebindPreflightAcceptsMatchingSourceAlias) {
  const auto source_before = ReadFile(json_path_);
  const auto rom_before = ReadFile(rom_path_);
  const auto alias = json_path_.parent_path() / "." / json_path_.filename();

  EXPECT_TRUE(ValidateRomCollisionSourceBinding(&rom_, alias).ok());

  EXPECT_EQ(ReadFile(json_path_), source_before);
  EXPECT_EQ(ReadFile(rom_path_), rom_before);
}

TEST_F(CollisionSourcePairingTest,
       RebindPreflightRefusesMissingOrInvalidSource) {
  const auto rom_before = ReadFile(rom_path_);
  fs::remove(json_path_);
  auto status = ValidateRomCollisionSourceBinding(&rom_, json_path_);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(std::string(status.message()).find(json_path_.string()),
            std::string::npos);
  EXPECT_FALSE(fs::exists(json_path_));

  WriteFile(json_path_, "invalid source");
  status = ValidateRomCollisionSourceBinding(&rom_, json_path_);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(ReadFile(json_path_), "invalid source");
  EXPECT_EQ(ReadFile(rom_path_), rom_before);
}

TEST_F(CollisionSourcePairingTest, FailedJsonWriteLeavesBothFilesUnchanged) {
#if defined(_WIN32)
  GTEST_SKIP() << "Uses POSIX directory permissions";
#else
  if (geteuid() == 0) {
    GTEST_SKIP() << "Root ignores directory permissions";
  }
  const std::string rom_before = ReadFile(rom_path_);
  const std::string json_before = ReadFile(json_path_);
  SetCollisionTile(&rom_, 200, 0xB0);
  rom_.set_dirty(true);
  fs::permissions(json_path_.parent_path(),
                  fs::perms::owner_read | fs::perms::owner_exec,
                  fs::perm_options::replace);

  const auto status = SaveRomWithCollisionSource(&rom_, json_path_);

  fs::permissions(json_path_.parent_path(), fs::perms::owner_all,
                  fs::perm_options::add);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(ReadFile(rom_path_), rom_before);
  EXPECT_EQ(ReadFile(json_path_), json_before);
  EXPECT_TRUE(rom_.dirty());
#endif
}

// Local check against Oracle of Secrets' own build validator, on copies:
//   YAZE_ORACLE_ROOT=~/src/hobby/oracle-of-secrets
TEST(CollisionSourcePairingOracleTest, SavedPairPassesOracleValidator) {
  const char* oracle_env = std::getenv("YAZE_ORACLE_ROOT");
  if (oracle_env == nullptr) {
    GTEST_SKIP() << "Set YAZE_ORACLE_ROOT to run against Oracle copies";
  }
  const fs::path oracle(oracle_env);
  const fs::path root = ::yaze::test::UniqueTempPath("yaze_oracle_pair", "");
  const fs::path rom_path = root / "Roms" / "oos168.sfc";
  const fs::path json_path =
      root / "Data" / "dungeons" / "custom_collision.json";
  fs::create_directories(rom_path.parent_path());
  fs::create_directories(json_path.parent_path());
  fs::copy_file(oracle / "Roms" / "oos168.sfc", rom_path);
  fs::copy_file(oracle / "Data" / "dungeons" / "custom_collision.json",
                json_path);
  const auto project_path = root / "Oracle-of-Secrets.yaze";
  fs::copy_file(oracle / "Oracle-of-Secrets.yaze", project_path);
  const std::string validator =
      (oracle / "Scripts" / "Generate" / "validate_custom_collision_source.py")
          .string();
  const auto validate = [&] {
    return std::system(absl::StrFormat("python3 '%s' --root '%s' --rom '%s'",
                                       validator, root.string(),
                                       rom_path.string())
                           .c_str());
  };
  ASSERT_EQ(validate(), 0) << "the copied pair must start out valid";

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());
  project::YazeProject copied_project;
  ASSERT_TRUE(copied_project.Open(project_path.string()).ok());
  rom::AdmitProjectExperimentalPageTile16(copied_project, &rom);
  const std::string json_before = ReadFile(json_path);
  // A no-op save keeps the tracked JSON byte-identical.
  const auto noop = SaveRomWithCollisionSource(&rom, json_path);
  ASSERT_TRUE(noop.ok()) << noop;
  EXPECT_EQ(ReadFile(json_path), json_before);
  EXPECT_EQ(validate(), 0);

  // Change one collision tile in a room that already has collision.
  auto map = zelda3::LoadCustomCollisionMap(&rom, 0x89);
  ASSERT_TRUE(map.ok());
  ASSERT_TRUE(map->has_data);
  map->tiles[0] = map->tiles[0] == 0xB0 ? 0xB1 : 0xB0;
  ASSERT_TRUE(zelda3::WriteTrackCollision(&rom, 0x89, *map).ok());
  ASSERT_TRUE(SaveRomWithCollisionSource(&rom, json_path).ok());
  EXPECT_NE(ReadFile(json_path), json_before);
  EXPECT_EQ(validate(), 0) << "saved ROM and JSON must still match";

  std::error_code ec;
  fs::remove_all(root, ec);
}

// The real save path on a copy of the Oracle project: EditorManager opens
// the copied .yaze (with [files] custom_collision_json and its hack
// manifest), a collision edit is saved with File > Save, and Oracle's
// validator must accept the pair. Save As must leave the tracked JSON alone.
//   YAZE_ORACLE_ROOT=~/src/hobby/oracle-of-secrets
TEST(CollisionSourcePairingOracleTest,
     EditorManagerSaveKeepsProjectPairInStep) {
  const char* oracle_env = std::getenv("YAZE_ORACLE_ROOT");
  if (oracle_env == nullptr) {
    GTEST_SKIP() << "Set YAZE_ORACLE_ROOT to run against Oracle copies";
  }
  const fs::path oracle(oracle_env);
  const fs::path root = ::yaze::test::UniqueTempPath("yaze_oracle_project", "");
  for (const char* rel :
       {"Oracle-of-Secrets.yaze", "Roms/oos168.sfc", "Roms/hack_manifest.json",
        "Data/dungeons/custom_collision.json"}) {
    fs::create_directories((root / rel).parent_path());
    fs::copy_file(oracle / rel, root / rel);
  }
  const fs::path rom_path = root / "Roms" / "oos168.sfc";
  const fs::path json_path =
      root / "Data" / "dungeons" / "custom_collision.json";
  const std::string validator =
      (oracle / "Scripts" / "Generate" / "validate_custom_collision_source.py")
          .string();
  const auto validate = [&] {
    return std::system(absl::StrFormat("python3 '%s' --root '%s' --rom '%s'",
                                       validator, root.string(),
                                       rom_path.string())
                           .c_str());
  };
  ASSERT_EQ(validate(), 0);

  const auto flags_before = core::FeatureFlags::get();
  ImGuiContext* imgui = ImGui::CreateContext();
  ImGui::SetCurrentContext(imgui);
  ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  {
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    const auto open =
        manager->OpenRomOrProject((root / "Oracle-of-Secrets.yaze").string());
    ASSERT_TRUE(open.ok()) << open;
    ASSERT_NE(manager->GetCurrentProject(), nullptr);
    const auto& project = *manager->GetCurrentProject();
    EXPECT_EQ(fs::weakly_canonical(
                  project.GetAbsolutePath(project.custom_collision_json)),
              fs::weakly_canonical(json_path));

    Rom* rom = manager->GetCurrentRom();
    ASSERT_NE(rom, nullptr);
    const std::string json_before = ReadFile(json_path);
    auto map = zelda3::LoadCustomCollisionMap(rom, 0x89);
    ASSERT_TRUE(map.ok());
    map->tiles[0] = map->tiles[0] == 0xB0 ? 0xB1 : 0xB0;
    const auto tracks = zelda3::WriteTrackCollision(rom, 0x89, *map);
    ASSERT_TRUE(tracks.ok()) << tracks;
    // The installed D3 prison owns a dense 64x64 collision stream. Exercise
    // its edit in the same normal save as an existing Goron map when present.
    const int prison_cell = 32 * 64 + 15;
    auto prison = zelda3::LoadCustomCollisionMap(rom, 0x65);
    ASSERT_TRUE(prison.ok()) << prison.status();
    const bool has_prison = zelda3::IsFullyExplicitCollisionMap(*prison);
    if (has_prison) {
      prison->SetOverride(prison_cell, prison->tiles[prison_cell] == 1 ? 2 : 1);
      const auto repaint = zelda3::WriteTrackCollision(rom, 0x65, *prison);
      ASSERT_TRUE(repaint.ok()) << repaint;
    }
    rom->set_dirty(true);

    const auto save = manager->SaveRom();
    ASSERT_TRUE(save.ok()) << save;
    EXPECT_NE(ReadFile(json_path), json_before) << "JSON was not updated";
    EXPECT_EQ(validate(), 0) << "saved ROM and JSON must match";
    if (has_prison) {
      Rom cold;
      ASSERT_TRUE(cold.LoadFromFile(rom_path.string()).ok());
      const auto reopened = zelda3::LoadCustomCollisionMap(&cold, 0x65);
      ASSERT_TRUE(reopened.ok()) << reopened.status();
      EXPECT_EQ(*reopened, *prison);
    }

    // Matching collision is necessary but does not override a manifest's
    // fixed development-ROM binding. Refuse the copy before changing state.
    const std::string json_after_save = ReadFile(json_path);
    const std::string original_after_save = ReadFile(rom_path);
    const auto bound_copy = root / "Roms" / "bound-copy.sfc";
    ASSERT_TRUE(manager->SaveRomAs(bound_copy.string()).ok());
    const auto descriptor_path = root / "Oracle-of-Secrets.yaze";
    const auto descriptor_before_copy_swap = ReadFile(descriptor_path);
    const auto copy_session_id = manager->GetCurrentSessionId();
    const auto compatible_copy_bytes = rom->vector();
    manager->MarkCurrentProjectDirty();
    const auto incompatible_binding =
        manager->SwapProjectRom(bound_copy.string());
    EXPECT_TRUE(absl::IsFailedPrecondition(incompatible_binding))
        << incompatible_binding;
    EXPECT_NE(std::string(incompatible_binding.message())
                  .find("Project source binding"),
              std::string::npos);
    EXPECT_NE(
        std::string(incompatible_binding.message()).find(rom_path.string()),
        std::string::npos);
    EXPECT_EQ(manager->GetCurrentRom(), rom);
    EXPECT_EQ(rom->vector(), compatible_copy_bytes);
    EXPECT_EQ(rom->filename(), bound_copy.string());
    EXPECT_FALSE(rom->dirty());
    EXPECT_EQ(manager->GetCurrentSessionId(), copy_session_id);
    EXPECT_TRUE(manager->IsCurrentProjectDirty());
    EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        manager->GetCurrentProject()->rom_filename, rom_path.string()));
    EXPECT_EQ(ReadFile(descriptor_path), descriptor_before_copy_swap);
    EXPECT_EQ(ReadFile(json_path), json_after_save);
    EXPECT_EQ(ReadFile(rom_path), original_after_save);
    EXPECT_EQ(ReadFile(bound_copy), original_after_save);

    // Return through an actual alias to the manifest's development ROM. The
    // binding must normalize before Save so an atomic write cannot replace the
    // alias as a separate file, and fresh reopen retains the writable source.
    const auto development_alias = root / "Roms" / "development-alias.sfc";
#ifndef _WIN32
    fs::create_symlink(rom_path, development_alias);
#else
    fs::create_hard_link(rom_path, development_alias);
#endif
    const auto restore_binding =
        manager->SwapProjectRom(development_alias.string());
    ASSERT_TRUE(restore_binding.ok()) << restore_binding;
    EXPECT_EQ(manager->GetCurrentRom()->filename(),
              fs::canonical(rom_path).string());
    EXPECT_EQ(manager->GetCurrentProject()->rom_filename,
              fs::canonical(rom_path).string());
    const auto rebound_save = manager->SaveRom();
    ASSERT_TRUE(rebound_save.ok()) << rebound_save;
#ifndef _WIN32
    EXPECT_TRUE(fs::is_symlink(development_alias));
    EXPECT_TRUE(fs::equivalent(development_alias, rom_path));
#endif

    // Reopen the descriptor through a fresh manager to prove the successful
    // binding survives disk, rather than inspecting only the in-memory path.
    manager.reset();
    manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_TRUE(
        manager->OpenRomOrProject((root / "Oracle-of-Secrets.yaze").string())
            .ok());
    EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        manager->GetCurrentRom()->filename(), rom_path.string()));
    EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        manager->GetCurrentRom()->filename(), rom_path.string()));
    EXPECT_NE(manager->GetCurrentRom()->filename(), development_alias.string());
    const auto reopened_save = manager->SaveRom();
    ASSERT_TRUE(reopened_save.ok()) << reopened_save;
    rom = manager->GetCurrentRom();
    ASSERT_NE(rom, nullptr);

    // Direct Save As after another collision edit still writes only the copy.
    // Swap must refuse it before changing the descriptor or live session.
    ASSERT_TRUE(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon).ok());
    auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
    ASSERT_NE(dungeon, nullptr);
    dungeon->add_room(0x89);
    auto& room = dungeon->rooms()[0x89];
    map->tiles[0] = map->tiles[0] == 0xB0 ? 0xB1 : 0xB0;
    room.SetCollisionTile(0, 0, map->tiles[0]);
    ASSERT_TRUE(dungeon
                    ->EditRoomMetadata(0x89, {RoomMetadataField::kMessage,
                                              (room.message_id() + 1) % 0x1000})
                    .ok());
    ASSERT_TRUE(dungeon->CanUndo());
    const auto divergent_copy = root / "Roms" / "practice-copy.sfc";
    const auto save_as = manager->SaveRomAs(divergent_copy.string());
    ASSERT_TRUE(save_as.ok()) << save_as;
    EXPECT_EQ(ReadFile(json_path), json_after_save);

    const auto descriptor_before_swap = ReadFile(descriptor_path);
    const auto copy_before_swap = ReadFile(divergent_copy);
    const auto session_id = manager->GetCurrentSessionId();
    const auto live_bytes = rom->vector();
    const auto undo_count = dungeon->undo_manager().UndoStackSize();
    const auto undo_description = dungeon->GetUndoDescription();
    manager->MarkCurrentProjectDirty();
    const auto refused = manager->SwapProjectRom(divergent_copy.string());
    EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
    EXPECT_NE(std::string(refused.message()).find("Swap ROM does not publish"),
              std::string::npos);
    EXPECT_NE(std::string(refused.message()).find(divergent_copy.string()),
              std::string::npos);
    EXPECT_NE(std::string(refused.message()).find(json_path.string()),
              std::string::npos);
    EXPECT_EQ(manager->GetCurrentRom(), rom);
    EXPECT_EQ(manager->GetCurrentRom()->vector(), live_bytes);
    EXPECT_EQ(manager->GetCurrentRom()->filename(), divergent_copy.string());
    EXPECT_FALSE(manager->GetCurrentRom()->dirty());
    EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
    EXPECT_EQ(dungeon->undo_manager().UndoStackSize(), undo_count);
    EXPECT_EQ(dungeon->GetUndoDescription(), undo_description);
    EXPECT_TRUE(dungeon->CanUndo());
    EXPECT_TRUE(manager->IsCurrentProjectDirty());
    EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        manager->GetCurrentProject()->rom_filename, rom_path.string()));
    EXPECT_EQ(ReadFile(descriptor_path), descriptor_before_swap);
    EXPECT_EQ(ReadFile(divergent_copy), copy_before_swap);
    EXPECT_EQ(ReadFile(json_path), json_after_save);
    EXPECT_EQ(ReadFile(rom_path), original_after_save);

    // Missing/invalid configured source also refuses a matching replacement,
    // without creating source files or partly switching the active session.
    fs::remove(json_path);
    EXPECT_TRUE(
        absl::IsFailedPrecondition(manager->SwapProjectRom(rom_path.string())));
    EXPECT_FALSE(fs::exists(json_path));
    WriteFile(json_path, "invalid source");
    EXPECT_TRUE(
        absl::IsFailedPrecondition(manager->SwapProjectRom(rom_path.string())));
    EXPECT_EQ(ReadFile(json_path), "invalid source");
    EXPECT_EQ(ReadFile(descriptor_path), descriptor_before_swap);
    EXPECT_EQ(manager->GetCurrentRom()->filename(), divergent_copy.string());
    EXPECT_TRUE(manager->IsCurrentProjectDirty());
    WriteFile(json_path, json_after_save);
  }
  ImGui::DestroyContext(imgui);
  core::FeatureFlags::get() = flags_before;
  std::error_code ec;
  fs::remove_all(root, ec);
}

}  // namespace
}  // namespace yaze::editor
