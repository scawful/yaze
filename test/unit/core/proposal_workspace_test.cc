#include "core/proposal_workspace.h"

#include <chrono>
#include <filesystem>
#include <fstream>

#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"

namespace yaze::core {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

class ProposalWorkspaceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("yaze_proposal_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root_ / "Draft.yazeproj/source");
    root_ = fs::canonical(root_);
    Write("Draft.yazeproj/project.yaze", "[files]\nrom_filename=rom\n");
    Write("Draft.yazeproj/rom", std::string(0x8000, 'R'));
    Write("Draft.yazeproj/source/sheet.bin", "source-backed graphics");
    Write("baseline.rom", std::string(0x8000, 'R'));
    json baseline = {
        {"rom", Hash("Draft.yazeproj/rom")},
        {"project.yaze", Hash("Draft.yazeproj/project.yaze")},
        {"source/sheet.bin", Hash("Draft.yazeproj/source/sheet.bin")}};
    Write("baseline.json", baseline.dump());
    fs::create_directories(root_ / "baseline-files/source");
    Write("baseline-files/source/sheet.bin", "source-backed graphics");
    Write("baseline-files.json",
          json({{"source/sheet.bin", Hash("baseline-files/source/sheet.bin")}})
              .dump());
    packet_ = {{"schema", "yaze.proposal-workbench.v1"},
               {"proposal_id", "water-control"},
               {"domain", "dungeon"},
               {"target", 0x25},
               {"graphics_entrance_slot", 0x31},
               {"draft_project", "Draft.yazeproj"},
               {"rom", "rom"},
               {"baseline_rom_sha256", Hash("baseline.rom")},
               {"baseline_inventory_sha256", Hash("baseline.json")},
               {"baseline_files_inventory_sha256", Hash("baseline-files.json")},
               {"references", json::array()}};
    Publish();
  }
  void TearDown() override {
    std::error_code error;
    fs::remove_all(root_, error);
  }
  void Write(const std::string& name, const std::string& content) {
    std::ofstream(root_ / name, std::ios::binary) << content;
  }
  std::string Hash(const std::string& name) {
    auto value = ComputeSourceArtifactFileSha256(root_ / name);
    EXPECT_TRUE(value.ok());
    return value.ok() ? *value : "";
  }
  void Publish() { Write("proposal.json", packet_.dump()); }
  fs::path root_;
  json packet_;
};

TEST_F(ProposalWorkspaceTest, LoadsDungeonWithExplicitEntranceContext) {
  auto result = LoadProposalWorkspace(root_);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->target, 0x25);
  EXPECT_EQ(result->graphics_entrance_slot, 0x31);
  EXPECT_EQ(result->project_file, root_ / "Draft.yazeproj/project.yaze");
}

TEST_F(ProposalWorkspaceTest, GraphicsSlotFromRegularEntranceAddsSpawnOffset) {
  // Regular 0x2B is castle entrance 0x02 at unified slot 50; slot 0x2B is
  // regular entrance 0x24 (cave walls).
  auto castle = GraphicsSlotFromRegularEntrance(0x2B);
  ASSERT_TRUE(castle.ok()) << castle.status();
  EXPECT_EQ(*castle, zelda3::kNumDungeonSpawnPoints + 0x2B);
  EXPECT_EQ(*castle, 50);
  auto cave = GraphicsSlotFromRegularEntrance(0x24);
  ASSERT_TRUE(cave.ok()) << cave.status();
  EXPECT_EQ(*cave, 0x2B);
  EXPECT_NE(*castle, *cave);
  ASSERT_TRUE(GraphicsSlotFromRegularEntrance(0).ok());
  EXPECT_EQ(*GraphicsSlotFromRegularEntrance(0), 7);
  EXPECT_EQ(
      *GraphicsSlotFromRegularEntrance(zelda3::kMaxRegularDungeonEntrances - 1),
      zelda3::kNumDungeonEntranceSlots - 1);
  EXPECT_FALSE(GraphicsSlotFromRegularEntrance(-1).ok());
  EXPECT_FALSE(
      GraphicsSlotFromRegularEntrance(zelda3::kMaxRegularDungeonEntrances)
          .ok());
}

TEST_F(ProposalWorkspaceTest, GraphicsSlotFromSpawnPointKeepsExplicitSpawns) {
  for (int spawn = 0; spawn < zelda3::kNumDungeonSpawnPoints; ++spawn) {
    auto slot = GraphicsSlotFromSpawnPoint(spawn);
    ASSERT_TRUE(slot.ok()) << slot.status();
    EXPECT_EQ(*slot, spawn);
  }
  EXPECT_FALSE(GraphicsSlotFromSpawnPoint(-1).ok());
  EXPECT_FALSE(GraphicsSlotFromSpawnPoint(zelda3::kNumDungeonSpawnPoints).ok());
}

TEST_F(ProposalWorkspaceTest, PacketRegularEntranceIdNormalizesToUnifiedSlot) {
  packet_.erase("graphics_entrance_slot");
  packet_["graphics_entrance_id"] = 0x2B;
  Publish();
  auto result = LoadProposalWorkspace(root_);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->graphics_entrance_slot, 50);

  packet_["graphics_entrance_id"] = 0x24;
  Publish();
  result = LoadProposalWorkspace(root_);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->graphics_entrance_slot, 0x2B);

  // A consistent slot alongside the ID is accepted; a contradicting one is not.
  packet_["graphics_entrance_slot"] = 0x2B;
  Publish();
  EXPECT_TRUE(LoadProposalWorkspace(root_).ok());
  packet_["graphics_entrance_slot"] = 0x24;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, PacketSpawnPointsStaySpawnSlots) {
  packet_.erase("graphics_entrance_slot");
  for (int spawn = 0; spawn < zelda3::kNumDungeonSpawnPoints; ++spawn) {
    packet_["graphics_spawn_point"] = spawn;
    Publish();
    auto result = LoadProposalWorkspace(root_);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->graphics_entrance_slot, spawn);
  }
  packet_["graphics_spawn_point"] = zelda3::kNumDungeonSpawnPoints;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
  packet_["graphics_spawn_point"] = 3;
  packet_["graphics_entrance_id"] = 0x2B;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
  packet_.erase("graphics_entrance_id");
  packet_["graphics_entrance_slot"] = 4;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, LoadsNativeSpecialOverworldTarget) {
  packet_["domain"] = "overworld";
  packet_["target"] = 0xBF;
  packet_["graphics_entrance_slot"] = nullptr;
  Publish();
  auto result = LoadProposalWorkspace(root_);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->target, 0xBF);
  EXPECT_EQ(result->graphics_entrance_slot, -1);
}

TEST_F(ProposalWorkspaceTest, RefusesInvalidRoomAndEntrance) {
  packet_["target"] = 296;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
  packet_["target"] = 0x25;
  packet_["graphics_entrance_slot"] = zelda3::kNumDungeonEntranceSlots;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, UsesExpandedCapacityFromTheEditingRom) {
  std::string rom(0x100000, '\0');
  // OOSR v1, 320 rooms, nonoverlapping split tables at $09:8000/$0A:8000.
  const unsigned char metadata[] = {'O', 'O',  'S', 'R', 1, 0,    0x40, 1,
                                    0,   0x80, 9,   0,   0, 0x80, 10,   0};
  rom.replace(0x7fe80, sizeof(metadata),
              reinterpret_cast<const char*>(metadata), sizeof(metadata));
  Write("Draft.yazeproj/rom", rom);
  packet_["target"] = 0x12B;
  Publish();
  EXPECT_TRUE(LoadProposalWorkspace(root_).ok());
  packet_["target"] = 320;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
  rom[0x7fe84] = 2;
  Write("Draft.yazeproj/rom", rom);
  packet_["target"] = 0x12B;
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, RefusesDraftEscape) {
  packet_["draft_project"] = "../Main.yazeproj";
  Publish();
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, NativeEntryRefusesDescriptorRomRedirect) {
  Write("shared-rom", "shared game");
  Write("Draft.yazeproj/project.yaze", "[files]\nrom_filename=../shared-rom\n");
  auto result = LoadProposalWorkspace(root_);
  ASSERT_FALSE(result.ok());
  EXPECT_NE(std::string(result.status().message()).find("draft ROM"),
            std::string::npos);
}

TEST_F(ProposalWorkspaceTest, NativeEntryRefusesExternalSourceAndOutput) {
  for (const auto& field :
       {"code_folder", "custom_collision_json", "output_folder"}) {
    Write("Draft.yazeproj/project.yaze",
          std::string("[files]\nrom_filename=rom\n") + field + "=../shared\n");
    EXPECT_FALSE(LoadProposalWorkspace(root_).ok()) << field;
  }
}

TEST_F(ProposalWorkspaceTest, NativeEntryRefusesExternalGraphicsSpecification) {
  Write("Draft.yazeproj/project.yaze",
        "[files]\nrom_filename=rom\ncode_folder=source\n[graphics_sheets]"
        "\nsource_spec=../../shared.json\n");
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, RefusesTamperedBaseline) {
  Write("baseline.rom", "different original");
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest, RefusesTamperedSourceGraphicsBaseline) {
  Write("baseline-files/source/sheet.bin", "changed baseline pixel");
  EXPECT_FALSE(LoadProposalWorkspace(root_).ok());
}

TEST_F(ProposalWorkspaceTest,
       ExportPreservesBaselineAndIncludesSourceGraphics) {
  auto workspace = LoadProposalWorkspace(root_);
  ASSERT_TRUE(workspace.ok());
  const auto baseline = Hash("baseline.rom");
  Write("Draft.yazeproj/source/sheet.bin", "user pixel edit");
  Write("Draft.yazeproj/rom", std::string(0x8000, 'E'));
  auto exported = ExportProposalFeedback(*workspace, "Move the inlet one tile");
  ASSERT_TRUE(exported.ok()) << exported.status();
  std::ifstream stream(*exported);
  const auto feedback = json::parse(stream);
  EXPECT_EQ(feedback["changed_files"].size(), 2);
  EXPECT_EQ(feedback["note"], "Move the inlet one tile");
  EXPECT_EQ(feedback["graphics_entrance_slot"], 0x31);
  EXPECT_EQ(Hash("baseline.rom"), baseline);
  EXPECT_EQ(Hash("Draft.yazeproj/rom"),
            ComputeSourceArtifactSha256(std::string(0x8000, 'E')));
}

TEST_F(ProposalWorkspaceTest, ExportRefusesChangedPacketIdentity) {
  auto workspace = LoadProposalWorkspace(root_);
  ASSERT_TRUE(workspace.ok());
  Write("Draft.yazeproj/other-rom", "other");
  packet_["rom"] = "other-rom";
  Publish();
  EXPECT_FALSE(ExportProposalFeedback(*workspace, "note").ok());
}

TEST_F(ProposalWorkspaceTest, NoteDraftRoundTripsOutsideDraftProject) {
  auto workspace = LoadProposalWorkspace(root_);
  ASSERT_TRUE(workspace.ok());
  auto empty = ReadProposalNoteDraft(*workspace);
  ASSERT_TRUE(empty.ok());
  EXPECT_EQ(*empty, "");
  // Longer than the old fixed 4096-byte buffer.
  const std::string note = "Move the inlet one tile\n" + std::string(5000, 'x');
  ASSERT_TRUE(WriteProposalNoteDraft(*workspace, note).ok());
  EXPECT_EQ(ProposalNoteDraftPath(*workspace).parent_path(), root_);
  auto reloaded = LoadProposalWorkspace(root_);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  auto read = ReadProposalNoteDraft(*reloaded);
  ASSERT_TRUE(read.ok());
  EXPECT_EQ(*read, note);
  // The note draft is not a draft-project change.
  auto exported = ExportProposalFeedback(*reloaded, note);
  ASSERT_TRUE(exported.ok()) << exported.status();
  std::ifstream stream(*exported);
  EXPECT_TRUE(json::parse(stream)["changed_files"].empty());
  ASSERT_TRUE(WriteProposalNoteDraft(*workspace, "").ok());
  EXPECT_FALSE(fs::exists(ProposalNoteDraftPath(*workspace)));
}

TEST_F(ProposalWorkspaceTest, NoteDraftRefusesSymlink) {
  auto workspace = LoadProposalWorkspace(root_);
  ASSERT_TRUE(workspace.ok());
  fs::create_symlink(root_ / "baseline.rom", ProposalNoteDraftPath(*workspace));
  EXPECT_FALSE(ReadProposalNoteDraft(*workspace).ok());
  EXPECT_FALSE(WriteProposalNoteDraft(*workspace, "note").ok());
  EXPECT_EQ(Hash("baseline.rom"),
            packet_["baseline_rom_sha256"].get<std::string>());
}

TEST_F(ProposalWorkspaceTest, RecognizesOnlyProposalDraftProjects) {
  EXPECT_TRUE(
      IsProposalDraftProject((root_ / "Draft.yazeproj/project.yaze").string()));
  EXPECT_FALSE(IsProposalDraftProject(""));
  fs::create_directories(root_ / "Other.yazeproj");
  Write("Other.yazeproj/project.yaze", "[files]\nrom_filename=rom\n");
  EXPECT_FALSE(
      IsProposalDraftProject((root_ / "Other.yazeproj/project.yaze").string()));
  // A normal project with no proposal.json two folders up.
  EXPECT_FALSE(IsProposalDraftProject(
      (root_ / "baseline-files/source/project.yaze").string()));
}

TEST_F(ProposalWorkspaceTest,
       ExportProposalFeedbackSeparatesEphemeralRuntimeFiles) {
  EXPECT_TRUE(IsEphemeralProposalRuntimeFile(".rom-editor.lock"));
  EXPECT_TRUE(IsEphemeralProposalRuntimeFile(".yaze-message-source-sync.lock"));
  EXPECT_TRUE(IsEphemeralProposalRuntimeFile("manifest.json"));
  EXPECT_TRUE(IsEphemeralProposalRuntimeFile("project.yaze.native-save.json"));
  EXPECT_TRUE(
      IsEphemeralProposalRuntimeFile("backups/rom_backup_1795730938.sfc"));
  EXPECT_FALSE(IsEphemeralProposalRuntimeFile("rom"));
  EXPECT_FALSE(IsEphemeralProposalRuntimeFile("project.yaze"));
  EXPECT_FALSE(IsEphemeralProposalRuntimeFile("source/sheet.bin"));
  EXPECT_FALSE(IsEphemeralProposalRuntimeFile("source/manifest.json"));

  auto workspace = LoadProposalWorkspace(root_);
  ASSERT_TRUE(workspace.ok()) << workspace.status();

  // Opening and closing in the editor creates/updates ephemeral runtime state.
  Write("Draft.yazeproj/.rom-editor.lock", "{\"pid\":123}");
  Write("Draft.yazeproj/.yaze-message-source-sync.lock", "lock");
  Write("Draft.yazeproj/manifest.json", "{\"version\":1}");
  Write("Draft.yazeproj/project.yaze.native-save.json", "{\"gen\":1}");
  fs::create_directories(root_ / "Draft.yazeproj/backups");
  Write("Draft.yazeproj/backups/rom_backup_1.sfc", "backup");

  auto clean_export = ExportProposalFeedback(*workspace, "");
  ASSERT_TRUE(clean_export.ok()) << clean_export.status();
  {
    std::ifstream stream(*clean_export);
    const auto feedback = json::parse(stream);
    EXPECT_TRUE(feedback["changed_files"].empty());
    EXPECT_EQ(feedback["ephemeral_changed_files"].size(), 5u);
  }

  // Real edits to rom, project.yaze, and source stay in changed_files.
  Write("Draft.yazeproj/rom", std::string(0x8000, 'E'));
  Write("Draft.yazeproj/project.yaze",
        "[files]\nrom_filename=rom\n[workspace_settings]\nfont_global_scale=1."
        "25\n");
  Write("Draft.yazeproj/source/sheet.bin", "edited source");

  auto edited_export = ExportProposalFeedback(*workspace, "Real edits");
  ASSERT_TRUE(edited_export.ok()) << edited_export.status();
  {
    std::ifstream stream(*edited_export);
    const auto feedback = json::parse(stream);
    EXPECT_EQ(feedback["changed_files"].size(), 3u);
    EXPECT_EQ(feedback["ephemeral_changed_files"].size(), 5u);
  }
}

}  // namespace
}  // namespace yaze::core
#endif
