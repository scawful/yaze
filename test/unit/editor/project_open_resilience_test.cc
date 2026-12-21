#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/session_coordinator.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "cli/handlers/rom/project_bundle_verify_commands.h"
#include "cli/handlers/rom/project_commands.h"
#include "core/features.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/project_workspace.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "imgui/imgui.h"
#include "oracle_rom_fixture.h"
#include "rom/rom.h"
#include "test_utils/scoped_env.h"
#include "testing.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/json.h"
#include "util/rom_hash.h"

namespace yaze::editor {

class ProjectOpenResilienceTestPeer {
 public:
  static void MarkSheetModified(GraphicsEditor* editor, uint16_t sheet_id) {
    gfx::Arena::Get().set_gfx_sheets_owner(editor->game_data());
    editor->state_.MarkSheetModified(sheet_id);
  }

  static absl::Status PaintPixel(GraphicsEditor* editor, uint8_t value,
                                 uint16_t sheet_id) {
    auto& state = editor->state_;
    const auto pixels = state.game_data->sheet_store.Sheet(sheet_id);
    std::vector<uint8_t> before(pixels.begin(), pixels.end());
    auto after = before;
    after[0] = value;
    auto status = CommitSheetPixels(state, sheet_id, after);
    if (!status.ok()) {
      return status;
    }
    editor->undo_manager_.Push(std::make_unique<GraphicsPixelEditAction>(
        &state, MakeSheetPixelDiff(sheet_id, before, after),
        "Resilience source pixel"));
    return absl::OkStatus();
  }

  static absl::Status RenameResourceLabel(OverworldEditor* editor,
                                          const std::string& type, int id,
                                          const std::string& label) {
    return editor->RenameProjectResourceLabelWithUndo(type, id, label);
  }
};

namespace {

namespace fs = std::filesystem;
using ::testing::HasSubstr;

class ScopedImGuiContext {
 public:
  ScopedImGuiContext() {
    ctx_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 800);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }
  ~ScopedImGuiContext() {
    if (ctx_ != nullptr) {
      ImGui::DestroyContext(ctx_);
    }
  }

 private:
  ImGuiContext* ctx_ = nullptr;
};

std::string ReadText(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  EXPECT_TRUE(input.is_open()) << path;
  return std::string(std::istreambuf_iterator<char>(input), {});
}

void WriteText(const fs::path& path, const std::string& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(output.is_open()) << path;
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  ASSERT_TRUE(output.good()) << path;
}

void WriteBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
  WriteText(path, std::string(bytes.begin(), bytes.end()));
}

std::vector<std::string> SplitLines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream iss(text);
  std::string line;
  while (std::getline(iss, line)) {
    lines.push_back(line);
  }
  return lines;
}

class ProjectOpenResilienceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // A native-save backup sibling appends ".yaze-backup-" and 32 hex
    // digits. That exceeds MAX_PATH when this root uses a long stem.
    const fs::path raw_root = yaze::test::UniqueTempPath("por");
    ASSERT_TRUE(fs::create_directories(raw_root));
    root_ = fs::canonical(raw_root);

    app_data_env_.Set((root_ / "appdata").string());
    proposal_env_.Set((root_ / "proposals").string());
    sandbox_env_.Set((root_ / "sandboxes").string());

    saved_flags_ = core::FeatureFlags::get();
    ResetManager();
  }

  void TearDown() override {
    manager_.reset();
    core::FeatureFlags::get() = saved_flags_;
    gfx::Arena::Get().ClearTextureQueue();
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  void ResetManager() {
    manager_.reset();
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager_->user_settings().prefs().backup_before_save = false;
  }

  struct SyntheticBundle {
    fs::path bundle_dir;
    fs::path project_path;
    fs::path rom_path;
    fs::path manifest_path;
    fs::path spec_path;
    util::RomIdentityHashes rom_hashes;
    std::string spec_sha1;
  };

  SyntheticBundle CreateSourceBundle(
      const std::string& name, const std::string& expected_hash_override,
      bool adopt_hash_on_open, const std::string& spec_sha1_override = "") {
    SyntheticBundle out;
    out.bundle_dir = root_ / (name + ".yazeproj");
    out.project_path = out.bundle_dir / "project.yaze";
    out.rom_path = out.bundle_dir / "rom";
    out.manifest_path = out.bundle_dir / "manifest.json";
    const fs::path graphics = out.bundle_dir / "Data" / "graphics";
    fs::create_directories(graphics);
    fs::create_directories(out.bundle_dir / "backups");

    auto fixture = test::BuildGfxSheetTestRom();
    fixture.bytes[0x7FD9] = 1;
    const std::string title = "RESILIENCE SYNTHETIC";
    std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
    WriteBytes(out.rom_path, fixture.bytes);
    out.rom_hashes = util::ComputeRomIdentityHashes(fixture.bytes.data(),
                                                    fixture.bytes.size());

    WriteText(out.bundle_dir / "backups" / "rom_backup_1.sfc", "backup");

    Json spec = {{"schema_version", 2},
                 {"start", "0x40D000"},
                 {"capacity", "0x3000"},
                 {"encoding", "lz2"},
                 {"sheets", Json::array()}};
    const std::vector<uint8_t> pixels(4096, 2);
    for (int id : {0xDF, 0xFE}) {
      const std::string txt_name = std::to_string(id) + ".txt";
      WriteText(graphics / txt_name, core::GfxSheetSource::EncodeText(pixels));
      spec["sheets"].push_back(
          {{"global_sheet", id},
           {"source", txt_name},
           {"decoded_sha256", core::GfxSheetSource::DecodedSha256(pixels)},
           {"why", "Project open resilience fixture"}});
    }
    const fs::path spec_file = graphics / "source_sprite_sheets.json";
    WriteText(spec_file, spec.dump(2) + "\n");
    std::error_code canonical_ec;
    out.spec_path = fs::canonical(spec_file, canonical_ec);
    EXPECT_FALSE(canonical_ec) << spec_file << " " << canonical_ec.message();
    out.spec_sha1 = core::GfxSheetSource::SpecSha1(ReadText(out.spec_path));

    const std::string effective_hash = expected_hash_override.empty()
                                           ? out.rom_hashes.crc32
                                           : expected_hash_override;
    const std::string effective_spec_sha1 =
        spec_sha1_override.empty() ? out.spec_sha1 : spec_sha1_override;

    WriteText(out.manifest_path,
              absl::StrFormat(
                  "{\n  \"name\": \"%s\",\n  \"romChecksum\": \"%s\"\n}\n",
                  name, std::string(40, '1')));

    WriteText(out.project_path,
              absl::StrFormat(
                  "# yaze Project File\n"
                  "# Last Modified: 2026-11-16 13:24:06\n"
                  "\n"
                  "[project]\n"
                  "name=%s\n"
                  "last_modified=2026-11-16 13:24:06\n"
                  "project_id=resilience_%s\n"
                  "\n"
                  "[files]\n"
                  "rom_filename=rom\n"
                  "rom_backup_folder=backups\n"
                  "code_folder=.\n"
                  "\n"
                  "[rom]\n"
                  "role=dev\n"
                  "expected_hash=%s\n"
                  "write_policy=block\n"
                  "adopt_hash_on_open=%s\n"
                  "\n"
                  "[graphics_sheets]\n"
                  "source_spec=Data/graphics/source_sprite_sheets.json\n"
                  "source_spec_sha1=%s\n"
                  "# scawful 2026-09-25: gfx 0x7B/0x7C must stay empty.\n"
                  "reserved_sheets=0x7B,0x7C\n",
                  name, name, effective_hash,
                  adopt_hash_on_open ? "true" : "false", effective_spec_sha1));
    return out;
  }

  ScopedImGuiContext imgui_;
  test::ScopedEnvVar app_data_env_ =
      test::ScopedEnvVar::Preserve(project::kAppDataDirEnv);
  test::ScopedEnvVar proposal_env_ =
      test::ScopedEnvVar::Preserve(project::kProposalRootEnv);
  test::ScopedEnvVar sandbox_env_ =
      test::ScopedEnvVar::Preserve(project::kSandboxRootEnv);
  core::FeatureFlags::Flags saved_flags_;
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
  fs::path root_;
};

TEST_F(ProjectOpenResilienceTest,
       StaleExpectedHashWithAdoptOffStagesAttentionThenAdoptsAndOpens) {
  auto b = CreateSourceBundle("StaleHash", "deadbeef",
                              /*adopt_hash_on_open=*/false);
  const std::string before_yaze = ReadText(b.project_path);

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));

  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  EXPECT_TRUE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectNeedsAttention));

  const auto& att = *manager_->pending_project_open_attention();
  EXPECT_EQ(att.kind,
            EditorManager::ProjectOpenAttention::Kind::kRomIdentityMismatch);
  EXPECT_EQ(att.rom_mismatch.expected_hash, "deadbeef");
  EXPECT_EQ(att.rom_mismatch.loaded_hash, b.rom_hashes.crc32);
  EXPECT_NE(att.rom_mismatch.rom_mtime, "unknown");
  EXPECT_THAT(att.rom_mismatch.newest_backup, HasSubstr("rom_backup_1.sfc ("));
  EXPECT_TRUE(att.can_adopt);
  EXPECT_EQ(att.adopt_rom_hash, b.rom_hashes.crc32);

  // Project file was not touched before user confirmation.
  EXPECT_EQ(ReadText(b.project_path), before_yaze);

  ASSERT_OK(manager_->AdoptPendingProjectOpenAttention());

  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_FALSE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectNeedsAttention));
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            b.rom_hashes.crc32);

  // Verify ONLY expected_hash changed in project.yaze, preserving comments and
  // last_modified timestamps verbatim.
  const auto before_lines = SplitLines(before_yaze);
  const auto after_lines = SplitLines(ReadText(b.project_path));
  ASSERT_EQ(before_lines.size(), after_lines.size());
  int diff_count = 0;
  for (size_t i = 0; i < before_lines.size(); ++i) {
    if (before_lines[i] != after_lines[i]) {
      ++diff_count;
      EXPECT_EQ(before_lines[i], "expected_hash=deadbeef");
      EXPECT_EQ(after_lines[i], "expected_hash=" + b.rom_hashes.crc32);
    }
  }
  EXPECT_EQ(diff_count, 1);

  // Bundle manifest romChecksum was also synced to the ROM SHA-1.
  const auto manifest_json = Json::parse(ReadText(b.manifest_path));
  EXPECT_EQ(manifest_json.at("romChecksum"), b.rom_hashes.sha1);
}

TEST_F(ProjectOpenResilienceTest,
       CancelAttentionLeavesClosedWithToastAndStatusBarReason) {
  auto b = CreateSourceBundle("CancelHash", "00000000",
                              /*adopt_hash_on_open=*/false);
  const std::string before_yaze = ReadText(b.project_path);

  ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));
  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);

  manager_->CancelPendingProjectOpenAttention();

  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_FALSE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectNeedsAttention));
  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  EXPECT_EQ(ReadText(b.project_path), before_yaze);

  EXPECT_TRUE(manager_->status_bar()->has_notification_for_test());
  EXPECT_THAT(manager_->status_bar()->notification_for_test(),
              HasSubstr("expected_hash=00000000"));
  ASSERT_FALSE(manager_->toast_manager()->GetHistory().empty());
  EXPECT_THAT(manager_->toast_manager()->GetHistory().front().message,
              HasSubstr("expected_hash=00000000"));
}

TEST_F(ProjectOpenResilienceTest, AdoptedHashAdmitsPageTile16OnFirstOpen) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.AddPageTile16();
  fixture.Seal();
  const auto sha1 =
      util::ComputeRomIdentityHashes(fixture.bytes.data(), fixture.bytes.size())
          .sha1;

  for (bool opted_in : {false, true}) {
    SCOPED_TRACE(opted_in);
    const auto folder = root_ / (opted_in ? "enabled" : "disabled");
    ASSERT_TRUE(fs::create_directories(folder));
    const auto descriptor = folder / "project.yaze";
    WriteBytes(folder / "native.sfc", fixture.bytes);
    WriteText(
        descriptor,
        absl::StrFormat(
            "[project]\nname=Native\nproject_id=page16_%d\n\n"
            "[files]\nrom_filename=native.sfc\n\n"
            "[rom]\nrole=dev\nexpected_hash=%s\nadopt_hash_on_open=true\n\n"
            "[feature_flags]\nexperimental_page_tile16=%s\n",
            static_cast<int>(opted_in), std::string(40, '2'),
            opted_in ? "true" : "false"));

    ASSERT_OK(manager_->OpenRomOrProject(descriptor.string()));
    ASSERT_NE(manager_->GetCurrentRom(), nullptr);
    EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash, sha1);
    EXPECT_EQ(manager_->GetCurrentRom()->experimental_page_tile16(), opted_in);
    ResetManager();
  }
}

TEST_F(ProjectOpenResilienceTest,
       AdoptHashOnOpenTrueAndNonInteractiveOpenStayUnchanged) {
  auto auto_bundle = CreateSourceBundle("AutoAdopt", std::string(40, '2'),
                                        /*adopt_hash_on_open=*/true);
  ASSERT_OK(manager_->OpenRomOrProject(auto_bundle.project_path.string()));
  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_FALSE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectNeedsAttention));
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            auto_bundle.rom_hashes.sha1);

  ResetManager();
  auto manual_bundle = CreateSourceBundle("ManualControl", "deadbeef",
                                          /*adopt_hash_on_open=*/false);
  const std::string before_yaze = ReadText(manual_bundle.project_path);
  const auto response = Json::parse(manager_->ExecuteEditorControl(
      Json({{"command", "project.open"},
            {"path", manual_bundle.project_path.string()}})
          .dump()));
  EXPECT_EQ(response.at("status"), "error");
  EXPECT_EQ(response.at("http_status"), 422);
  EXPECT_THAT(response.at("error").get<std::string>(),
              HasSubstr("expected_hash=deadbeef"));
  EXPECT_THAT(response.at("error").get<std::string>(),
              HasSubstr("loaded_hash=" + manual_bundle.rom_hashes.crc32));
  EXPECT_THAT(response.at("error").get<std::string>(), HasSubstr("rom_mtime="));
  EXPECT_THAT(response.at("error").get<std::string>(),
              HasSubstr("newest_backup=rom_backup_1.sfc ("));
  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_EQ(ReadText(manual_bundle.project_path), before_yaze);
}

TEST_F(ProjectOpenResilienceTest,
       StaleSpecSha1WithValidSpecAdoptsOnlyThatKeyAndOpens) {
  const std::string stale_sha1(40, '0');
  auto b = CreateSourceBundle("StaleSpec", /*expected_hash_override=*/"",
                              /*adopt_hash_on_open=*/false, stale_sha1);
  const std::string before_yaze = ReadText(b.project_path);

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));

  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  EXPECT_TRUE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectNeedsAttention));

  const auto& att = *manager_->pending_project_open_attention();
  EXPECT_EQ(
      att.kind,
      EditorManager::ProjectOpenAttention::Kind::kGraphicsSpecSha1Mismatch);
  EXPECT_EQ(att.spec_mismatch.recorded_sha1, stale_sha1);
  EXPECT_EQ(att.spec_mismatch.on_disk_sha1, b.spec_sha1);
  EXPECT_EQ(att.spec_mismatch.spec_path, b.spec_path.string());
  EXPECT_TRUE(att.spec_mismatch.spec_valid);
  EXPECT_TRUE(att.can_adopt);
  EXPECT_EQ(ReadText(b.project_path), before_yaze);

  ASSERT_OK(manager_->AdoptPendingProjectOpenAttention());

  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* gfx = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(gfx, nullptr);
  EXPECT_EQ(gfx->game_data()->sheet_store.Sheet(0xFE)[0], 2);

  // Verify ONLY source_spec_sha1 changed in project.yaze.
  const auto before_lines = SplitLines(before_yaze);
  const auto after_lines = SplitLines(ReadText(b.project_path));
  ASSERT_EQ(before_lines.size(), after_lines.size());
  int diff_count = 0;
  for (size_t i = 0; i < before_lines.size(); ++i) {
    if (before_lines[i] != after_lines[i]) {
      ++diff_count;
      EXPECT_EQ(before_lines[i], "source_spec_sha1=" + stale_sha1);
      EXPECT_EQ(after_lines[i], "source_spec_sha1=" + b.spec_sha1);
    }
  }
  EXPECT_EQ(diff_count, 1);
}

TEST_F(ProjectOpenResilienceTest,
       StaleSpecSha1RefusesInvalidSpecMalformedJsonAndOpenSourceDraft) {
  // 1. Corrupted decoded_sha256 in the on-disk spec -> refused before Adopt.
  {
    const std::string stale_sha1(40, '0');
    auto b = CreateSourceBundle("BadSpecDigest", "", false, stale_sha1);
    auto spec_json = Json::parse(ReadText(b.spec_path));
    spec_json["sheets"][0]["decoded_sha256"] = std::string(64, 'f');
    WriteText(b.spec_path, spec_json.dump(2) + "\n");
    const std::string before_yaze = ReadText(b.project_path);

    ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));
    ASSERT_TRUE(manager_->has_pending_project_open_attention());
    const auto& att = *manager_->pending_project_open_attention();
    EXPECT_FALSE(att.spec_mismatch.spec_valid);
    EXPECT_FALSE(att.can_adopt);
    EXPECT_FALSE(att.adopt_disabled_reason.empty());

    EXPECT_EQ(manager_->AdoptPendingProjectOpenAttention().code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(ReadText(b.project_path), before_yaze);
    manager_->CancelPendingProjectOpenAttention();
    EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  }

  // 2. Malformed JSON spec on disk -> refused cleanly.
  {
    ResetManager();
    const std::string stale_sha1(40, '0');
    auto b = CreateSourceBundle("MalformedSpec", "", false, stale_sha1);
    WriteText(b.spec_path, "{invalid json");
    const std::string before_yaze = ReadText(b.project_path);

    ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));
    ASSERT_TRUE(manager_->has_pending_project_open_attention());
    EXPECT_FALSE(manager_->pending_project_open_attention()->can_adopt);
    EXPECT_FALSE(manager_->pending_project_open_attention()
                     ->adopt_disabled_reason.empty());
    EXPECT_EQ(manager_->AdoptPendingProjectOpenAttention().code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(ReadText(b.project_path), before_yaze);
    manager_->CancelPendingProjectOpenAttention();
  }

  // 3. Another open session on the same spec holds an unsaved source draft ->
  //    adopting spec SHA-1 is refused so draft edits aren't orphaned.
  {
    ResetManager();
    auto session_a = CreateSourceBundle("SharedSpecA", "", false);
    ASSERT_OK(manager_->OpenRomOrProject(session_a.project_path.string()));
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
    auto* gfx_a = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
    ASSERT_NE(gfx_a, nullptr);

    // Open a second clean project session so MaybeGuardPendingSessionAction
    // does not prompt on the active session when opening peer_proj.
    const fs::path plain_rom = root_ / "plain_clean.sfc";
    WriteBytes(plain_rom, test::BuildGfxSheetTestRom().bytes);
    const fs::path plain_proj = root_ / "PlainClean.yaze";
    WriteText(plain_proj,
              "[project]\nname=PlainClean\nproject_id=plain_clean_1\n\n"
              "[files]\nrom_filename=plain_clean.sfc\n\n[rom]\nrole=dev\n");
    ASSERT_OK(manager_->OpenRomOrProject(plain_proj.string()));
    ASSERT_EQ(manager_->GetActiveSessionCount(), 2u);

    ProjectOpenResilienceTestPeer::MarkSheetModified(gfx_a, 0xFE);
    ASSERT_TRUE(gfx_a->HasPendingSourceChanges());

    const fs::path peer_dir = root_ / "peer_dir";
    ASSERT_TRUE(fs::create_directories(peer_dir));
    const fs::path peer_rom = peer_dir / "peer_rom.sfc";
    fs::copy_file(session_a.rom_path, peer_rom,
                  fs::copy_options::overwrite_existing);
    const fs::path peer_proj = peer_dir / "peer_stale_spec.yaze";
    std::string peer_text = ReadText(session_a.project_path);
    const auto rom_pos = peer_text.find("rom_filename=rom");
    ASSERT_NE(rom_pos, std::string::npos);
    peer_text.replace(rom_pos, std::string("rom_filename=rom").size(),
                      "rom_filename=peer_rom.sfc");
    const auto code_pos = peer_text.find("code_folder=.");
    ASSERT_NE(code_pos, std::string::npos);
    peer_text.replace(code_pos, std::string("code_folder=.").size(),
                      "code_folder=" + session_a.bundle_dir.string());
    peer_text.replace(peer_text.find(session_a.spec_sha1),
                      session_a.spec_sha1.size(), std::string(40, '0'));
    WriteText(peer_proj, peer_text);
    const std::string before_peer = ReadText(peer_proj);

    ASSERT_OK(manager_->OpenRomOrProject(peer_proj.string()));
    ASSERT_TRUE(manager_->has_pending_project_open_attention());
    const auto& att = *manager_->pending_project_open_attention();
    EXPECT_FALSE(att.can_adopt);
    EXPECT_THAT(att.adopt_disabled_reason,
                HasSubstr("unsaved graphics source draft"));
    EXPECT_EQ(manager_->AdoptPendingProjectOpenAttention().code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(ReadText(peer_proj), before_peer);
    manager_->CancelPendingProjectOpenAttention();
  }
}

TEST_F(
    ProjectOpenResilienceTest,
    DescriptorSaveGuardRefusesExternalOverwriteAndHandlesReloadOverwriteCancel) {
  // 1. Non-source project: YazeProject::Save and SaveProject refuse external
  //    on-disk edits, support Cancel / Overwrite anyway (confirm) / Reload.
  {
    const fs::path plain_rom = root_ / "plain.sfc";
    auto fixture = test::BuildGfxSheetTestRom();
    WriteBytes(plain_rom, fixture.bytes);
    const fs::path proj_path = root_ / "PlainGuard.yaze";
    WriteText(proj_path,
              "[project]\n"
              "name=PlainGuard\n"
              "project_id=plain_guard_1\n\n"
              "[files]\n"
              "rom_filename=plain.sfc\n\n"
              "[rom]\n"
              "role=dev\n");

    // Direct YazeProject::Save guard.
    project::YazeProject direct;
    ASSERT_OK(direct.Open(proj_path.string()));
    const std::string external_direct =
        ReadText(proj_path) + "\n# external agent edit\n[notes]\ntag=keep\n";
    WriteText(proj_path, external_direct);
    direct.metadata.description = "stale memory write";
    EXPECT_EQ(direct.Save().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(ReadText(proj_path), external_direct);

    // Direct YazeProject::Save guard must also fail closed on external deletion
    // instead of silently recreating the deleted descriptor.
    {
      const fs::path deleted_proj = root_ / "DeletedGuard.yaze";
      WriteText(deleted_proj,
                "[project]\n"
                "name=DeletedGuard\n"
                "project_id=deleted_guard_1\n\n"
                "[files]\n"
                "rom_filename=plain.sfc\n\n"
                "[rom]\n"
                "role=dev\n");
      project::YazeProject direct_deleted;
      ASSERT_OK(direct_deleted.Open(deleted_proj.string()));
      ASSERT_TRUE(fs::remove(deleted_proj));
      direct_deleted.metadata.description = "write after external delete";
      EXPECT_EQ(direct_deleted.Save().code(),
                absl::StatusCode::kFailedPrecondition);
      EXPECT_FALSE(fs::exists(deleted_proj));
    }

    // EditorManager::SaveProject guard + modal actions.
    WriteText(proj_path,
              "[project]\n"
              "name=PlainGuard\n"
              "project_id=plain_guard_1\n\n"
              "[files]\n"
              "rom_filename=plain.sfc\n\n"
              "[rom]\n"
              "role=dev\n");
    ASSERT_OK(manager_->OpenRomOrProject(proj_path.string()));

    const std::string external_text =
        "[project]\n"
        "name=ExternalRenamed\n"
        "project_id=plain_guard_1\n\n"
        "[files]\n"
        "rom_filename=plain.sfc\n\n"
        "[rom]\n"
        "role=dev\n"
        "# external marker\n";
    WriteText(proj_path, external_text);

    // SaveProject must refuse and open kProjectDescriptorChanged without
    // touching disk.
    EXPECT_EQ(manager_->SaveProject().code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(ReadText(proj_path), external_text);
    ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_TRUE(manager_->popup_manager()->IsVisible(
        PopupID::kProjectDescriptorChanged));

    // Cancel keeps disk untouched and records status bar + toast notification.
    manager_->CancelDescriptorConflict();
    EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_FALSE(manager_->popup_manager()->IsVisible(
        PopupID::kProjectDescriptorChanged));
    EXPECT_EQ(ReadText(proj_path), external_text);
    EXPECT_TRUE(manager_->status_bar()->has_notification_for_test());
    EXPECT_THAT(manager_->status_bar()->notification_for_test(),
                HasSubstr("project.yaze changed on disk"));

    // Dirty ROM blocks Reload project; SaveProject stages conflict with
    // can_reload == false.
    ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x200, 0x55));
    EXPECT_EQ(manager_->SaveProject().code(),
              absl::StatusCode::kFailedPrecondition);
    ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_FALSE(manager_->pending_descriptor_save_conflict()->can_reload);
    EXPECT_FALSE(manager_->pending_descriptor_save_conflict()
                     ->reload_disabled_reason.empty());
    EXPECT_EQ(manager_->ReloadProjectAfterDescriptorConflict().code(),
              absl::StatusCode::kFailedPrecondition);

    // Two-step overwrite confirm: Confirm fails before Request, succeeds after.
    EXPECT_EQ(manager_->ConfirmOverwriteDescriptorConflict().code(),
              absl::StatusCode::kFailedPrecondition);
    manager_->RequestOverwriteDescriptorConflict();
    ASSERT_TRUE(
        manager_->pending_descriptor_save_conflict()->confirming_overwrite);
    manager_->GetCurrentProject()->metadata.description = "confirmed overwrite";
    ASSERT_OK(manager_->ConfirmOverwriteDescriptorConflict());
    EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_THAT(ReadText(proj_path),
                HasSubstr("description=confirmed overwrite"));

    // Clear dirty ROM bit via SaveRom? Easier: reopen fresh on clean session
    // to test ReloadProjectAfterDescriptorConflict when clean!
    manager_->CancelDescriptorConflict();
  }

  // 2. Clean GfxSheetSource lazy project: SaveProject refuses external
  //    edit and ReloadProjectAfterDescriptorConflict loads the new disk state!
  {
    ResetManager();
    auto b = CreateSourceBundle("LazyReload", "", false);
    ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));

    std::string updated_disk = ReadText(b.project_path);
    const auto name_pos = updated_disk.find("name=LazyReload");
    ASSERT_NE(name_pos, std::string::npos);
    updated_disk.replace(name_pos, std::string("name=LazyReload").size(),
                         "name=DiskUpdatedName");
    WriteText(b.project_path, updated_disk);

    // Even in lazy mode before GraphicsEditor materializes, SaveProject must
    // NOT re-read updated_disk and overwrite it!
    EXPECT_EQ(manager_->SaveProject().code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(ReadText(b.project_path), updated_disk);
    ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_TRUE(manager_->pending_descriptor_save_conflict()->can_reload);

    ASSERT_OK(manager_->ReloadProjectAfterDescriptorConflict());
    EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_EQ(manager_->GetCurrentProject()->name, "DiskUpdatedName");
  }

  // 3. Pending graphics source draft keeps existing project.cc guard behavior
  //    ("Project descriptor changed on disk; source draft retained").
  {
    ResetManager();
    auto b = CreateSourceBundle("SourceDraftGuard", "", false);
    ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
    auto* gfx = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
    ASSERT_NE(gfx, nullptr);
    ASSERT_OK(ProjectOpenResilienceTestPeer::PaintPixel(gfx, 6, 0xFE));

    const std::string external_disk =
        ReadText(b.project_path) + "\n# external source-draft guard\n";
    WriteText(b.project_path, external_disk);

    const absl::Status status = manager_->SaveProject();
    EXPECT_FALSE(status.ok());
    EXPECT_THAT(
        std::string(status.message()),
        HasSubstr("Project descriptor changed on disk; source draft retained"));
    EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
    EXPECT_FALSE(manager_->popup_manager()->IsVisible(
        PopupID::kProjectDescriptorChanged));
    EXPECT_EQ(ReadText(b.project_path), external_disk);
  }
}

TEST_F(ProjectOpenResilienceTest,
       CliParityHandlersReportMismatchFieldsWithoutModifyingProject) {
  const std::string stale_sha1(40, '0');
  auto b = CreateSourceBundle("CliParity", "deadbeef",
                              /*adopt_hash_on_open=*/false, stale_sha1);
  const std::string before_yaze = ReadText(b.project_path);

  project::YazeProject proj;
  ASSERT_OK(proj.Open(b.project_path.string()));
  Rom rom;
  ASSERT_OK(rom.LoadFromFile(b.rom_path.string()));

  const auto layout_status = core::ResolveGfxSheetLayout(rom, proj).status();
  ASSERT_FALSE(layout_status.ok());
  EXPECT_THAT(std::string(layout_status.message()),
              HasSubstr("expected_hash=deadbeef"));
  EXPECT_THAT(std::string(layout_status.message()),
              HasSubstr("loaded_hash=" + b.rom_hashes.crc32));
  EXPECT_THAT(std::string(layout_status.message()), HasSubstr("rom_mtime="));
  EXPECT_THAT(std::string(layout_status.message()),
              HasSubstr("newest_backup=rom_backup_1.sfc ("));

  const auto source_status = core::GfxSheetSource::Load(proj).status();
  ASSERT_FALSE(source_status.ok());
  EXPECT_THAT(std::string(source_status.message()),
              HasSubstr("recorded_sha1=" + stale_sha1));
  EXPECT_THAT(std::string(source_status.message()),
              HasSubstr("on_disk_sha1=" + b.spec_sha1));
  EXPECT_THAT(std::string(source_status.message()),
              HasSubstr("spec_path=" + b.spec_path.string()));

  cli::handlers::ProjectBundleVerifyCommandHandler verify_handler;
  std::string out;
  const absl::Status verify_status =
      verify_handler.Run({"--project=" + b.project_path.string(),
                          "--check-rom-hash", "--format=json"},
                         nullptr, &out);
  EXPECT_FALSE(verify_status.ok());
  const auto doc = Json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  bool found = false;
  const auto& checks = doc.contains("Project Bundle Verify")
                           ? doc.at("Project Bundle Verify").at("checks")
                           : doc.at("checks");
  for (const auto& chk : checks) {
    if (chk.value("name", "") == "rom_hash_check" &&
        chk.value("status", "") == "fail") {
      found = true;
      EXPECT_THAT(chk.value("detail", ""), HasSubstr("rom_mtime="));
      EXPECT_THAT(chk.value("detail", ""),
                  HasSubstr("newest_backup=rom_backup_1.sfc ("));
    }
  }
  EXPECT_TRUE(found) << out;
  EXPECT_EQ(ReadText(b.project_path), before_yaze);
}

TEST_F(ProjectOpenResilienceTest,
       SingleKeyRomHashAdoptRefusesExternalDiskEditsAndStagesConflictModal) {
  auto b =
      CreateSourceBundle("SingleKeyGuard", "", /*adopt_hash_on_open=*/false);
  ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));

  std::string external_disk = ReadText(b.project_path);
  const auto name_pos = external_disk.find("name=SingleKeyGuard");
  ASSERT_NE(name_pos, std::string::npos);
  external_disk.replace(name_pos, std::string("name=SingleKeyGuard").size(),
                        "name=ExternalTextEdit");
  external_disk += "\n# external user note\n";
  WriteText(b.project_path, external_disk);

  // Settings "Use Current ROM Hash" / RecordProjectRomHash must refuse without
  // poisoning loaded_descriptor_bytes_, preserve external disk edits, and
  // stage the descriptor-changed modal.
  EXPECT_EQ(manager_->RecordProjectRomHash("cafebabe").code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReadText(b.project_path), external_disk);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            b.rom_hashes.crc32);
  ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_TRUE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectDescriptorChanged));

  // Cancel must keep the external edit intact and must NOT allow a subsequent
  // SaveProject() (Ctrl+S) to overwrite disk.
  manager_->CancelDescriptorConflict();
  EXPECT_EQ(ReadText(b.project_path), external_disk);
  EXPECT_EQ(manager_->SaveProject().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReadText(b.project_path), external_disk);
  ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
  manager_->CancelDescriptorConflict();

  // Explicit two-step Overwrite anyway on a non-source project after a refused
  // RecordProjectRomHash applies the pending hash adoption once confirmed.
  ResetManager();
  const fs::path plain_rom = root_ / "plain_adopt.sfc";
  auto fixture = test::BuildGfxSheetTestRom();
  WriteBytes(plain_rom, fixture.bytes);
  const fs::path plain_proj = root_ / "PlainAdopt.yaze";
  WriteText(plain_proj,
            "[project]\n"
            "name=PlainAdopt\n"
            "project_id=plain_adopt_1\n\n"
            "[files]\n"
            "rom_filename=plain_adopt.sfc\n\n"
            "[rom]\n"
            "role=dev\n"
            "expected_hash=11111111\n");
  ASSERT_OK(manager_->OpenRomOrProject(plain_proj.string()));
  const std::string plain_external =
      ReadText(plain_proj) + "# external comment\n";
  WriteText(plain_proj, plain_external);

  EXPECT_EQ(manager_->RecordProjectRomHash("cafebabe").code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
  manager_->RequestOverwriteDescriptorConflict();
  ASSERT_OK(manager_->ConfirmOverwriteDescriptorConflict());
  EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_THAT(ReadText(plain_proj), HasSubstr("expected_hash=cafebabe"));
}

TEST_F(ProjectOpenResilienceTest,
       DualProjectCopiesSyncBaselineAcrossLabelRenameAndDirectSessionSave) {
  const fs::path rom_path = root_ / "label_sync.sfc";
  auto fixture = test::BuildGfxSheetTestRom();
  WriteBytes(rom_path, fixture.bytes);
  const fs::path proj_path = root_ / "LabelSync.yaze";
  WriteText(proj_path,
            "[project]\n"
            "name=LabelSync\n"
            "project_id=label_sync_1\n\n"
            "[files]\n"
            "rom_filename=label_sync.sfc\n\n"
            "[rom]\n"
            "role=dev\n");

  // Case A: OverworldEditor::RenameProjectResourceLabelWithUndo followed by
  // EditorManager::SaveProject() must NOT trigger a false conflict modal and
  // must NOT overwrite the renamed label with stale in-memory state.
  ASSERT_OK(manager_->OpenRomOrProject(proj_path.string()));
  auto* overworld = manager_->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(overworld, nullptr);
  ASSERT_OK(ProjectOpenResilienceTestPeer::RenameResourceLabel(
      overworld, "overworld", 0, "Kalyxo"));
  EXPECT_THAT(ReadText(proj_path), HasSubstr("0=Kalyxo"));
  EXPECT_OK(manager_->SaveProject());
  EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_FALSE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectDescriptorChanged));
  EXPECT_THAT(ReadText(proj_path), HasSubstr("0=Kalyxo"));

  // Undo and Redo of the label rename must also keep both project copies
  // and their shared descriptor baseline in sync.
  ASSERT_OK(overworld->Undo());
  EXPECT_THAT(ReadText(proj_path), ::testing::Not(HasSubstr("0=Kalyxo")));
  EXPECT_OK(manager_->SaveProject());
  EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_THAT(ReadText(proj_path), ::testing::Not(HasSubstr("0=Kalyxo")));
  ASSERT_OK(overworld->Redo());
  EXPECT_THAT(ReadText(proj_path), HasSubstr("0=Kalyxo"));
  EXPECT_OK(manager_->SaveProject());
  EXPECT_FALSE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_THAT(ReadText(proj_path), HasSubstr("0=Kalyxo"));

  // Case B: Direct save on session->project_context (e.g. direct
  // RenameProjectResourceLabel call on the session copy) keeps
  // current_project_'s shared baseline in sync, while still detecting true
  // external edits afterward.
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  ASSERT_OK(RenameProjectResourceLabel(&*session->project_context, "overworld",
                                       1, "TailPond"));
  EXPECT_OK(manager_->GetCurrentProject()->CheckDescriptorUnchangedOnDisk());
  EXPECT_THAT(ReadText(proj_path), HasSubstr("1=TailPond"));

  const std::string external_after =
      ReadText(proj_path) + "\n# external after label rename\n";
  WriteText(proj_path, external_after);
  EXPECT_EQ(manager_->SaveProject().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_EQ(ReadText(proj_path), external_after);
}

TEST_F(ProjectOpenResilienceTest,
       DirtyProjectSettingsBlocksDescriptorConflictReload) {
  const fs::path rom_path = root_ / "dirty_settings.sfc";
  auto fixture = test::BuildGfxSheetTestRom();
  WriteBytes(rom_path, fixture.bytes);
  const fs::path proj_path = root_ / "DirtySettings.yaze";
  WriteText(proj_path,
            "[project]\n"
            "name=DirtySettings\n"
            "project_id=dirty_settings_1\n\n"
            "[files]\n"
            "rom_filename=dirty_settings.sfc\n\n"
            "[rom]\n"
            "role=dev\n");

  ASSERT_OK(manager_->OpenRomOrProject(proj_path.string()));
  // Simulate project settings edits on a clean ROM with no editor drafts.
  manager_->MarkCurrentProjectDirty();

  const std::string external_disk = ReadText(proj_path) + "\n# outside edit\n";
  WriteText(proj_path, external_disk);

  EXPECT_EQ(manager_->SaveProject().code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(manager_->has_pending_descriptor_save_conflict());
  EXPECT_FALSE(manager_->pending_descriptor_save_conflict()->can_reload);
  EXPECT_THAT(
      manager_->pending_descriptor_save_conflict()->reload_disabled_reason,
      HasSubstr("project-setting"));
  EXPECT_EQ(manager_->ReloadProjectAfterDescriptorConflict().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReadText(proj_path), external_disk);
}

TEST_F(ProjectOpenResilienceTest,
       OpenAttentionAdoptRefusesExternalDescriptorEditDuringModal) {
  auto b = CreateSourceBundle("ModalExternal", "deadbeef",
                              /*adopt_hash_on_open=*/false);
  ASSERT_OK(manager_->OpenRomOrProject(b.project_path.string()));
  ASSERT_TRUE(manager_->has_pending_project_open_attention());

  const std::string external_edit =
      ReadText(b.project_path) + "\n# edited while modal open\n";
  WriteText(b.project_path, external_edit);

  EXPECT_EQ(manager_->AdoptPendingProjectOpenAttention().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReadText(b.project_path), external_edit);
  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  manager_->CancelPendingProjectOpenAttention();
}

TEST_F(ProjectOpenResilienceTest,
       AdoptHashOnOpenAutoAdoptsValidSpecSha1WithoutModal) {
  const std::string stale_sha1(40, '0');
  auto b = CreateSourceBundle("AutoAdoptSpec", /*expected_hash_override=*/"",
                              /*adopt_hash_on_open=*/true, stale_sha1);
  ASSERT_TRUE(project::UpdateProjectDescriptorKey(
                  b.project_path, "rom", "expected_hash", b.rom_hashes.sha1)
                  .ok());
  const std::string before_yaze = ReadText(b.project_path);

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));

  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_FALSE(
      manager_->popup_manager()->IsVisible(PopupID::kProjectNeedsAttention));
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* gfx = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(gfx, nullptr);
  EXPECT_EQ(gfx->game_data()->sheet_store.Sheet(0xFE)[0], 2);

  const auto before_lines = SplitLines(before_yaze);
  const auto after_lines = SplitLines(ReadText(b.project_path));
  ASSERT_EQ(before_lines.size(), after_lines.size());
  int diff_count = 0;
  for (size_t i = 0; i < before_lines.size(); ++i) {
    if (before_lines[i] != after_lines[i]) {
      ++diff_count;
      EXPECT_EQ(before_lines[i], "source_spec_sha1=" + stale_sha1);
      EXPECT_EQ(after_lines[i], "source_spec_sha1=" + b.spec_sha1);
    }
  }
  EXPECT_EQ(diff_count, 1);
}

TEST_F(ProjectOpenResilienceTest,
       AdoptHashOnOpenStillBlocksInvalidGraphicsSpec) {
  const std::string stale_sha1(40, '0');
  auto b = CreateSourceBundle("AutoAdoptBadSpec", /*expected_hash_override=*/"",
                              /*adopt_hash_on_open=*/true, stale_sha1);
  ASSERT_TRUE(project::UpdateProjectDescriptorKey(
                  b.project_path, "rom", "expected_hash", b.rom_hashes.sha1)
                  .ok());
  WriteText(b.spec_path, "{broken json");
  const std::string before_yaze = ReadText(b.project_path);

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));

  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  const auto& att = *manager_->pending_project_open_attention();
  EXPECT_EQ(
      att.kind,
      EditorManager::ProjectOpenAttention::Kind::kGraphicsSpecSha1Mismatch);
  EXPECT_FALSE(att.spec_mismatch.spec_valid);
  EXPECT_FALSE(att.can_adopt);
  EXPECT_EQ(ReadText(b.project_path), before_yaze);
  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  manager_->CancelPendingProjectOpenAttention();
}

TEST_F(ProjectOpenResilienceTest,
       ReloadProjectRomAdoptsHashAndPollDetectsExternalRomUpdate) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  const std::string title = "RELOAD POLL SYNTH";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  const auto initial_hashes = util::ComputeRomIdentityHashes(
      fixture.bytes.data(), fixture.bytes.size());

  auto b = CreateSourceBundle("ReloadPoll", initial_hashes.sha1,
                              /*adopt_hash_on_open=*/true);
  WriteBytes(b.rom_path, fixture.bytes);
  // Reset project.yaze expected_hash and manifest.json to match initial bytes.
  ASSERT_TRUE(project::UpdateProjectDescriptorKey(
                  b.project_path, "rom", "expected_hash", initial_hashes.sha1)
                  .ok());

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));
  ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());

  // Mutate a free byte externally and advance mtime cleanly.
  std::vector<uint8_t> updated_bytes = fixture.bytes;
  updated_bytes[0x1234] ^= 0x5A;
  const auto updated_hashes = util::ComputeRomIdentityHashes(
      updated_bytes.data(), updated_bytes.size());
  ASSERT_NE(updated_hashes.sha1, initial_hashes.sha1);
  WriteBytes(b.rom_path, updated_bytes);
  std::error_code ec;
  const auto bumped =
      fs::last_write_time(b.rom_path, ec) + std::chrono::seconds(5);
  fs::last_write_time(b.rom_path, bumped, ec);

  manager_->PollExternalRomChangeForTest();
  ASSERT_TRUE(manager_->status_bar()->has_notification_for_test());
  EXPECT_THAT(manager_->status_bar()->notification_for_test(),
              HasSubstr("reload ready"));

  // Dirty ROM edits block reload.
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1235, 0x77));
  EXPECT_EQ(manager_->ReloadProjectRom().code(),
            absl::StatusCode::kFailedPrecondition);
  manager_->GetCurrentRom()->ClearDirty();

  ASSERT_OK(manager_->ReloadProjectRom());
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1234], updated_bytes[0x1234]);
  EXPECT_THAT(ReadText(b.project_path),
              HasSubstr("expected_hash=" + updated_hashes.sha1 + "\n"));
  EXPECT_THAT(ReadText(b.manifest_path), HasSubstr(updated_hashes.sha1));
}

TEST_F(ProjectOpenResilienceTest,
       ReturningToProjectNoticesBackgroundRomUpdate) {
  const auto first = CreateSourceBundle("First", "", true);
  const auto second = CreateSourceBundle("Second", "", true);
  ASSERT_OK(manager_->OpenRomOrProject(first.bundle_dir.string()));
  auto incoming = manager_->GetCurrentRom()->vector();
  const uint8_t original = incoming[0x1234];
  ASSERT_OK(manager_->OpenRomOrProject(second.bundle_dir.string()));
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 1u);

  // The publisher can replace a same-size ROM and preserve its timestamp.
  const auto stamp = fs::last_write_time(first.rom_path);
  incoming[0x1234] ^= 0x5A;
  WriteBytes(first.rom_path, incoming);
  fs::last_write_time(first.rom_path, stamp);

  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  manager_->PollExternalRomChangeForTest();
  EXPECT_THAT(manager_->status_bar()->notification_for_test(),
              HasSubstr("reload ready"));
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1234], original);

  manager_->SwitchToSession(1);
  manager_->PollExternalRomChangeForTest();
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());
  manager_->SwitchToSession(0);
  manager_->PollExternalRomChangeForTest();
  EXPECT_THAT(manager_->status_bar()->notification_for_test(),
              HasSubstr("reload ready"));
  ASSERT_OK(manager_->ReloadProjectRom());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1234], incoming[0x1234]);
}

TEST_F(ProjectOpenResilienceTest, ReloadRetainsUnsavedProjectSettings) {
  const auto bundle = CreateSourceBundle("Settings", "", true);
  ASSERT_OK(manager_->OpenRomOrProject(bundle.bundle_dir.string()));
  const auto original = manager_->GetCurrentRom()->vector();
  auto incoming = original;
  incoming[0x1234] ^= 0x5A;
  WriteBytes(bundle.rom_path, incoming);
  manager_->MarkCurrentProjectDirty();

  EXPECT_EQ(manager_->ReloadProjectRom().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1234], original[0x1234]);
}

TEST_F(ProjectOpenResilienceTest,
       OrdinarySourceBundleSaveUpdatesManifestRomChecksumBeforeReopen) {
  auto b = CreateSourceBundle("OrdinaryBundleSave", "",
                              /*adopt_hash_on_open=*/true);
  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));
  ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_THAT(ReadText(b.manifest_path), HasSubstr(b.rom_hashes.sha1));

  // Simulate an ordinary in-session ROM edit + user save confirmation, just
  // like saving Oracle-of-Secrets.yazeproj after modifying a room or tile.
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  const uint8_t before_byte = manager_->GetCurrentRom()->vector()[0x1234];
  const uint8_t after_byte = static_cast<uint8_t>(before_byte ^ 0x3C);
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, after_byte));
  manager_->ConfirmRomWrite();
  ASSERT_OK(manager_->SaveProject());

  const std::string saved_disk_bytes = ReadText(b.rom_path);
  const auto saved_hashes = util::ComputeRomIdentityHashes(
      reinterpret_cast<const uint8_t*>(saved_disk_bytes.data()),
      saved_disk_bytes.size());
  ASSERT_NE(saved_hashes.sha1, b.rom_hashes.sha1);
  EXPECT_THAT(ReadText(b.project_path),
              HasSubstr("expected_hash=" + saved_hashes.sha1 + "\n"));
  // Immediately after Save (before reopening), manifest.json must already
  // record the saved ROM SHA-1 so project-bundle-verify passes 8/8.
  EXPECT_THAT(ReadText(b.manifest_path), HasSubstr(saved_hashes.sha1));

  cli::handlers::ProjectBundleVerifyCommandHandler verify_handler;
  std::string out;
  ASSERT_OK(verify_handler.Run({"--project=" + b.bundle_dir.string(),
                                "--check-rom-hash", "--format=json"},
                               nullptr, &out));
  const auto doc = Json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;

  // Reopen in a fresh EditorManager to confirm clean round-trip with no
  // attention popup or hash mismatch notification.
  ResetManager();
  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));
  EXPECT_FALSE(manager_->has_pending_project_open_attention());
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1234], after_byte);
}

TEST_F(ProjectOpenResilienceTest,
       AutoReloadCleanOnExternalChangePreservesRoomAndZoom) {
  const auto fixture = test::FindOracleRomFixture();
  if (fixture.empty()) {
    GTEST_SKIP() << "Oracle ROM fixture is unavailable";
  }

  auto b = CreateSourceBundle("AutoReloadRoom", "",
                              /*adopt_hash_on_open=*/true);
  fs::copy_file(fixture, b.rom_path, fs::copy_options::overwrite_existing);
  const std::string rom_bytes_str = ReadText(b.rom_path);
  const auto initial_hashes = util::ComputeRomIdentityHashes(
      reinterpret_cast<const uint8_t*>(rom_bytes_str.data()),
      rom_bytes_str.size());
  ASSERT_TRUE(project::UpdateProjectDescriptorKey(
                  b.project_path, "rom", "expected_hash", initial_hashes.sha1)
                  .ok());
  ASSERT_TRUE(project::UpdateBundleManifestRomChecksum(b.bundle_dir,
                                                       initial_hashes.sha1)
                  .ok());

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  manager_->SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true);
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);

  constexpr int kRoomId = 0x12;
  dungeon->OpenModularRoomWorkspace(kRoomId, /*lightweight=*/true,
                                    /*open_selector=*/false);
  auto* viewer = dungeon->GetStandaloneViewerForRoom(kRoomId);
  ASSERT_NE(viewer, nullptr);
  viewer->canvas().SetGlobalScale(2.0f);

  manager_->SetAutoReloadCleanOnExternalChange(true);

  std::vector<uint8_t> updated(rom_bytes_str.begin(), rom_bytes_str.end());
  ASSERT_GT(updated.size(), 0x40u);
  const size_t mutate_offset = updated.size() - 0x40u;
  updated[mutate_offset] ^= 0x5A;
  WriteBytes(b.rom_path, updated);
  std::error_code ec;
  const auto bumped =
      fs::last_write_time(b.rom_path, ec) + std::chrono::seconds(5);
  fs::last_write_time(b.rom_path, bumped, ec);

  manager_->PollExternalRomChangeForTest();

  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[mutate_offset],
            updated[mutate_offset]);
  EXPECT_FALSE(manager_->external_rom_dirty_conflict_pending());
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());
  EXPECT_EQ(dungeon->current_room_id(), kRoomId);
  EXPECT_TRUE(manager_->window_manager().IsWindowOpen(
      manager_->GetCurrentSessionId(),
      absl::StrFormat("dungeon.room_%d", kRoomId)));
  auto* reloaded_viewer = dungeon->GetStandaloneViewerForRoom(kRoomId);
  ASSERT_NE(reloaded_viewer, nullptr);
  EXPECT_FLOAT_EQ(reloaded_viewer->canvas().global_scale(), 2.0f);
}

TEST_F(ProjectOpenResilienceTest,
       ExternalRomChangeWhileDirtySetsConflictBannerAndKeepEditsClearsIt) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  const std::string title = "DIRTY CONFLICT";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  const auto initial_hashes = util::ComputeRomIdentityHashes(
      fixture.bytes.data(), fixture.bytes.size());

  auto b = CreateSourceBundle("DirtyConflict", initial_hashes.sha1,
                              /*adopt_hash_on_open=*/true);
  WriteBytes(b.rom_path, fixture.bytes);
  ASSERT_TRUE(project::UpdateProjectDescriptorKey(
                  b.project_path, "rom", "expected_hash", initial_hashes.sha1)
                  .ok());

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));
  manager_->SetAutoReloadCleanOnExternalChange(true);

  const uint8_t dirty_byte = static_cast<uint8_t>(fixture.bytes[0x1235] ^ 0x33);
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1235, dirty_byte));

  std::vector<uint8_t> updated = fixture.bytes;
  updated[0x1234] ^= 0x5A;
  WriteBytes(b.rom_path, updated);
  std::error_code ec;
  const auto bumped =
      fs::last_write_time(b.rom_path, ec) + std::chrono::seconds(5);
  fs::last_write_time(b.rom_path, bumped, ec);

  manager_->PollExternalRomChangeForTest();
  EXPECT_TRUE(manager_->external_rom_dirty_conflict_pending());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1234], fixture.bytes[0x1234]);
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1235], dirty_byte);
  ASSERT_TRUE(manager_->status_bar()->has_notification_for_test());
  EXPECT_THAT(manager_->status_bar()->notification_for_test(),
              HasSubstr("New agent revision on disk"));

  manager_->KeepExternalRomEdits();
  EXPECT_FALSE(manager_->external_rom_dirty_conflict_pending());
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x1235], dirty_byte);

  // Same suppressed disk revision stays dismissed across subsequent polls.
  manager_->PollExternalRomChangeForTest();
  EXPECT_FALSE(manager_->external_rom_dirty_conflict_pending());
  EXPECT_FALSE(manager_->status_bar()->has_notification_for_test());
}

TEST_F(ProjectOpenResilienceTest,
       GuiAdoptThisRomAppendsLedgerEntryAndChainsWithCliControl) {
  auto b = CreateSourceBundle("GuiLedgerAdopt", "deadbeef",
                              /*adopt_hash_on_open=*/false);
  const fs::path ledger_path =
      b.bundle_dir / ".workspace" / "rom-adoptions.jsonl";
  const auto rom_v1_sha256_or =
      core::ComputeSourceArtifactFileSha256(b.rom_path);
  ASSERT_OK(rom_v1_sha256_or.status());

  ASSERT_OK(manager_->OpenRomOrProject(b.bundle_dir.string()));
  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  EXPECT_FALSE(fs::exists(ledger_path));

  // GUI "Adopt this ROM" must append exactly one canonical JSONL ledger entry.
  ASSERT_OK(manager_->AdoptPendingProjectOpenAttention());
  ASSERT_TRUE(fs::exists(ledger_path));
  const auto lines_after_gui = SplitLines(ReadText(ledger_path));
  ASSERT_EQ(lines_after_gui.size(), 1u);

  const auto gui_entry = nlohmann::ordered_json::parse(
      lines_after_gui[0], nullptr, /*allow_exceptions=*/false);
  ASSERT_FALSE(gui_entry.is_discarded()) << lines_after_gui[0];
  std::vector<std::string> gui_keys;
  for (auto it = gui_entry.begin(); it != gui_entry.end(); ++it) {
    gui_keys.push_back(it.key());
  }
  const std::vector<std::string> expected_keys = {
      "adopted_at",        "project",           "rom",
      "old_expected_hash", "new_expected_hash", "old_manifest_sha1",
      "new_manifest_sha1", "old_sha256",        "old_sha256_source",
      "new_sha256",        "new_crc32",         "reason",
  };
  EXPECT_EQ(gui_keys, expected_keys);
  EXPECT_FALSE(gui_entry.value("adopted_at", "").empty());
  EXPECT_EQ(gui_entry.value("project", ""),
            fs::absolute(b.project_path).lexically_normal().string());
  EXPECT_EQ(gui_entry.value("rom", ""),
            fs::absolute(b.rom_path).lexically_normal().string());
  EXPECT_EQ(gui_entry.value("old_expected_hash", ""), "deadbeef");
  EXPECT_EQ(gui_entry.value("new_expected_hash", ""), b.rom_hashes.crc32);
  EXPECT_EQ(gui_entry.value("old_manifest_sha1", ""), std::string(40, '1'));
  EXPECT_EQ(gui_entry.value("new_manifest_sha1", ""), b.rom_hashes.sha1);
  EXPECT_EQ(gui_entry.value("old_sha256", ""), "");
  EXPECT_EQ(gui_entry.value("old_sha256_source", ""), "none");
  EXPECT_EQ(gui_entry.value("new_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(gui_entry.value("new_crc32", ""), b.rom_hashes.crc32);
  EXPECT_EQ(gui_entry.value("reason", ""), "gui: Adopt this ROM");

  // Mutate the ROM on disk, close the editor session, and run CLI adopt:
  // CLI must append a 2nd line and chain old_sha256 from the GUI's entry.
  ResetManager();
  const std::string rom_v1_raw = ReadText(b.rom_path);
  std::vector<uint8_t> rom_v2_bytes(rom_v1_raw.begin(), rom_v1_raw.end());
  ASSERT_GT(rom_v2_bytes.size(), 0x1235u);
  rom_v2_bytes[0x1234] ^= 0x5A;
  WriteBytes(b.rom_path, rom_v2_bytes);
  const auto rom_v2_hashes =
      util::ComputeRomIdentityHashes(rom_v2_bytes.data(), rom_v2_bytes.size());
  const auto rom_v2_sha256_or =
      core::ComputeSourceArtifactFileSha256(b.rom_path);
  ASSERT_OK(rom_v2_sha256_or.status());

  cli::handlers::ProjectAdoptRomCommandHandler cli_adopt;
  std::string cli_out;
  ASSERT_OK(cli_adopt.Run(
      {"--project=" + b.bundle_dir.string(), "--rom=" + b.rom_path.string(),
       "--reason=cli follow-up", "--format=json"},
      nullptr, &cli_out));
  const auto cli_doc =
      Json::parse(cli_out, nullptr, /*allow_exceptions=*/false);
  ASSERT_FALSE(cli_doc.is_discarded()) << cli_out;
  EXPECT_EQ(cli_doc.value("status", ""), "adopted");
  EXPECT_TRUE(cli_doc.value("record_written", false));
  EXPECT_EQ(cli_doc.value("old_sha256_source", ""), "ledger");
  EXPECT_EQ(cli_doc.value("old_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(cli_doc.value("record_path", ""),
            fs::absolute(ledger_path).lexically_normal().string());

  const auto lines_after_cli = SplitLines(ReadText(ledger_path));
  ASSERT_EQ(lines_after_cli.size(), 2u);
  const auto cli_entry = nlohmann::ordered_json::parse(
      lines_after_cli[1], nullptr, /*allow_exceptions=*/false);
  ASSERT_FALSE(cli_entry.is_discarded()) << lines_after_cli[1];
  std::vector<std::string> cli_keys;
  for (auto it = cli_entry.begin(); it != cli_entry.end(); ++it) {
    cli_keys.push_back(it.key());
  }
  EXPECT_EQ(cli_keys, expected_keys);
  EXPECT_EQ(cli_entry.value("old_expected_hash", ""), b.rom_hashes.crc32);
  EXPECT_EQ(cli_entry.value("new_expected_hash", ""), rom_v2_hashes.sha1);
  EXPECT_EQ(cli_entry.value("old_manifest_sha1", ""), b.rom_hashes.sha1);
  EXPECT_EQ(cli_entry.value("new_manifest_sha1", ""), rom_v2_hashes.sha1);
  EXPECT_EQ(cli_entry.value("old_sha256", ""), *rom_v1_sha256_or);
  EXPECT_EQ(cli_entry.value("old_sha256_source", ""), "ledger");
  EXPECT_EQ(cli_entry.value("new_sha256", ""), *rom_v2_sha256_or);
  EXPECT_EQ(cli_entry.value("new_crc32", ""), rom_v2_hashes.crc32);
  EXPECT_EQ(cli_entry.value("reason", ""), "cli follow-up");
}

TEST_F(ProjectOpenResilienceTest,
       CliAdoptRomControlWritesUnchangedLedgerFormat) {
  auto b = CreateSourceBundle("CliLedgerControl", "deadbeef",
                              /*adopt_hash_on_open=*/false);
  const fs::path ledger_path =
      b.bundle_dir / ".workspace" / "rom-adoptions.jsonl";
  const auto rom_sha256_or = core::ComputeSourceArtifactFileSha256(b.rom_path);
  ASSERT_OK(rom_sha256_or.status());

  cli::handlers::ProjectAdoptRomCommandHandler cli_adopt;
  std::string cli_out;
  ASSERT_OK(cli_adopt.Run(
      {"--project=" + b.bundle_dir.string(), "--rom=" + b.rom_path.string(),
       "--reason=cli control", "--format=json"},
      nullptr, &cli_out));
  ASSERT_TRUE(fs::exists(ledger_path));
  const auto lines = SplitLines(ReadText(ledger_path));
  ASSERT_EQ(lines.size(), 1u);

  const auto entry = nlohmann::ordered_json::parse(lines[0], nullptr,
                                                   /*allow_exceptions=*/false);
  ASSERT_FALSE(entry.is_discarded()) << lines[0];
  std::vector<std::string> keys;
  for (auto it = entry.begin(); it != entry.end(); ++it) {
    keys.push_back(it.key());
  }
  const std::vector<std::string> expected_keys = {
      "adopted_at",        "project",           "rom",
      "old_expected_hash", "new_expected_hash", "old_manifest_sha1",
      "new_manifest_sha1", "old_sha256",        "old_sha256_source",
      "new_sha256",        "new_crc32",         "reason",
  };
  EXPECT_EQ(keys, expected_keys);
  EXPECT_EQ(entry.value("old_expected_hash", ""), "deadbeef");
  EXPECT_EQ(entry.value("new_expected_hash", ""), b.rom_hashes.sha1);
  EXPECT_EQ(entry.value("old_manifest_sha1", ""), std::string(40, '1'));
  EXPECT_EQ(entry.value("new_manifest_sha1", ""), b.rom_hashes.sha1);
  EXPECT_EQ(entry.value("old_sha256", ""), "");
  EXPECT_EQ(entry.value("old_sha256_source", ""), "none");
  EXPECT_EQ(entry.value("new_sha256", ""), *rom_sha256_or);
  EXPECT_EQ(entry.value("new_crc32", ""), b.rom_hashes.crc32);
  EXPECT_EQ(entry.value("reason", ""), "cli control");
}

TEST_F(ProjectOpenResilienceTest,
       GuiAdoptCurrentRomHashAppendsOneLineAndNonRomPathsWriteNone) {
  // Cancelled ROM attention must not write a ledger entry.
  auto cancelled = CreateSourceBundle("CancelNoLedger", "00000000",
                                      /*adopt_hash_on_open=*/false);
  const fs::path cancel_ledger =
      cancelled.bundle_dir / ".workspace" / "rom-adoptions.jsonl";
  ASSERT_OK(manager_->OpenRomOrProject(cancelled.bundle_dir.string()));
  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  manager_->CancelPendingProjectOpenAttention();
  EXPECT_FALSE(fs::exists(cancel_ledger));

  // Adopting a graphics spec SHA-1 mismatch must not write a ROM ledger entry.
  auto spec_only =
      CreateSourceBundle("SpecNoLedger", "",
                         /*adopt_hash_on_open=*/false, std::string(40, 'a'));
  const fs::path spec_ledger =
      spec_only.bundle_dir / ".workspace" / "rom-adoptions.jsonl";
  ASSERT_OK(manager_->OpenRomOrProject(spec_only.bundle_dir.string()));
  ASSERT_TRUE(manager_->has_pending_project_open_attention());
  EXPECT_EQ(
      manager_->pending_project_open_attention()->kind,
      EditorManager::ProjectOpenAttention::Kind::kGraphicsSpecSha1Mismatch);
  ASSERT_OK(manager_->AdoptPendingProjectOpenAttention());
  EXPECT_FALSE(fs::exists(spec_ledger));

  // In-session "Adopt Current ROM Hash" appends one entry when adopting, and a
  // repeated no-op call does not append a duplicate line.
  ResetManager();
  auto adopt_cur = CreateSourceBundle("AdoptCurrentLedger", "",
                                      /*adopt_hash_on_open=*/false);
  ASSERT_TRUE(project::UpdateProjectDescriptorKey(adopt_cur.project_path, "rom",
                                                  "expected_hash", "")
                  .ok());
  const fs::path cur_ledger =
      adopt_cur.bundle_dir / ".workspace" / "rom-adoptions.jsonl";
  ASSERT_OK(manager_->OpenRomOrProject(adopt_cur.bundle_dir.string()));
  EXPECT_FALSE(fs::exists(cur_ledger));

  ASSERT_OK(manager_->AdoptCurrentRomHashForProject());
  ASSERT_TRUE(fs::exists(cur_ledger));
  const auto first_lines = SplitLines(ReadText(cur_ledger));
  ASSERT_EQ(first_lines.size(), 1u);
  const auto entry = Json::parse(first_lines[0], nullptr,
                                 /*allow_exceptions=*/false);
  ASSERT_FALSE(entry.is_discarded()) << first_lines[0];
  EXPECT_EQ(entry.value("old_expected_hash", ""), "");
  EXPECT_EQ(entry.value("new_expected_hash", ""), adopt_cur.rom_hashes.sha1);
  EXPECT_EQ(entry.value("reason", ""), "gui: Adopt current ROM hash");

  ASSERT_OK(manager_->AdoptCurrentRomHashForProject());
  EXPECT_EQ(SplitLines(ReadText(cur_ledger)).size(), 1u);
}

}  // namespace
}  // namespace yaze::editor
