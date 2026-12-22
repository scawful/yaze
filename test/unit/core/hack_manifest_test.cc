#include "core/hack_manifest.h"

#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include "absl/strings/str_format.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "gtest/gtest.h"
#include "rom/snes.h"
#include "util/json.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze::core {

namespace {

std::string SanitizeForPath(const std::string& value) {
  std::string sanitized;
  sanitized.reserve(value.size());
  for (unsigned char ch : value) {
    if (std::isalnum(ch) || ch == '-' || ch == '_') {
      sanitized.push_back(static_cast<char>(ch));
    } else {
      sanitized.push_back('_');
    }
  }
  return sanitized;
}

std::filesystem::path MakeUniqueTempDir(const std::string& prefix) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
  const std::string name =
      prefix + "_" +
      (info ? (std::string(info->test_suite_name()) + "_" + info->name())
            : "unknown_test") +
      "_" + std::to_string(now);
  return std::filesystem::temp_directory_path() / SanitizeForPath(name);
}

class ScopedTempDir {
 public:
  explicit ScopedTempDir(std::filesystem::path path) : path_(std::move(path)) {
    std::filesystem::create_directories(path_);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void WriteTextFile(const std::filesystem::path& path,
                   const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream file(path);
  ASSERT_TRUE(file.is_open())
      << "Failed to open file for writing: " << path.string();
  file << content;
  file.close();
}

std::string ManifestWithDungeonStreams(const std::string& streams) {
  return "{\"manifest_version\":2,\"dungeon_stream_regions\":" + streams + "}";
}

Json ManifestWithExpandedGraphicsPointers() {
  return Json::parse(R"json({
    "manifest_version": 3,
    "graphics_sheet_regions": {
      "pointer_layout": {
        "bank_pc": "0x11FD00",
        "high_pc": "0x11FE00",
        "low_pc": "0x11FF00",
        "physical_table_rows": 256,
        "usable_sheet_count": 255,
        "default_sheet_id": 255,
        "rom_sha1": "ABCDEF0123456789ABCDEF0123456789ABCDEF01",
        "rom_role": "compiled",
        "source_path": "Data/graphics/source_sprite_sheets.json",
        "source_sha1": "0123456789ABCDEF0123456789ABCDEF01234567"
      }
    }
  })json");
}

void ExpectManifestLoadFailure(const std::string& json,
                               const std::string& message_fragment) {
  HackManifest manifest;
  const absl::Status status = manifest.LoadFromString(json);
  EXPECT_FALSE(status.ok());
  EXPECT_FALSE(manifest.loaded());
  EXPECT_FALSE(manifest.HasDungeonStreamLayouts());
  EXPECT_TRUE(manifest.protected_regions().empty());
  EXPECT_TRUE(manifest.editor_managed_regions().empty());
  EXPECT_FALSE(manifest.minecart_track_layout().source.has_value());
  EXPECT_FALSE(manifest.graphics_sheet_layout().pointer_layout.has_value());
  EXPECT_FALSE(manifest.IsEditorManaged(0x228880));
  EXPECT_NE(std::string(status.message()).find(message_fragment),
            std::string::npos)
      << status;
}

}  // namespace

TEST(HackManifestTest, LoadsAndClassifiesAddresses) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 2,
  "hack_name": "Oracle of Secrets",
  "build_pipeline": {
    "dev_rom": "Roms/oos168.sfc",
    "patched_rom": "Roms/oos168x.sfc",
    "assembler": "asar",
    "entry_point": "Meadow_main.asm",
    "build_script": "scripts/build_rom.sh"
  },
  "protected_regions": {
    "total_hooks": 2,
    "regions": [
      {"start":"0x008000","end":"0x008004","size":4,"hook_count":1,"module":"Core"},
      {"start":"0x01CC14","end":"0x01CC18","size":4,"hook_count":1,"module":"Dungeons"}
    ]
  },
  "owned_banks": {
    "banks": [
      {"bank":"0x1E","bank_start":"0x1E8000","bank_end":"0x1EFFFF","ownership":"asm_owned","ownership_note":"Fully owned by ASM hack"},
      {"bank":"0x20","bank_start":"0x208000","bank_end":"0x20FFFF","ownership":"shared","ownership_note":"Shared bank"}
    ]
  },
  "room_tags": {
    "tags": [
      {"tag_id":"0x23","address":"0x01CC04","name":"RoomTag_MinishSwitch","feature_flag":"!ENABLE_D3_PRISON_SEQUENCE","enabled":false}
    ]
  },
  "feature_flags": {
    "flags": [
      {"name":"!ENABLE_D3_PRISON_SEQUENCE","value":0,"enabled":false,"source":"Config/feature_flags.asm:10"},
      {"name":"!ENABLE_WATER_GATE_HOOKS","value":1,"enabled":true,"source":"Config/feature_flags.asm:8"}
    ]
  },
  "sram": {
    "variables": [
      {"name":"CastleAmbushFlags","address":"0x7EF306","purpose":"one-shot flags"}
    ]
  },
  "messages": {
    "hook_address": "0x0ED436",
    "data_start": "0x2F8000",
    "data_end": "0x2FFFFF",
    "expanded_range": {"first":"0x18D","last":"0x1D1","count":69},
    "vanilla_count": 397
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(std::string(kJson)).ok());
  ASSERT_TRUE(manifest.loaded());
  EXPECT_EQ(manifest.manifest_version(), 2);
  EXPECT_EQ(manifest.hack_name(), "Oracle of Secrets");
  EXPECT_EQ(manifest.total_hooks(), 2);

  // Protected regions use [start, end) semantics.
  EXPECT_EQ(manifest.ClassifyAddress(0x008000), AddressOwnership::kHookPatched);
  EXPECT_EQ(manifest.ClassifyAddress(0x008003), AddressOwnership::kHookPatched);
  EXPECT_EQ(manifest.ClassifyAddress(0x008004), AddressOwnership::kVanillaSafe);

  // FastROM mirrors ($80-$FF banks) should classify the same as canonical banks.
  EXPECT_EQ(manifest.ClassifyAddress(0x808000), AddressOwnership::kHookPatched);
  EXPECT_EQ(manifest.ClassifyAddress(0x81CC14), AddressOwnership::kHookPatched);

  // Whole-bank ownership applies when no more-specific rule exists.
  EXPECT_EQ(manifest.ClassifyAddress(0x1E8000), AddressOwnership::kAsmOwned);
  EXPECT_FALSE(manifest.IsWriteOverwritten(0x20AF20));  // shared bank
  EXPECT_TRUE(manifest.IsWriteOverwritten(0x1E8000));   // asm owned

  // Room tags and feature flags.
  EXPECT_EQ(manifest.GetRoomTagLabel(0x23), "RoomTag_MinishSwitch");
  auto tag = manifest.GetRoomTag(0x23);
  ASSERT_TRUE(tag.has_value());
  EXPECT_FALSE(tag->enabled);
  EXPECT_EQ(tag->feature_flag, "!ENABLE_D3_PRISON_SEQUENCE");
  EXPECT_FALSE(manifest.IsFeatureEnabled("!ENABLE_D3_PRISON_SEQUENCE"));
  EXPECT_TRUE(manifest.IsFeatureEnabled("!ENABLE_WATER_GATE_HOOKS"));

  // SRAM vars.
  EXPECT_EQ(manifest.GetSramVariableName(0x7EF306), "CastleAmbushFlags");

  // Expanded message range.
  EXPECT_TRUE(manifest.IsExpandedMessage(0x18D));
  EXPECT_TRUE(manifest.IsExpandedMessage(0x1D1));
  EXPECT_FALSE(manifest.IsExpandedMessage(0x18C));

  // Range analysis should return coarse conflicts (not per-byte).
  auto conflicts = manifest.AnalyzeWriteRanges({
      {0x008000, 0x008020},  // overlaps first protected region
      {0x1E8000, 0x1E9000},  // owned bank
      {0x100000, 0x100100},  // vanilla safe
  });
  ASSERT_GE(conflicts.size(), 2u);
  bool saw_hook_patched = false;
  bool saw_asm_owned = false;
  for (const auto& c : conflicts) {
    saw_hook_patched |= (c.ownership == AddressOwnership::kHookPatched);
    saw_asm_owned |= (c.ownership == AddressOwnership::kAsmOwned);
  }
  EXPECT_TRUE(saw_hook_patched);
  EXPECT_TRUE(saw_asm_owned);

  // PC-offset ranges should be converted and checked against SNES ranges.
  const uint32_t pc_hook = yaze::SnesToPc(0x01CC14);
  auto pc_conflicts = manifest.AnalyzePcWriteRanges({
      {pc_hook, pc_hook + 4},
  });
  ASSERT_FALSE(pc_conflicts.empty());
  bool saw_pc_hook_patched = false;
  for (const auto& c : pc_conflicts) {
    saw_pc_hook_patched |= (c.ownership == AddressOwnership::kHookPatched);
  }
  EXPECT_TRUE(saw_pc_hook_patched);
}

TEST(HackManifestTest,
     EditorManagedRegionsSplitOwnedWritesAndKeepProtectedHooksBlocked) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 3,
  "protected_regions": {
    "regions": [
      {"start":"0x228880","end":"0x228890","module":"CriticalHook"}
    ]
  },
  "editor_managed_regions": {
    "regions": [
      {"start":"0x228800","end":"0x228900"},
      {"start":"0x07F61D","end":"0x07F86D"}
    ]
  },
  "owned_banks": {
    "banks": [
      {"bank":"0x22","bank_start":"0x228000","bank_end":"0x22FFFF","ownership":"asm_owned","ownership_note":"Bank 22 ASM"}
    ]
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  ASSERT_EQ(manifest.editor_managed_regions().size(), 2u);

  // Exact [start, end) boundaries and FastROM mirrors classify identically.
  EXPECT_EQ(manifest.ClassifyAddress(0x2287FF), AddressOwnership::kAsmOwned);
  EXPECT_EQ(manifest.ClassifyAddress(0x228800), AddressOwnership::kVanillaSafe);
  EXPECT_EQ(manifest.ClassifyAddress(0xA28800), AddressOwnership::kVanillaSafe);
  EXPECT_EQ(manifest.ClassifyAddress(0x2288FF), AddressOwnership::kVanillaSafe);
  EXPECT_EQ(manifest.ClassifyAddress(0x228900), AddressOwnership::kAsmOwned);
  EXPECT_TRUE(manifest.IsEditorManaged(0x228800));
  EXPECT_FALSE(manifest.IsWriteOverwritten(0x228800));

  // An explicit hook remains blocked even inside the editor-managed region.
  EXPECT_TRUE(manifest.IsEditorManaged(0x228880));
  EXPECT_TRUE(manifest.IsProtected(0x228880));
  EXPECT_EQ(manifest.ClassifyAddress(0x228880), AddressOwnership::kHookPatched);
  EXPECT_TRUE(manifest.IsWriteOverwritten(0x228880));

  const auto conflicts = manifest.AnalyzeWriteRanges({{0x2287F0, 0x228910}});
  ASSERT_EQ(conflicts.size(), 3u);
  EXPECT_EQ(conflicts[0].address, 0x2287F0u);
  EXPECT_EQ(conflicts[0].ownership, AddressOwnership::kAsmOwned);
  EXPECT_EQ(conflicts[0].module, "Bank 22 ASM");
  EXPECT_EQ(conflicts[1].address, 0x228880u);
  EXPECT_EQ(conflicts[1].ownership, AddressOwnership::kHookPatched);
  EXPECT_EQ(conflicts[1].module, "CriticalHook");
  EXPECT_EQ(conflicts[2].address, 0x228900u);
  EXPECT_EQ(conflicts[2].ownership, AddressOwnership::kAsmOwned);

  const uint32_t pc_start = SnesToPc(0x2287F0);
  const uint32_t pc_end = SnesToPc(0x228910);
  const auto pc_conflicts = manifest.AnalyzePcWriteRanges({{pc_start, pc_end}});
  ASSERT_EQ(pc_conflicts.size(), conflicts.size());
  for (size_t index = 0; index < conflicts.size(); ++index) {
    EXPECT_EQ(pc_conflicts[index].address, conflicts[index].address);
    EXPECT_EQ(pc_conflicts[index].ownership, conflicts[index].ownership);
    EXPECT_EQ(pc_conflicts[index].module, conflicts[index].module);
  }

  EXPECT_TRUE(manifest.AnalyzeWriteRanges({{0x228800, 0x228880}}).empty());
  EXPECT_TRUE(
      manifest.AnalyzePcWriteRanges({{SnesToPc(0x228800), SnesToPc(0x228880)}})
          .empty());
}

TEST(HackManifestTest, EditorManagedRegionsAllowAdjacentNormalizedRanges) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 3,
  "editor_managed_regions": {
    "regions": [
      {"start":"0x228100","end":"0x228180"},
      {"start":"0xA28180","end":"0xA28200"}
    ]
  },
  "owned_banks": {
    "banks": [
      {"bank":"0x22","bank_start":"0x228000","bank_end":"0x22FFFF","ownership":"asm_owned"}
    ]
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  EXPECT_TRUE(manifest.IsEditorManaged(0x22817F));
  EXPECT_TRUE(manifest.IsEditorManaged(0x228180));
  EXPECT_FALSE(manifest.IsEditorManaged(0x228200));
  EXPECT_TRUE(manifest.AnalyzeWriteRanges({{0x228100, 0x228200}}).empty());

  ASSERT_TRUE(
      manifest.LoadFromString(R"json({"manifest_version":3})json").ok());
  EXPECT_TRUE(manifest.editor_managed_regions().empty());
  EXPECT_FALSE(manifest.IsEditorManaged(0x228180));
}

TEST(HackManifestTest, RejectsMalformedEditorManagedRegions) {
  const std::pair<const char*, const char*> invalid_manifests[] = {
      {R"json({"manifest_version":2,"editor_managed_regions":{"regions":[{"start":"0x228100","end":"0x228200"}]}})json",
       "requires manifest_version 3"},
      {R"json({"manifest_version":"3","editor_managed_regions":{"regions":[{"start":"0x228100","end":"0x228200"}]}})json",
       "manifest_version must be"},
      {R"json({"manifest_version":3,"editor_managed_regions":[]})json",
       "must be a non-empty object"},
      {R"json({"manifest_version":3,"editor_managed_regions":{}})json",
       "must be a non-empty object"},
      {R"json({"manifest_version":3,"editor_managed_regions":{"regions":[]}})json",
       "regions must be a non-empty array"},
      {R"json({"manifest_version":3,"editor_managed_regions":{"regions":[{"start":2261248,"end":"0x228200"}]}})json",
       "start must be a hexadecimal string"},
      {R"json({"manifest_version":3,"editor_managed_regions":{"regions":[{"start":"0x220100","end":"0x228200"}]}})json",
       "must be a mapped LoROM address"},
      {R"json({"manifest_version":3,"editor_managed_regions":{"regions":[{"start":"0x228200","end":"0x228100"}]}})json",
       "end > start"},
      {R"json({"manifest_version":3,"editor_managed_regions":{"regions":[{"start":"0x228100","end":"0x228200"},{"start":"0x228180","end":"0x228280"}]}})json",
       "regions overlap"},
      {R"json({"manifest_version":3,"editor_managed_regions":{"regions":[{"start":"0x228100","end":"0x228200"},{"start":"0xA28180","end":"0xA28280"}]}})json",
       "regions overlap"},
  };

  for (const auto& [json, message] : invalid_manifests) {
    SCOPED_TRACE(json);
    ExpectManifestLoadFailure(json, message);
  }
}

// ParseHexAddress used std::stoul, which stopped at the first invalid
// character and truncated anything past 32 bits. A bank address with trailing
// junk loaded as a shorter address, "0x100000000" loaded as 0x000000, and "-1"
// loaded as 0xFFFFFFFF. All three now fail the manifest load.
TEST(HackManifestTest, RejectsMalformedOwnedBankAddresses) {
  auto manifest_with_bank_start = [](const char* bank_start) {
    return absl::StrFormat(
        R"json({"manifest_version":2,"owned_banks":{"banks":[{"bank":"0x1E","bank_start":"%s","bank_end":"0x1EFFFF","ownership":"asm_owned"}]}})json",
        bank_start);
  };

  for (const char* bank_start :
       {"0x1E80zz", "0x1E8000 ; note", "1E 8000", "0x100000000", "1FFFFFFFF",
        "-1", "0x-1", "", "0x"}) {
    SCOPED_TRACE(bank_start);
    ExpectManifestLoadFailure(manifest_with_bank_start(bank_start),
                              "Invalid hex address");
  }
}

// Forms that parsed before must keep parsing: surrounding whitespace, an
// uppercase prefix, a "$" prefix, and bare digits.
TEST(HackManifestTest, AcceptsWhitespacePaddedAndUppercasePrefixAddresses) {
  for (const char* bank_start :
       {" 0x1E8000", "0x1E8000 ", "0X1E8000", "$1E8000", "1E8000"}) {
    SCOPED_TRACE(bank_start);
    const std::string json = absl::StrFormat(
        R"json({"manifest_version":2,"owned_banks":{"banks":[{"bank":"0x1E","bank_start":"%s","bank_end":"0x1EFFFF","ownership":"asm_owned"}]}})json",
        bank_start);

    HackManifest manifest;
    const absl::Status status = manifest.LoadFromString(json);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_TRUE(manifest.loaded());
  }
}

TEST(HackManifestTest,
     RejectsMalformedProtectedRegionsBeforeActivatingEditorExemption) {
  const std::pair<const char*, const char*> invalid_manifests[] = {
      {R"json({"manifest_version":3,"protected_regions":[],"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "protected_regions must be an object"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":{}},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "protected_regions.regions must be an array"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":["not-an-object"]},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "protected_regions.regions[0] must be an object"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":[{"end":"0x228890"}]},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "protected_regions.regions[0].start is required"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":[{"start":"0x228880"}]},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "protected_regions.regions[0].end is required"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":[{"start":2263168,"end":"0x228890"}]},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "start must be a hexadecimal string"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":[{"start":"0x228890","end":"0x228880"}]},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "end > start"},
      {R"json({"manifest_version":3,"protected_regions":{"regions":[{"start":"0x220100","end":"0x228880"}]},"editor_managed_regions":{"regions":[{"start":"0x228800","end":"0x228900"}]}})json",
       "must be a mapped LoROM address"},
      {R"json({"manifest_version":2,"protected_regions":{"regions":[{"start":"0x1E7F21"}]}})json",
       "protected_regions.regions[0].end is required"},
  };

  for (const auto& [json, message] : invalid_manifests) {
    SCOPED_TRACE(json);
    ExpectManifestLoadFailure(json, message);
  }
}

TEST(HackManifestTest, LegacyProtectedRegionAllowsOracleLowHalfAddress) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 2,
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {"start":"0x1E7F21","end":"0x1E7F25","hook_count":1,"module":"Sprites"}
    ]
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  ASSERT_TRUE(manifest.loaded());
  ASSERT_EQ(manifest.protected_regions().size(), 1u);
  EXPECT_TRUE(manifest.IsProtected(0x1E7F21));
  EXPECT_EQ(manifest.protected_regions()[0].module, "Sprites");
}

TEST(HackManifestTest, ProtectedRegionsAllowOverlapAndPreserveMetadata) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 3,
  "protected_regions": {
    "total_hooks": 3,
    "regions": [
      {"start":"0x228870","end":"0x2288A0","hook_count":2,"module":"OuterHooks"},
      {"start":"0x228880","end":"0x228890","hook_count":1,"module":"CriticalHook"}
    ]
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  ASSERT_TRUE(manifest.loaded());
  ASSERT_EQ(manifest.protected_regions().size(), 2u);
  EXPECT_EQ(manifest.total_hooks(), 3);
  EXPECT_EQ(manifest.protected_regions()[0].module, "OuterHooks");
  EXPECT_EQ(manifest.protected_regions()[0].hook_count, 2);
  EXPECT_EQ(manifest.protected_regions()[1].module, "CriticalHook");
  EXPECT_EQ(manifest.protected_regions()[1].hook_count, 1);

  const auto conflicts = manifest.AnalyzeWriteRanges({{0x228875, 0x228895}});
  ASSERT_EQ(conflicts.size(), 3u);
  EXPECT_EQ(conflicts[0].address, 0x228875u);
  EXPECT_EQ(conflicts[0].module, "OuterHooks");
  EXPECT_EQ(conflicts[1].address, 0x228880u);
  EXPECT_EQ(conflicts[1].module, "CriticalHook");
  EXPECT_EQ(conflicts[2].address, 0x228890u);
  EXPECT_EQ(conflicts[2].module, "OuterHooks");
}

TEST(HackManifestTest, ReloadClearsPreviousState) {
  constexpr const char* kJsonA = R"json(
{
  "manifest_version": 2,
  "hack_name": "A",
  "feature_flags": {"flags": [{"name":"!A","value":1,"enabled":true}]}
}
)json";
  constexpr const char* kJsonB = R"json(
{
  "manifest_version": 2,
  "hack_name": "B",
  "feature_flags": {"flags": [{"name":"!B","value":0,"enabled":false}]}
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(std::string(kJsonA)).ok());
  ASSERT_TRUE(manifest.loaded());
  EXPECT_TRUE(manifest.IsFeatureEnabled("!A"));
  EXPECT_FALSE(manifest.IsFeatureEnabled("!B"));

  ASSERT_TRUE(manifest.LoadFromString(std::string(kJsonB)).ok());
  ASSERT_TRUE(manifest.loaded());
  EXPECT_FALSE(manifest.IsFeatureEnabled("!A"));
  EXPECT_FALSE(manifest.IsFeatureEnabled("!B"));
  EXPECT_EQ(manifest.hack_name(), "B");
  EXPECT_EQ(manifest.feature_flags().size(), 1u);
}

TEST(HackManifestTest, ParsesMessageLayout) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 2,
  "messages": {
    "hook_address": "0x0ED436",
    "data_start": "0x2F8000",
    "data_end": "0x2FFFFF",
    "expanded_range": {"first":"0x18D","last":"0x1D1","count":69},
    "vanilla_count": 397
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());

  const auto& layout = manifest.message_layout();
  EXPECT_EQ(layout.hook_address, 0x0ED436);
  EXPECT_EQ(layout.data_start, 0x2F8000);
  EXPECT_EQ(layout.first_expanded_id, 0x18D);
  EXPECT_EQ(layout.expanded_count, 69);
  EXPECT_EQ(layout.vanilla_count, 397);

  EXPECT_TRUE(manifest.IsExpandedMessage(0x18D));
  EXPECT_TRUE(manifest.IsExpandedMessage(0x1D1));
  EXPECT_FALSE(manifest.IsExpandedMessage(0x18C));
  EXPECT_FALSE(manifest.IsExpandedMessage(0x1D2));
}

TEST(HackManifestTest, ParsesOptionalMessageSourceMetadata) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 3,
  "messages": {
    "data_start": "0x2F8026",
    "data_end": "0x2FFFFF",
    "expanded_range": {"first":"0x18D","last":"0x1F9","count":109},
    "source": {
      "format": "yaze-message-bundle",
      "version": 1,
      "canonical_bundle_path": "Data/Messages/expanded.json",
      "generated_asm_include_path": "Core/generated/messages.asm"
    }
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  ASSERT_TRUE(manifest.message_layout().source.has_value());
  EXPECT_EQ(manifest.message_layout().source->format, "yaze-message-bundle");
  EXPECT_EQ(manifest.message_layout().source->version, 1);
  EXPECT_EQ(manifest.message_layout().source->canonical_bundle_path,
            "Data/Messages/expanded.json");
  EXPECT_EQ(manifest.message_layout().source->generated_asm_include_path,
            "Core/generated/messages.asm");
}

TEST(HackManifestTest, RejectsMalformedMessageSourceMetadata) {
  const std::pair<const char*, const char*> invalid_manifests[] = {
      {R"json({"manifest_version":3,"messages":{"source":[]}})json",
       "must be an object"},
      {R"json({"manifest_version":3,"messages":{"source":{"format":"other","version":1,"canonical_bundle_path":"messages.json","generated_asm_include_path":"messages.asm"}}})json",
       "format must be"},
      {R"json({"manifest_version":3,"messages":{"source":{"format":"yaze-message-bundle","version":"1","canonical_bundle_path":"messages.json","generated_asm_include_path":"messages.asm"}}})json",
       "version must be integer 1"},
      {R"json({"manifest_version":3,"messages":{"source":{"format":"yaze-message-bundle","version":4294967297,"canonical_bundle_path":"messages.json","generated_asm_include_path":"messages.asm"}}})json",
       "version must be integer 1"},
      {R"json({"manifest_version":3,"messages":{"source":{"format":"yaze-message-bundle","version":1,"canonical_bundle_path":"","generated_asm_include_path":"messages.asm"}}})json",
       "canonical_bundle_path must be"},
      {R"json({"manifest_version":3,"messages":{"source":{"format":"yaze-message-bundle","version":1,"canonical_bundle_path":"messages.json","generated_asm_include_path":"messages.asm","extra":true}}})json",
       "unknown field"},
  };

  for (const auto& [json, expected_message] : invalid_manifests) {
    SCOPED_TRACE(json);
    ExpectManifestLoadFailure(json, expected_message);
  }
}

TEST(HackManifestTest, ParsesOptionalMinecartTrackSourceMetadata) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 3,
  "minecart_tracks": {
    "source": {
      "format": "yaze-minecart-track-table",
      "version": 1,
      "path": "Sprites/Objects/data/minecart_tracks.asm"
    }
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  ASSERT_TRUE(manifest.minecart_track_layout().source.has_value());
  EXPECT_EQ(manifest.minecart_track_layout().source->format,
            "yaze-minecart-track-table");
  EXPECT_EQ(manifest.minecart_track_layout().source->version, 1);
  EXPECT_EQ(manifest.minecart_track_layout().source->path,
            "Sprites/Objects/data/minecart_tracks.asm");

  ASSERT_TRUE(
      manifest
          .LoadFromString(R"json({"manifest_version":3,"hack_name":"B"})json")
          .ok());
  EXPECT_FALSE(manifest.minecart_track_layout().source.has_value());
}

TEST(HackManifestTest, RejectsMalformedMinecartTrackSourceMetadata) {
  const std::pair<const char*, const char*> invalid_manifests[] = {
      {R"json({"manifest_version":3,"minecart_tracks":[]})json",
       "minecart_tracks must be an object"},
      {R"json({"manifest_version":3,"minecart_tracks":{}})json",
       "minecart_tracks.source is required"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{},"extra":true}})json",
       "minecart_tracks contains unknown field"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":[]}})json",
       "minecart_tracks.source must be an object"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{}}})json",
       "minecart_tracks.source.format is required"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"other","version":1,"path":"minecart_tracks.asm"}}})json",
       "format must be"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":"1","path":"minecart_tracks.asm"}}})json",
       "version must be integer 1"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":2,"path":"minecart_tracks.asm"}}})json",
       "version must be integer 1"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":7}}})json",
       "path must be a string"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":""}}})json",
       "non-empty portable"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"/tmp/minecart_tracks.asm"}}})json",
       "project-relative file path"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"C:/tmp/minecart_tracks.asm"}}})json",
       "portable project-relative"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"../minecart_tracks.asm"}}})json",
       "may not contain"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"Sprites/./minecart_tracks.asm"}}})json",
       "may not contain"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"Sprites\\minecart_tracks.asm"}}})json",
       "portable project-relative"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"Sprites//minecart_tracks.asm"}}})json",
       "normalized project-relative"},
      {R"json({"manifest_version":3,"minecart_tracks":{"source":{"format":"yaze-minecart-track-table","version":1,"path":"minecart_tracks.asm","extra":true}}})json",
       "source contains unknown field"},
  };

  for (const auto& [json, expected_message] : invalid_manifests) {
    SCOPED_TRACE(json);
    ExpectManifestLoadFailure(json, expected_message);
  }
}

TEST(HackManifestTest, RejectsModuloNarrowingMessageLayoutCounts) {
  const std::pair<const char*, const char*> invalid_manifests[] = {
      {R"json({"manifest_version":3,"messages":{"expanded_range":{"first":"0x18D","last":"0x18F","count":4294967299}}})json",
       "messages.expanded_range.count is too large"},
      {R"json({"manifest_version":3,"messages":{"vanilla_count":4294967693}})json",
       "messages.vanilla_count is too large"},
  };

  for (const auto& [json, expected_message] : invalid_manifests) {
    SCOPED_TRACE(json);
    ExpectManifestLoadFailure(json, expected_message);
  }
}

TEST(HackManifestTest, ParsesExpandedGraphicsPointerLayout) {
  HackManifest manifest;
  ASSERT_TRUE(
      manifest.LoadFromString(ManifestWithExpandedGraphicsPointers().dump())
          .ok());
  ASSERT_TRUE(manifest.graphics_sheet_layout().pointer_layout.has_value());
  const auto& layout = *manifest.graphics_sheet_layout().pointer_layout;
  EXPECT_EQ(layout.bank_pc, 0x11FD00u);
  EXPECT_EQ(layout.high_pc, 0x11FE00u);
  EXPECT_EQ(layout.low_pc, 0x11FF00u);
  EXPECT_EQ(layout.physical_table_rows, 256);
  EXPECT_EQ(layout.usable_sheet_count, 255);
  EXPECT_EQ(layout.default_sheet_id, 255);
  EXPECT_EQ(layout.rom_sha1, "abcdef0123456789abcdef0123456789abcdef01");
  EXPECT_EQ(layout.rom_role, "compiled");
  EXPECT_EQ(layout.source_path, "Data/graphics/source_sprite_sheets.json");
  EXPECT_EQ(layout.source_sha1, "0123456789abcdef0123456789abcdef01234567");
}

TEST(HackManifestTest, GraphicsPointerLayoutIsOptionalAndClearsOnReload) {
  HackManifest manifest;
  ASSERT_TRUE(
      manifest.LoadFromString(ManifestWithExpandedGraphicsPointers().dump())
          .ok());
  ASSERT_TRUE(manifest.graphics_sheet_layout().pointer_layout.has_value());
  ASSERT_TRUE(manifest
                  .LoadFromString(R"json({
    "manifest_version": 3,
    "graphics_sheet_regions": {
      "allocation_regions": [{"start":"0x238000","end":"0x23FC00"}],
      "reserved_sheets": ["0x7B", "0x7C"]
    }
  })json")
                  .ok());
  EXPECT_FALSE(manifest.graphics_sheet_layout().pointer_layout.has_value());
  ASSERT_EQ(manifest.graphics_sheet_layout().allocation_regions.size(), 1u);
  EXPECT_EQ(manifest.graphics_sheet_layout().reserved_sheets,
            (std::vector<uint16_t>{0x7B, 0x7C}));

  ASSERT_TRUE(manifest.LoadFromString("{\"manifest_version\":3}").ok());
  EXPECT_FALSE(manifest.graphics_sheet_layout().pointer_layout.has_value());
}

TEST(HackManifestTest, ParsesIdentityBoundLegacyGraphicsPointers) {
  auto document = ManifestWithExpandedGraphicsPointers();
  auto& pointer = document["graphics_sheet_regions"]["pointer_layout"];
  pointer["bank_pc"] = "0x004F80";
  pointer["high_pc"] = "0x00505F";
  pointer["low_pc"] = "0x00513E";
  pointer["physical_table_rows"] = 223;
  pointer["usable_sheet_count"] = 223;
  pointer["rom_role"] = "development";
  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(document.dump()).ok());
  ASSERT_TRUE(manifest.graphics_sheet_layout().pointer_layout.has_value());
  const auto& layout = *manifest.graphics_sheet_layout().pointer_layout;
  EXPECT_EQ(layout.bank_pc, 0x4F80u);
  EXPECT_EQ(layout.physical_table_rows, 223);
  EXPECT_EQ(layout.usable_sheet_count, 223);
  EXPECT_EQ(layout.rom_role, "development");
}

TEST(HackManifestTest, RejectsGraphicsPointerCountsAndInvalidSentinel) {
  const std::vector<std::pair<const char*, Json>> invalid = {
      {"physical_table_rows", 0},     {"physical_table_rows", 255},
      {"physical_table_rows", 257},   {"physical_table_rows", -1},
      {"physical_table_rows", 256.0}, {"physical_table_rows", true},
      {"usable_sheet_count", 223},    {"usable_sheet_count", 256},
      {"usable_sheet_count", "255"},  {"usable_sheet_count", 255.0},
      {"default_sheet_id", 254},      {"default_sheet_id", 256},
      {"default_sheet_id", "0xFF"},   {"default_sheet_id", 255.0}};
  for (const auto& [field, value] : invalid) {
    SCOPED_TRACE(std::string(field) + "=" + value.dump());
    auto document = ManifestWithExpandedGraphicsPointers();
    document["graphics_sheet_regions"]["pointer_layout"][field] = value;
    ExpectManifestLoadFailure(document.dump(),
                              "graphics_sheet_regions.pointer_layout");
  }
  auto mismatched = ManifestWithExpandedGraphicsPointers();
  mismatched["graphics_sheet_regions"]["pointer_layout"]
            ["physical_table_rows"] = 223;
  ExpectManifestLoadFailure(mismatched.dump(), "223/223 or 256/255");
}

TEST(HackManifestTest, RequiresEveryGraphicsPointerIdentityField) {
  for (const char* field :
       {"bank_pc", "high_pc", "low_pc", "physical_table_rows",
        "usable_sheet_count", "default_sheet_id", "rom_sha1", "rom_role",
        "source_path", "source_sha1"}) {
    SCOPED_TRACE(field);
    auto document = ManifestWithExpandedGraphicsPointers();
    document["graphics_sheet_regions"]["pointer_layout"].erase(field);
    ExpectManifestLoadFailure(document.dump(),
                              std::string(field) + " is required");
  }
  auto legacy = ManifestWithExpandedGraphicsPointers();
  auto& pointer = legacy["graphics_sheet_regions"]["pointer_layout"];
  pointer["physical_table_rows"] = 223;
  pointer["usable_sheet_count"] = 223;
  pointer.erase("source_sha1");
  ExpectManifestLoadFailure(legacy.dump(), "source_sha1 is required");
}

TEST(HackManifestTest, RejectsMalformedGraphicsPointerSourceIdentity) {
  const std::vector<std::pair<const char*, Json>> invalid = {
      {"rom_sha1", "abcdef"},
      {"rom_sha1", "g123456789abcdef0123456789abcdef01234567"},
      {"rom_sha1", 123},
      {"rom_role", "dev"},
      {"rom_role", true},
      {"source_path", "../Data/graphics/source_sprite_sheets.json"},
      {"source_path", "Data/graphics/other.json"},
      {"source_path", nullptr},
      {"source_sha1", "0123456789abcdef0123456789abcdef0123456 "},
      {"source_sha1", nullptr}};
  for (const auto& [field, value] : invalid) {
    SCOPED_TRACE(std::string(field) + "=" + value.dump());
    auto document = ManifestWithExpandedGraphicsPointers();
    document["graphics_sheet_regions"]["pointer_layout"][field] = value;
    ExpectManifestLoadFailure(document.dump(), field);
  }
}

TEST(HackManifestTest, RejectsGraphicsPointerOffsetsAndPhysicalSpanOverlap) {
  const std::vector<Json> invalid_offsets = {
      0x11FD00, -1, 1.5, true, "0x1000000", "0x11FD00junk"};
  for (const auto& value : invalid_offsets) {
    SCOPED_TRACE(value.dump());
    auto document = ManifestWithExpandedGraphicsPointers();
    document["graphics_sheet_regions"]["pointer_layout"]["bank_pc"] = value;
    ExpectManifestLoadFailure(document.dump(), "bank_pc");
  }
  for (const auto& value : {"0x11FD00", "0x11FDFF", "0x11FF00"}) {
    SCOPED_TRACE(value);
    auto document = ManifestWithExpandedGraphicsPointers();
    document["graphics_sheet_regions"]["pointer_layout"]["high_pc"] = value;
    // At FDFF the usable 255 rows do not overlap, but the physical FF row does.
    ExpectManifestLoadFailure(document.dump(), "table spans overlap");
  }
  auto past_pc_limit = ManifestWithExpandedGraphicsPointers();
  past_pc_limit["graphics_sheet_regions"]["pointer_layout"]["bank_pc"] =
      "0xFFFFFF";
  ExpectManifestLoadFailure(past_pc_limit.dump(), "24-bit PC address range");
}

TEST(HackManifestTest, RejectsUnknownAndNonobjectGraphicsPointerLayout) {
  auto unknown = ManifestWithExpandedGraphicsPointers();
  unknown["graphics_sheet_regions"]["pointer_layout"]["allow_writes"] = true;
  ExpectManifestLoadFailure(unknown.dump(), "unknown key 'allow_writes'");
  for (const auto& value : {Json(nullptr), Json::array(), Json("layout")}) {
    auto document = ManifestWithExpandedGraphicsPointers();
    document["graphics_sheet_regions"]["pointer_layout"] = value;
    ExpectManifestLoadFailure(document.dump(),
                              "pointer_layout must be an object");
  }
}

TEST(HackManifestTest, GraphicsReservationsFollowUsableCountAndExcludeDefault) {
  auto document = ManifestWithExpandedGraphicsPointers();
  document["graphics_sheet_regions"]["reserved_sheets"] = {"0xDF", "0xFE"};
  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(document.dump()).ok());
  EXPECT_EQ(manifest.graphics_sheet_layout().reserved_sheets,
            (std::vector<uint16_t>{0xDF, 0xFE}));

  document["graphics_sheet_regions"]["reserved_sheets"] = {"0xFF"};
  ExpectManifestLoadFailure(document.dump(), "reserved_sheets[0]");
  document["graphics_sheet_regions"]["reserved_sheets"] = {"0xDF"};
  document["graphics_sheet_regions"]["pointer_layout"]["physical_table_rows"] =
      223;
  document["graphics_sheet_regions"]["pointer_layout"]["usable_sheet_count"] =
      223;
  ExpectManifestLoadFailure(document.dump(), "reserved_sheets[0]");
  document["graphics_sheet_regions"].erase("pointer_layout");
  ExpectManifestLoadFailure(document.dump(), "reserved_sheets[0]");
}

TEST(HackManifestTest, SourceReservationsAcceptGeneratedPackingMetadata) {
  auto document = Json::parse(R"json({
    "manifest_version": 3,
    "graphics_sheet_regions": {"reserved_sheets": ["0xDF"]},
    "source_sprite_sheets": {
      "schema_version": 1,
      "spec": "Data/graphics/source_sprite_sheets.json",
      "spec_sha256": "53b98f3ab840793a1432868dabbdbaf51ce83648d91fe2ace7dda4d2dbb01bb36",
      "feature_flag": "enable_source_sprite_sheets",
      "sprite_sheet_ids": ["0x6C"],
      "global_sheet_ids": ["0xDF"],
      "owned_region": {"pc_start": "0x205000", "pc_end": "0x208000"},
      "global_region": {"pc_start": "0x238000", "pc_end": "0x240000"},
      "global_overflow_region": {
        "start": "0x448000", "end": "0x44E000", "end_exclusive": true,
        "pc_start": "0x220000", "pc_end": "0x226000", "size": 24576,
        "global_sheet_ids": "0xDF-0xFE"
      },
      "global_spill_region": {
        "start": "0x43A000", "end": "0x43C000", "end_exclusive": true,
        "pc_start": "0x21A000", "pc_end": "0x21C000", "size": 8192,
        "global_sheet_ids": "0xDF-0xFE"
      },
      "window_region": {
        "bank": "0x5D", "start": "0x5DFC00", "end": "0x5DFD80",
        "end_exclusive": true, "pc_start": "0x2EFC00",
        "pc_end": "0x2EFD80", "size": 384
      },
      "generated_include": "Core/Generated/source_sprites/sheet_overrides.asm"
    }
  })json");
  HackManifest manifest;
  const auto status = manifest.LoadFromString(document.dump());
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(manifest.graphics_sheet_layout().pointer_layout);
  EXPECT_EQ(manifest.graphics_sheet_layout().reserved_sheets,
            (std::vector<uint16_t>{0xDF}));

  document["source_sprite_sheets"]["window_regions"] = Json::object();
  ExpectManifestLoadFailure(document.dump(), "unknown key 'window_regions'");
}

TEST(HackManifestTest, SourceReservationsKeepLegacyNativeLayoutUnchanged) {
  auto document = Json::parse(R"json({
    "manifest_version": 3,
    "graphics_sheet_regions": {"reserved_sheets": ["0xD7", "0xDF", "0xFE"]},
    "source_sprite_sheets": {
      "schema_version": 1,
      "spec": "Data/graphics/source_sprite_sheets.json",
      "global_sheet_ids": ["0xD7", "0xDF", "0xFE"]
    }
  })json");
  HackManifest manifest;
  auto status = manifest.LoadFromString(document.dump());
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(manifest.graphics_sheet_layout().pointer_layout);
  EXPECT_EQ(manifest.graphics_sheet_layout().reserved_sheets,
            (std::vector<uint16_t>{0xD7, 0xDF, 0xFE}));

  for (const auto& path :
       {"source/Data/graphics/source_sprite_sheets.json",
        "/private/source/Data/graphics/source_sprite_sheets.json",
        "C:\\private\\source\\Data\\graphics\\source_sprite_sheets.json"}) {
    document["source_sprite_sheets"]["spec"] = path;
    status = manifest.LoadFromString(document.dump());
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_FALSE(manifest.graphics_sheet_layout().pointer_layout);
  }

  auto legacy = ManifestWithExpandedGraphicsPointers()["graphics_sheet_regions"]
                                                      ["pointer_layout"];
  legacy["bank_pc"] = "0x004F80";
  legacy["high_pc"] = "0x00505F";
  legacy["low_pc"] = "0x00513E";
  legacy["physical_table_rows"] = 223;
  legacy["usable_sheet_count"] = 223;
  document["graphics_sheet_regions"]["pointer_layout"] = legacy;
  status = manifest.LoadFromString(document.dump());
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_TRUE(manifest.graphics_sheet_layout().pointer_layout);
  EXPECT_EQ(
      manifest.graphics_sheet_layout().pointer_layout->physical_table_rows,
      223);
  EXPECT_EQ(manifest.graphics_sheet_layout().pointer_layout->usable_sheet_count,
            223);
  EXPECT_EQ(manifest.graphics_sheet_layout().pointer_layout->default_sheet_id,
            255);
}

TEST(HackManifestTest,
     SourceReservationsRejectUnclaimedMalformedAndSentinelIds) {
  const auto original = Json::parse(R"json({
    "manifest_version": 3,
    "graphics_sheet_regions": {"reserved_sheets": ["0xDF"]},
    "source_sprite_sheets": {
      "schema_version": 1,
      "spec": "Data/graphics/source_sprite_sheets.json",
      "global_sheet_ids": ["0xDF"]
    }
  })json");
  auto document = original;
  document.erase("source_sprite_sheets");
  ExpectManifestLoadFailure(document.dump(), "reserved_sheets[0]");
  for (const auto& value : std::vector<Json>{0, 2, 1.0, true, "1", nullptr,
                                             Json(uint64_t{4294967297ULL})}) {
    SCOPED_TRACE(value.dump());
    document = original;
    document["source_sprite_sheets"]["schema_version"] = value;
    ExpectManifestLoadFailure(document.dump(), "source_sprite_sheets");
  }
  for (const char* key : {"schema_version", "spec", "global_sheet_ids"}) {
    document = original;
    document["source_sprite_sheets"].erase(key);
    ExpectManifestLoadFailure(document.dump(), "source_sprite_sheets");
  }
  for (const auto& value :
       std::vector<Json>{"", std::string("bad\0path", 8), 1, nullptr}) {
    document = original;
    document["source_sprite_sheets"]["spec"] = value;
    ExpectManifestLoadFailure(document.dump(), "source_sprite_sheets");
  }
  for (const auto& value : std::vector<Json>{
           Json::object(), nullptr, "0xDF", 223, Json::array({"0xDF", "0xDF"}),
           Json::array({"0xFF"}), Json::array({"0x100"}),
           Json::array({"0xDFjunk"}), Json::array({223}), Json::array({223.0}),
           Json::array({true}), Json::array({-1}),
           Json::array({Json(uint64_t{4294967519ULL})})}) {
    SCOPED_TRACE(value.dump());
    document = original;
    document["source_sprite_sheets"]["global_sheet_ids"] = value;
    ExpectManifestLoadFailure(document.dump(), "source_sprite_sheets");
  }
  document = original;
  document["graphics_sheet_regions"]["reserved_sheets"] = {"0xFE"};
  ExpectManifestLoadFailure(document.dump(), "reserved_sheets[0]");
  for (const char* id : {"0xFF", "0x100"}) {
    document = original;
    document["graphics_sheet_regions"]["reserved_sheets"] = {id};
    document["source_sprite_sheets"]["global_sheet_ids"] = {id};
    ExpectManifestLoadFailure(document.dump(), "reserved_sheets[0]");
  }
}

TEST(HackManifestTest, GraphicsPointerDeclarationDoesNotGrantWritePermission) {
  auto document = ManifestWithExpandedGraphicsPointers();
  document["protected_regions"] = Json::parse(R"json({"regions":[{
    "start":"0x23FC00", "end":"0x248000", "hook_count":1, "module":"Core"
  }]})json");
  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(document.dump()).ok());
  EXPECT_EQ(manifest.ClassifyAddress(0x23FC00), AddressOwnership::kHookPatched);
  EXPECT_EQ(manifest.ClassifyAddress(0x23FD00), AddressOwnership::kHookPatched);
  EXPECT_TRUE(manifest.IsWriteOverwritten(0x23FFFE));
}

TEST(HackManifestTest, ParsesDungeonStreamLayouts) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 2,
  "dungeon_stream_regions": {
    "objects": {
      "pointer_table": "0x828000",
      "pointer_count": 296,
      "pointer_encoding": "long24",
      "strategy": "copy_on_write",
      "data_regions": [
        {"start":"0xA98000","end":"0xAA8000"},
        {"start":"0x2B8000","end":"0x2C8000"}
      ],
      "allocation_regions": [
        {"start":"0xA9C000","end":"0xAA8000"}
      ]
    },
    "sprites": {
      "pointer_table": "0x038000",
      "pointer_count": 296,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x89",
      "strategy": "copy_on_write",
      "data_regions": [
        {"start":"0x898000","end":"0x8A8000"}
      ],
      "allocation_regions": [
        {"start":"0x89E000","end":"0x8A8000"}
      ]
    },
    "pot_items": {
      "pointer_table": "0x048000",
      "pointer_count": 296,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x01",
      "strategy": "repack_all",
      "data_regions": [
        {"start":"0x018000","end":"0x028000"}
      ],
      "allocation_regions": [
        {"start":"0x018000","end":"0x028000"}
      ]
    }
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(kJson).ok());
  ASSERT_TRUE(manifest.loaded());
  ASSERT_TRUE(manifest.HasDungeonStreamLayouts());

  const auto* objects =
      manifest.GetDungeonStreamLayout(DungeonStreamType::kObjects);
  ASSERT_NE(objects, nullptr);
  EXPECT_EQ(objects->pointer_table, 0x028000);
  EXPECT_EQ(objects->pointer_count, 296u);
  EXPECT_EQ(objects->pointer_encoding, DungeonPointerEncoding::kLong24);
  EXPECT_FALSE(objects->pointer_bank.has_value());
  EXPECT_EQ(objects->strategy, DungeonWriteStrategy::kCopyOnWrite);
  ASSERT_EQ(objects->data_regions.size(), 2u);
  EXPECT_EQ(objects->data_regions[0].start, 0x298000);
  EXPECT_EQ(objects->allocation_regions[0].start, 0x29C000);

  const auto* sprites =
      manifest.GetDungeonStreamLayout(DungeonStreamType::kSprites);
  ASSERT_NE(sprites, nullptr);
  EXPECT_EQ(sprites->pointer_encoding, DungeonPointerEncoding::kBank16);
  ASSERT_TRUE(sprites->pointer_bank.has_value());
  EXPECT_EQ(*sprites->pointer_bank, 0x09);

  const auto* pot_items =
      manifest.GetDungeonStreamLayout(DungeonStreamType::kPotItems);
  ASSERT_NE(pot_items, nullptr);
  EXPECT_EQ(pot_items->strategy, DungeonWriteStrategy::kRepackAll);
  EXPECT_EQ(pot_items->allocation_regions[0].end, 0x028000);
}

TEST(HackManifestTest, DungeonStreamSectionIsOptional) {
  HackManifest manifest;
  ASSERT_TRUE(
      manifest.LoadFromString(R"json({"manifest_version":2})json").ok());
  EXPECT_TRUE(manifest.loaded());
  EXPECT_FALSE(manifest.HasDungeonStreamLayouts());
  EXPECT_EQ(manifest.GetDungeonStreamLayout(DungeonStreamType::kObjects),
            nullptr);
}

TEST(HackManifestTest, RejectsMalformedDungeonStreamSectionTypes) {
  ExpectManifestLoadFailure(
      R"json({"manifest_version":2,"dungeon_stream_regions":[]})json",
      "non-empty object");
  ExpectManifestLoadFailure(
      ManifestWithDungeonStreams(R"json({"objects":[]})json"),
      "objects must be an object");
  ExpectManifestLoadFailure(
      ManifestWithDungeonStreams(R"json({"unknown_stream":{}})json"),
      "unknown stream");
}

TEST(HackManifestTest, RejectsInvalidDungeonStreamPointerMetadata) {
  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "pointer_count is required");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x038000",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x098000","end":"0x0A8000"}],
          "allocation_regions":[{"start":"0x09E000","end":"0x0A8000"}]
        }
      })json"),
                            "pointer_bank is required");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "pointer_bank":"0x29",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "pointer_bank is not allowed");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":321,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "must be in [1, 320]");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":0,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "must be in [1, 320]");

  HackManifest expanded_manifest;
  EXPECT_TRUE(expanded_manifest
                  .LoadFromString(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":320,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"))
                  .ok());

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x038000",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"0xGG",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x098000","end":"0x0A8000"}],
          "allocation_regions":[{"start":"0x09E000","end":"0x0A8000"}]
        }
      })json"),
                            "invalid hexadecimal value");

  for (const char* bank : {"0x7E", "0x7F", "0xFE", "0xFF"}) {
    ExpectManifestLoadFailure(ManifestWithDungeonStreams(absl::StrFormat(
                                  R"json({
        "sprites": {
          "pointer_table":"0x038000",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"%s",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x098000","end":"0x0A8000"}],
          "allocation_regions":[{"start":"0x09E000","end":"0x0A8000"}]
        }
      })json",
                                  bank)),
                              "WRAM bank");
  }
}

TEST(HackManifestTest, RejectsBank16PointerTableCrossingRuntimeCpuBank) {
  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x09FF00",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"0x09",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x098000","end":"0x099000"}],
          "allocation_regions":[{"start":"0x098000","end":"0x099000"}]
        }
      })json"),
                            "runtime CPU bank");
}

TEST(HackManifestTest, AcceptsBank16PointerTableEndingAtRuntimeBankEnd) {
  HackManifest manifest;
  const absl::Status status =
      manifest.LoadFromString(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x09FDB0",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"0x09",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x098000","end":"0x099000"}],
          "allocation_regions":[{"start":"0x098000","end":"0x099000"}]
        }
      })json"));

  ASSERT_TRUE(status.ok()) << status;
  const auto* layout =
      manifest.GetDungeonStreamLayout(DungeonStreamType::kSprites);
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ((layout->pointer_table & 0xFFFFu) + layout->pointer_count * 2,
            0x10000u);
}

TEST(HackManifestTest, AcceptsOracleSpritePointerTableAndAdjacentData) {
  HackManifest manifest;
  const absl::Status status =
      manifest.LoadFromString(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x09D2B2",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"0x09",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x09D502","end":"0x09EC9F"}],
          "allocation_regions":[{"start":"0x09D502","end":"0x09EC9F"}]
        }
      })json"));

  ASSERT_TRUE(status.ok()) << status;
  const auto* layout =
      manifest.GetDungeonStreamLayout(DungeonStreamType::kSprites);
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->pointer_table + layout->pointer_count * 2,
            layout->data_regions.front().start);
}

TEST(DungeonStreamLayoutAdapterTest,
     RejectsSpriteAllocationBeyondLegacySaveBoundary) {
  HackManifest manifest;
  ASSERT_TRUE(manifest
                  .LoadFromString(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x038000",
          "pointer_count":1,
          "pointer_encoding":"bank16",
          "pointer_bank":"0x09",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x098000","end":"0x0A8000"}],
          "allocation_regions":[{"start":"0x09E000","end":"0x0A8000"}]
        }
      })json"))
                  .ok());
  const auto* layout =
      manifest.GetDungeonStreamLayout(DungeonStreamType::kSprites);
  ASSERT_NE(layout, nullptr);

  const auto converted =
      ToDungeonStreamAllocatorLayout(DungeonStreamType::kSprites, *layout);

  ASSERT_FALSE(converted.ok());
  EXPECT_EQ(converted.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(converted.status().message().find("legacy sprite data boundary"),
            std::string::npos)
      << converted.status();
  EXPECT_LT(zelda3::kSpritesDataEndExclusive, SnesToPc(0x0A8000));
}

TEST(HackManifestTest, RejectsInvalidDungeonStreamRanges) {
  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x7E8000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "WRAM bank");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[42],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "data_regions[0] must be an object");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}]
        }
      })json"),
                            "allocation_regions must be a non-empty array");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x020000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "mapped LoROM address");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x298000"}],
          "allocation_regions":[{"start":"0x298000","end":"0x2A8000"}]
        }
      })json"),
                            "end > start");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[
            {"start":"0x298000","end":"0x2A8000"},
            {"start":"0x29C000","end":"0x2A8000"}
          ],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "data_regions overlap");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x2B8000","end":"0x2C8000"}]
        }
      })json"),
                            "not fully contained");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "sprites": {
          "pointer_table":"0x038000",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"0x09",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x0A8000","end":"0x0B8000"}],
          "allocation_regions":[{"start":"0x0AE000","end":"0x0B8000"}]
        }
      })json"),
                            "must stay within pointer_bank");
}

TEST(HackManifestTest, RejectsMirroredWramDungeonStreamAddresses) {
  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0xFE8000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "WRAM bank");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0xFE8000","end":"0xFE9000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        }
      })json"),
                            "WRAM bank");

  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0xFE8000","end":"0xFE9000"}]
        }
      })json"),
                            "WRAM bank");
}

TEST(HackManifestTest, RejectsCrossStreamDungeonRangeOverlap) {
  ExpectManifestLoadFailure(ManifestWithDungeonStreams(R"json({
        "objects": {
          "pointer_table":"0x028000",
          "pointer_count":296,
          "pointer_encoding":"long24",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x298000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29C000","end":"0x2A8000"}]
        },
        "sprites": {
          "pointer_table":"0x038000",
          "pointer_count":296,
          "pointer_encoding":"bank16",
          "pointer_bank":"0x29",
          "strategy":"copy_on_write",
          "data_regions":[{"start":"0x29E000","end":"0x2A8000"}],
          "allocation_regions":[{"start":"0x29E000","end":"0x2A8000"}]
        }
      })json"),
                            "pointer/data ranges overlap");
}

TEST(HackManifestTest, NormalizesMirroredAddressesOnLoad) {
  constexpr const char* kJson = R"json(
{
  "manifest_version": 2,
  "hack_name": "Test Mirrors",
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {"start":"0x81CC14","end":"0x81CC18","size":4,"hook_count":1,"module":"Dungeons"}
    ]
  },
  "owned_banks": {
    "banks": [
      {"bank":"0x9E","bank_start":"0x9E8000","bank_end":"0x9EFFFF","ownership":"asm_owned","ownership_note":"Mirror bank"}
    ]
  }
}
)json";

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(std::string(kJson)).ok());
  ASSERT_TRUE(manifest.loaded());

  // Protected region in a mirrored bank should still classify correctly.
  EXPECT_EQ(manifest.ClassifyAddress(0x01CC14), AddressOwnership::kHookPatched);
  EXPECT_EQ(manifest.ClassifyAddress(0x81CC14), AddressOwnership::kHookPatched);

  // Owned bank in a mirrored bank should still classify correctly.
  EXPECT_EQ(manifest.ClassifyAddress(0x1E8000), AddressOwnership::kAsmOwned);
  EXPECT_EQ(manifest.ClassifyAddress(0x9E8000), AddressOwnership::kAsmOwned);
}

TEST(HackManifestTest, LoadsUnifiedResourceLabelsFromProjectRegistry) {
  namespace fs = std::filesystem;

  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_registry"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";

  WriteTextFile(planning / "oracle_resource_labels.json", R"json(
{
  "room": {
    "0x06": "Arrghus Boss",
    "7": "Transit Room"
  },
  "sprite": {
    "0x39": "Zora Baby"
  },
  "music": {
    "12": "Zora Temple Theme"
  }
}
)json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());

  const auto& labels = manifest.project_registry().all_resource_labels;
  ASSERT_TRUE(labels.contains("room"));
  ASSERT_TRUE(labels.contains("sprite"));
  ASSERT_TRUE(labels.contains("music"));

  // Keys are normalized to decimal strings for project resource_labels.
  EXPECT_EQ(labels.at("room").at("6"), "Arrghus Boss");
  EXPECT_EQ(labels.at("room").at("7"), "Transit Room");
  EXPECT_EQ(labels.at("sprite").at("57"), "Zora Baby");
  EXPECT_EQ(labels.at("music").at("12"), "Zora Temple Theme");
}

TEST(HackManifestTest, LoadsReceiptLabelsSeparatelyFromGenericItemLabels) {
  namespace fs = std::filesystem;
  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_receipt_labels"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";
  WriteTextFile(planning / "oracle_resource_labels.json", R"json(
{
  "item": {"0x25": "Blue Potion", "224": "Generic High Item"},
  "item_receipt": {"0x25": "Big chest key", "0xE0": "Custom Treasure",
                   "240": "Other Receipt"}
}
)json");
  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());
  const auto& labels = manifest.project_registry().all_resource_labels;
  ASSERT_TRUE(labels.contains("item"));
  ASSERT_TRUE(labels.contains("item_receipt"));
  EXPECT_EQ(labels.at("item").at("37"), "Blue Potion");
  EXPECT_EQ(labels.at("item").at("224"), "Generic High Item");
  EXPECT_EQ(labels.at("item_receipt").at("37"), "Big chest key");
  EXPECT_EQ(labels.at("item_receipt").at("224"), "Custom Treasure");
  EXPECT_EQ(labels.at("item_receipt").at("240"), "Other Receipt");
}

TEST(HackManifestTest, ExtendedReceiptsOverrideStaleExportAsAUnit) {
  ScopedTempDir temp(MakeUniqueTempDir("yaze_extended_receipt_registry"));
  WriteTextFile(temp.path() / "Docs/Dev/Planning/oracle_resource_labels.json",
                R"json({
    "item":{"0x4D":"Inventory entry"},
    "item_receipt":{"0x25":"Big key","0x4D":"Switch Hook"}
  })json");
  const auto registry = temp.path() / "Data/items/extended_receipts.json";
  WriteTextFile(registry, R"json({
    "schema_version":1,"base_id":"0x4C","max_id":"0x7F","receipts":[
      {"id":"0x4C","name":"Bombchu"},{"id":"0x4D","name":"Gust Jar"},
      {"id":"0x4E","name":"Slingshot"},{"id":"0x4F","name":"Clockwork Beetle"},
      {"id":"0x50","name":"Switch Hook"}]
  })json");
  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());
  const auto& labels = manifest.project_registry().all_resource_labels;
  EXPECT_EQ(labels.at("item_receipt").at("77"), "Gust Jar");
  EXPECT_EQ(labels.at("item_receipt").at("80"), "Switch Hook");
  EXPECT_EQ(labels.at("item_receipt").at("37"), "Big key");
  EXPECT_EQ(labels.at("item").at("77"), "Inventory entry");
  // Repeated IDs must not partially replace the existing project registry.
  WriteTextFile(registry, R"json({
    "schema_version":1,"base_id":"0x4C","max_id":"0x7F","receipts":[
      {"id":"0x4C","name":"Bad first"},{"id":"0x4C","name":"Duplicate"}]
  })json");
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());
  const auto& fallback =
      manifest.project_registry().all_resource_labels.at("item_receipt");
  EXPECT_FALSE(fallback.contains("76"));
  EXPECT_EQ(fallback.at("77"), "Switch Hook");
}

TEST(HackManifestTest, MirrorsDungeonRoomNamesIntoResourceLabels) {
  namespace fs = std::filesystem;

  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_registry_dungeons"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";

  WriteTextFile(planning / "dungeons.json", R"json(
{
  "dungeons": [
    {
      "id": "D4",
      "name": "Zora Temple",
      "rooms": [
        {"id": "0x25", "name": "Water Grate"},
        {"id": "0x26", "name": "Floodgate Switch"}
      ]
    }
  ]
}
)json");
  WriteTextFile(planning / "oracle_resource_labels.json", R"json(
{
  "room": {
    "0x25": "Stale Generated Label"
  }
}
)json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());

  const auto& labels = manifest.project_registry().all_resource_labels;
  ASSERT_TRUE(labels.contains("room"));

  // dungeons.json is canonical for Oracle room names and overrides stale
  // generated oracle_*_labels.json entries.
  EXPECT_EQ(labels.at("room").at("37"), "Water Grate");
  EXPECT_EQ(labels.at("room").at("38"), "Floodgate Switch");
}

TEST(HackManifestTest, ParsesDungeonRoomFloorAndGridPresence) {
  namespace fs = std::filesystem;

  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_registry_room_floor"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";

  WriteTextFile(planning / "dungeons.json", R"json(
{
  "dungeons": [
    {
      "id": "D6",
      "name": "Goron Mines",
      "rooms": [
        {
          "id": "0x69",
          "name": "B1 Side",
          "floor": "B1",
          "grid_row": 6,
          "grid_col": 9
        },
        {
          "id": "0x79",
          "name": "Northeast Hall",
          "floor": "F1"
        }
      ]
    }
  ]
}
)json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());

  ASSERT_EQ(manifest.project_registry().dungeons.size(), 1u);
  const auto& rooms = manifest.project_registry().dungeons[0].rooms;
  ASSERT_EQ(rooms.size(), 2u);
  EXPECT_EQ(rooms[0].id, 0x69);
  EXPECT_EQ(rooms[0].floor, "B1");
  EXPECT_TRUE(rooms[0].has_grid_position);
  EXPECT_EQ(rooms[0].grid_row, 6);
  EXPECT_EQ(rooms[0].grid_col, 9);
  EXPECT_EQ(rooms[1].floor, "F1");
  EXPECT_FALSE(rooms[1].has_grid_position);
}

TEST(HackManifestTest, FallsBackToLegacyRoomLabelsFromProjectRegistry) {
  namespace fs = std::filesystem;

  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_registry_legacy"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";

  WriteTextFile(planning / "oracle_room_labels.json", R"json(
{
  "resource_labels": {
    "room": {
      "0x06": "Legacy Boss Room"
    }
  }
}
)json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());

  const auto& labels = manifest.project_registry().all_resource_labels;
  ASSERT_TRUE(labels.contains("room"));
  EXPECT_EQ(labels.at("room").at("6"), "Legacy Boss Room");
}

TEST(HackManifestTest, LoadsStoryEventsFromProjectRegistry) {
  namespace fs = std::filesystem;

  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_registry_story"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";

  WriteTextFile(planning / "story_events.json", R"json(
{
  "events": [
    { "id": "A", "name": "Start", "dependencies": [], "unlocks": ["B"] },
    { "id": "B", "name": "Next", "dependencies": ["A"] }
  ],
  "edges": [
    { "from": "A", "to": "B", "type": "dependency" }
  ]
}
)json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());

  const auto& graph = manifest.project_registry().story_events;
  ASSERT_TRUE(graph.loaded());
  ASSERT_EQ(graph.nodes().size(), 2u);
  ASSERT_EQ(graph.edges().size(), 1u);

  // AutoLayout assigns x by dependency depth: A in layer 0, B in layer 1.
  EXPECT_EQ(graph.nodes()[0].id, "A");
  EXPECT_EQ(graph.nodes()[1].id, "B");
  EXPECT_FLOAT_EQ(graph.nodes()[0].pos_x, 0.0f);
  EXPECT_FLOAT_EQ(graph.nodes()[1].pos_x, 200.0f);

  // UpdateStatus (0,0) makes start nodes available and dependent nodes locked.
  EXPECT_EQ(graph.nodes()[0].status, StoryNodeStatus::kAvailable);
  EXPECT_EQ(graph.nodes()[1].status, StoryNodeStatus::kLocked);
}

TEST(HackManifestTest, UpdatesStoryEventsFromOracleProgressionState) {
  namespace fs = std::filesystem;

  ScopedTempDir temp(MakeUniqueTempDir("yaze_project_registry_story_state"));
  const fs::path planning = temp.path() / "Docs" / "Dev" / "Planning";

  WriteTextFile(planning / "story_events.json", R"json(
{
  "events": [
    {
      "id": "A",
      "name": "Start",
      "dependencies": [],
      "unlocks": ["B"],
      "completed_when": [
        {"reg": "GAMESTATE", "op": ">=", "value": 1}
      ]
    },
    { "id": "B", "name": "Next", "dependencies": ["A"] }
  ],
  "edges": [
    { "from": "A", "to": "B", "type": "dependency" }
  ]
}
)json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadProjectRegistry(temp.path().string()).ok());

  // Default state (0,0): A is available, B is locked.
  const auto& graph0 = manifest.project_registry().story_events;
  ASSERT_TRUE(graph0.loaded());
  ASSERT_EQ(graph0.nodes().size(), 2u);
  EXPECT_EQ(graph0.nodes()[0].id, "A");
  EXPECT_EQ(graph0.nodes()[1].id, "B");
  EXPECT_EQ(graph0.nodes()[0].status, StoryNodeStatus::kAvailable);
  EXPECT_EQ(graph0.nodes()[1].status, StoryNodeStatus::kLocked);

  OracleProgressionState state;
  state.game_state = 1;
  manifest.SetOracleProgressionState(state);

  // After update: A completed (game_state>=1), B becomes available.
  const auto& graph1 = manifest.project_registry().story_events;
  EXPECT_EQ(graph1.nodes()[0].status, StoryNodeStatus::kCompleted);
  EXPECT_EQ(graph1.nodes()[1].status, StoryNodeStatus::kAvailable);
}

TEST(HackManifestTest, ParsesGraphicsSheetWindowAndPerWorldSourceClaims) {
  const auto doc = Json::parse(R"json({
    "manifest_version": 3,
    "graphics_sheet_regions": {
      "allocation_regions": [{"start": "0x369000", "end": "0x36D000"}],
      "reserved_sheets": ["0x7B", "0xF7"]
    },
    "source_sprite_sheets": {
      "schema_version": 1,
      "spec": "Data/graphics/source_sprite_sheets.json",
      "generated_include": "Core/Generated/gfx_sheet_window.asm",
      "feature_flag": "ENABLE_EXPANDED_GRAPHICS_TABLE",
      "global_sheet_ids": ["0xDF", "0xFE"],
      "global_only_ids": ["0x7B"],
      "world_sheet_ids": {
        "0": ["0xDF", "0xE3"],
        "1": ["0xF7", "0xF8"],
        "2": ["0xE4", "0xEB"],
        "3": ["0xDF", "0xF3"]
      }
    },
    "graphics_sheet_window": {
      "schema_version": 1,
      "header_magic": "OOSG",
      "header_version": 1,
      "header_snes": "0x0FFED0",
      "header_pc": "0x07FED0",
      "header_size": 32,
      "window_base": "0xDF",
      "window_count": 32,
      "default_sheet_id": "0xFF",
      "world_count": 4,
      "plane_stride": 128,
      "window_tables_snes": "0x5DFC00",
      "window_tables_pc": "0x2EFC00",
      "window_tables_size": 384,
      "layout": "plane_soa",
      "worlds": [
        {"id": 0, "name": "LW", "selector": "INDOORS==0 && OWSCR<=0x3F", "reserved_sheets": ["0xDF", "0xE3"]},
        {"id": 1, "name": "DW", "selector": "INDOORS==0 && 0x40<=OWSCR<=0x7F", "reserved_sheets": ["0xF7", "0xF8"]},
        {"id": 2, "name": "Special", "selector": "INDOORS==0 && 0x80<=OWSCR<=0xBF", "reserved_sheets": ["0xE4", "0xEB"]},
        {"id": 3, "name": "Dungeon", "selector": "INDOORS!=0", "reserved_sheets": ["0xDF", "0xF3"]}
      ]
    }
  })json");

  HackManifest manifest;
  ASSERT_TRUE(manifest.LoadFromString(doc.dump()).ok())
      << manifest.LoadFromString(doc.dump());
  ASSERT_TRUE(manifest.graphics_sheet_window().has_value());
  const auto& win = *manifest.graphics_sheet_window();
  EXPECT_EQ(win.header_magic, "OOSG");
  EXPECT_EQ(win.header_version, 1);
  EXPECT_EQ(win.header_snes, 0x0FFED0u);
  EXPECT_EQ(win.header_pc, 0x07FED0u);
  EXPECT_EQ(win.window_base, 0xDFu);
  EXPECT_EQ(win.window_count, 32u);
  EXPECT_EQ(win.default_sheet_id, 0xFFu);
  EXPECT_EQ(win.world_count, 4u);
  EXPECT_EQ(win.plane_stride, 128u);
  EXPECT_EQ(win.window_tables_snes, 0x5DFC00u);
  EXPECT_EQ(win.window_tables_pc, 0x2EFC00u);
  EXPECT_EQ(win.window_tables_size, 384u);
  EXPECT_EQ(win.layout, "plane_soa");
  ASSERT_EQ(win.worlds.size(), 4u);
  EXPECT_EQ(win.worlds[1].name, "DW");
  EXPECT_EQ(win.worlds[1].reserved_sheets, (std::vector<uint16_t>{0xF7, 0xF8}));
}

TEST(HackManifestTest, RejectsMalformedGraphicsSheetWindowAndWorldClaims) {
  const auto base = Json::parse(R"json({
    "manifest_version": 3,
    "source_sprite_sheets": {
      "schema_version": 1,
      "spec": "Data/graphics/source_sprite_sheets.json",
      "global_sheet_ids": ["0xDF"],
      "world_sheet_ids": {"1": ["0xF7"]}
    },
    "graphics_sheet_window": {
      "schema_version": 1,
      "header_magic": "OOSG",
      "header_version": 1,
      "header_snes": "0x0FFED0",
      "header_pc": "0x07FED0",
      "header_size": 32,
      "window_base": "0xDF",
      "window_count": 32,
      "default_sheet_id": "0xFF",
      "world_count": 4,
      "plane_stride": 128,
      "window_tables_snes": "0x5DFC00",
      "window_tables_pc": "0x2EFC00",
      "window_tables_size": 384,
      "layout": "plane_soa",
      "worlds": [
        {"id": 0, "name": "LW", "selector": "w0", "reserved_sheets": []},
        {"id": 1, "name": "DW", "selector": "w1", "reserved_sheets": ["0xF7"]},
        {"id": 2, "name": "Special", "selector": "w2", "reserved_sheets": []},
        {"id": 3, "name": "Dungeon", "selector": "w3", "reserved_sheets": []}
      ]
    }
  })json");

  {
    auto d = base;
    d["graphics_sheet_window"]["header_magic"] = "BAD!";
    ExpectManifestLoadFailure(d.dump(), "header_magic");
  }
  {
    auto d = base;
    d["graphics_sheet_window"]["header_pc"] = "0x07FEE0";
    ExpectManifestLoadFailure(d.dump(), "does not match header_pc");
  }
  {
    auto d = base;
    d["graphics_sheet_window"]["window_tables_pc"] = "0x368100";
    ExpectManifestLoadFailure(d.dump(), "does not match window_tables_pc");
  }
  {
    auto d = base;
    d["graphics_sheet_window"]["worlds"][1]["reserved_sheets"] = {"0x7B"};
    ExpectManifestLoadFailure(d.dump(), "0xDF-0xFE");
  }
  {
    auto d = base;
    d["graphics_sheet_window"]["worlds"][1]["id"] = 0;
    ExpectManifestLoadFailure(d.dump(), "duplicate world id");
  }
  {
    auto d = base;
    d["source_sprite_sheets"]["world_sheet_ids"] = {{"5", {"0xF7"}}};
    ExpectManifestLoadFailure(d.dump(), "invalid world key");
  }
  {
    auto d = base;
    d["source_sprite_sheets"]["world_sheet_ids"] = {{"0", {"0x7B"}}};
    ExpectManifestLoadFailure(d.dump(), "must be >= 0xDF");
  }
  {
    auto d = base;
    d["graphics_sheet_window"]["layout"] = "interleaved";
    ExpectManifestLoadFailure(d.dump(), "plane_soa");
  }
  {
    // Version 2 still needs the version 1 geometry fields to agree.
    auto d = base;
    d["graphics_sheet_window"]["header_version"] = 2;
    ExpectManifestLoadFailure(d.dump(), "world_count must be integer 5");
  }
}

TEST(HackManifestTest, GraphicsSheetWindowVersion2HasFiveWorlds) {
  auto d = Json::parse(R"json({
    "manifest_version": 3,
    "graphics_sheet_window": {
      "schema_version": 1,
      "header_magic": "OOSG",
      "header_version": 2,
      "header_snes": "0x0FFED0",
      "header_pc": "0x07FED0",
      "header_size": 32,
      "window_base": "0xDF",
      "window_count": 32,
      "default_sheet_id": "0xFF",
      "world_count": 5,
      "plane_stride": 160,
      "window_tables_snes": "0x5DFC00",
      "window_tables_pc": "0x2EFC00",
      "window_tables_size": 480,
      "layout": "plane_soa",
      "worlds": [
        {"id": 0, "name": "LW", "selector": "w0", "reserved_sheets": []},
        {"id": 1, "name": "DW", "selector": "w1", "reserved_sheets": []},
        {"id": 2, "name": "Special", "selector": "w2", "reserved_sheets": []},
        {"id": 3, "name": "Dungeon", "selector": "w3", "reserved_sheets": []},
        {"id": 4, "name": "Minish", "selector": "select", "reserved_sheets": ["0xFA"]}
      ]
    }
  })json");
  HackManifest manifest;
  auto status = manifest.LoadFromString(d.dump());
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_TRUE(manifest.graphics_sheet_window().has_value());
  EXPECT_EQ(manifest.graphics_sheet_window()->world_count, 5u);
  EXPECT_EQ(manifest.graphics_sheet_window()->worlds.size(), 5u);

  d["graphics_sheet_window"]["worlds"][4]["id"] = 5;
  ExpectManifestLoadFailure(d.dump(), ".id");
}

}  // namespace yaze::core
