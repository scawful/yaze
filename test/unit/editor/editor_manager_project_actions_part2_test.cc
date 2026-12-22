#include "unit/editor/editor_manager_project_actions_test_support.h"

#include <algorithm>

#include "app/editor/shell/dialogs/new_project_dialog.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "util/rom_hash.h"

#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
#include "app/editor/overworld/saved_build_preview.h"
#endif

namespace yaze::editor {
namespace {

using namespace project_actions_test_support;

// These synthetic receipts exercise the existing Build/Run consumer contract.
// They do not establish an Oracle allocation grant or compiled gameplay proof.
struct ExpandedRunFixture {
  using Json = nlohmann::json;
  EditorManager& manager;
  std::filesystem::path root, project, source, stale, target, seed, request;
  std::filesystem::path producer, proof, prepare, verification, build_receipt;
  std::filesystem::path symbols, ledger, editor, verifier, source_binding;
  std::filesystem::path context, save_receipt, snapshot, staged;
  Json request_json, prepare_json, verification_json, build_json;
  static constexpr uint64_t kGeneration = 7;
  static constexpr char kOperation[] = "y12b-native-save";

  // Evidence records canonical paths; macOS temp_directory_path() is a
  // symlink (/var -> /private/var).
  ExpandedRunFixture(EditorManager& owner, const std::filesystem::path& folder)
      : manager(owner),
        root(std::filesystem::weakly_canonical(folder)),
        project(root / "project.yaze"),
        source(root / "editing.sfc"),
        stale(root / "stale.sfc"),
        target(root / "engine" / "Roms" / "generation-7" / "oos168x.sfc"),
        seed(root / "candidate.sfc"),
        request(root / "snapshot" / "request.json"),
        producer(root / "producer.json"),
        proof(root / "future" / "proof.json"),
        prepare(root / "engine" / "Data" / "Generated" / "lyra_project" /
                "prepare.json"),
        verification(target.parent_path() / "oos168x.lyra-verification.json"),
        build_receipt(target.parent_path() / "oos168x.build.json"),
        symbols(target.parent_path() / "oos168x.sym"),
        ledger(root / "engine" / "Config" / "allocation_ownership.json"),
        editor(root / "selected-editor.bin"),
        verifier(root / "selected-z3ed.bin"),
        source_binding(root / "engine" / "Oracle_main.asm"),
        save_receipt(root / "project.yaze.native-save.json"),
        snapshot(root / "snapshot"),
        staged(root / "staged") {}

  static std::string Text(const std::filesystem::path& path) {
    const auto utf8 = path.generic_u8string();
    return std::string(utf8.begin(), utf8.end());
  }
  static void Write(const std::filesystem::path& path,
                    const std::string& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    ASSERT_TRUE(output.is_open()) << path;
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(output.good()) << path;
  }
  static void WriteJson(const std::filesystem::path& path, const Json& value) {
    Write(path, value.dump(2) + "\n");
  }
  static Json Binding(const std::filesystem::path& path,
                      const std::filesystem::path& bytes_from = {}) {
    const auto& bytes_path = bytes_from.empty() ? path : bytes_from;
    const auto digest = core::ComputeSourceArtifactFileSha256(bytes_path);
    EXPECT_TRUE(digest.ok()) << digest.status();
    return {{"path", Text(path)}, {"sha256", digest.ok() ? *digest : ""}};
  }
  static Json Artifact(const std::filesystem::path& path,
                       const std::filesystem::path& bytes_from = {}) {
    auto row = Binding(path, bytes_from);
    row["size"] =
        std::filesystem::file_size(bytes_from.empty() ? path : bytes_from);
    return row;
  }
  static Json SaveArtifact(const std::string& role,
                           const std::filesystem::path& path) {
    auto row = Binding(path);
    row["role"] = role;
    row["bytes"] = std::filesystem::file_size(path);
    return row;
  }

  void Initialize() {
    WriteRomFile(source, "EDITING SOURCE");
    WriteRomFile(stale, "STALE MANIFEST");
    WriteRomFile(seed, "GENERATION SEVEN");
    std::filesystem::resize_file(seed, 0x400000);
    std::filesystem::create_directories(staged);
    std::filesystem::create_directories(target.parent_path());
    Write(editor, "selected editor fixture\n");
    Write(verifier, "selected verifier fixture\n");
    Write(source_binding, "; selected source fixture\n");
    Write(ledger, "{}\n");
    const auto terrain = root / "terrain.json";
    Write(terrain, "{}\n");
    WriteJson(root / "hack_manifest.json",
              {{"manifest_version", 2},
               {"hack_name", "Run target fixture"},
               {"build_pipeline", {{"patched_rom", "stale.sfc"}}}});
    auto* model = manager.GetCurrentProject();
    ASSERT_NE(model, nullptr);
    model->name = "Expanded Run generation";
    model->filepath = project.string();
    model->rom_filename = source.string();
    model->code_folder = (root / "engine").string();
    model->lyra_terrain_file = terrain.string();
    model->lyra_build_request_file = request.string();
    model->native_save_producer_file = producer.string();
    model->native_save_transfer_proof_file = proof.string();
    model->native_save_receipt_file = (root / "legacy-receipt.json").string();
    model->build_target = target.string();
    model->hack_manifest_file = (root / "hack_manifest.json").string();
#ifdef _WIN32
    model->build_script = "build-fixture.cmd";
#else
    model->build_script = "sh build-fixture.sh";
#endif
    // Opening a real project assigns its persistent identity before Save.
    // Normalize this in-memory fixture through the same parser before hashing.
    const auto descriptor = model->SerializeToString();
    ASSERT_TRUE(descriptor.ok()) << descriptor.status();
    ASSERT_OK(model->LoadFromString(*descriptor, project.string()));
    ASSERT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        model->hack_manifest_file, (root / "hack_manifest.json").string()));
    ASSERT_OK(model->Save());
    const Json producer_identity{
        {"kind", "yaze.native_save_producer_identity.v1"},
        {"source_head", std::string(40, 'a')},
        {"editor", Binding(editor)},
        {"verifier", Binding(verifier)},
        {"source_bindings", Json::array({Binding(source_binding)})}};
    WriteJson(producer, producer_identity);
    const auto producer_artifact = SaveArtifact("producer", editor);
    WriteJson(save_receipt,
              {{"kind", "yaze.native_save.v1"},
               {"generation", kGeneration},
               {"operation_id", kOperation},
               {"operation", "save"},
               {"receipt_path", Text(save_receipt)},
               {"bindings_complete", true},
               {"binding_errors", Json::array()},
               {"artifacts", Json::array({SaveArtifact("project", project),
                                          SaveArtifact("rom", source),
                                          SaveArtifact("sidecar", terrain),
                                          producer_artifact})}});
    auto native_context =
        core::GetNativeSaveContext(source.string(), project.string());
    ASSERT_TRUE(native_context.ok()) << native_context.status();
    context = native_context->path;
    WriteJson(context,
              {{"kind", "yaze.native_save_context.v1"},
               {"editing_source_path", native_context->editing_source_path},
               {"project_path", native_context->project_path},
               {"rom_path", Text(source)},
               {"producer", producer_artifact},
               {"state", "committed"},
               {"native_commit",
                {{"receipt_path", Text(save_receipt)},
                 {"generation", kGeneration},
                 {"operation_id", kOperation}}}});
    Json live_inputs{{"project", Binding(project)},
                     {"rom", Binding(source)},
                     {"terrain", Binding(terrain)}};
    Json snapshot_inputs = Json::object();
    for (const auto& [role, row] : live_inputs.items()) {
      const auto copy = snapshot / (role + ".snapshot");
      std::filesystem::create_directories(copy.parent_path());
      std::filesystem::copy_file(
          std::filesystem::u8path(row.at("path").get<std::string>()), copy);
      snapshot_inputs[role] = Binding(copy);
    }
    for (const auto& [name, original] :
         std::vector<std::pair<std::string, std::filesystem::path>>{
             {"native-save.json", save_receipt},
             {"producer.json", producer},
             {"context.json", context}}) {
      std::filesystem::copy_file(original, snapshot / name);
    }
    Write(snapshot / "observation.json", "{}\n");
    const auto execution = snapshot / "native-verification.json";
    WriteJson(
        execution,
        {{"kind", "yaze.lyra_verify_project_execution.v1"},
         {"binary", Binding(verifier)},
         {"source_bindings", producer_identity["source_bindings"]},
         {"generation", kGeneration},
         {"operation_id", kOperation},
         {"save_receipt", Binding(save_receipt)},
         {"save_context", Binding(context)},
         {"source_rom_sha256", Binding(source)["sha256"]},
         {"exit_code", 0},
         {"command", Json::array({Text(verifier), "lyra-verify-project",
                                  "--project-context=" + Text(project),
                                  "--rom=" + Text(source), "--format=json"})},
         {"observation", Binding(snapshot / "observation.json")}});
    const Json target_row{{"path", Text(target)},
                          {"size", 0x400000},
                          {"role", "compiled_candidate"},
                          {"native_serializer_after_compile", "forbidden"}};
    request_json = {{"kind", "lyra.current_save_transfer_request.v1"},
                    {"live",
                     {{"project", Text(project)},
                      {"inputs", live_inputs},
                      {"producer", Binding(producer)},
                      {"producer_identity", producer_identity},
                      {"save_receipt", Binding(save_receipt)},
                      {"save_context", Binding(context)},
                      {"generation", kGeneration},
                      {"operation_id", kOperation},
                      {"enforcement_receipt", Text(proof)}}},
                    {"snapshot_root", Text(snapshot)},
                    {"inputs", snapshot_inputs},
                    {"observation", Binding(snapshot / "observation.json")},
                    {"save_snapshot", Binding(snapshot / "native-save.json")},
                    {"producer_snapshot", Binding(snapshot / "producer.json")},
                    {"context_snapshot", Binding(snapshot / "context.json")},
                    {"native_verification", Binding(execution)},
                    {"census", Json::object()},
                    {"allocation_policy_id", "current_runtime"},
                    {"target", target_row}};
    request_json["transfer_id"] =
        core::ComputeSourceArtifactSha256(request_json.dump());
    WriteJson(request, request_json);
    Json inputs = Json::array();
    for (const auto& path :
         {project, source, request, ledger, source_binding, execution}) {
      inputs.push_back(Binding(path));
    }
    for (const auto& row : snapshot_inputs)
      inputs.push_back(row);
    prepare_json = {
        {"kind", "lyra.current_build_prepare.v1"},
        {"selected", true},
        {"allocation_granted", true},
        {"producer_enforcement_verified", true},
        {"runtime_admission", true},
        {"ordinary_build_ready", true},
        {"project", Text(project)},
        {"base_rom", Text(source)},
        {"request", Text(request)},
        {"ledger", Text(ledger)},
        {"saved_rom_sha256", Binding(source)["sha256"]},
        {"current_ledger_sha256", Binding(ledger)["sha256"]},
        {"inputs", inputs},
        {"current_source_profile",
         {{"kind", "lyra.current_native_source_profile.v1"},
          {"selected_source",
           {{"root", Text(root / "engine")},
            {"head", std::string(40, 'a')},
            {"bindings", Json::array({Binding(source_binding)})}}}}},
        {"terrain_plan",
         {{"target", target_row},
          {"transfer_id", request_json["transfer_id"]},
          {"generation", kGeneration},
          {"operation_id", kOperation},
          {"save_context", Binding(context)},
          {"retirement", "next_native_save"},
          {"enforcement_owner", "oracle.current_builder"},
          {"enforcement_receipt", Binding(execution)}}}};
    WriteJson(prepare, prepare_json);
    verification_json = {
        {"kind", "lyra.current_build_verification.v1"},
        {"compiled_consumers_verified", true},
        {"compiled_rom_sha256", Binding(seed)["sha256"]},
        {"saved_rom_sha256", Binding(source)["sha256"]},
        {"symbols_sha256",
         core::ComputeSourceArtifactSha256("fixture symbols\n")},
        {"prepared_sha256", Binding(prepare)["sha256"]},
        {"current_ledger_sha256", Binding(ledger)["sha256"]},
        {"runtime_verified", false},
        {"native_gameplay_verified", false},
        {"save_reopen_verified", false},
        {"production_maps", Json::array()},
        {"production_edge_ids", Json::array()},
        {"compile_order",
         {{"owner", "oracle.current_builder"},
          {"required_order",
           Json::array({"native_save", "immutable_snapshot",
                        "compile_candidate", "no_native_serializer"})},
          {"native_verification", Binding(execution)},
          {"saved_generation_unchanged", true},
          {"immutable_snapshot_verified", true},
          {"derived_output_verified", true},
          {"oracle_compile_order_verified", true}}}};
    RefreshBuildEvidence();
#ifdef _WIN32
    std::string script = "@echo off\r\n";
    for (const auto& name :
         {"oos168x.sfc", "oos168x.sym", "oos168x.lyra-verification.json",
          "oos168x.build.json"}) {
      script += "copy /b /y \"staged\\" + std::string(name) +
                "\" \"engine\\Roms\\generation-7\\" + name +
                "\" >nul\r\nif errorlevel 1 exit /b 1\r\n";
    }
    script += "echo fixture-build-complete\r\n";
    Write(root / "build-fixture.cmd", script);
#else
    std::string script = "set -e\n";
    for (const auto& name :
         {"oos168x.sfc", "oos168x.sym", "oos168x.lyra-verification.json",
          "oos168x.build.json"}) {
      script += "cp 'staged/" + std::string(name) +
                "' 'engine/Roms/generation-7/" + name + "'\n";
    }
    script += "printf 'fixture-build-complete\\n'\n";
    Write(root / "build-fixture.sh", script);
#endif
    project::YazeProject checked;
    ASSERT_OK(checked.Open(project.string()));
    ASSERT_FALSE(checked.rom_filename.empty());
    ASSERT_TRUE(std::filesystem::is_regular_file(checked.rom_filename));
    ASSERT_OK(manager.OpenRomOrProject(project.string()));
    ASSERT_TRUE(manager.GetCurrentProject()->project_opened());
    ASSERT_TRUE(manager.GetCurrentProject()->hack_manifest.loaded());
  }

  void RefreshBuildEvidence() {
    std::filesystem::copy_file(
        seed, staged / "oos168x.sfc",
        std::filesystem::copy_options::overwrite_existing);
    Write(staged / "oos168x.sym", "fixture symbols\n");
    WriteJson(staged / "oos168x.lyra-verification.json", verification_json);
    build_json = {{"schema_version", 1},
                  {"state", "completed"},
                  {"root", Text(root / "engine")},
                  {"base_rom", Artifact(source)},
                  {"finish",
                   {{"exit_code", 0},
                    {"required_gaps", Json::array()},
                    {"optional_gaps", Json::array()}}},
                  {"checks", Json::array({{{"name", "lyra_verify"},
                                           {"status", "passed"},
                                           {"required", true},
                                           {"exit_code", 0}}})},
                  {"artifacts",
                   {{"output_rom", Artifact(target, staged / "oos168x.sfc")},
                    {"symbols", Artifact(symbols, staged / "oos168x.sym")},
                    {"lyra_prepare", Artifact(prepare)},
                    {"lyra_verification",
                     Artifact(verification,
                              staged / "oos168x.lyra-verification.json")}}}};
    WriteJson(staged / "oos168x.build.json", build_json);
  }
};

#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
TEST(EditorManagerProjectActionsTest,
     ExpandedPreviewRejectsReplacedEvidenceDuringAndAfterTransfer) {
  namespace fs = std::filesystem;
  ScopedTempDir temp(MakeTempDir("yaze_preview_transfer"));
  const auto receipt = temp.path / "build.json";
  const auto proof = temp.path / "verification.json";
  const auto next = temp.path / "replacement.json";
  ExpandedRunFixture::Write(receipt, "{}");
  ExpandedRunFixture::Write(proof, "123");
  SavedBuildPreview worker;
  ASSERT_TRUE(worker.Watch(receipt));
  ASSERT_TRUE(worker.Watch(proof));
  const auto wire = worker.EncodeDependencies();
  SavedBuildPreview displayed;
  ASSERT_TRUE(displayed.AcceptDependencies(wire));
  ASSERT_TRUE(displayed.Unchanged());
  EXPECT_EQ(displayed.EncodeDependencies(), wire);

  auto malformed = nlohmann::json::parse(wire);
  malformed[1] = {proof.string(), "old time", 3};
  SavedBuildPreview arriving;
  EXPECT_FALSE(arriving.AcceptDependencies(malformed.dump()));
  EXPECT_FALSE(arriving.AcceptDependencies("[]"));
  EXPECT_FALSE(arriving.AcceptDependencies("{"));
  EXPECT_TRUE(arriving.dependencies.empty());

  const auto modified = fs::last_write_time(proof);
  ExpandedRunFixture::Write(next, "456");
  fs::last_write_time(next, modified);
  fs::rename(next, proof);
  ASSERT_EQ(fs::last_write_time(proof), modified);
  ASSERT_EQ(fs::file_size(proof), 3u);
  EXPECT_FALSE(displayed.Unchanged());
  EXPECT_FALSE(arriving.AcceptDependencies(wire));
  EXPECT_TRUE(arriving.dependencies.empty());

  SavedBuildPreview refreshed;
  ASSERT_TRUE(refreshed.Watch(proof));
  ASSERT_TRUE(arriving.AcceptDependencies(refreshed.EncodeDependencies()));
  EXPECT_TRUE(arriving.Unchanged());
  fs::rename(proof, next);
  EXPECT_FALSE(arriving.Unchanged());
  EXPECT_FALSE(displayed.AcceptDependencies(refreshed.EncodeDependencies()));
}
#endif

TEST(EditorManagerProjectActionsTest,
     ExpandedPreviewTracksVerifiedFilesAndClearsRejectedEvidence) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp(MakeTempDir("yaze_preview_evidence"));
  ExpandedRunFixture fixture(*manager, temp.path);
  fixture.Initialize();
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  ASSERT_OK(manager->BuildCurrentProject());
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  std::vector<std::string> paths;
  auto resolve = [&] {
    return project->ResolveExpandedBuildWithEvidence(fixture.source.string(),
                                                     &paths);
  };
  const auto selected = resolve();
  ASSERT_TRUE(selected.ok()) << selected.status();
  ASSERT_TRUE(selected->has_value());
  EXPECT_EQ(**selected, fixture.target.string());
  for (const auto& path :
       {fixture.request, fixture.prepare, fixture.verification, fixture.context,
        fixture.build_receipt, fixture.target}) {
    EXPECT_NE(std::find(paths.begin(), paths.end(), path.string()), paths.end())
        << path;
  }
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
  SavedBuildPreview worker;
  for (const auto& path : paths) {
    ASSERT_TRUE(worker.Watch(path)) << path;
  }
  SavedBuildPreview panel;
  const auto evidence = worker.EncodeDependencies();
  ASSERT_TRUE(panel.AcceptDependencies(evidence));
  EXPECT_TRUE(panel.Unchanged());
#endif
  ExpandedRunFixture::Write(fixture.verification, "{}");
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
  EXPECT_FALSE(panel.Unchanged());
  EXPECT_FALSE(panel.AcceptDependencies(evidence));
#endif
  EXPECT_FALSE(resolve().ok());
  EXPECT_TRUE(paths.empty());
}

TEST(EditorManagerProjectActionsTest,
     ExpandedExternalGenerationCannotOverrideFailedLocalBuild) {
  ScopedImGuiContext imgui;
  for (const bool fail_local : {false, true}) {
    SCOPED_TRACE(fail_local);
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ScopedTempDir temp(MakeTempDir("yaze_external_generation"));
    ExpandedRunFixture fixture(*manager, temp.path);
    fixture.Initialize();
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    // Publish the same complete generation outside the editor in both cases.
    for (const auto& path : {fixture.target, fixture.symbols,
                             fixture.verification, fixture.build_receipt}) {
      ASSERT_TRUE(
          std::filesystem::copy_file(fixture.staged / path.filename(), path));
    }
    if (fail_local) {
#ifdef _WIN32
      ExpandedRunFixture::Write(fixture.root / "build-fixture.cmd",
                                "@exit /b 17\r\n");
#else
      ExpandedRunFixture::Write(fixture.root / "build-fixture.sh", "exit 17\n");
#endif
      ASSERT_FALSE(manager->BuildCurrentProject().ok());
    }
    // Prove that any refusal comes from the local attempt, not stale files.
    const auto selected =
        manager->GetCurrentProject()->ResolveExpandedBuildWithEvidence(
            fixture.source.string(), nullptr);
    ASSERT_TRUE(selected.ok()) << selected.status();
    ASSERT_TRUE(selected->has_value());
    ASSERT_EQ(**selected, fixture.target.string());
    const auto run = manager->RunCurrentProject();
    if (fail_local) {
      EXPECT_EQ(run.code(), absl::StatusCode::kFailedPrecondition);
      EXPECT_EQ(run.message(), "Build the project before running its output");
    } else {
      ASSERT_OK(run);
      EXPECT_EQ(
          LoadedLoRomSha256(*manager, 0x400000),
          fixture.verification_json["compiled_rom_sha256"].get<std::string>());
    }
    EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
              fixture.source);
  }
}

TEST(EditorManagerProjectActionsTest,
     ExpandedBuildThenRunLoadsSameGenerationPathAndHash) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp(MakeTempDir("yaze_build_then_run_generation"));
  ExpandedRunFixture fixture(*manager, temp.path);
  fixture.Initialize();
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  ASSERT_FALSE(std::filesystem::exists(fixture.target));
  ASSERT_OK(manager->BuildCurrentProject());
  EXPECT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kSuccess);
  const auto built_hash = core::ComputeSourceArtifactFileSha256(fixture.target);
  ASSERT_TRUE(built_hash.ok()) << built_hash.status();
  const auto source_hash =
      core::ComputeSourceArtifactFileSha256(fixture.source);
  ASSERT_TRUE(source_hash.ok()) << source_hash.status();
  ASSERT_OK(manager->RunCurrentProject());
  const auto status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(status.state, ProjectWorkflowState::kSuccess);
  EXPECT_EQ(std::filesystem::path(status.detail), fixture.target);
  EXPECT_EQ(
      *built_hash,
      fixture.verification_json["compiled_rom_sha256"].get<std::string>());
  EXPECT_EQ(LoadedLoRomSha256(*manager, 0x400000), *built_hash);
  EXPECT_NE(*built_hash, *source_hash);
  EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
            fixture.source);
  EXPECT_FALSE(std::filesystem::exists(fixture.proof.parent_path()));
}

void PublishProjectFixtureNativeSave(const project::YazeProject& project,
                                     const std::filesystem::path& rom,
                                     const std::filesystem::path& producer) {
  core::NativeSaveReceiptRequest request;
  request.receipt_path = project.filepath + ".native-save.json";
  request.operation = "save";
  request.operation_id = "generic-fixture-current-save";
  const auto context =
      core::GetNativeSaveContext(rom.string(), project.filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  request.context = *context;
  for (const auto& [role, path] :
       std::vector<std::pair<std::string, std::filesystem::path>>{
           {"project", project.filepath},
           {"rom", rom},
           {"producer", producer}}) {
    const auto hash = core::ComputeSourceArtifactFileSha256(path);
    ASSERT_TRUE(hash.ok()) << hash.status();
    request.artifacts.push_back({role, path, *hash});
  }
  for (const auto& [role, reference] :
       std::vector<std::pair<std::string, std::string>>{
           {"sidecar", project.lyra_terrain_file},
           {"producer_identity", project.native_save_producer_file},
           {"transfer_proof", project.native_save_transfer_proof_file}}) {
    if (reference.empty()) {
      continue;
    }
    const auto path = project.GetAbsolutePath(reference);
    const auto hash = core::ComputeSourceArtifactFileSha256(path);
    ASSERT_TRUE(hash.ok()) << hash.status();
    request.artifacts.push_back({role, path, *hash});
  }
  const auto receipt = core::PublishNativeSaveReceipt(request);
  ASSERT_TRUE(receipt.ok()) << receipt.status();
}

TEST(EditorManagerProjectActionsTest,
     RunWithoutExpandedAdmissionRetainsManifestTarget) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp(MakeTempDir("yaze_run_unadmitted_manifest"));
  ExpandedRunFixture fixture(*manager, temp.path);
  fixture.Initialize();
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  // A Lyra document or legacy receipt reference alone is not expanded admission.
  auto* project = manager->GetCurrentProject();
  project->native_save_producer_file.clear();
  project->native_save_transfer_proof_file.clear();
  project->lyra_build_request_file.clear();
  ASSERT_FALSE(project->lyra_terrain_file.empty());
  ASSERT_FALSE(std::filesystem::exists(fixture.target));
  project->build_script = CopyCommand(fixture.seed, fixture.stale);
  ASSERT_OK(SaveProjectFixture(*project));
  PublishProjectFixtureNativeSave(*project, fixture.source, fixture.editor);
  ASSERT_FALSE(::testing::Test::HasFatalFailure());
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  EXPECT_EQ(std::filesystem::path(
                ContentRegistry::Context::run_workflow_status().detail),
            fixture.stale);
  const auto expected = core::ComputeSourceArtifactFileSha256(fixture.stale);
  ASSERT_TRUE(expected.ok()) << expected.status();
  EXPECT_EQ(
      LoadedLoRomSha256(*manager, std::filesystem::file_size(fixture.stale)),
      *expected);
}

TEST(EditorManagerProjectActionsTest,
     RunWithoutExpandedRequestPreservesDailyAndLabManifestTarget) {
  // Match the persisted daily/Lab configuration: native-save capability refs
  // are configured, but no expanded build request has been selected.
  for (const auto* name : {"Oracle-of-Secrets", "Oracle Prototype Lab"}) {
    SCOPED_TRACE(name);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ScopedTempDir temp(MakeTempDir("yaze_daily_manifest_run"));
    const auto bundle = temp.path / "Oracle.yazeproj";
    const auto descriptor = bundle / "project.yaze";
    const auto source = bundle / "rom";
    const auto target = bundle / "project" / "Roms" / "oos168x.sfc";
    const auto manifest = target.parent_path() / "hack_manifest.json";
    std::filesystem::create_directories(target.parent_path());
    const auto build_artifact = target.parent_path() / "daily_run_artifact.sfc";
    WriteRomFile(source, "DAILY EDITING SOURCE");
    WriteRomFile(build_artifact, "DAILY MANIFEST OUTPUT");
    WriteRomFile(target, "STALE DAILY OUTPUT");
    ExpandedRunFixture::Write(
        descriptor,
        "[project]\nname=" + std::string(name) +
            "\nproject_id=yaze_daily_manifest_fixture\n\n"
            "[files]\nrom_filename=rom\ncode_folder=project\n"
            "lyra_terrain_file=assets/project/lyra_terrain_file/"
            "unified.lyra-terrain.json\nlyra_build_request_file=\n"
            "hack_manifest_file=project/Roms/hack_manifest.json\n"
            "native_save_producer_file=transfer/producer-identity.json\n"
            "native_save_transfer_proof_file=transfer/transfer-proof.json\n\n"
            "[rom]\nrole=dev\nwrite_policy=block\n\n"
            "[build]\nbuild_script=python3 project/Scripts/Build/"
            "authoring_bundle_build.py --project project.yaze\n"
            "build_target=project/Roms/oos168x.sfc\n\n"
            "[workspace]\nautosave_enabled=false\nbackup_on_save=false\n");
    ExpandedRunFixture::WriteJson(
        manifest,
        {{"manifest_version", 2},
         {"hack_name", "Oracle of Secrets"},
         {"build_pipeline",
          {{"dev_rom", "rom"}, {"patched_rom", "project/Roms/oos168x.sfc"}}}});
    const auto manifest_before = ReadFile(manifest);
    const auto source_before = core::ComputeSourceArtifactFileSha256(source);
    const auto target_hash =
        core::ComputeSourceArtifactFileSha256(build_artifact);
    ASSERT_TRUE(source_before.ok()) << source_before.status();
    ASSERT_TRUE(target_hash.ok()) << target_hash.status();
    ASSERT_NE(*source_before, *target_hash);

    project::YazeProject saved_project;
    ASSERT_OK(saved_project.Open(descriptor.string()));
    saved_project.build_script = CopyCommand(build_artifact, target);
    ASSERT_OK(saved_project.Save());
    const auto producer = bundle / "selected-editor.bin";
    ExpandedRunFixture::Write(producer, "selected generic producer fixture");
    // These capability documents are bound inputs, not expanded admission.
    for (const auto& reference :
         {saved_project.lyra_terrain_file,
          saved_project.native_save_producer_file,
          saved_project.native_save_transfer_proof_file}) {
      ExpandedRunFixture::Write(saved_project.GetAbsolutePath(reference),
                                "{}\n");
    }
    PublishProjectFixtureNativeSave(saved_project, source, producer);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    const auto descriptor_before = ReadFile(descriptor);
    const auto context =
        core::GetNativeSaveContext(source.string(), descriptor.string());
    ASSERT_TRUE(context.ok()) << context.status();
    std::vector<std::pair<std::filesystem::path, std::string>> native_before;
    for (const std::filesystem::path& path : std::vector<std::filesystem::path>{
             descriptor.string() + ".native-save.json", context->path,
             saved_project.GetAbsolutePath(saved_project.lyra_terrain_file),
             saved_project.GetAbsolutePath(
                 saved_project.native_save_producer_file),
             saved_project.GetAbsolutePath(
                 saved_project.native_save_transfer_proof_file)}) {
      native_before.emplace_back(path, ReadFile(path));
    }
    ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
    const auto* project = manager->GetCurrentProject();
    ASSERT_NE(project, nullptr);
    ASSERT_TRUE(project->project_opened());
    ASSERT_FALSE(project->native_save_producer_file.empty());
    ASSERT_FALSE(project->native_save_transfer_proof_file.empty());
    ASSERT_TRUE(project->lyra_build_request_file.empty());
    ASSERT_TRUE(project->hack_manifest.loaded());
    ASSERT_OK(manager->BuildCurrentProject());
    const auto result = manager->RunCurrentProject();
    EXPECT_TRUE(result.ok()) << result;
    if (!result.ok()) {
      continue;
    }
    EXPECT_EQ(std::filesystem::path(
                  ContentRegistry::Context::run_workflow_status().detail),
              target);
    EXPECT_EQ(LoadedLoRomSha256(*manager, std::filesystem::file_size(target)),
              *target_hash);
    EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
              source);
    const auto source_after = core::ComputeSourceArtifactFileSha256(source);
    ASSERT_TRUE(source_after.ok()) << source_after.status();
    EXPECT_EQ(*source_after, *source_before);
    EXPECT_EQ(ReadFile(descriptor), descriptor_before);
    EXPECT_EQ(ReadFile(manifest), manifest_before);
    for (const auto& [path, before] : native_before) {
      EXPECT_EQ(ReadFile(path), before) << path;
    }
  }
}

TEST(EditorManagerProjectActionsTest,
     ExpandedRunRejectsChangedOrUnadmittedGenerationWithoutManifestFallback) {
  using Fixture = ExpandedRunFixture;
  using Json = Fixture::Json;
  const std::vector<std::pair<std::string, std::function<void(Fixture&)>>>
      cases{{"missing build receipt",
             [](auto& f) { std::filesystem::remove(f.build_receipt); }},
            {"malformed build receipt",
             [](auto& f) { Fixture::Write(f.build_receipt, "{"); }},
            {"in-progress build",
             [](auto& f) {
               f.build_json["state"] = "in_progress";
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"failed build",
             [](auto& f) {
               f.build_json["finish"]["exit_code"] = 7;
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"required build gap",
             [](auto& f) {
               f.build_json["finish"]["required_gaps"] =
                   Json::array({"lyra_verify"});
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"changed compiled ROM",
             [](auto& f) {
               std::fstream rom(
                   f.target, std::ios::in | std::ios::out | std::ios::binary);
               rom.seekp(0x7FC0);
               rom.put('X');
             }},
            {"missing verification",
             [](auto& f) { std::filesystem::remove(f.verification); }},
            {"legacy verification",
             [](auto& f) {
               f.verification_json["kind"] =
                   "lyra.ordinary_build_verification.v1";
               Fixture::WriteJson(f.verification, f.verification_json);
               f.build_json["artifacts"]["lyra_verification"] =
                   Fixture::Artifact(f.verification);
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"preview-only admission",
             [](auto& f) {
               f.prepare_json["ordinary_build_ready"] = false;
               f.prepare_json["runtime_scope"] = "seeded_checkpoint_preview";
               Fixture::WriteJson(f.prepare, f.prepare_json);
               f.verification_json["prepared_sha256"] =
                   Fixture::Binding(f.prepare)["sha256"];
               Fixture::WriteJson(f.verification, f.verification_json);
               f.build_json["artifacts"]["lyra_prepare"] =
                   Fixture::Artifact(f.prepare);
               f.build_json["artifacts"]["lyra_verification"] =
                   Fixture::Artifact(f.verification);
               Fixture::WriteJson(f.build_receipt, f.build_json);
             }},
            {"next native Save",
             [](auto& f) {
               auto receipt = Json::parse(ReadFile(f.save_receipt));
               receipt["generation"] = Fixture::kGeneration + 1;
               receipt["operation_id"] = "next-native-save";
               Fixture::WriteJson(f.save_receipt, receipt);
             }},
            {"legacy receipt cannot replace canonical completion",
             [](auto& f) {
               std::filesystem::copy_file(f.save_receipt,
                                          f.root / "legacy-receipt.json");
               std::filesystem::remove(f.save_receipt);
             }},
            {"rebound native context",
             [](auto& f) {
               auto context = Json::parse(ReadFile(f.context));
               context["state"] = "rebound";
               context["native_commit"] = nullptr;
               Fixture::WriteJson(f.context, context);
             }},
            {"changed selected editor",
             [](auto& f) { Fixture::Write(f.editor, "new editor\n"); }},
            {"changed terrain",
             [](auto& f) {
               Fixture::Write(f.root / "terrain.json", "{\"changed\":true}\n");
             }},
            {"changed transfer target",
             [](auto& f) {
               f.request_json["target"]["path"] = Fixture::Text(f.stale);
               Fixture::WriteJson(f.request, f.request_json);
             }},
            {"changed active target",
             [](auto& f) {
               f.manager.GetCurrentProject()->build_target = f.stale.string();
             }},
            {"missing selected request file",
             [](auto& f) { std::filesystem::remove(f.request); }},
            {"malformed selected request file",
             [](auto& f) { Fixture::Write(f.request, "{"); }},
            {"selected request without producer",
             [](auto& f) {
               f.manager.GetCurrentProject()->native_save_producer_file.clear();
             }},
            {"selected request without proof",
             [](auto& f) {
               f.manager.GetCurrentProject()
                   ->native_save_transfer_proof_file.clear();
             }},
            {"selected request without native-save capabilities",
             [](auto& f) {
               auto* project = f.manager.GetCurrentProject();
               project->native_save_producer_file.clear();
               project->native_save_transfer_proof_file.clear();
             }},
            {"selected request without terrain", [](auto& f) {
               f.manager.GetCurrentProject()->lyra_terrain_file.clear();
             }}};
  for (const auto& [name, mutate] : cases) {
    SCOPED_TRACE(name);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ScopedTempDir temp(MakeTempDir("yaze_rejected_run_generation"));
    Fixture fixture(*manager, temp.path);
    fixture.Initialize();
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    ASSERT_OK(manager->BuildCurrentProject());
    ASSERT_OK(manager->RunCurrentProject());
    const auto runtime_before = LoadedLoRomSha256(*manager, 0x400000);
    const auto source_before =
        core::ComputeSourceArtifactFileSha256(fixture.source);
    ASSERT_TRUE(source_before.ok()) << source_before.status();
    mutate(fixture);
    const auto result = manager->RunCurrentProject();
    EXPECT_FALSE(result.ok()) << name;
    EXPECT_EQ(ContentRegistry::Context::run_workflow_status().state,
              ProjectWorkflowState::kFailure);
    EXPECT_EQ(LoadedLoRomSha256(*manager, 0x400000), runtime_before);
    const auto source_after =
        core::ComputeSourceArtifactFileSha256(fixture.source);
    ASSERT_TRUE(source_after.ok()) << source_after.status();
    EXPECT_EQ(*source_after, *source_before);
  }
}

TEST(EditorManagerProjectActionsTest,
     WorkflowCallbacksTriggerBuildRunAndOpenOutputPanel) {

  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_workflow_callbacks"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto marker_seed = temp_dir.path / "marker.seed";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  const auto source_rom = temp_dir.path / "editing_source.sfc";
  const auto valid_rom = temp_dir.path / "patched_valid.sfc";
  const auto build_artifact = temp_dir.path / "callback_run_artifact.sfc";
  WriteRomFile(source_rom, "CALLBACK EDITING SOURCE");
  WriteRomFile(build_artifact, "CALLBACK RUN ROM");
  WriteRomFile(valid_rom, "STALE CALLBACK OUTPUT");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Generic Hack",
  "build_pipeline": {
    "patched_rom": "patched_valid.sfc"
  }
}
)json";
  }
  {
    std::ofstream seed(marker_seed);
    seed << "callback-build";
    ASSERT_TRUE(seed.good());
  }

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "WorkflowCallbacks";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_script = CopyCommand(marker_seed, marker_path) + " && " +
                          CopyCommand(build_artifact, valid_rom);
  project->hack_manifest_file = manifest_path.string();
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  auto show_output = ContentRegistry::Context::show_workflow_output_callback();
  ASSERT_TRUE(show_output);
  show_output();
  EXPECT_TRUE(manager->window_manager().IsWindowOpen(
      manager->GetCurrentSessionId(), "workflow.output"));

  auto start_build = ContentRegistry::Context::start_build_workflow_callback();
  ASSERT_TRUE(start_build);
  start_build();

  const auto build_status = ContentRegistry::Context::build_workflow_status();
  EXPECT_TRUE(build_status.visible);
  EXPECT_TRUE(build_status.can_cancel);
  EXPECT_EQ(build_status.state, ProjectWorkflowState::kRunning);

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (ContentRegistry::Context::build_workflow_status().state ==
             ProjectWorkflowState::kRunning &&
         std::chrono::steady_clock::now() < deadline) {
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    ImGui::NewFrame();
    const auto status = manager->Update();
    ImGui::Render();
    ASSERT_OK(status);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const auto completed = ContentRegistry::Context::build_workflow_status();
  ASSERT_EQ(completed.state, ProjectWorkflowState::kSuccess)
      << completed.detail;
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  EXPECT_EQ(ReadFile(marker_path), "callback-build");

  auto run_project = ContentRegistry::Context::run_project_workflow_callback();
  ASSERT_TRUE(run_project);
  run_project();
  const auto run_status = ContentRegistry::Context::run_workflow_status();
  ASSERT_EQ(run_status.state, ProjectWorkflowState::kSuccess)
      << run_status.detail;
  const auto output_hash = core::ComputeSourceArtifactFileSha256(valid_rom);
  ASSERT_TRUE(output_hash.ok()) << output_hash.status();
  EXPECT_EQ(LoadedLoRomSha256(*manager, std::filesystem::file_size(valid_rom)),
            *output_hash);

  EXPECT_TRUE(manager->emulator().is_snes_initialized());
  EXPECT_TRUE(manager->emulator().running());
  ASSERT_FALSE(ContentRegistry::Context::workflow_history().empty());
  EXPECT_EQ(ContentRegistry::Context::workflow_history().front().kind, "Run");
}

TEST(EditorManagerProjectActionsTest,
     ProjectPanelOnlyClearsDirtyStateAfterSuccessfulSave) {
  ProjectManagementPanel panel;
  project::YazeProject project;
  project.name = "Panel Save";
  project.filepath = "panel-save.yaze";
  panel.SetProject(&project, /*dirty=*/true);

  panel.SetSaveProjectCallback(
      []() { return absl::InternalError("expected save failure"); });
  EXPECT_FALSE(panel.SaveProjectEdits().ok());
  EXPECT_TRUE(panel.IsProjectDirty());

  panel.SetSaveProjectCallback([]() { return absl::OkStatus(); });
  EXPECT_TRUE(panel.SaveProjectEdits().ok());
  EXPECT_FALSE(panel.IsProjectDirty());
}

TEST(EditorManagerProjectActionsTest, RunScriptRoundTripsThroughProjectFile) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_roundtrip"));
  const auto project_path = temp.path / "project.yaze";
  project::YazeProject model;
  model.name = "Run script roundtrip";
  model.filepath = project_path.string();
  model.build_script = "./build.sh";
  model.run_script = "./run with spaces.sh";
  ASSERT_OK(model.Save());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.run_script, "./run with spaces.sh");

  ProjectManagementPanel panel;
  panel.SetProject(&reopened);
  EXPECT_EQ(ProjectManagementPanelBufferTestPeer::RunScriptBuffer(panel),
            "./run with spaces.sh");
  reopened.run_script = "./updated-run.sh";
  panel.SetProject(&reopened, /*dirty=*/true);
  EXPECT_EQ(ProjectManagementPanelBufferTestPeer::RunScriptBuffer(panel),
            "./updated-run.sh");
  EXPECT_TRUE(panel.IsProjectDirty());
  panel.SetSaveProjectCallback([&reopened]() { return reopened.Save(); });
  ASSERT_OK(panel.SaveProjectEdits());
  EXPECT_FALSE(panel.IsProjectDirty());
  ProjectManagementPanelBufferTestPeer::ReloadProjectBuffers(panel);
  EXPECT_EQ(ProjectManagementPanelBufferTestPeer::RunScriptBuffer(panel),
            "./updated-run.sh");
  project::YazeProject persisted;
  ASSERT_OK(persisted.Open(project_path.string()));
  EXPECT_EQ(persisted.run_script, "./updated-run.sh");
}

TEST(EditorManagerProjectActionsTest,
     RecreatingProjectClearsPreviousRunLauncher) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_recreate"));
  project::YazeProject reused;
  reused.run_script = "./previous-project-launcher.sh";
  ASSERT_OK(reused.Create("Fresh", temp.path.string()));
  EXPECT_TRUE(reused.run_script.empty());
}

TEST(EditorManagerProjectActionsTest,
     RunScriptClearsWhenOpeningProjectWithoutField) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_clear"));
  const auto project_a = temp.path / "with_run.yaze";
  const auto project_b = temp.path / "without_run.yaze";
  project::YazeProject first;
  first.name = "With run";
  first.filepath = project_a.string();
  first.run_script = "./keep-me.sh";
  ASSERT_OK(first.Save());
  {
    std::ofstream out(project_b);
    out << "[project]\nname=Without run\n\n[build]\nbuild_script=./build.sh\n";
  }
  project::YazeProject reused;
  ASSERT_OK(reused.Open(project_a.string()));
  EXPECT_EQ(reused.run_script, "./keep-me.sh");
  ASSERT_OK(reused.Open(project_b.string()));
  EXPECT_TRUE(reused.run_script.empty());
}

#ifdef YAZE_ENABLE_JSON_PROJECT_FORMAT
TEST(EditorManagerProjectActionsTest,
     RunScriptClearsWhenOpeningJsonProjectWithoutField) {
  ScopedTempDir temp(MakeTempDir("yaze_run_script_json_clear"));
  const auto json_a = temp.path / "with_run.yaze";
  const auto json_b = temp.path / "without_run.yaze";
  project::YazeProject first;
  first.name = "Json with run";
  first.filepath = json_a.string();
  first.run_script = "./json-run.sh";
  ASSERT_OK(first.SaveToJsonFormat());
  {
    std::ofstream out(json_b);
    out << R"({"yaze_project":{"name":"Json without run","build_script":"./b.sh"}})";
  }
  project::YazeProject reused;
  ASSERT_OK(reused.Open(json_a.string()));
  EXPECT_EQ(reused.run_script, "./json-run.sh");
  ASSERT_OK(reused.Open(json_b.string()));
  EXPECT_TRUE(reused.run_script.empty());
}
#endif

TEST(EditorManagerProjectActionsTest,
     ExternalRunLauncherReceivesExactProjectOutputPath) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp(MakeTempDir("yaze_external_run_launcher"));
  const auto spaced_root = temp.path / "project root with spaces";
  std::filesystem::create_directories(spaced_root);
  const auto project_path = spaced_root / "project.yaze";
  const auto source_rom = spaced_root / "source.sfc";
  const auto output_rom = spaced_root / "built output.sfc";
  const auto capture_path = spaced_root / "launcher-output.txt";
  WriteRomFile(source_rom, "SOURCE");
  WriteRomFile(output_rom, "STALE");
#ifdef _WIN32
  const std::string build_command = WinCopyRomCommand(source_rom, output_rom);
  const std::string run_command = WinCaptureProjectOutputCommand(capture_path);
#else
  const auto build_script = spaced_root / "build.sh";
  const auto run_script = spaced_root / "run_launcher.sh";
  {
    std::ofstream build(build_script);
    build << "#!/bin/sh\n";
    build << "cp \"" << source_rom.string() << "\" \"" << output_rom.string()
          << "\"\n";
  }
  {
    std::ofstream run(run_script);
    run << "#!/bin/sh\n";
    run << "printf '%s' \"$YAZE_PROJECT_OUTPUT\" > \"" << capture_path.string()
        << "\"\n";
  }
  for (const auto& script : {build_script, run_script}) {
    std::filesystem::permissions(script,
                                 std::filesystem::perms::owner_exec |
                                     std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
  }
  const std::string build_command = "./build.sh";
  const std::string run_command = "./run_launcher.sh";
#endif

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "External run";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_target = output_rom.filename().string();
  project->build_script = build_command;
  project->run_script = run_command;
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(capture_path));
  std::string captured = ReadFile(capture_path);
  while (!captured.empty() &&
         (captured.back() == '\r' || captured.back() == '\n' ||
          captured.back() == ' ')) {
    captured.pop_back();
  }
  EXPECT_EQ(captured, output_rom.string());
  const auto run_status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(run_status.state, ProjectWorkflowState::kSuccess);
  EXPECT_NE(run_status.summary.find("External launcher"), std::string::npos);
}

TEST(EditorManagerProjectActionsTest, ExternalRunRequiresSavedProjectSettings) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp(MakeTempDir("yaze_external_run_unsaved"));
  const auto project_path = temp.path / "project.yaze";
  const auto source_rom = temp.path / "source.sfc";
  const auto output_rom = temp.path / "output.sfc";
  WriteRomFile(source_rom);
  WriteRomFile(output_rom, "STALE");
#ifdef _WIN32
  const std::string build_command = WinCopyRomCommand(source_rom, output_rom);
  const std::string run_command = "cmd /c exit 0";
  const std::string alternate_run = "cmd /c exit 7";
#else
  const auto build_script = temp.path / "build.sh";
  const auto run_script = temp.path / "run.sh";
  {
    std::ofstream build(build_script);
    build << "#!/bin/sh\n";
    build << "cp \"" << source_rom.string() << "\" \"" << output_rom.string()
          << "\"\n";
  }
  {
    std::ofstream run(run_script);
    run << "#!/bin/sh\nexit 0\n";
  }
  for (const auto& script : {build_script, run_script}) {
    std::filesystem::permissions(script,
                                 std::filesystem::perms::owner_exec |
                                     std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
  }
  const std::string build_command = "./build.sh";
  const std::string run_command = "./run.sh";
  const std::string alternate_run = "./different-run.sh";
#endif

  auto* project = manager->GetCurrentProject();
  project->name = "External run unsaved settings";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_target = output_rom.filename().string();
  project->build_script = build_command;
  project->run_script = run_command;
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  project->run_script = alternate_run;
  manager->MarkCurrentProjectDirty();
  const auto status = manager->RunCurrentProject();
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("Save project"), std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileDraftStateRoundTripsWithoutClearingModification) {
  ProjectFileEditor editor;
  project::YazeProject project;
  editor.SetProject(&project);
  ASSERT_OK(editor.NewFile());
  editor.set_active(true);

  const ProjectFileEditorState draft = editor.CaptureState();
  ASSERT_TRUE(draft.initialized);
  ASSERT_TRUE(draft.modified);
  ASSERT_TRUE(draft.active);
  ASSERT_FALSE(draft.text.empty());

  editor.ResetForProject(nullptr);
  EXPECT_FALSE(editor.IsInitialized());
  EXPECT_FALSE(editor.IsModified());

  editor.RestoreState(draft, &project);
  const ProjectFileEditorState restored = editor.CaptureState();
  EXPECT_EQ(restored.filepath, draft.filepath);
  EXPECT_EQ(restored.text, draft.text);
  EXPECT_TRUE(restored.initialized);
  EXPECT_TRUE(restored.modified);
  EXPECT_TRUE(restored.active);
}

TEST(EditorManagerProjectActionsTest, ProjectFileSaveIsByteStable) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_file_roundtrip"));
  const auto project_path = temp_dir.path / "roundtrip.yaze";
  const std::string original = "[project]\nname=Round Trip\n\n";
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << original;
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  ASSERT_OK(editor.SaveFile());
  EXPECT_EQ(ReadFile(project_path), original);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileValidationAcceptsSerializedProject) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_validation"));
  const auto project_path = temp_dir.path / "serialized.yaze";
  project::YazeProject project;
  project.name = "Serialized Project";
  ASSERT_OK(project.SaveAs(project_path.string()));
  ASSERT_NE(ReadFile(project_path).find("[sprite_assets]"), std::string::npos);

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  EXPECT_TRUE(editor.CaptureState().validation_errors.empty())
      << ::testing::PrintToString(editor.CaptureState().validation_errors);
  EXPECT_FALSE(editor.IsModified());
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileValidationAcceptsSerializedOptionalSections) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_optional_validation"));
  const auto project_path = temp_dir.path / "optional.yaze";
  project::YazeProject project;
  project.name = "Optional Sections";
  project.graphics_sheets.reserved_sheets = {0x73};
  project.atlas.section_present = true;
  project.zscream_project_file = "original.zsproj";
  project.resource_labels["sprite"]["0x01"] = "Test Sprite";
  ASSERT_OK(project.SaveAs(project_path.string()));
  const std::string serialized = ReadFile(project_path);
  for (const auto* section : {"[graphics_sheets]", "[atlas]",
                              "[zscream_compatibility]", "[labels_sprite]"}) {
    ASSERT_NE(serialized.find(section), std::string::npos) << section;
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  EXPECT_TRUE(editor.CaptureState().validation_errors.empty())
      << ::testing::PrintToString(editor.CaptureState().validation_errors);
  EXPECT_EQ(editor.CaptureState().text, serialized);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileValidationRetainsUnknownAndMalformedDiagnostics) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_validation_errors"));
  const auto project_path = temp_dir.path / "invalid.yaze";
  const std::string original =
      "[workspace_settings]\nshow_grid=true\n[unknown_extension]\n"
      "enabled=true\nmissing_equals\n";
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << original;
    ASSERT_TRUE(out.good());
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.LoadFile(project_path.string()));
  const std::vector<std::string> expected = {
      "Line 3: Unknown section [unknown_extension]",
      "Line 5: Invalid format, expected key=value"};
  EXPECT_EQ(editor.CaptureState().validation_errors, expected);
  EXPECT_EQ(editor.CaptureState().text, original);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileSaveAsRejectsExistingUnrelatedDescriptor) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_file_save_as_collision"));
  const auto project_path = temp_dir.path / "existing.yaze";
  const std::string original = "unrelated project descriptor\n";
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << original;
  }

  ProjectFileEditor editor;
  ASSERT_OK(editor.NewFile());
  const auto status = editor.SaveFileAs(project_path.string());

  EXPECT_EQ(status.code(), absl::StatusCode::kAlreadyExists);
  EXPECT_TRUE(editor.IsModified());
  EXPECT_TRUE(editor.filepath().empty());
  EXPECT_EQ(ReadFile(project_path), original);

  const std::string temp_prefix = project_path.filename().string() + ".tmp.";
  for (const auto& entry : std::filesystem::directory_iterator(temp_dir.path)) {
    EXPECT_NE(entry.path().filename().string().find(temp_prefix), 0u);
  }
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileSaveGuardPreservesDraftOnFailure) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_file_guard"));
  const auto project_path = temp_dir.path / "guarded.yaze";
  ProjectFileEditor editor;
  ASSERT_OK(editor.NewFile());
  editor.SetSaveGuardCallback([](const std::string&, const std::string&) {
    return absl::FailedPreconditionError("conflicting draft");
  });

  auto status = editor.SaveFileAs(project_path.string());
  EXPECT_FALSE(status.ok());
  EXPECT_TRUE(editor.IsModified());
  EXPECT_FALSE(std::filesystem::exists(project_path));
}

TEST(EditorManagerProjectActionsTest,
     ProjectDirtyStateIsSessionOwnedAndSavedBeforeSwitch) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_dirty_sessions"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  const auto project_a = temp_dir.path / "a.yaze";
  WriteRomFile(rom_a, "PROJECT DIRTY A");
  WriteRomFile(rom_b, "PROJECT DIRTY B");

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "Session A Project";
  project->filepath = project_a.string();
  manager->MarkCurrentProjectDirty();

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                "unsaved project settings"),
            std::string::npos);
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_TRUE(std::filesystem::exists(project_a));

  manager->SwitchToSession(0);
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
}

TEST(EditorManagerProjectActionsTest,
     SaveAndContinueRefusesProjectDraftWithoutDestination) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_draft_guard"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  WriteRomFile(rom_a, "PROJECT DRAFT A");
  WriteRomFile(rom_b, "PROJECT DRAFT B");

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);

  auto* file_editor = manager->project_file_editor();
  ASSERT_NE(file_editor, nullptr);
  ASSERT_OK(file_editor->NewFile());
  file_editor->set_active(true);

  manager->SwitchToSession(1);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                "unsaved project-file draft"),
            std::string::npos);
  manager->ConfirmPendingUnsavedSessionActionSaveAndContinue();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(file_editor->IsModified());
  ASSERT_FALSE(manager->toast_manager()->GetHistory().empty());
  EXPECT_NE(manager->toast_manager()->GetHistory().front().message.find(
                "use Save As first"),
            std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     ProjectFileNewAndOpenRefuseToDiscardModifiedDraft) {
  ScopedTempDir temp_dir(MakeTempDir("yaze_project_draft_replace_guard"));
  const auto other_path = temp_dir.path / "other.yaze";
  WriteProjectFile(other_path, "Other Project", temp_dir.path / "other.sfc");

  ProjectFileEditor editor;
  ASSERT_OK(editor.NewFile());
  auto draft = editor.CaptureState();
  draft.text = "sentinel modified draft";
  draft.modified = true;
  editor.RestoreState(draft, nullptr);
  EXPECT_EQ(editor.NewFile().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(editor.LoadFile(other_path.string()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(editor.IsModified());
  EXPECT_TRUE(editor.filepath().empty());
  EXPECT_EQ(editor.CaptureState().text, "sentinel modified draft");
}

TEST(EditorManagerProjectActionsTest,
     RawProjectSaveRebindsSessionBeforeStructuredSave) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_raw_project_rebind"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "RAW REBIND ROM");
  WriteProjectFile(project_path, "Before Raw Save", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();
  auto* editor = manager->project_file_editor();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(editor, nullptr);
  ASSERT_NE(session, nullptr);
  auto* version_manager = session->version_manager.get();

  MakeModifiedProjectDraft(editor, manager->GetCurrentProject(),
                           ProjectFileContents("After Raw Save", rom_path));
  ASSERT_OK(editor->SaveFile());
  EXPECT_EQ(manager->GetCurrentProject()->name, "After Raw Save");
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(session->project_context->name, "After Raw Save");
  EXPECT_EQ(session->version_manager.get(), version_manager);

  ASSERT_OK(manager->SaveProject());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "After Raw Save");
}

TEST(EditorManagerProjectActionsTest, RawProjectSaveRejectsBackingFileChanges) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_raw_project_backing_guard"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto other_rom_path = temp_dir.path / "other.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "RAW BACKING ROM");
  WriteRomFile(other_rom_path, "OTHER BACKING ROM");
  WriteProjectFile(project_path, "Backing Guard", rom_path);
  const std::string descriptor_before = ReadFile(project_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();
  auto* editor = manager->project_file_editor();
  MakeModifiedProjectDraft(
      editor, manager->GetCurrentProject(),
      ProjectFileContents("Backing Guard", other_rom_path));

  EXPECT_EQ(editor->SaveFile().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(editor->IsModified());
  EXPECT_EQ(ReadFile(project_path), descriptor_before);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentProject()->rom_filename, rom_path.string()));
}

TEST(EditorManagerProjectActionsTest,
     RawSaveAsResolvesStructuredAndRawDraftConflict) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_draft_conflict"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto raw_copy_path = temp_dir.path / "raw-copy.yaze";
  WriteRomFile(rom_path, "DRAFT CONFLICT ROM");
  WriteProjectFile(project_path, "Original Project", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();
  auto* editor = manager->project_file_editor();
  MakeModifiedProjectDraft(editor, manager->GetCurrentProject(),
                           ProjectFileContents("Raw Draft", rom_path));
  manager->GetCurrentProject()->name = "Structured Draft";
  manager->MarkCurrentProjectDirty();

  EXPECT_EQ(editor->SaveFile().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager->SaveProject().code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_OK(editor->SaveFileAs(raw_copy_path.string()));
  EXPECT_FALSE(editor->IsModified());
  ASSERT_OK(manager->SaveProject());

  project::YazeProject structured;
  project::YazeProject raw_copy;
  ASSERT_OK(structured.Open(project_path.string()));
  ASSERT_OK(raw_copy.Open(raw_copy_path.string()));
  EXPECT_EQ(structured.name, "Structured Draft");
  EXPECT_EQ(raw_copy.name, "Raw Draft");
}

TEST(EditorManagerProjectActionsTest, AutosavePersistsProjectOnlyWork) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_only_autosave"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "PROJECT AUTOSAVE ROM");
  WriteProjectFile(project_path, "Before Autosave", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();

  manager->GetCurrentProject()->name = "After Autosave";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->AutosaveActiveSession());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_NE(manager->project_file_editor()->CaptureState().text.find(
                "name=After Autosave"),
            std::string::npos);

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "After Autosave");
}

TEST(EditorManagerProjectActionsTest,
     DungeonRoomRenameMarksAuthoritativeProjectAndSurvivesSave) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_room_rename"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto other_rom = temp_dir.path / "other.sfc";
  WriteRomFile(rom_path, "ROOM RENAME ROM");
  WriteRomFile(other_rom, "ROOM RENAME OTHER");
  WriteProjectFile(project_path, "Room Rename", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_FALSE(manager->IsCurrentProjectDirty());

  auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::string("Flooded Hall")));
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(
      dungeon_project_labels::GetRoomLabel(manager->GetCurrentProject(), 0x25),
      "Flooded Hall");

  // Save Project serializes EditorManager's project, not the session copy.
  ASSERT_OK(manager->SaveProject());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  {
    project::YazeProject reopened;
    ASSERT_OK(reopened.Open(project_path.string()));
    EXPECT_EQ(dungeon_project_labels::GetRoomLabel(&reopened, 0x25),
              "Flooded Hall");
  }

  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::nullopt));
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->SaveProject());
  {
    project::YazeProject reopened;
    ASSERT_OK(reopened.Open(project_path.string()));
    EXPECT_FALSE(dungeon_project_labels::HasCustomRoomLabel(&reopened, 0x25));
  }

  // A dungeon editor whose session is not active must not edit the project
  // that another session owns.
  ASSERT_OK(manager->OpenRomOrProject(other_rom.string()));
  const auto refused =
      dungeon->ApplyRoomLabelEdit(0x25, std::string("Wrong Session"));
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_FALSE(dungeon_project_labels::HasCustomRoomLabel(
      manager->GetCurrentProject(), 0x25));
}

#ifdef YAZE_WITH_JSON
TEST(EditorManagerProjectActionsTest,
     DungeonAssignmentAndSavedSwapUpdateTheDungeonList) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_room_ownership"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto other_rom = temp_dir.path / "other.sfc";
  WriteRomFile(rom_path, "ROOM OWNER ROM");
  WriteRomFile(other_rom, "ROOM OWNER OTHER");
  WriteProjectFile(project_path, "Room Owner", rom_path);
  const auto planning = temp_dir.path / "Docs" / "Dev" / "Planning";
  std::filesystem::create_directories(planning);
  const auto list = planning / "dungeons.json";
  std::ofstream(list, std::ios::binary) << R"json({
  "dungeons": [
    {"id": "D1", "name": "Grotto", "vanilla_name": "", "rooms": [
      {"id": "0x25", "name": "Grotto — Hall", "grid_row": 2, "grid_col": 5,
       "type": "normal", "palette": 0, "blockset": 0, "spriteset": 0,
       "tag1": 0, "tag2": 0}],
     "stairs": [], "holewarps": [], "doors": []},
    {"id": "D2", "name": "Castle", "vanilla_name": "", "rooms": [
      {"id": "0x30", "name": "Castle — Gate", "grid_row": 3, "grid_col": 0,
       "type": "normal", "palette": 0, "blockset": 0, "spriteset": 0,
       "tag1": 0, "tag2": 0}],
     "stairs": [], "holewarps": [], "doors": []}]
})json";
  const auto original = ReadFile(list);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  const auto owner = [&](int room) {
    return dungeon_project_labels::GetDungeonNameForRoom(
        manager->GetCurrentProject(), room);
  };
  const auto grotto = owner(0x25);
  const auto castle = owner(0x30);
  ASSERT_FALSE(grotto.empty());
  ASSERT_NE(grotto, castle);

  // Move, then undo and redo: the open project follows each time.
  ASSERT_OK(dungeon->AssignRoomToDungeon(0x25, "D2", std::nullopt));
  EXPECT_EQ(owner(0x25), castle);
  const auto moved = ReadFile(list);
  EXPECT_NE(moved, original);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(ReadFile(list), original);
  EXPECT_EQ(owner(0x25), grotto);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(ReadFile(list), moved);
  ASSERT_OK(dungeon->Undo());

  // A new dungeon starts with an unlisted room, and a room can leave the list.
  ASSERT_OK(dungeon->AssignRoomToDungeon(
      0x40, "", core::NewDungeon{"CRYPT", "Church Crypt"}));
  EXPECT_NE(owner(0x40).find("Church Crypt"), std::string::npos);
  ASSERT_OK(dungeon->AssignRoomToDungeon(0x40, "", std::nullopt));
  EXPECT_TRUE(owner(0x40).empty());
  EXPECT_FALSE(dungeon->AssignRoomToDungeon(0x40, "NOPE", std::nullopt).ok());

  // A swap reaches the list only when published, and blocks moves until then.
  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::string("My Hall")));
  const auto before_swap = ReadFile(list);
  dungeon->TrackRoomSwap(0x25, 0x30);
  EXPECT_EQ(ReadFile(list), before_swap);
  EXPECT_TRUE(absl::IsFailedPrecondition(
      dungeon->AssignRoomToDungeon(0x40, "D1", std::nullopt)));
  ASSERT_OK(dungeon->PublishRoomSwapOwnership());
  EXPECT_EQ(owner(0x25), castle);
  EXPECT_EQ(owner(0x30), grotto);
  EXPECT_EQ(
      dungeon_project_labels::GetRoomLabel(manager->GetCurrentProject(), 0x30),
      "My Hall");
  EXPECT_FALSE(dungeon_project_labels::HasCustomRoomLabel(
      manager->GetCurrentProject(), 0x25));

  // An undone swap leaves nothing to publish.
  const auto published = ReadFile(list);
  dungeon->TrackRoomSwap(0x25, 0x30);
  dungeon->TrackRoomSwap(0x30, 0x25);
  ASSERT_OK(dungeon->PublishRoomSwapOwnership());
  EXPECT_EQ(ReadFile(list), published);

  // Undo never overwrites an edit made elsewhere.
  ASSERT_OK(dungeon->AssignRoomToDungeon(0x40, "D1", std::nullopt));
  std::ofstream(list, std::ios::binary | std::ios::app) << "\n";
  const auto outside = ReadFile(list);
  EXPECT_FALSE(dungeon->Undo().ok());
  EXPECT_EQ(ReadFile(list), outside);

  // Another session's project is off limits.
  ASSERT_OK(manager->SaveProject());
  const size_t project_session = manager->GetCurrentSessionId();
  ASSERT_OK(manager->OpenRomOrProject(other_rom.string()));
  ASSERT_NE(manager->GetCurrentSessionId(), project_session);
  EXPECT_TRUE(absl::IsFailedPrecondition(
      dungeon->AssignRoomToDungeon(0x25, "D1", std::nullopt)));
  EXPECT_EQ(ReadFile(list), outside);
}

TEST(EditorManagerProjectActionsTest, SwappedRoomNamesFollowUnlistedRooms) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_room_names"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "ROOM NAME ROM");
  WriteProjectFile(project_path, "Room Names", rom_path);
  const auto planning = temp_dir.path / "Docs" / "Dev" / "Planning";
  std::filesystem::create_directories(planning);
  const auto list = planning / "dungeons.json";
  std::ofstream(list, std::ios::binary) << R"json({
  "dungeons": [
    {"id": "D1", "name": "Grotto", "vanilla_name": "", "rooms": [
      {"id": "0x25", "name": "Grotto — Hall", "grid_row": 2, "grid_col": 5,
       "type": "normal", "palette": 0, "blockset": 0, "spriteset": 0,
       "tag1": 0, "tag2": 0}],
     "stairs": [], "holewarps": [], "doors": []}]
})json";
  // The label file repeats the dungeon's name and names a room outside it.
  std::ofstream(planning / "oracle_resource_labels.json", std::ios::binary)
      << R"json({"room": {"0x25": "Grotto — Hall",
                          "0x50": "Fairy Fountain — Room $050",
                          "0x60": "Room $060"}})json";
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  const auto name = [&](int room) {
    return dungeon_project_labels::GetRoomLabel(manager->GetCurrentProject(),
                                                room);
  };
  const auto swap = [&](int first, int second) {
    dungeon->TrackRoomSwap(first, second);
    ASSERT_OK(dungeon->PublishRoomSwapOwnership());
  };
  const auto expect_original = [&] {
    EXPECT_EQ(name(0x25), "Grotto — Hall");
    EXPECT_EQ(name(0x50), "Fairy Fountain — Room $050");
    EXPECT_EQ(name(0x60), "Room $060");
    for (const int room : {0x25, 0x50, 0x60}) {
      EXPECT_FALSE(dungeon_project_labels::HasCustomRoomLabel(
          manager->GetCurrentProject(), room))
          << room;
    }
  };
  expect_original();

  // A dungeon room trades with a free one: its old number keeps no name.
  swap(0x25, 0x60);
  EXPECT_EQ(name(0x60), "Grotto — Hall");
  EXPECT_EQ(name(0x25), "Room $025");
  swap(0x25, 0x60);
  expect_original();

  // Neither room is in a dungeon.
  swap(0x50, 0x60);
  EXPECT_EQ(name(0x60), "Fairy Fountain — Room $060");
  EXPECT_EQ(name(0x50), "Room $050");
  swap(0x60, 0x50);
  expect_original();

  // A dungeon room trades with a named one, and the names survive a reopen.
  swap(0x25, 0x50);
  EXPECT_EQ(name(0x50), "Grotto — Hall");
  EXPECT_EQ(name(0x25), "Fairy Fountain — Room $025");
  ASSERT_OK(manager->SaveProject());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(dungeon_project_labels::GetRoomLabel(&reopened, 0x50),
            "Grotto — Hall");
  EXPECT_EQ(dungeon_project_labels::GetRoomLabel(&reopened, 0x25),
            "Fairy Fountain — Room $025");
  swap(0x25, 0x50);
  expect_original();
}
#endif

TEST(EditorManagerProjectActionsTest,
     DungeonRoomRenameAndResetRefreshGlobalRoomLabel) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_room_label_refresh"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  const auto other_rom = temp_dir.path / "other.sfc";
  WriteRomFile(rom_path, "ROOM LABEL REFRESH ROM");
  WriteRomFile(other_rom, "ROOM LABEL REFRESH OTHER");
  WriteProjectFile(project_path, "Room Label Refresh", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  const std::string default_label = zelda3::GetRoomLabel(0x25);
  ASSERT_NE(default_label, "Lyra Native Rename");

  auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);

  // Matrix captions, search, and navigation read the global provider, so a
  // rename must be visible there without reopening the project.
  ASSERT_OK(
      dungeon->ApplyRoomLabelEdit(0x25, std::string("Lyra Native Rename")));
  EXPECT_EQ(zelda3::GetRoomLabel(0x25), "Lyra Native Rename");
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());

  ASSERT_OK(dungeon->ApplyRoomLabelEdit(0x25, std::nullopt));
  EXPECT_EQ(zelda3::GetRoomLabel(0x25), default_label);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());

  // Opening another ROM over unsaved project work only queues a prompt.
  ASSERT_OK(manager->SaveProject());
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  const size_t project_session_id = manager->GetCurrentSessionId();
  ASSERT_OK(manager->OpenRomOrProject(other_rom.string()));
  ASSERT_NE(manager->GetCurrentSessionId(), project_session_id);
  const std::string other_session_label = zelda3::GetRoomLabel(0x25);

  const auto refused =
      dungeon->ApplyRoomLabelEdit(0x25, std::string("Wrong Session"));
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_EQ(zelda3::GetRoomLabel(0x25), other_session_label);
}

TEST(EditorManagerProjectActionsTest,
     StructuredSaveRebasesRawDraftBeforeLaterRawSave) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_structured_save_raw_rebase"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "STRUCTURED REBASE ROM");
  WriteProjectFile(project_path, "Before Structured Save", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  manager->ShowProjectFileEditor();

  manager->GetCurrentProject()->name = "After Structured Save";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveProject());

  auto* editor = manager->project_file_editor();
  auto raw_state = editor->CaptureState();
  EXPECT_NE(raw_state.text.find("name=After Structured Save"),
            std::string::npos);
  const auto autosave_pos = raw_state.text.find("autosave_enabled=false");
  ASSERT_NE(autosave_pos, std::string::npos);
  raw_state.text.replace(autosave_pos,
                         std::string("autosave_enabled=false").size(),
                         "autosave_enabled=true");
  raw_state.modified = true;
  editor->RestoreState(raw_state, manager->GetCurrentProject());
  ASSERT_OK(editor->SaveFile());

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "After Structured Save");
  EXPECT_TRUE(reopened.workspace_settings.autosave_enabled);
}

TEST(EditorManagerProjectActionsTest,
     StructuredSaveAsRebasesCleanRawProjectEditor) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_structured_save_as_rebase"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto old_project_path = temp_dir.path / "old.yaze";
  const auto new_project_path = temp_dir.path / "new.yaze";
  WriteRomFile(rom_path, "SAVE AS REBASE ROM");
  WriteProjectFile(old_project_path, "Save As Project", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(old_project_path.string()));
  manager->ShowProjectFileEditor();
  ASSERT_FALSE(manager->project_file_editor()->IsModified());
  manager->GetCurrentProject()->name = "Updated Save As Project";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveProjectAs(new_project_path.string()));

  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->project_file_editor()->filepath(), new_project_path.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_file_editor_state.filepath, new_project_path.string()));
  EXPECT_NE(manager->project_file_editor()->CaptureState().text.find(
                "name=Updated Save As Project"),
            std::string::npos);
  EXPECT_FALSE(manager->project_file_editor()->IsModified());
}

TEST(EditorManagerProjectActionsTest, RefusesUnpolledReplacementAndRecovers) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  namespace fs = std::filesystem;
  ScopedTempDir temp_dir(MakeTempDir("external_project_replace"));
  auto dir = temp_dir.path;
  auto path = dir / "vanilla.sfc";
  auto file = dir / "recovery.yaze";
  WriteRomFile(path);
  fs::resize_file(path, 1024 * 1024);
  ASSERT_OK(manager->CreateNewProjectFromRom("Vanilla ROM Hack", path.string(),
                                             "Recovery", file.string()));
  manager->PollExternalRomChangeForTest();
  auto* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  std::string disk = ReadFile(path);
  const auto descriptor = ReadFile(file);
  ASSERT_GT(disk.size(), 0x1235u);
  auto local = static_cast<uint8_t>(disk[0x1235] ^ 0x33);
  ASSERT_OK(rom->WriteByte(0x1235, local));
  ASSERT_TRUE(rom->dirty());
  disk[0x1234] ^= 0x5a;
  auto tmp = dir / "replacement.sfc";
  std::ofstream(tmp, std::ios::binary) << disk;
  fs::rename(tmp, path);
  // Save before the next watcher tick. The destination check must still fire.
  const auto blocked = manager->SaveRom();
  ASSERT_TRUE(absl::IsCancelled(blocked)) << blocked;
  EXPECT_TRUE(ReadFile(path) == disk);
  EXPECT_TRUE(ReadFile(file) == descriptor);
  EXPECT_TRUE(rom->dirty());
  EXPECT_EQ(rom->vector()[0x1235], local);
  ASSERT_OK(manager->DiscardAndReloadExternalRomNow());
  rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_TRUE(std::string(rom->vector().begin(), rom->vector().end()) == disk);
  EXPECT_FALSE(rom->dirty());
  EXPECT_FALSE(manager->external_rom_dirty_conflict_pending());
  ASSERT_OK(manager->SaveProject(false));
  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(
      file.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_TRUE(std::string(rom->vector().begin(), rom->vector().end()) == disk);
  EXPECT_TRUE(ReadFile(path) == disk);
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectFromRomPersistsAndAdoptsSessionContext) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_adoption"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "oracle-test.yaze";
  WriteRomFile(rom_path, "CREATE PROJECT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom("Vanilla ROM Hack",
                                             rom_path.string(), "Oracle Test",
                                             project_path.string()));
  ASSERT_TRUE(std::filesystem::exists(project_path));
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Oracle Test");
  EXPECT_EQ(session->project_context->name, "Oracle Test");
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_context->filepath, project_path.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_context->rom_filename, rom_path.string()));
  EXPECT_EQ(manager->GetVersionManager(), session->version_manager.get());

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(project_path.string()));
  EXPECT_EQ(reopened.name, "Oracle Test");
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.rom_filename, rom_path.string()));
}

// Opening a project must not run `git init`. The project file carries
// git_repository=. the way a copied Oracle of Secrets folder does, so that
// value alone must not count as opting in.
TEST(EditorManagerProjectActionsTest,
     OpenProjectWithoutGitDoesNotCreateRepository) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_open_project_no_git"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "NO GIT ROM");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << ProjectFileContents("No Git", rom_path)
        << "\n[build]\ngit_repository=.\ntrack_changes=true\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_FALSE(std::filesystem::exists(temp_dir.path / ".git"));

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  EXPECT_FALSE(std::filesystem::exists(temp_dir.path / ".git"));
  ASSERT_NE(manager->GetVersionManager(), nullptr);
  EXPECT_FALSE(manager->GetVersionManager()->IsGitInitialized());
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectDoesNotCreateGitRepository) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_create_project_no_git"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "created.yaze";
  WriteRomFile(rom_path, "CREATE NO GIT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", rom_path.string(), "Created", project_path.string()));

  ASSERT_TRUE(std::filesystem::exists(project_path));
  EXPECT_FALSE(std::filesystem::exists(temp_dir.path / ".git"));
  ASSERT_NE(manager->GetVersionManager(), nullptr);
  EXPECT_FALSE(manager->GetVersionManager()->IsGitInitialized());
}

// A project folder that is already a repository keeps working: open records
// it in git_repository, and the check resolves against the project directory
// rather than the test's working directory.
TEST(EditorManagerProjectActionsTest, OpenProjectAdoptsExistingGitRepository) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_open_project_existing_git"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  // A .git entry is all the adopt check reads; no git process runs.
  std::filesystem::create_directories(temp_dir.path / ".git");
  WriteRomFile(rom_path, "EXISTING GIT ROM");
  WriteProjectFile(project_path, "Existing Git", rom_path);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  EXPECT_EQ(manager->GetCurrentProject()->git_repository, ".");
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(session->project_context->git_repository, ".");
  ASSERT_NE(manager->GetVersionManager(), nullptr);
  EXPECT_TRUE(manager->GetVersionManager()->IsGitInitialized());
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectRoutesToGuidedDialogWithoutMutatingSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_guided_project_creation"));
  const auto rom_path = temp_dir.path / "game.sfc";
  WriteRomFile(rom_path, "GUIDED PROJECT ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));

  Rom* const rom = manager->GetCurrentRom();
  const size_t session_id = manager->GetCurrentSessionId();
  const size_t session_count =
      manager->session_coordinator()->GetTotalSessionCount();
  const std::string project_name = manager->GetCurrentProject()->name;
  const std::string project_path = manager->GetCurrentProject()->filepath;
  ASSERT_NE(manager->ui_coordinator(), nullptr);
  ASSERT_FALSE(manager->ui_coordinator()->IsNewProjectDialogOpen());

  ASSERT_OK(manager->CreateNewProject("ZSCustomOverworld v3"));

  EXPECT_TRUE(manager->ui_coordinator()->IsNewProjectDialogOpen());
  EXPECT_EQ(manager->GetCurrentRom(), rom);
  EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            session_count);
  EXPECT_EQ(manager->GetCurrentProject()->name, project_name);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, project_path);
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectReusesAlreadyLoadedRawRomSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_raw_reuse"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "CREATE REUSE ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  const size_t session_count =
      manager->session_coordinator()->GetTotalSessionCount();

  ASSERT_OK(manager->CreateNewProjectFromRom("ZSCustomOverworld v3",
                                             rom_path.string(), "Reuse Project",
                                             project_path.string()));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            session_count);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Reuse Project");
  EXPECT_TRUE(std::filesystem::exists(project_path));
  EXPECT_TRUE(manager->GetCurrentProject()
                  ->feature_flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(manager->GetCurrentProject()->feature_flags.kSaveAllPalettes);
  EXPECT_TRUE(manager->GetCurrentProject()->feature_flags.kSaveGfxGroups);
}

TEST(EditorManagerProjectActionsTest, Revision5CreationRequiresMatchingRom) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir dir(MakeTempDir("yaze_page_tile16_creation"));
  const auto rom = dir.path / "game.sfc";
  const auto descriptor = dir.path / "test.yaze";
  auto create = [&] {
    return manager->CreateNewProjectFromRom(
        NewProjectDialog::kPageTile16Template, rom.string(), "Test",
        descriptor.string());
  };
  WriteRomFile(rom, "ORDINARY ROM");
  EXPECT_TRUE(absl::IsFailedPrecondition(create()));
  EXPECT_FALSE(std::filesystem::exists(descriptor));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 0u);

  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.AddPageTile16();
  fixture.Seal();
  {
    std::ofstream out(rom, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  const auto mismatched = manager->CreateNewProjectFromRom(
      "Yaze Expanded", rom.string(), "wrong profile", descriptor.string());
  EXPECT_TRUE(absl::IsFailedPrecondition(mismatched));
  EXPECT_NE(mismatched.message().find("Revision 5"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(descriptor));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 0u);
  ASSERT_OK(create());
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(manager->GetCurrentRom()->experimental_page_tile16());
  project::YazeProject saved;
  ASSERT_OK(saved.Open(descriptor.string()));
  EXPECT_TRUE(saved.experimental_page_tile16);
  EXPECT_EQ(saved.rom_metadata.expected_hash,
            util::ComputeSha1Hex(fixture.bytes.data(), fixture.bytes.size()));
  EXPECT_TRUE(saved.feature_flags.overworld.kEnableSpecialWorldExpansion);

  auto changed = fixture.bytes;
  changed[0x1234] ^= 1;
  const std::pair<uint32_t, uint32_t> allowed[] = {{0x1234, 0x1235}};
  ASSERT_OK(manager->GetCurrentRom()->CommitNativeNonOverworldImage(
      fixture.bytes, std::move(changed), allowed));
  const auto original = ReadFile(descriptor);
  {
    std::ofstream external(descriptor, std::ios::app | std::ios::binary);
    external << "\n# external edit\n";
  }
  EXPECT_TRUE(absl::IsFailedPrecondition(manager->SaveRom()));
  EXPECT_EQ(util::ComputeFileSha1Hex(rom.string()),
            saved.rom_metadata.expected_hash);
  EXPECT_EQ(ReadFile(descriptor), original + "\n# external edit\n");
  manager->CancelDescriptorConflict();
  std::ofstream(descriptor, std::ios::binary) << original;
  ASSERT_OK(manager->SaveCurrentSession(/*allow_dialogs=*/false));
  project::YazeProject edited;
  ASSERT_OK(edited.Open(descriptor.string()));
  EXPECT_NE(saved.rom_metadata.expected_hash,
            edited.rom_metadata.expected_hash);
  EXPECT_EQ(edited.rom_metadata.expected_hash,
            util::ComputeFileSha1Hex(rom.string()));

  auto next = manager->GetCurrentRom()->vector();
  next[0x1234] ^= 1;
  ASSERT_OK(manager->GetCurrentRom()->CommitNativeNonOverworldImage(
      manager->GetCurrentRom()->vector(), std::move(next), allowed));
  ASSERT_OK(manager->SaveRomAs(rom.string()));
  project::YazeProject updated;
  ASSERT_OK(updated.Open(descriptor.string()));
  EXPECT_NE(edited.rom_metadata.expected_hash,
            updated.rom_metadata.expected_hash);
  EXPECT_EQ(updated.rom_metadata.expected_hash,
            util::ComputeFileSha1Hex(rom.string()));
  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(manager->GetCurrentRom()->experimental_page_tile16());
}

TEST(EditorManagerProjectActionsTest,
     CreateNewProjectRollsBackAndCanRetryAfterDescriptorFinalizeFailure) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_retry"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto blocker = temp_dir.path / "not_a_directory";
  const auto failed_project_path = blocker / "cannot-create.yaze";
  const auto valid_project_path = temp_dir.path / "retry-succeeded.yaze";
  WriteRomFile(rom_path, "CREATE RETRY ROM");
  {
    std::ofstream out(blocker, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "blocker";
  }

  const auto first_status = manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", rom_path.string(), "Retry Project",
      failed_project_path.string());
  EXPECT_FALSE(first_status.ok());
  EXPECT_FALSE(std::filesystem::exists(failed_project_path));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const raw_rom = manager->GetCurrentRom();
  ASSERT_NE(raw_rom, nullptr);
  EXPECT_FALSE(manager
                   ->CreateNewProjectFromRom("ZSCustomOverworld v3",
                                             rom_path.string(), "Retry Project",
                                             failed_project_path.string())
                   .ok());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentRom(), raw_rom);
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());

  ASSERT_OK(manager->CreateNewProjectFromRom("ZSCustomOverworld v3",
                                             rom_path.string(), "Retry Project",
                                             valid_project_path.string()));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  EXPECT_TRUE(std::filesystem::exists(valid_project_path));
  EXPECT_EQ(manager->GetCurrentProject()->name, "Retry Project");
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      session->project_context->filepath, valid_project_path.string()));
  EXPECT_TRUE(session->project_context->feature_flags.kSaveAllPalettes);
}

TEST(EditorManagerProjectActionsTest,
     RomLoadOptionsProjectCreationDoesNotReusePriorProjectState) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_sequential_project_creation"));
  const auto first_rom_path = temp_dir.path / "first.sfc";
  const auto second_rom_path = temp_dir.path / "second.sfc";
  const auto first_project_path = temp_dir.path / "first.yaze";
  const auto second_project_path = temp_dir.path / "second.yaze";
  WriteRomFile(first_rom_path, "FIRST PROJECT ROM");
  WriteRomFile(second_rom_path, "SECOND PROJECT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", first_rom_path.string(), "First Project",
      first_project_path.string()));
  EXPECT_EQ(manager->GetCurrentProject()->music_persistence.storage_key,
            "First_Project_music");

  // Loading another raw ROM is the state immediately before the load-options
  // dialog confirms its optional "Create associated project" action.
  ASSERT_OK(manager->OpenRomOrProject(second_rom_path.string()));
  ASSERT_OK(manager->FinalizeNewProject("Second Project",
                                        second_project_path.string()));

  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(second_project_path.string()));
  EXPECT_EQ(reopened.music_persistence.storage_key, "Second_Project_music");
  EXPECT_NE(reopened.music_persistence.storage_key, "First_Project_music");
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.rom_filename, second_rom_path.string()));
}

// Interactive opens (File > Open, Recent Files, drag and drop) ask for load
// options. Startup files and automation pass kNoPrompt and never wait on the
// dialog.
TEST(EditorManagerProjectActionsTest,
     RawRomOpenAsksForLoadOptionsOnlyWhenPrompted) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  // Reopening an open path only activates its session, so each open uses its
  // own file.
  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_prompt"));
  const auto quiet_rom_path = temp_dir.path / "quiet.sfc";
  const auto asked_rom_path = temp_dir.path / "asked.sfc";
  WriteRomFile(quiet_rom_path, "QUIET ROM");
  WriteRomFile(asked_rom_path, "ASKED ROM");

  ASSERT_OK(manager->OpenRomOrProject(
      quiet_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());

  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), asked_rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
}

// A choice remembered for a ROM file applies before assets load and replaces
// the dialog. It sets flags only; it never changes the ROM.
TEST(EditorManagerProjectActionsTest,
     RememberedRomLoadChoiceSkipsLoadOptionsAndLeavesRomUnchanged) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };

  ScopedTempDir temp_dir(MakeTempDir("yaze_remembered_load_options"));
  const auto rom_path = temp_dir.path / "remembered.sfc";
  WriteRomFile(rom_path, "REMEMBERED ROM");

  Rom probe;
  ASSERT_OK(probe.LoadFromFile(rom_path.string()));
  const int zso_byte = zelda3::OverworldVersionHelper::GetAsmVersion(probe);
  RomLoadOptionsDialog::LoadOptions options;
  options.enable_custom_overworld = true;
  options.save_gfx_groups = true;
  options.selected_preset = "ZSCustomOverworld v3 (Recommended)";
  manager->user_settings()
      .prefs()
      .rom_load_choices[RomLoadOptionsDialog::RomChoiceKey(rom_path.string())] =
      RomLoadOptionsDialog::EncodeRememberedChoice(options, zso_byte);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(core::FeatureFlags::get().overworld.kLoadCustomOverworld);
  EXPECT_TRUE(core::FeatureFlags::get().kSaveGfxGroups);
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(zelda3::OverworldVersionHelper::GetAsmVersion(*rom), zso_byte);
}

// A new project owns its feature flags, so creating one from a ROM never asks
// for load options.
TEST(EditorManagerProjectActionsTest, ProjectCreationFromRomSkipsLoadOptions) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_load_options"));
  const auto rom_path = temp_dir.path / "created.sfc";
  const auto project_path = temp_dir.path / "created.yaze";
  WriteRomFile(rom_path, "CREATED PROJECT ROM");

  ASSERT_OK(manager->CreateNewProjectFromRom(
      "Vanilla ROM Hack", rom_path.string(), "Created Project",
      project_path.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
}

// The unsaved-work guard replays an open after the user decides. The replay
// keeps the caller's prompt choice in both directions.
TEST(EditorManagerProjectActionsTest,
     GuardedRawRomOpenReplayKeepsPromptChoice) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_guarded_load_options"));
  const auto first_rom_path = temp_dir.path / "first.sfc";
  const auto quiet_rom_path = temp_dir.path / "quiet.sfc";
  const auto asked_rom_path = temp_dir.path / "asked.sfc";
  WriteRomFile(first_rom_path, "FIRST GUARDED ROM");
  WriteRomFile(quiet_rom_path, "QUIET GUARDED ROM");
  WriteRomFile(asked_rom_path, "ASKED GUARDED ROM");

  ASSERT_OK(manager->OpenRomOrProject(
      first_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  manager->GetCurrentRom()->set_dirty(true);

  ASSERT_OK(manager->OpenRomOrProject(
      quiet_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), quiet_rom_path.string()));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());

  manager->GetCurrentRom()->set_dirty(true);
  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), asked_rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
}

}  // namespace
}  // namespace yaze::editor
