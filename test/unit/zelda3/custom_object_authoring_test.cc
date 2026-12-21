#include "zelda3/dungeon/custom_object_authoring.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {

namespace fs = std::filesystem;
using ::testing::HasSubstr;

// object_handler.asm shapes copied from Oracle master: 0x31 indents its tables
// and uses aligned decimal comments; 0x54 puts .ObjOffset at column 0; 0x32
// mixes aligned and unaligned hex comments. Handler code before .ObjOffset is
// abbreviated.
std::string Handler31Block() {
  const std::vector<std::pair<std::string, std::string>> rows = {
      {"LeftRight", "track_LR.bin"},
      {"UpDown", "track_UD.bin"},
      {"TopLeft", "track_corner_TL.bin"},
      {"TopRight", "track_corner_TR.bin"},
      {"Bottomleft", "track_corner_BL.bin"},
      {"BottomRight", "track_corner_BR.bin"},
      {"UpDownFloor", "track_floor_UD.bin"},
      {"LeftRightFloor", "track_floor_LR.bin"},
      {"TopLeftFloor", "track_floor_corner_TL.bin"},
      {"TopRightFloor", "track_floor_corner_TR.bin"},
      {"BottomleftFloor", "track_floor_corner_BL.bin"},
      {"BottomRightFloor", "track_floor_corner_BR.bin"},
      {"FloorAny", "track_floor_any.bin"},
      {"WallSwordHouse", "wall_sword_house.bin"},
      {"TrackAny", "track_any.bin"},
      {"SmallStatue", "small_statue.bin"},
  };
  std::string text =
      "CustomObjectHandler:\n{\n  PHB : PHK : PLB\n  RTL\n\n  .ObjOffset\n";
  for (size_t i = 0; i < rows.size(); ++i) {
    const std::string dw = absl::StrCat("    dw .", rows[i].first, "-.ObjData");
    text += absl::StrFormat("%-34s; %02d\n", dw, static_cast<int>(i));
  }
  text += "\n  .ObjData\n";
  for (const auto& [label, file] : rows) {
    text += absl::StrCat("    .", label, "\n      incbin Data/", file, "\n");
  }
  text += "}\n";
  return text;
}

constexpr char kHandler54Block[] =
    "SpriteObjectsDraw:\n"
    "{\n"
    "  PHB : PHK : PLB\n"
    "  RTL\n"
    "\n"
    ".ObjOffset\n"
    "  dw .KydreeokBody-.ObjData     ; 00\n"
    "  dw .ManhandlaBody1-.ObjData   ; 01\n"
    "\n"
    ".ObjData\n"
    "  .KydreeokBody\n"
    "    incbin Data/kydreeok_body.bin\n"
    "  .ManhandlaBody1\n"
    "    incbin Data/manhandla_body_1a.bin\n"
    "}\n";

std::string Handler32Block() {
  const std::vector<std::pair<std::string, std::string>> rows = {
      {"IceFurnace", "furnace.bin"},
      {"Firewood", "firewood.bin"},
      {"IceChair", "ice_chair.bin"},
      {"FloorTN", "track_floor_T_N.bin"},
      {"FloorTS", "track_floor_T_S.bin"},
      {"FloorTE", "track_floor_T_E.bin"},
      {"FloorTW", "track_floor_T_W.bin"},
      {"PitTN", "track_T_N.bin"},
      {"PitTS", "track_T_S.bin"},
      {"PitTE", "track_T_E.bin"},
      {"PitTW", "track_T_W.bin"},
      {"TimberKettle", "timber_kettle.bin"},
      {"SkyCrackHairline", "sky_crack_hairline.bin"},
      {"SkyCrackVent", "sky_crack_vent.bin"},
      {"SkyCrackFissure", "sky_crack_fissure.bin"},
      {"SkyCrackDiag", "sky_crack_diag.bin"},
  };
  std::string text =
      "CustomObjectHandler2:\n{\n  PHB : PHK : PLB\n  RTL\n\n  .ObjOffset\n";
  for (size_t i = 0; i < rows.size(); ++i) {
    const std::string dw = absl::StrCat("    dw .", rows[i].first, "-.ObjData");
    text += i < 3 ? absl::StrFormat("%-34s; %02X\n", dw, static_cast<int>(i))
                  : absl::StrFormat("%s ; %02X\n", dw, static_cast<int>(i));
  }
  text += "\n  .ObjData\n";
  for (const auto& [label, file] : rows) {
    text += absl::StrCat("    .", label, "\n      incbin Data/", file, "\n");
  }
  text += "}\n";
  return text;
}

std::string OracleHandlerSource() {
  return absl::StrCat("; Oracle custom object handlers\norg $2C8017\n\n",
                      Handler31Block(), "\n", kHandler54Block, "\n",
                      Handler32Block(), "\nObjectHandler_CodeResume = pc()\n");
}

std::vector<uint8_t> ReadBytes(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

std::string ReadString(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

void WriteString(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << text;
}

void WriteBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

std::vector<uint8_t> BlankObjectBytes(int width, int height) {
  auto object = MakeBlankCustomObject(width, height);
  EXPECT_TRUE(object.ok()) << object.status();
  auto bytes = EncodeCustomObjectBinary(*object);
  EXPECT_TRUE(bytes.ok()) << bytes.status();
  return bytes.ok() ? *bytes : std::vector<uint8_t>{};
}

// Restores the process-global CustomObjectManager after a test.
struct ScopedManagerState {
  std::optional<uint64_t> previous_context_id =
      CustomObjectManager::Get().active_runtime_context_id();
  CustomObjectManager::State previous =
      CustomObjectManager::Get().SnapshotState();
  ~ScopedManagerState() {
    auto& manager = CustomObjectManager::Get();
    if (previous_context_id.has_value()) {
      manager.ActivateRuntimeContext(*previous_context_id, previous);
    } else {
      manager.ActivateStandaloneContext();
      manager.RestoreState(previous);
    }
  }
};

class CustomObjectAuthoringTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = ::yaze::test::UniqueTempPath("yaze_custom_obj_author");
    ASSERT_TRUE(fs::create_directories(root_ / "objects"));
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path objects_folder() const { return root_ / "objects"; }
  fs::path code_folder() const { return root_ / "code"; }

  ScopedManagerState restore_;
  fs::path root_;
};

TEST_F(CustomObjectAuthoringTest, LoadsHandler3FromThePrisonObjectFile) {
  const fs::path dungeons = code_folder() / "Dungeons";
  ASSERT_TRUE(fs::create_directories(dungeons / "Objects"));
  WriteString(dungeons / "Objects" / "object_handler.asm",
              "org $01B30B\n"
              "ExpandedObject3:\n"
              "  JSL CustomObjectHandler3\n"
              "  RTS\n");
  WriteString(dungeons / "d3_prison_objects.asm",
              "CustomObjectHandler3:\n"
              "{\n"
              "  RTL\n"
              ".ObjOffset\n"
              "  dw .PrisonTable-.ObjData\n"
              "  dw .MinishWallHole-.ObjData\n"
              ".ObjData\n"
              "  .PrisonTable\n"
              "    incbin Objects/Data/prison_table.bin\n"
              "  .MinishWallHole\n"
              "    incbin Objects/Data/minish_wall_hole.bin\n"
              "}\n");
  auto tables = LoadCustomObjectHandlerSource(code_folder());
  ASSERT_TRUE(tables.ok()) << tables.status();
  const auto* table = tables->Find(0x6E);
  ASSERT_NE(table, nullptr);
  const auto names = CustomObjectSourceFilenames(*table);
  ASSERT_EQ(names.size(), 2u);
  EXPECT_EQ(names[0], "prison_table.bin");
  EXPECT_EQ(names[1], "minish_wall_hole.bin");
}

TEST_F(CustomObjectAuthoringTest, InlinePrisonHolePreservesStrictSlotChecks) {
  const fs::path dungeons = code_folder() / "Dungeons";
  ASSERT_TRUE(fs::create_directories(dungeons / "Objects"));
  WriteString(dungeons / "Objects" / "object_handler.asm",
              absl::StrCat(OracleHandlerSource(),
                           "\nExpandedObject3:\n  JSL CustomObjectHandler3\n"));
  const auto companion = dungeons / "d3_prison_objects.asm";
  auto& manager = CustomObjectManager::Get();
  manager.ActivateStandaloneContext();
  manager.Initialize(objects_folder().string());
  const std::vector<std::string> names = {
      "prison_table.bin", "minish_wall_hole.bin", "loose_rubble.bin",
      "cracked_rubble.bin", "zora_rim_west.bin", "zora_rim_platform.bin",
      "zora_rim_east.bin"};
  for (const auto& name : names) {
    WriteBytes(objects_folder() / name, BlankObjectBytes(2, 2));
  }
  manager.SetObjectFileMap({{0x6E, names}});
  const std::string source = R"(CustomObjectHandler3:
{
  .ObjOffset
    dw .PrisonTable-.ObjData
    dw .MinishWallHole-.ObjData
    dw .LooseRubble-.ObjData
    dw .CrackedRubble-.ObjData
    dw .ZoraRimWest-.ObjData
    dw .ZoraRimPlatform-.ObjData
    dw .ZoraRimEast-.ObjData
  .ObjData
    .PrisonTable
      incbin Objects/Data/prison_table.bin
    .MinishWallHole
      ; mirrored wall
      dw $8003, $FFFF, $FFFF, $FFFF
      dw $8003, $FFFF, $FFFF, $FFFF
      dw $8003, $0000, $0983, $0984
      dw $8003, $0000, $0985, $0986
      dw $0000
    .LooseRubble
      incbin Objects/Data/loose_rubble.bin
    .CrackedRubble
      incbin Objects/Data/cracked_rubble.bin
    .ZoraRimWest
      incbin Objects/Data/zora_rim_west.bin
    .ZoraRimPlatform
      incbin Objects/Data/zora_rim_platform.bin
    .ZoraRimEast
      incbin Objects/Data/zora_rim_east.bin
}
)";
  EXPECT_FALSE(ParseCustomObjectHandlerSource(source).ok());
  WriteString(companion, source);
  auto tables = LoadCustomObjectHandlerSource(code_folder());
  ASSERT_TRUE(tables.ok()) << tables.status();
  const auto* table = tables->Find(0x6E);
  ASSERT_NE(table, nullptr);
  auto expected = names;
  expected[1].clear();
  EXPECT_EQ(CustomObjectSourceFilenames(*table), expected);
  EXPECT_FALSE(manager.AdmitSourceDeclaredSlots(0x6E, expected).ok());
  SyncCustomObjectSourceSlots(manager, code_folder());
  EXPECT_TRUE(manager.inline_wall_hole());
  const auto frozen = manager.CaptureRenderSnapshot(true);
  EXPECT_TRUE(frozen.inline_wall_hole());
  EXPECT_EQ(manager.GetSubtypeCount(0x6E), 7);
  EXPECT_TRUE(manager.GetObjectInternal(0x6E, 6).ok());

  const auto reject = [&](std::string from, std::string to) {
    std::string bad = source;
    const auto pos = bad.find(from);
    ASSERT_NE(pos, std::string::npos);
    bad.replace(pos, from.size(), to);
    WriteString(companion, bad);
    auto parsed = LoadCustomObjectHandlerSource(code_folder());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_NE(parsed->Find(0x31), nullptr);
    EXPECT_NE(parsed->Find(0x32), nullptr);
    EXPECT_NE(parsed->Find(0x54), nullptr);
    EXPECT_EQ(parsed->Find(0x6E), nullptr);
    SyncCustomObjectSourceSlots(manager, code_folder());
    EXPECT_FALSE(manager.inline_wall_hole());
    EXPECT_TRUE(frozen.inline_wall_hole());
    EXPECT_EQ(manager.GetSubtypeCount(0x6E), 2);
    EXPECT_FALSE(manager.GetObjectInternal(0x6E, 6).ok());
  };
  reject("$0983", "$0982");
  reject("dw $0000", "incbin Objects/Data/minish_wall_hole.bin");
  reject("dw $0000", "dw $0000\n      incbin Objects/Data/minish_wall_hole.bin");
  reject("incbin Objects/Data/loose_rubble.bin", "dw $0000");
  reject("dw .LooseRubble-.ObjData", "dw .MinishWallHole-.ObjData");
  reject("dw $0000", "");
  reject("    .LooseRubble", "    .MinishWallHole\n      incbin Objects/Data/minish_wall_hole.bin\n    .LooseRubble");
  WriteString(companion, source);
  auto wrong = names;
  wrong[2] = names[3];
  manager.SetObjectFileMap({{0x6E, wrong}});
  SyncCustomObjectSourceSlots(manager, code_folder());
  EXPECT_EQ(manager.GetSubtypeCount(0x6E), 2);
  manager.SetObjectFileMap({{0x6E, names}});
  SyncCustomObjectSourceSlots(manager, code_folder());
  EXPECT_EQ(manager.GetSubtypeCount(0x6E), 7);
}

TEST(CustomObjectAuthoringParseTest, ReadsCustomObjectHandler3AsObject6E) {
  const char* source =
      "CustomObjectHandler3:\n"
      "{\n"
      "  RTL\n"
      "\n"
      ".ObjOffset\n"
      "  dw .PrisonTable-.ObjData     ; 00\n"
      "  dw .MinishHole-.ObjData      ; 01\n"
      "  dw .SkyCrack-.ObjData        ; 02\n"
      "\n"
      ".ObjData\n"
      "  .PrisonTable\n"
      "    incbin Data/prison_table.bin\n"
      "  .MinishHole\n"
      "    incbin Data/minish_wall_hole.bin\n"
      "  .SkyCrack\n"
      "    incbin Data/sky_crack.bin\n"
      "}\n";
  auto tables = ParseCustomObjectHandlerSource(source);
  ASSERT_TRUE(tables.ok()) << tables.status();
  const auto* table = tables->Find(0x6E);
  ASSERT_NE(table, nullptr);
  EXPECT_EQ(table->handler, "CustomObjectHandler3");
  const auto names = CustomObjectSourceFilenames(*table);
  ASSERT_EQ(names.size(), 3u);
  EXPECT_EQ(names[0], "prison_table.bin");
  EXPECT_EQ(names[1], "minish_wall_hole.bin");
  EXPECT_EQ(names[2], "sky_crack.bin");
}

TEST(CustomObjectAuthoringParseTest, NestedIncbinsKeepTheFileName) {
  const char* source =
      "CustomObjectHandler3:\n"
      "{\n"
      ".ObjOffset\n"
      "  dw .PrisonTable-.ObjData\n"
      "  dw .MinishWallHole-.ObjData\n"
      ".ObjData\n"
      "  .PrisonTable\n"
      "    incbin Objects/Data/prison_table.bin\n"
      "  .MinishWallHole\n"
      "    incbin Objects/Data/minish_wall_hole.bin\n"
      "}\n";
  auto tables = ParseCustomObjectHandlerSource(source);
  ASSERT_TRUE(tables.ok()) << tables.status();
  const auto* table = tables->Find(0x6E);
  ASSERT_NE(table, nullptr);
  EXPECT_EQ(table->incbin_prefix, "Objects/Data/");
  const auto names = CustomObjectSourceFilenames(*table);
  ASSERT_EQ(names.size(), 2u);
  EXPECT_EQ(names[0], "prison_table.bin");
  EXPECT_EQ(names[1], "minish_wall_hole.bin");
}

TEST(CustomObjectAuthoringParseTest, ReadsAllThreeOracleTables) {
  auto tables = ParseCustomObjectHandlerSource(OracleHandlerSource());
  ASSERT_TRUE(tables.ok()) << tables.status();
  ASSERT_EQ(tables->tables.size(), 3u);

  const auto* t31 = tables->Find(0x31);
  ASSERT_NE(t31, nullptr);
  EXPECT_EQ(t31->handler, "CustomObjectHandler");
  ASSERT_EQ(t31->entries.size(), 16u);
  EXPECT_EQ(t31->entries[0].label, "LeftRight");
  EXPECT_EQ(t31->entries[0].filename, "track_LR.bin");
  EXPECT_EQ(t31->entries[15].filename, "small_statue.bin");
  EXPECT_TRUE(t31->comment_decimal);

  const auto* t54 = tables->Find(0x54);
  ASSERT_NE(t54, nullptr);
  ASSERT_EQ(t54->entries.size(), 2u);
  EXPECT_EQ(t54->entries[1].label, "ManhandlaBody1");
  EXPECT_EQ(t54->entries[1].incbin_path, "Data/manhandla_body_1a.bin");
  EXPECT_EQ(t54->entries[1].filename, "manhandla_body_1a.bin");
  EXPECT_EQ(t54->offset_indent, "  ");
  EXPECT_EQ(t54->label_indent, "  ");
  EXPECT_EQ(t54->incbin_indent, "    ");

  const auto* t32 = tables->Find(0x32);
  ASSERT_NE(t32, nullptr);
  ASSERT_EQ(t32->entries.size(), 16u);
  EXPECT_EQ(t32->entries[11].filename, "timber_kettle.bin");
  EXPECT_FALSE(t32->comment_decimal);
}

TEST(CustomObjectAuthoringParseTest, RejectsUnknownLineInsideTable) {
  std::string text = kHandler54Block;
  const std::string anchor = "  dw .ManhandlaBody1-.ObjData   ; 01\n";
  text.insert(text.find(anchor) + anchor.size(), "  db $00\n");
  auto tables = ParseCustomObjectHandlerSource(text);
  ASSERT_FALSE(tables.ok());
  EXPECT_THAT(tables.status().message(), HasSubstr("SpriteObjectsDraw"));
}

TEST(CustomObjectAuthoringParseTest, ReportsSlotsAndNextFree) {
  auto tables = ParseCustomObjectHandlerSource(OracleHandlerSource());
  ASSERT_TRUE(tables.ok()) << tables.status();

  const auto* t54 = tables->Find(0x54);
  const auto r54 = BuildCustomObjectSlotReport(
      0x54, t54, {"kydreeok_body.bin", "manhandla_body_1a.bin"});
  ASSERT_TRUE(r54.next_free.has_value());
  EXPECT_EQ(*r54.next_free, 2);
  EXPECT_EQ(r54.occupants.size(), 2u);

  // A mapping-only entry (source not added yet) occupies its slot as pending.
  const auto pending = BuildCustomObjectSlotReport(
      0x54, t54,
      {"kydreeok_body.bin", "manhandla_body_1a.bin", "crystal_pillar.bin"});
  ASSERT_EQ(pending.occupants.size(), 3u);
  EXPECT_EQ(pending.occupants[2].state, CustomObjectSlotState::kMappingOnly);
  EXPECT_EQ(pending.occupants[2].label, "CrystalPillar");
  EXPECT_EQ(pending.next_free, 3);

  const auto r31 = BuildCustomObjectSlotReport(
      0x31, tables->Find(0x31),
      CustomObjectSourceFilenames(*tables->Find(0x31)));
  EXPECT_FALSE(r31.next_free.has_value());
  EXPECT_EQ(r31.occupants.size(), 16u);
  EXPECT_EQ(r31.occupants[13].label, "WallSwordHouse");
  EXPECT_THAT(r31.full_reason, HasSubstr("0x31"));
  EXPECT_THAT(CustomObjectExpansionNote(0x31), HasSubstr("new object ID"));
}

TEST(CustomObjectAuthoringNamesTest, MakesFilenameAndLabel) {
  auto names = MakeCustomObjectNames("Crystal Pillar");
  ASSERT_TRUE(names.ok()) << names.status();
  EXPECT_EQ(names->filename, "crystal_pillar.bin");
  EXPECT_EQ(names->label, "CrystalPillar");

  auto from_file = MakeCustomObjectNames("crystal_pillar_2.bin");
  ASSERT_TRUE(from_file.ok()) << from_file.status();
  EXPECT_EQ(from_file->filename, "crystal_pillar_2.bin");
  EXPECT_EQ(from_file->label, "CrystalPillar2");

  EXPECT_FALSE(MakeCustomObjectNames("2nd pillar").ok());
  EXPECT_FALSE(MakeCustomObjectNames("   ").ok());
  EXPECT_FALSE(MakeCustomObjectNames("--").ok());
}

TEST_F(CustomObjectAuthoringTest, CreateSaveLoadRoundTrip) {
  auto blank = MakeBlankCustomObject(3, 2);
  ASSERT_TRUE(blank.ok()) << blank.status();
  EXPECT_EQ(blank->tiles.size(), 6u);
  EXPECT_FALSE(MakeBlankCustomObject(0, 2).ok());
  EXPECT_FALSE(MakeBlankCustomObject(2, kNewCustomObjectMaxTiles + 1).ok());

  // Draw into the blank object the way the tile editor does, then save.
  blank->tiles[4].tile_data = 0x0D21;
  auto bytes = EncodeCustomObjectBinary(*blank);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  auto created = CreateCustomObjectFile(objects_folder().string(),
                                        "crystal_pillar.bin", *bytes);
  ASSERT_TRUE(created.ok()) << created.status();
  EXPECT_EQ(created->filename(), "crystal_pillar.bin");
  EXPECT_EQ(ReadBytes(objects_folder() / "crystal_pillar.bin"), *bytes);

  auto loaded =
      LoadCustomObjectAsset(objects_folder().string(), "crystal_pillar.bin");
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->object.tiles, blank->tiles);
  EXPECT_EQ(loaded->source_bytes, *bytes);

  // No temporary files are left beside the asset.
  int entries = 0;
  for (const auto& entry : fs::directory_iterator(objects_folder())) {
    (void)entry;
    ++entries;
  }
  EXPECT_EQ(entries, 1);
}

TEST_F(CustomObjectAuthoringTest, CreateRefusesExistingFileAndNamesIt) {
  const std::vector<uint8_t> original = {0x01, 0x80, 0x21, 0x0D, 0x00, 0x00};
  WriteBytes(objects_folder() / "crystal_pillar.bin", original);

  auto created = CreateCustomObjectFile(
      objects_folder().string(), "crystal_pillar.bin", BlankObjectBytes(2, 2));
  ASSERT_FALSE(created.ok());
  EXPECT_EQ(created.status().code(), absl::StatusCode::kAlreadyExists);
  EXPECT_THAT(created.status().message(), HasSubstr("crystal_pillar.bin"));
  EXPECT_EQ(ReadBytes(objects_folder() / "crystal_pillar.bin"), original);

  // Names that are not lower-case snake_case are refused before any write.
  EXPECT_FALSE(CreateCustomObjectFile(objects_folder().string(),
                                      "CrystalPillar.bin",
                                      BlankObjectBytes(1, 1))
                   .ok());
  EXPECT_FALSE(CreateCustomObjectFile(objects_folder().string(),
                                      "../escape.bin", BlankObjectBytes(1, 1))
                   .ok());
}

TEST(CustomObjectAuthoringMappingTest, ExtendsOnlyAtNextFreeSlot) {
  auto tables = ParseCustomObjectHandlerSource(OracleHandlerSource());
  ASSERT_TRUE(tables.ok()) << tables.status();
  const auto* t54 = tables->Find(0x54);

  // An empty project mapping is seeded from source before appending.
  auto extended = ExtendCustomObjectMapping({}, t54, 2, "crystal_pillar.bin");
  ASSERT_TRUE(extended.ok()) << extended.status();
  EXPECT_EQ(*extended, (std::vector<std::string>{"kydreeok_body.bin",
                                                 "manhandla_body_1a.bin",
                                                 "crystal_pillar.bin"}));

  EXPECT_FALSE(
      ExtendCustomObjectMapping({}, t54, 3, "crystal_pillar.bin").ok());
  EXPECT_FALSE(ExtendCustomObjectMapping({}, t54, 2, "Kydreeok_Body.bin").ok());
  auto mismatch =
      ExtendCustomObjectMapping({"other.bin"}, t54, 2, "crystal_pillar.bin");
  ASSERT_FALSE(mismatch.ok());
  EXPECT_THAT(mismatch.status().message(), HasSubstr("subtype 00"));

  auto full = ExtendCustomObjectMapping({}, tables->Find(0x31), 16,
                                        "crystal_pillar.bin");
  ASSERT_FALSE(full.ok());
  EXPECT_EQ(full.status().code(), absl::StatusCode::kResourceExhausted);
}

TEST(CustomObjectAuthoringPatchTest, PlansExactLinesFor54) {
  const std::string source = OracleHandlerSource();
  auto patch = PlanCustomObjectSourcePatch(
      source, 0x54, 2, "crystal_pillar.bin", "CrystalPillar");
  ASSERT_TRUE(patch.ok()) << patch.status();
  EXPECT_EQ(patch->offset_line, "  dw .CrystalPillar-.ObjData    ; 02");
  EXPECT_EQ(patch->data_lines,
            "  .CrystalPillar\n    incbin Data/crystal_pillar.bin");

  EXPECT_THAT(patch->patched_text,
              HasSubstr("  dw .ManhandlaBody1-.ObjData   ; 01\n"
                        "  dw .CrystalPillar-.ObjData    ; 02\n"));
  EXPECT_THAT(patch->patched_text,
              HasSubstr("    incbin Data/manhandla_body_1a.bin\n"
                        "  .CrystalPillar\n"
                        "    incbin Data/crystal_pillar.bin\n"
                        "}\n"));
  // Only the 0x54 block changed.
  EXPECT_EQ(
      patch->patched_text.size(),
      source.size() + patch->offset_line.size() + patch->data_lines.size() + 2);
  auto reparsed = ParseCustomObjectHandlerSource(patch->patched_text);
  ASSERT_TRUE(reparsed.ok()) << reparsed.status();
  EXPECT_EQ(reparsed->Find(0x31)->entries.size(), 16u);
  EXPECT_EQ(reparsed->Find(0x32)->entries.size(), 16u);
  EXPECT_EQ(reparsed->Find(0x54)->entries.size(), 3u);
}

TEST(CustomObjectAuthoringPatchTest, RefusesFullTablesAndCollisions) {
  const std::string source = OracleHandlerSource();
  for (int id : {0x31, 0x32}) {
    auto patch = PlanCustomObjectSourcePatch(
        source, id, 16, "crystal_pillar.bin", "CrystalPillar");
    ASSERT_FALSE(patch.ok());
    EXPECT_EQ(patch.status().code(), absl::StatusCode::kResourceExhausted);
    EXPECT_THAT(patch.status().message(), HasSubstr("16 of 16"));
  }
  EXPECT_FALSE(PlanCustomObjectSourcePatch(
                   source, 0x54, 3, "crystal_pillar.bin", "CrystalPillar")
                   .ok());
  EXPECT_EQ(PlanCustomObjectSourcePatch(source, 0x54, 2, "crystal_pillar.bin",
                                        "KydreeokBody")
                .status()
                .code(),
            absl::StatusCode::kAlreadyExists);
  EXPECT_EQ(PlanCustomObjectSourcePatch(source, 0x54, 2, "kydreeok_body.bin",
                                        "CrystalPillar")
                .status()
                .code(),
            absl::StatusCode::kAlreadyExists);
}

TEST(CustomObjectAuthoringPatchTest, KeepsCrlfLineEndings) {
  std::string source = OracleHandlerSource();
  std::string crlf;
  for (char c : source) {
    if (c == '\n')
      crlf += '\r';
    crlf += c;
  }
  auto patch = PlanCustomObjectSourcePatch(crlf, 0x54, 2, "crystal_pillar.bin",
                                           "CrystalPillar");
  ASSERT_TRUE(patch.ok()) << patch.status();
  EXPECT_THAT(patch->patched_text,
              HasSubstr("  dw .CrystalPillar-.ObjData    ; 02\r\n"));
  EXPECT_THAT(
      patch->patched_text,
      HasSubstr("  .CrystalPillar\r\n    incbin Data/crystal_pillar.bin\r\n"));
}

TEST_F(CustomObjectAuthoringTest, AppliesSourcePatchAndDataFile) {
  WriteString(CustomObjectHandlerSourcePath(code_folder()),
              OracleHandlerSource());
  fs::create_directories(CustomObjectSourceDataFolder(code_folder()));

  CustomObjectSourceApplyRequest request;
  request.code_folder = code_folder();
  request.object_id = 0x54;
  request.subtype = 2;
  request.filename = "crystal_pillar.bin";
  request.label = "CrystalPillar";
  request.asset_bytes = BlankObjectBytes(2, 3);

  auto applied = ApplyCustomObjectSourcePatch(request);
  ASSERT_TRUE(applied.ok()) << applied.status();
  EXPECT_TRUE(applied->data_created);
  EXPECT_EQ(ReadString(applied->handler_path), applied->patch.patched_text);
  EXPECT_EQ(ReadBytes(applied->data_path), request.asset_bytes);

  auto loaded = LoadCustomObjectHandlerSource(code_folder());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->Find(0x54)->entries.size(), 3u);

  // Re-applying the same subtype is refused: 02 is now declared.
  EXPECT_FALSE(ApplyCustomObjectSourcePatch(request).ok());
  EXPECT_EQ(ReadString(applied->handler_path), applied->patch.patched_text);
}

TEST_F(CustomObjectAuthoringTest, ApplyRefusesConflictingDataFile) {
  const std::string source = OracleHandlerSource();
  WriteString(CustomObjectHandlerSourcePath(code_folder()), source);
  const fs::path data =
      CustomObjectSourceDataFolder(code_folder()) / "crystal_pillar.bin";
  const std::vector<uint8_t> other = BlankObjectBytes(4, 4);
  WriteBytes(data, other);

  CustomObjectSourceApplyRequest request;
  request.code_folder = code_folder();
  request.object_id = 0x54;
  request.subtype = 2;
  request.filename = "crystal_pillar.bin";
  request.label = "CrystalPillar";
  request.asset_bytes = BlankObjectBytes(2, 3);

  auto applied = ApplyCustomObjectSourcePatch(request);
  ASSERT_FALSE(applied.ok());
  EXPECT_EQ(applied.status().code(), absl::StatusCode::kAlreadyExists);
  EXPECT_THAT(applied.status().message(), HasSubstr("crystal_pillar.bin"));
  EXPECT_EQ(ReadString(CustomObjectHandlerSourcePath(code_folder())), source);
  EXPECT_EQ(ReadBytes(data), other);

  // Identical bytes are accepted and the file is kept as-is.
  request.asset_bytes = other;
  auto same = ApplyCustomObjectSourcePatch(request);
  ASSERT_TRUE(same.ok()) << same.status();
  EXPECT_FALSE(same->data_created);
  EXPECT_EQ(ReadBytes(data), other);
}

TEST_F(CustomObjectAuthoringTest, SourceAdmissionRaisesCapacityOnlyWithSource) {
  auto& manager = CustomObjectManager::Get();
  manager.ActivateStandaloneContext();
  manager.Initialize(objects_folder().string());
  for (const char* name :
       {"kydreeok_body.bin", "manhandla_body_1a.bin", "crystal_pillar.bin"}) {
    WriteBytes(objects_folder() / name, BlankObjectBytes(2, 2));
  }
  const std::vector<std::string> three = {
      "kydreeok_body.bin", "manhandla_body_1a.bin", "crystal_pillar.bin"};
  manager.SetObjectFileMap({{0x54, three}});

  // A longer mapping alone keeps the built-in capacity.
  EXPECT_EQ(manager.GetSubtypeCount(0x54), 2);
  EXPECT_FALSE(manager.GetObjectInternal(0x54, 2).ok());

  // A source list that disagrees with the mapping is refused.
  auto mismatch = manager.AdmitSourceDeclaredSlots(
      0x54, {"kydreeok_body.bin", "manhandla_body_1a.bin", "other.bin"});
  ASSERT_FALSE(mismatch.ok());
  EXPECT_THAT(mismatch.message(), HasSubstr("subtype 02"));
  EXPECT_EQ(manager.GetSubtypeCount(0x54), 2);

  ASSERT_TRUE(manager.AdmitSourceDeclaredSlots(0x54, three).ok());
  EXPECT_EQ(manager.GetSubtypeCount(0x54), 3);
  auto placed = manager.GetObjectInternal(0x54, 2);
  ASSERT_TRUE(placed.ok()) << placed.status();
  EXPECT_EQ((*placed)->tiles.size(), 4u);

  // 0x32 keeps its ROM-verified admission path.
  EXPECT_FALSE(manager.AdmitSourceDeclaredSlots(0x32, three).ok());

  manager.ClearSourceDeclaredSlots(0x54);
  EXPECT_EQ(manager.GetSubtypeCount(0x54), 2);
}

TEST_F(CustomObjectAuthoringTest, NewObjectCommitsMappingOrLeavesNoFile) {
  auto tables = ParseCustomObjectHandlerSource(OracleHandlerSource());
  ASSERT_TRUE(tables.ok()) << tables.status();
  auto blank = MakeBlankCustomObject(2, 2);
  ASSERT_TRUE(blank.ok());
  auto bytes = EncodeCustomObjectBinary(*blank);
  ASSERT_TRUE(bytes.ok());

  NewCustomObjectRequest request;
  request.custom_objects_folder = objects_folder().string();
  request.object_id = 0x54;
  request.display_name = "Crystal Pillar";
  request.bytes = *bytes;
  request.source = tables->Find(0x54);
  request.effective_mapping = CustomObjectSourceFilenames(*request.source);

  // A failed project commit removes the just-created file.
  auto failed =
      CreateNewCustomObject(request, [](const std::vector<std::string>&) {
        return absl::FailedPreconditionError("project closed");
      });
  EXPECT_EQ(failed.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(fs::exists(objects_folder() / "crystal_pillar.bin"));

  std::vector<std::string> committed;
  auto created = CreateNewCustomObject(
      request, [&](const std::vector<std::string>& mapping) {
        committed = mapping;
        return absl::OkStatus();
      });
  ASSERT_TRUE(created.ok()) << created.status();
  EXPECT_EQ(created->subtype, 2);
  EXPECT_EQ(created->names.label, "CrystalPillar");
  ASSERT_EQ(committed.size(), 3u);
  EXPECT_EQ(committed[2], "crystal_pillar.bin");
  EXPECT_EQ(ReadBytes(objects_folder() / "crystal_pillar.bin"), *bytes);

  // A second create with the same name refuses and never touches the file.
  request.effective_mapping = committed;
  auto again = CreateNewCustomObject(
      request,
      [](const std::vector<std::string>&) { return absl::OkStatus(); });
  EXPECT_EQ(again.status().code(), absl::StatusCode::kAlreadyExists);
  EXPECT_THAT(std::string(again.status().message()),
              ::testing::HasSubstr("crystal_pillar.bin"));

  // A full ID refuses before writing anything.
  request.object_id = 0x31;
  request.display_name = "Lantern";
  request.source = tables->Find(0x31);
  request.effective_mapping = CustomObjectSourceFilenames(*request.source);
  auto full = CreateNewCustomObject(
      request,
      [](const std::vector<std::string>&) { return absl::OkStatus(); });
  EXPECT_EQ(full.status().code(), absl::StatusCode::kResourceExhausted);
  EXPECT_FALSE(fs::exists(objects_folder() / "lantern.bin"));
}

// Parses a real Oracle checkout when YAZE_TEST_ORACLE_CODE_FOLDER names one.
// Reads only; the planned patch stays in memory.
TEST(CustomObjectAuthoringOracleSourceTest, ParsesOracleHandlerWhenProvided) {
  const char* code_folder = std::getenv("YAZE_TEST_ORACLE_CODE_FOLDER");
  if (code_folder == nullptr || code_folder[0] == '\0') {
    GTEST_SKIP() << "YAZE_TEST_ORACLE_CODE_FOLDER is not set";
  }
  auto tables = LoadCustomObjectHandlerSource(code_folder);
  ASSERT_TRUE(tables.ok()) << tables.status();
  for (int id : {0x31, 0x32, 0x54}) {
    const CustomObjectSourceTable* table = tables->Find(id);
    ASSERT_NE(table, nullptr) << absl::StrFormat("0x%02X", id);
    std::printf("0x%02X %s: %zu subtypes\n", id, table->handler.c_str(),
                table->entries.size());
    EXPECT_LE(table->entries.size(),
              static_cast<size_t>(kCustomObjectSubtypeCapacity));
  }

  const CustomObjectSourceTable* sprite_objects = tables->Find(0x54);
  const int next = static_cast<int>(sprite_objects->entries.size());
  std::ifstream in(CustomObjectHandlerSourcePath(code_folder),
                   std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  auto plan = PlanCustomObjectSourcePatch(
      text, 0x54, next, "crystal_pillar.bin", "CrystalPillar");
  ASSERT_TRUE(plan.ok()) << plan.status();
  std::printf("offset: %s\ndata:\n%s\n", plan->offset_line.c_str(),
              plan->data_lines.c_str());
  auto patched = ParseCustomObjectHandlerSource(plan->patched_text);
  ASSERT_TRUE(patched.ok()) << patched.status();
  EXPECT_EQ(patched->Find(0x54)->entries.size(),
            sprite_objects->entries.size() + 1);
  EXPECT_EQ(patched->Find(0x31)->entries.size(),
            tables->Find(0x31)->entries.size());
  EXPECT_EQ(patched->Find(0x32)->entries.size(),
            tables->Find(0x32)->entries.size());
}

// Runs the editor's create -> source -> place -> save -> reopen flow on a
// disposable Oracle bundle copy named by YAZE_TEST_CUSTOM_OBJECT_BUNDLE. The
// bundle's project file, custom objects folder, code folder and ROM are
// written; never point it at a bundle someone else uses.
TEST(CustomObjectAuthoringBundleTest, CreatePlaceSaveReopenWhenProvided) {
  const char* bundle = std::getenv("YAZE_TEST_CUSTOM_OBJECT_BUNDLE");
  if (bundle == nullptr || bundle[0] == '\0') {
    GTEST_SKIP() << "YAZE_TEST_CUSTOM_OBJECT_BUNDLE is not set";
  }
  const char* room_env = std::getenv("YAZE_TEST_CUSTOM_OBJECT_ROOM");
  const int room_id = room_env != nullptr && room_env[0] != '\0'
                          ? static_cast<int>(std::strtol(room_env, nullptr, 0))
                          : 0x12;
  constexpr int kId = 0x54;

  project::YazeProject project;
  ASSERT_TRUE(project.Open(bundle).ok());
  const std::string objects =
      project.GetAbsolutePath(project.custom_objects_folder);
  const std::string code = project.GetAbsolutePath(project.code_folder);
  const std::string rom_path = project.GetAbsolutePath(project.rom_filename);
  std::printf("objects=%s\ncode=%s\nrom=%s\n", objects.c_str(), code.c_str(),
              rom_path.c_str());

  auto& manager = CustomObjectManager::Get();
  manager.ActivateStandaloneContext();
  manager.Initialize(objects);
  manager.SetObjectFileMap(project.custom_object_files);

  // 1. Create: 2x3 object with visible tile words, as the dialog does.
  auto tables = LoadCustomObjectHandlerSource(code);
  ASSERT_TRUE(tables.ok()) << tables.status();
  auto object = MakeBlankCustomObject(2, 3);
  ASSERT_TRUE(object.ok()) << object.status();
  for (size_t i = 0; i < object->tiles.size(); ++i) {
    object->tiles[i].tile_data = static_cast<uint16_t>(0x0C00 | (0x40 + i));
  }
  auto bytes = EncodeCustomObjectBinary(*object);
  ASSERT_TRUE(bytes.ok()) << bytes.status();

  NewCustomObjectRequest request;
  request.custom_objects_folder = objects;
  request.object_id = kId;
  request.display_name = "Crystal Pillar";
  request.bytes = *bytes;
  request.source = tables->Find(kId);
  request.effective_mapping = manager.GetEffectiveFileList(kId);
  auto created = CreateNewCustomObject(
      request, [&](const std::vector<std::string>& mapping) {
        project.custom_object_files[kId] = mapping;
        return project.Save();
      });
  ASSERT_TRUE(created.ok()) << created.status();
  std::printf("created %s subtype %02X\n", created->path.string().c_str(),
              created->subtype);

  // 2. "Add to project source": handler lines + Data/<file> copy.
  CustomObjectSourceApplyRequest apply;
  apply.code_folder = code;
  apply.object_id = kId;
  apply.subtype = created->subtype;
  apply.filename = created->names.filename;
  apply.label = created->names.label;
  apply.asset_bytes = *bytes;
  auto applied = ApplyCustomObjectSourcePatch(apply);
  ASSERT_TRUE(applied.ok()) << applied.status();
  std::printf("source %s\n%s\n%s\n", applied->handler_path.string().c_str(),
              applied->patch.offset_line.c_str(),
              applied->patch.data_lines.c_str());

  // 3. Place it in a room and save the ROM.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
    // Same session admission the editor applies for a project that opts in to
    // native page Tile16 (revision 5); without it every save is refused.
    if (project.experimental_page_tile16) {
      ASSERT_TRUE(rom::AdmitProjectExperimentalPageTile16(project, &rom));
    }
    Room room = LoadRoomFromRom(&rom, room_id);
    // Oracle rooms are packed exactly and growing one needs the editor's
    // manifest-backed stream relocation. Swap one existing BG1 object for the
    // custom one so the stream keeps its size.
    size_t swap_index = room.GetTileObjects().size();
    for (size_t i = 0; i < room.GetTileObjects().size(); ++i) {
      const auto& obj = room.GetTileObjects()[i];
      if (obj.GetLayerValue() == 0 && obj.id_ < 0x100) {
        swap_index = i;
        break;
      }
    }
    ASSERT_LT(swap_index, room.GetTileObjects().size())
        << "room has no BG1 subtype-1 object to swap";
    const auto& swapped = room.GetTileObjects()[swap_index];
    std::printf("swap out object 0x%03X at (%d,%d)\n", swapped.id_, swapped.x_,
                swapped.y_);
    ASSERT_TRUE(room.RemoveObject(swap_index).ok());
    ASSERT_TRUE(
        room.AddObject(RoomObject(kId, 20, 20,
                                  static_cast<uint8_t>(created->subtype), 0))
            .ok());
    auto saved_objects = room.SaveObjects();
    ASSERT_TRUE(saved_objects.ok()) << saved_objects;
    Rom::SaveSettings settings;
    settings.filename = rom_path;
    auto saved_rom = rom.SaveToFile(settings);
    ASSERT_TRUE(saved_rom.ok()) << saved_rom;
  }

  // 4. Reopen everything from disk and resolve the placed object the way the
  //    object drawer does (id + size & 0x1F).
  manager.ClearSourceDeclaredSlots(kId);
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(bundle).ok());
  ASSERT_EQ(reopened.custom_object_files[kId].size(),
            static_cast<size_t>(created->subtype) + 1);
  manager.Initialize(reopened.GetAbsolutePath(reopened.custom_objects_folder));
  manager.SetObjectFileMap(reopened.custom_object_files);
  auto reparsed = LoadCustomObjectHandlerSource(code);
  ASSERT_TRUE(reparsed.ok()) << reparsed.status();
  ASSERT_TRUE(manager
                  .AdmitSourceDeclaredSlots(
                      kId, CustomObjectSourceFilenames(*reparsed->Find(kId)))
                  .ok());

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  Room room = LoadRoomFromRom(&rom, room_id);
  const RoomObject* placed = nullptr;
  for (const auto& obj : room.GetTileObjects()) {
    if (obj.id_ == kId && (obj.size_ & 0x1F) == created->subtype &&
        obj.x_ == 20 && obj.y_ == 20) {
      placed = &obj;
    }
  }
  ASSERT_NE(placed, nullptr) << "object not found after reopen";
  auto drawn = manager.GetObjectInternal(placed->id_, placed->size_ & 0x1F);
  ASSERT_TRUE(drawn.ok()) << drawn.status();
  EXPECT_EQ((*drawn)->tiles.size(), 6u);
  EXPECT_EQ((*drawn)->tiles, object->tiles);
  std::printf(
      "room 0x%03X: 0x%02X subtype %02X at (20,20) resolves to %zu "
      "tiles after reopen\n",
      room_id, kId, created->subtype, (*drawn)->tiles.size());
  manager.ClearSourceDeclaredSlots(kId);
}

}  // namespace
}  // namespace yaze::zelda3
