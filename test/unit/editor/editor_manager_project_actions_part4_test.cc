#include "unit/editor/editor_manager_project_actions_test_support.h"

namespace yaze::editor {
namespace {

using namespace project_actions_test_support;

TEST_F(EditorControlRomSwapTest, CellsReadReportsLiveTilesWithoutWrites) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  // An unsaved edit in memory is what a reader must see.
  uint16_t& edited = editor->overworld().GetMapTiles(0)[2][8];
  edited = edited == 1 ? 2 : 1;
  const uint16_t live = edited;
  const auto rom_bytes_before = manager_->GetCurrentRom()->vector();
  const std::string rom_file_before = ReadFile(rom_path_);

  const auto some = Execute({{"command", "overworld.cells.read"},
                             {"map_id", 0},
                             {"cells", {{{"x", 2}, {"y", 8}}}}});
  ASSERT_EQ(some["http_status"], 200) << some.dump();
  ASSERT_EQ(some["cells"].size(), 1u);
  EXPECT_EQ(some["cells"][0]["tile16"], live);
  EXPECT_EQ(some["state"]["rom_sha256"], State()["rom_sha256"]);

  const auto all =
      Execute({{"command", "overworld.cells.read"}, {"map_id", 0}});
  ASSERT_EQ(all["http_status"], 200) << all.dump();
  ASSERT_EQ(all["cells"].size(), 1024u);
  EXPECT_EQ(all["cells"][8 * 32 + 2]["tile16"], live);  // row-major

  for (const auto& bad :
       {nlohmann::json{{"command", "overworld.cells.read"}, {"map_id", 0x1000}},
        nlohmann::json{{"command", "overworld.cells.read"},
                       {"map_id", 0},
                       {"cells", {{{"x", 32}, {"y", 0}}}}},
        nlohmann::json{{"command", "overworld.cells.read"}, {"map_id", "0"}}}) {
    const auto refused = Execute(bad);
    EXPECT_EQ(refused["http_status"], 400)
        << bad.dump() << " -> " << refused.dump();
    EXPECT_FALSE(refused.contains("cells")) << refused.dump();
  }
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_bytes_before);
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
}

TEST_F(EditorControlRomSwapTest,
       CapabilitiesAndNavigationValidationRejectBadInputs) {
  const auto status = Execute({{"command", "status"}});
  ASSERT_EQ(status["http_status"], 200);
  const auto& commands = status["capabilities"]["commands"];
  for (const char* expected_cmd :
       {"editor.switch", "panel.open", "overworld.select", "graphics.select",
        "sprite.select", "wall_kit.preview", "review.publish", "review.list",
        "review.dismiss"}) {
    EXPECT_NE(std::find(commands.begin(), commands.end(), expected_cmd),
              commands.end())
        << expected_cmd;
  }

  // editor.switch supports Planning, Oracle, Dungeon, etc., and rejects unknown.
  const auto sw_plan =
      Execute({{"command", "editor.switch"}, {"editor", "Planning"}});
  EXPECT_EQ(sw_plan["http_status"], 200) << sw_plan.dump();
  EXPECT_EQ(sw_plan["category"], "Planning");
  EXPECT_TRUE(sw_plan["switched"].is_boolean());

  const auto sw_oracle =
      Execute({{"command", "editor.switch"}, {"editor", "Oracle"}});
  EXPECT_EQ(sw_oracle["http_status"], 200) << sw_oracle.dump();
  EXPECT_EQ(sw_oracle["editor"], "Oracle");
  EXPECT_TRUE(sw_oracle["switched"].is_boolean());
  EXPECT_TRUE(sw_oracle["opened_panels"].is_array());

  EXPECT_EQ(Execute({{"command", "editor.switch"},
                     {"editor", "Bogus"}})["http_status"],
            400);

  // panel.open opens a registered panel ID and rejects unknown / non-bool focus.
  const auto opened = Execute({{"command", "panel.open"},
                               {"panel", "agent.review_boards"},
                               {"focus", true}});
  EXPECT_EQ(opened["http_status"], 200) << opened.dump();
  EXPECT_TRUE(opened["panel_visible"].get<bool>());
  EXPECT_EQ(Execute({{"command", "panel.open"},
                     {"panel", "no.such.panel"}})["http_status"],
            404);
  EXPECT_EQ(Execute({{"command", "panel.open"},
                     {"panel", "agent.review_boards"},
                     {"focus", "yes"}})["http_status"],
            400);

  // Strict validation on overworld.select, graphics.select, sprite.select,
  // and wall_kit.preview.
  for (const auto& bad : std::vector<nlohmann::json>{
           {{"command", "overworld.select"}, {"map_id", 0xC0}},
           {{"command", "overworld.tail.status"}},
           {{"command", "overworld.tail.status"}, {"map_id", 0x10}},
           {{"command", "overworld.tail.status"}, {"map_id", true}},
           {{"command", "dungeon.minecart.read"}},
           {{"command", "dungeon.minecart.read"}, {"room_id", -1}},
           {{"command", "dungeon.water.read"}, {"room_id", true}},
           {{"command", "dungeon.water.read"}, {"room_id", 256}},
           {{"command", "message.read"}},
           {{"command", "message.read"}, {"message_id", -1}},
           {{"command", "message.read"}, {"message_id", 70000}},
           {{"command", "message.read"}, {"message_id", true}},
           {{"command", "dungeon.custom_object.read"}},
           {{"command", "dungeon.custom_object.read"}, {"object_id", -1}},
           {{"command", "dungeon.custom_object.read"}, {"object_id", 256}},
           {{"command", "dungeon.custom_object.admit"}},
           {{"command", "dungeon.custom_object.admit"}, {"object_id", -1}},
           {{"command", "dungeon.custom_object.admit"},
            {"object_id", 0x6E},
            {"filenames", "prison_table.bin"}},
           {{"command", "overworld.select"}, {"map_id", true}},
           {{"command", "overworld.select"}, {"map_id", 0}, {"tile_x", 5}},
           {{"command", "overworld.select"}, {"map_id", 0}, {"tile16_id", 7}},
           {{"command", "overworld.select"}, {"map_id", 0}, {"quadrant", 0}},
           {{"command", "overworld.select"},
            {"map_id", 0},
            {"tile16_id", 7},
            {"quadrant", 4}},
           {{"command", "overworld.select"},
            {"map_id", 0},
            {"tile16_id", -1},
            {"quadrant", 1}},
           {{"command", "overworld.select"},
            {"map_id", 0},
            {"tile16_id", 7},
            {"quadrant", 1},
            {"mode", "focused"}},
           {{"command", "graphics.select"}},
           {{"command", "graphics.select"}, {"sheet_id", 1}, {"asset_id", "a"}},
           {{"command", "graphics.select"}, {"sheet_id", 1}, {"page", 0}},
           {{"command", "graphics.select"}, {"sheet_id", 255}},
           {{"command", "graphics.select"}, {"sheet_id", -1}},
           {{"command", "graphics.select"}, {"asset_id", "a"}, {"page", -1}},
           {{"command", "graphics.form.select"}},
           {{"command", "graphics.form.select"}, {"form_index", true}},
           {{"command", "graphics.form.select"}, {"form_index", -1}},
           {{"command", "sprite.select"}},
           {{"command", "sprite.select"}, {"sprite_id", 1}, {"actor_id", 2}},
           {{"command", "sprite.select"}, {"sprite_id", 256}},
           {{"command", "wall_kit.preview"}, {"room_id", 0}},
           {{"command", "wall_kit.preview"}, {"room_id", -1}, {"clear", true}},
           {{"command", "wall_kit.preview"},
            {"room_id", 0},
            {"profile_id", 256}},
       }) {
    const auto resp = Execute(bad);
    EXPECT_EQ(resp["http_status"], 400) << bad.dump() << " -> " << resp.dump();
  }
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest, CustomObjectReadDoesNotAdmitSlots) {
  const auto rom_before = manager_->GetCurrentRom()->vector();
  const auto read =
      Execute({{"command", "dungeon.custom_object.read"}, {"object_id", 0x6E}});
  ASSERT_EQ(read["http_status"], 200) << read.dump();
  EXPECT_EQ(read["object_id"], 0x6E);
  EXPECT_EQ(read["runtime_count"], 0);
  EXPECT_EQ(read["file_count"], 0);
  EXPECT_FALSE(read["admitted"].get<bool>());
  EXPECT_TRUE(read["filenames"].empty());
  EXPECT_FALSE(read["source_read"].get<bool>());
  EXPECT_FALSE(read.contains("source_file_count"));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  EXPECT_EQ(zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(0x6E), 0);
}

TEST_F(EditorControlRomSwapTest, CustomObjectAdmitSaysWhenNoSlotsWereRecorded) {
  const auto within_defaults =
      Execute({{"command", "dungeon.custom_object.admit"},
               {"object_id", 0x31},
               {"filenames", {"track_LR.bin"}}});
  ASSERT_EQ(within_defaults["http_status"], 200) << within_defaults.dump();
  EXPECT_FALSE(within_defaults["admitted"].get<bool>());
  EXPECT_EQ(within_defaults["declared_count"], 1);
  EXPECT_EQ(within_defaults["recorded_count"], 0);
  EXPECT_EQ(within_defaults["runtime_count"], 16);

  const auto pair_without_files =
      Execute({{"command", "dungeon.custom_object.admit"},
               {"object_id", 0x6E},
               {"filenames", {"prison_table.bin", "minish_wall_hole.bin"}}});
  EXPECT_EQ(pair_without_files["http_status"], 409)
      << pair_without_files.dump();
  const auto read =
      Execute({{"command", "dungeon.custom_object.read"}, {"object_id", 0x6E}});
  ASSERT_EQ(read["http_status"], 200) << read.dump();
  EXPECT_FALSE(read["admitted"].get<bool>());
  EXPECT_EQ(read["runtime_count"], 0);
}

TEST_F(EditorControlRomSwapTest, ProjectCapabilitiesReportsTheOpenProject) {
  const auto rom_before = manager_->GetCurrentRom()->vector();
  const auto report = Execute({{"command", "project.capabilities"}});
  ASSERT_EQ(report["http_status"], 200) << report.dump();
  EXPECT_FALSE(report["opted_in_tier"].get<std::string>().empty());
  EXPECT_FALSE(report["effective_tier"].get<std::string>().empty());
  EXPECT_TRUE(report.contains("object32_compiled_in_rom"));
  EXPECT_TRUE(report.contains("object32_compiled_in_output_rom"));
  const char* keys[] = {"custom_overworld",         "special_world_expansion",
                        "expanded_graphics_sheets", "expanded_entrances",
                        "expanded_transports",      "compiled_wall_kits",
                        "custom_objects",           "dungeon_collision",
                        "water_fill_zones"};
  for (const char* key : keys) {
    const auto& item = report["capabilities"].at(key);
    EXPECT_TRUE(item.contains("detected_in_output_rom")) << key;
    const auto state = item["state"].get<std::string>();
    EXPECT_TRUE(state == "not_detected" || state == "detected" ||
                state == "active" || state == "opted_in_only")
        << key << " " << item.dump();
  }
  const auto& commands = report["capabilities"]["commands"];
  ASSERT_TRUE(commands.is_array());
  EXPECT_NE(std::find(commands.begin(), commands.end(), "project.capabilities"),
            commands.end());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
}

TEST_F(EditorControlRomSwapTest, GraphicsFormSelectKeepsRomOnBadIndex) {
  // The swap fixture is 512 KiB, which ends before the bank $1B palette
  // records, and LoadGameData expands ROMs under 2 MiB to 2 MiB on first
  // asset load. Pad the 1 MiB sheet fixture to 2 MiB so form 0 selects (200)
  // and form 99 rejects (400) without changing ROM size or bytes.
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 0x01;
  fixture.bytes.resize(0x200000, 0x00);
  {
    std::ofstream out(rom_path_, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager_->ReloadProjectRom());
  const auto rom_before = manager_->GetCurrentRom()->vector();
  ASSERT_EQ(rom_before, fixture.bytes);

  const auto selected =
      Execute({{"command", "graphics.form.select"}, {"form_index", 0}});
  ASSERT_EQ(selected["http_status"], 200) << selected.dump();
  EXPECT_EQ(selected["selected_form_index"], 0);

  const auto refused =
      Execute({{"command", "graphics.form.select"}, {"form_index", 99}});
  ASSERT_EQ(refused["http_status"], 400) << refused.dump();
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
}

TEST_F(EditorControlRomSwapTest,
       ReviewPublishListDismissAndShowcaseActionCallback) {
  const auto pub = Execute({{"command", "review.publish"},
                            {"title", "Room 0x12 Wall Kit"},
                            {"agent", "codex"},
                            {"summary", "Preview stone kit"},
                            {"room_id", 0x12},
                            {"kit_id", "stone_alt"},
                            {"editor", "Planning"}});
  ASSERT_EQ(pub["http_status"], 200) << pub.dump();
  const std::string card_id = pub["card"]["id"].get<std::string>();
  EXPECT_EQ(card_id, "room-0x12-wall-kit");
  EXPECT_TRUE(pub["showcase_requested"].get<bool>());
  EXPECT_TRUE(pub["showcase_opened"].is_boolean());
  EXPECT_TRUE(
      std::filesystem::exists(pub["card"]["file_path"].get<std::string>()));

  const auto listed = Execute({{"command", "review.list"}});
  ASSERT_EQ(listed["http_status"], 200);
  ASSERT_EQ(listed["cards"].size(), 1u);
  EXPECT_EQ(listed["cards"][0]["id"], card_id);

  // Showcase chip action callback routes cleanly back through EditorManager.
  AgentReviewActionChip chip;
  chip.label = "Open Editor";
  chip.command = "editor.switch";
  chip.editor = "Planning";
  EXPECT_TRUE(manager_->ExecuteAgentShowcaseAction(chip).ok());

  // Invalid publish / dismiss inputs fail cleanly without mutating disk.
  EXPECT_EQ(Execute({{"command", "review.publish"},
                     {"summary", "no title"}})["http_status"],
            400);
  EXPECT_EQ(Execute({{"command", "review.dismiss"},
                     {"id", "../escape"}})["http_status"],
            400);

  const auto dismissed =
      Execute({{"command", "review.dismiss"}, {"id", card_id}});
  ASSERT_EQ(dismissed["http_status"], 200) << dismissed.dump();
  EXPECT_TRUE(dismissed["dismissed"].get<bool>());
  EXPECT_FALSE(
      std::filesystem::exists(pub["card"]["file_path"].get<std::string>()));
  EXPECT_EQ(
      Execute({{"command", "review.dismiss"}, {"id", card_id}})["http_status"],
      404);
  EXPECT_TRUE(Execute({{"command", "review.list"}})["cards"].empty());
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       ShowcaseRejectsUnknownPacketWithoutNavigation) {
  ASSERT_EQ(Execute({{"command", "editor.switch"},
                     {"editor", "Planning"}})["http_status"],
            200);
  const auto* previous = manager_->GetCurrentEditor();
  AgentReviewActionChip chip;
  chip.command = "proposal.load";
  chip.proposal_path = "unknown.json";
  for (const auto* bytes : {"[]", R"({"schema":false})",
                            R"({"schema":"yaze.overworld_proposal.v1"})"}) {
    std::ofstream(temp_dir_.path / chip.proposal_path) << bytes;
    const auto status = manager_->ExecuteAgentShowcaseAction(chip);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(manager_->GetCurrentEditor(), previous);
    ExpectUnchanged();
  }
}

TEST_F(EditorControlRomSwapTest, ShowcaseOffersBothOverworldPacketVersions) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  // Model a visible second viewport without a display or an OS window.
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(800, 600);
  ImGui::NewFrame();
  const auto flags = io.ConfigFlags;
  io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
  absl::Cleanup frame = [&] {
    io.ConfigFlags = flags;
    ImGui::EndFrame();
  };
  const auto opened = Execute({{"command", "workspace.view.open"},
                               {"kind", "room"},
                               {"id", 18},
                               {"placement", "detached"},
                               {"expected", State()}});
  ASSERT_EQ(opened["http_status"], 200) << opened.dump();
  const auto name = manager_->GetWindowManager()->GetWorkspaceWindowName(
      manager_->GetCurrentSessionId(), "dungeon.workbench");
  ImGui::Begin(name.c_str());
  auto* room_window = ImGui::GetCurrentWindow();
  ImGui::End();
  ImGuiViewportP detached_viewport;
  detached_viewport.PlatformHandle = &detached_viewport;
  const auto original_viewport = room_window->Viewport;
  room_window->Viewport = &detached_viewport;
  room_window->Hidden = false;
  absl::Cleanup restore_viewport = [&] {
    room_window->Viewport = original_viewport;
  };
  const auto views = State()["workspace_views"];
  ASSERT_EQ(views.size(), 1u);
  ASSERT_EQ(views[0]["placement"], "detached");
  ASSERT_TRUE(views[0]["visible"].get<bool>());
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld = manager_->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(overworld, nullptr);
  const int tile = overworld->overworld().GetMapTiles(0)[2][8];
  const auto before = manager_->GetCurrentRom()->vector();
  for (int version : {1, 2}) {
    SCOPED_TRACE(version);
    const std::string id = "showcase-" + std::to_string(version);
    nlohmann::json packet = {
        {"schema", "yaze.overworld_live_proposal.v" + std::to_string(version)},
        {"id", id},
        {"title", "Showcase packet"},
        {"map_id", 0},
        {"cells",
         {{{"x", 2},
           {"y", 8},
           {"expected", tile},
           {"proposed", tile == 1 ? 2 : 1}}}}};
    if (version == 2) {
      packet["groups"] = {{{"id", "shore"}, {"label", "Shore"}}};
      packet["cells"][0]["group"] = "shore";
    }
    AgentReviewCard card;
    card.proposal_path = id + ".json";
    const auto path = temp_dir_.path / card.proposal_path;
    std::ofstream(path) << packet.dump();
    const auto chips = BuildEffectiveReviewActions(card);
    ASSERT_EQ(chips.size(), 1u);
    ASSERT_OK(manager_->ExecuteAgentShowcaseAction(chips.front()));
    const auto* proposal = overworld->live_proposals().Selected();
    ASSERT_NE(proposal, nullptr);
    EXPECT_EQ(proposal->id, id);
    EXPECT_EQ(proposal->schema_version, version);
    EXPECT_EQ(proposal->packet_sha256,
              core::ComputeSourceArtifactSha256(ReadFile(path)));
    EXPECT_EQ(manager_->GetCurrentEditor(), overworld);
    EXPECT_EQ(dungeon->current_room_id(), 18);
    EXPECT_EQ(overworld->overworld().GetMapTiles(0)[2][8], tile);
    EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
  }
  // A dungeon overlay opens in the existing room window without taking the
  // main editor away from the selected overworld proposal.
  AgentReviewActionChip overlay;
  overlay.command = "proposal.load";
  overlay.proposal_path = "overlay.json";
  std::ofstream(temp_dir_.path / overlay.proposal_path)
      << R"({"format":"yaze-dungeon-proposal-overlay","version":1,"rooms":[18],"layers":[]})";
  ASSERT_OK(manager_->ExecuteAgentShowcaseAction(overlay));
  EXPECT_EQ(manager_->GetCurrentEditor(), overworld);
  EXPECT_EQ(dungeon->current_room_id(), 18);
}

TEST_F(EditorControlRomSwapTest,
       ProposalDocumentSelectsExactRevisionWithoutApplying) {
  const auto dir = core::ProposalQueueDirectory(*manager_->GetCurrentProject());
  const auto packet = temp_dir_.path / "packet.json";
  std::ofstream(packet)
      << R"({"schema":"yaze.overworld_live_proposal.v1","id":"shore","title":"Shore","map_id":0,"cells":[{"x":2,"y":8,"expected":1,"proposed":2}]})";
  auto row = core::OfferProposalToQueue(dir, packet);
  ASSERT_TRUE(row.ok()) << row.status();
  auto other = nlohmann::json::parse(ReadFile(packet));
  other["id"] = "another";
  const auto other_file = temp_dir_.path / "another.json";
  std::ofstream(other_file) << other.dump();
  ASSERT_TRUE(core::OfferProposalToQueue(dir, other_file).ok());
  const auto link = temp_dir_.path / "Review.yazeproposal";
  const nlohmann::json document = {{"schema", "yaze.proposal-link.v1"},
                                   {"project", project_path_.string()},
                                   {"id", row->id},
                                   {"kind", row->kind},
                                   {"revision", row->revision},
                                   {"sha256", row->revision_sha256}};
  std::ofstream(link) << document.dump();
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  EXPECT_TRUE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  EXPECT_TRUE(manager_->GetWindowManager()->IsProjectViewWindow(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  ExpectUnchanged();
  EXPECT_EQ(core::LoadProposalQueue(dir)->front().state,
            core::ProposalQueueState::kQueued);
  ASSERT_TRUE(core::SetProposalQueueState(dir, row->kind, row->id,
                                          core::ProposalQueueState::kDismissed,
                                          row->revision_sha256)
                  .ok());
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  EXPECT_TRUE(ProposalInboxPanelTestPeer::InHistory(*panel));
  ASSERT_OK(manager_->OpenRomOrProject(other_file.string()));
  EXPECT_FALSE(ProposalInboxPanelTestPeer::InHistory(*panel));
  EXPECT_FALSE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  manager_->GetCurrentRom()->WriteByte(12, 0x74).IgnoreError();
  ASSERT_OK(manager_->OpenRomOrProject(packet.string()));
  EXPECT_TRUE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  auto stale = document;
  stale["revision"] = 2;
  std::ofstream(link) << stale.dump();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  std::ofstream(packet, std::ios::app) << " ";
  std::ofstream(link) << document.dump();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[12], 0x74);
  const auto unknown = temp_dir_.path / "random.json";
  std::ofstream(unknown) << "{}";
  EXPECT_FALSE(manager_->OpenRomOrProject(unknown.string()).ok());
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), rom_path_.string());
}

TEST_F(EditorControlRomSwapTest,
       ProposalDocumentOpensOtherProjectAndReusesInactiveSession) {
  const auto owner = temp_dir_.path / "other";
  std::filesystem::create_directory(owner);
  const auto descriptor = owner / "project.yaze";
  WriteProjectFile(descriptor, "Second project", candidate_path_);
  project::YazeProject target;
  target.filepath = descriptor.string();
  const auto packet = owner / "row.json";
  std::ofstream(packet)
      << R"({"schema":"yaze.overworld_live_proposal.v1","id":"second","title":"Second project shore","map_id":0,"cells":[{"x":2,"y":8,"expected":1,"proposed":2}]})";
  auto row =
      core::OfferProposalToQueue(core::ProposalQueueDirectory(target), packet);
  ASSERT_TRUE(row.ok()) << row.status();
  nlohmann::json doc = {{"schema", "yaze.proposal-link.v1"},
                        {"project", descriptor.string()},
                        {"id", row->id},
                        {"kind", row->kind},
                        {"revision", row->revision},
                        {"sha256", row->revision_sha256}};
  const auto link = temp_dir_.path / "other.yazeproposal";
  doc["sha256"] = std::string(64, 'a');
  std::ofstream(link) << doc.dump();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, project_path_.string());
  doc["sha256"] = row->revision_sha256;
  std::ofstream(link) << doc.dump();
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  ASSERT_EQ(manager_->GetCurrentProject()->filepath, descriptor.string());
  const auto owner_sid = manager_->GetCurrentSessionId();
  ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
  ASSERT_NE(manager_->GetCurrentSessionId(), owner_sid);
  ASSERT_OK(manager_->OpenRomOrProject(link.string()));
  EXPECT_EQ(manager_->GetCurrentSessionId(), owner_sid);
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(owner_sid,
                                                     "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  EXPECT_TRUE(ProposalInboxPanelTestPeer::Selected(*panel, *row));
  ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
  manager_->GetCurrentRom()->WriteByte(12, 0x73).IgnoreError();
  EXPECT_FALSE(manager_->OpenRomOrProject(link.string()).ok());
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, project_path_.string());
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[12], 0x73);
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
}

struct BoardState {
  std::mutex mutex;
  std::string list;
  std::vector<std::string> posts;  // "<url> <body>"
  bool offline = false;
};

core::ReviewHttpTransport MockBoard(const std::shared_ptr<BoardState>& state) {
  return [state](std::string_view method, const std::string& url,
                 const std::string& body) -> absl::StatusOr<std::string> {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->offline)
      return absl::UnavailableError("connection refused");
    if (method == "POST") {
      state->posts.push_back(url + " " + body);
      return std::string(R"({"ok": true})");
    }
    return state->list;
  };
}

// Pumps the panel until the async board fetch settles.
template <typename Done>
bool PollUntil(ProposalInboxPanel& panel, const project::YazeProject& project,
               Done done) {
  for (int i = 0; i < 300; ++i) {
    ProposalInboxPanelTestPeer::ExpirePoll(panel);
    panel.Poll(&project);
    if (done())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxCountsATwinOnceAndApprovesThroughTheBoard) {
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto board = std::make_shared<BoardState>();
  board->list = R"json({
    "schema": "yaze.review_item_list.v2", "waiting": 2,
    "items": [
      {"id": "shore-board", "board_id": "shore-board", "title": "Shore",
       "state": "waiting", "waiting": true, "proposal_ids": ["shore"],
       "primary_proposal_id": "shore", "changes": ["map $00 shore"]},
      {"id": "board-only", "board_id": "board-only", "title": "Board only",
       "state": "waiting", "waiting": true, "proposal_ids": []}]})json";
  SetPlanningBoardUrl("http://127.0.0.1:55260");
  const absl::Cleanup board_off = [] {
    SetPlanningBoardUrl("off");
  };
  ProposalInboxPanel::Actions actions;
  actions.board_http = MockBoard(board);
  ProposalInboxPanel panel(std::move(actions));
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.board_connected(); }));
  // The queue row and its board twin are one waiting item; the board-only
  // item is the second.
  EXPECT_EQ(panel.pending_count(), 2);

  // Approve routes to the board's verdict API, not the local ledger.
  using Action = ProposalInboxPanelTestPeer::Action;
  ASSERT_OK(ProposalInboxPanelTestPeer::Act(panel, *offered, Action::kApprove));
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    ASSERT_EQ(board->posts.size(), 1u);
    EXPECT_EQ(board->posts[0],
              "http://127.0.0.1:55260/api/review-items/shore-board/decide "
              R"({"decision":"approve","require_explicit_answers":true})");
  }
  EXPECT_FALSE(core::LoadProposalMergeDecisions(directory)->count(
      std::make_tuple(offered->kind, offered->id, offered->revision,
                      offered->revision_sha256)));

  // An unreachable board falls back to the local queue without an error.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    board->offline = true;
  }
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return !panel.board_connected(); }));
  EXPECT_EQ(panel.pending_count(), 1);
}

// Board list with one waiting item (`shore-board`) linked to queue row
// `shore`.
std::string LinkedBoardList(const std::string& extra_fields,
                            const char* state = "waiting",
                            bool waiting = true) {
  return std::string(R"json({
    "schema": "yaze.review_item_list.v2", "waiting": )json") +
         (waiting ? "1" : "0") +
         R"json(,
    "items": [
      {"id": "shore-board", "board_id": "shore-board", "title": "Shore",
       "state": ")json" +
         state + R"json(", "waiting": )json" + (waiting ? "true" : "false") +
         R"json(, "proposal_ids": ["shore"], "primary_proposal_id": "shore",
       "updated_at": "2026-11-27T01:00:00Z",
       "rom_diff": {"candidate_sha256": "cafe0000cafe0000"},
       "tech_notes": {"board_sha256": "abcdef0123456789",
                      "board_revision": 3, "proposal_revision": 1},
       "changes": ["map $00 shore"])json" +
         extra_fields + "}]}";
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxBoardAcceptGuardsChoicesAndStaleItems) {
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto board = std::make_shared<BoardState>();
  auto conflict = std::make_shared<std::atomic<bool>>(false);
  auto opened = std::make_shared<std::vector<std::string>>();
  board->list = LinkedBoardList(R"json(, "questions": [{"id": "q1"}])json");
  SetPlanningBoardUrl("http://127.0.0.1:55260");
  const absl::Cleanup board_off = [] {
    SetPlanningBoardUrl("off");
  };
  ProposalInboxPanel::Actions actions;
  const auto mock = MockBoard(board);
  actions.board_http =
      [mock, conflict](std::string_view method, const std::string& url,
                       const std::string& body) -> absl::StatusOr<std::string> {
    if (method == "POST" && conflict->load()) {
      return absl::FailedPreconditionError(
          "This review changed since you opened it.");
    }
    return mock(method, url, body);
  };
  actions.open_url = [opened](const std::string& url) {
    opened->push_back(url);
    return true;
  };
  ProposalInboxPanel panel(std::move(actions));
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.board_connected(); }));
  ASSERT_OK(panel.SelectRevision(*offered));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1024, 768);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_Always);
    ImGui::Begin("Queue test");
    panel.Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  };
  const auto detail_window = [&] {
    ImGuiWindow* detail = nullptr;
    constexpr std::string_view kPrefix = "Queue test/##proposal-detail";
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      const std::string_view name(window->Name);
      if (name.find(kPrefix) == 0 &&
          name.find('/', std::string_view("Queue test/").size()) ==
              std::string_view::npos)
        detail = window;
    }
    return detail;
  };
  const auto posts = [&] {
    std::lock_guard<std::mutex> lock(board->mutex);
    return board->posts;
  };
  draw();
  const auto* detail = detail_window();
  ASSERT_NE(detail, nullptr);
  const auto seed = ImHashStr(offered->id.c_str(), 0,
                              ImHashStr(offered->kind.c_str(), 0, detail->ID));

  // 1. A multi-choice item never accepts in one click: Accept is replaced by
  // "Choose on board…", which opens the decision form and posts nothing.
  EXPECT_EQ(ProposalInboxPanelTestPeer::FirstBoardQuestionCount(panel), 1);
  ImGui::ActivateItemByID(ImHashStr("Choose on board…", 0, seed));
  draw();
  ASSERT_EQ(opened->size(), 1u);
  EXPECT_EQ(opened->front(), "http://127.0.0.1:55260/reviews#item=shore-board");
  EXPECT_TRUE(posts().empty());

  // 2. Without choices Accept carries what the reviewer saw. A 409 shows the
  // board's message and asks for a refresh.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    board->list = LinkedBoardList("");
  }
  panel.Poll(&project, true);
  ASSERT_TRUE(PollUntil(panel, project, [&] {
    return ProposalInboxPanelTestPeer::FirstBoardQuestionCount(panel) == 0;
  }));
  draw();
  conflict->store(true);
  ImGui::ActivateItemByID(ImHashStr("Accept", 0, seed));
  draw();
  EXPECT_NE(ProposalInboxPanelTestPeer::ActionError(panel).find("changed"),
            std::string::npos);
  EXPECT_TRUE(ProposalInboxPanelTestPeer::BoardRefreshRequested(panel));
  EXPECT_TRUE(posts().empty());  // The refused POST never reached the mock.
  conflict->store(false);
  ImGui::ActivateItemByID(ImHashStr("Accept", 0, seed));
  draw();
  const auto sent = posts();
  ASSERT_EQ(sent.size(), 1u);
  const std::string url_prefix =
      "http://127.0.0.1:55260/api/review-items/shore-board/decide ";
  ASSERT_EQ(sent[0].rfind(url_prefix, 0), 0u);
  EXPECT_EQ(nlohmann::json::parse(sent[0].substr(url_prefix.size())),
            nlohmann::json::parse(R"json({
              "decision": "approve",
              "expected_updated_at": "2026-11-27T01:00:00Z",
              "expected_board_sha256": "abcdef0123456789",
              "expected_candidate_sha256": "cafe0000cafe0000",
              "require_explicit_answers": true})json"));
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxLinkedKeepForLaterRoutesThroughTheBoard) {
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto board = std::make_shared<BoardState>();
  board->list = LinkedBoardList("");
  SetPlanningBoardUrl("http://127.0.0.1:55260");
  const absl::Cleanup board_off = [] {
    SetPlanningBoardUrl("off");
  };
  ProposalInboxPanel::Actions actions;
  actions.board_http = MockBoard(board);
  ProposalInboxPanel panel(std::move(actions));
  panel.Poll(&project, true);
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.board_connected(); }));
  EXPECT_EQ(panel.pending_count(), 1);
  ASSERT_OK(panel.SelectRevision(*offered));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1024, 768);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_Always);
    ImGui::Begin("Queue test");
    panel.Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  };
  draw();
  ImGuiWindow* detail = nullptr;
  constexpr std::string_view kPrefix = "Queue test/##proposal-detail";
  for (auto* window : ImGui::GetCurrentContext()->Windows) {
    const std::string_view name(window->Name);
    if (name.find(kPrefix) == 0 &&
        name.find('/', std::string_view("Queue test/").size()) ==
            std::string_view::npos)
      detail = window;
  }
  ASSERT_NE(detail, nullptr);
  const auto seed = ImHashStr(offered->id.c_str(), 0,
                              ImHashStr(offered->kind.c_str(), 0, detail->ID));
  ImGui::ActivateItemByID(ImHashStr(ICON_MD_MORE_HORIZ "##actions", 0, seed));
  draw();
  draw();
  ImGuiWindow* popup = nullptr;
  for (auto* window : ImGui::GetCurrentContext()->Windows)
    if (window->Active && std::string_view(window->Name).find("##Popup_") == 0)
      popup = window;
  ASSERT_NE(popup, nullptr);
  ImGui::ActivateItemByID(ImHashStr("Keep for later", 0, popup->ID));
  draw();

  // The linked row goes through the board's authoritative decision, not the
  // local ledger alone.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    ASSERT_EQ(board->posts.size(), 1u);
    EXPECT_EQ(board->posts[0],
              "http://127.0.0.1:55260/api/review-items/shore-board/decide "
              R"({"decision":"later"})");
  }
  const auto local = core::LoadProposalQueue(directory);
  ASSERT_TRUE(local.ok());
  for (const auto& entry : *local) {
    if (entry.id == offered->id)
      EXPECT_EQ(entry.state, core::ProposalQueueState::kQueued);
  }
  // The board now reports the item as Later; the refresh drops Waiting.
  {
    std::lock_guard<std::mutex> lock(board->mutex);
    board->list = LinkedBoardList("", "later", /*waiting=*/false);
  }
  ASSERT_TRUE(
      PollUntil(panel, project, [&] { return panel.pending_count() == 0; }));
}

TEST_F(EditorControlRomSwapTest, ProposalsDrawerOpensTheProposalInbox) {
  auto* drawers = manager_->right_drawer_manager();
  ASSERT_NE(drawers, nullptr);
  drawers->OpenDrawer(RightDrawerManager::DrawerType::kProposals);
  EXPECT_EQ(drawers->GetActiveDrawer(),
            RightDrawerManager::DrawerType::kProposals);
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  manager_->OpenProposalInbox();
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxTracksQuietOffersAndHistoryWithoutNavigation) {
  using Action = ProposalInboxPanelTestPeer::Action;
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  panel->Poll(&project, true);
  ASSERT_EQ(panel->pending_count(), 0);
  const auto* previous = manager_->GetCurrentEditor();
  const auto path = temp_dir_.path / "packet.json";
  nlohmann::json bytes = {
      {"schema", "yaze.overworld_live_proposal.v1"},
      {"id", "shore"},
      {"title", "Shore"},
      {"map_id", 0},
      {"cells", {{{"x", 2}, {"y", 8}, {"expected", 1}, {"proposed", 2}}}}};
  std::ofstream(path) << bytes.dump();
  auto offered = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(offered.ok()) << offered.status();
  panel->Poll(&project);
  EXPECT_EQ(panel->pending_count(), 0);  // A steady frame does no directory IO.
  ProposalInboxPanelTestPeer::ExpirePoll(*panel);
  panel->Poll(&project);
  EXPECT_EQ(panel->pending_count(), 1);
  EXPECT_EQ(manager_->GetCurrentEditor(), previous);
  auto act = [&](Action action, core::ProposalQueueState expected) {
    auto before = core::LoadProposalQueue(directory);
    ASSERT_TRUE(before.ok());
    ASSERT_EQ(before->size(), 1u);
    ASSERT_OK(ProposalInboxPanelTestPeer::Act(*panel, before->front(), action));
    panel->Poll(&project);
    auto after = core::LoadProposalQueue(directory);
    ASSERT_TRUE(after.ok());
    EXPECT_EQ(after->front().state, expected);
  };
  act(Action::kLater, core::ProposalQueueState::kLater);
  EXPECT_EQ(panel->pending_count(), 1);
  act(Action::kDismiss, core::ProposalQueueState::kDismissed);
  EXPECT_EQ(panel->pending_count(), 0);
  act(Action::kRestore, core::ProposalQueueState::kQueued);
  bytes["cells"][0]["proposed"] = 3;
  std::ofstream(path) << bytes.dump();
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, *offered, Action::kOpen).ok());
  auto new_revision = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(new_revision.ok());
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, *offered, Action::kDismiss).ok());
  EXPECT_EQ(core::LoadProposalQueue(directory)->front().state,
            core::ProposalQueueState::kQueued);
  EXPECT_EQ(manager_->GetCurrentEditor(), previous);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxComparesMatchingWholeRomWithoutApplyingDraft) {
  const auto& project = *manager_->GetCurrentProject();
  const auto dir = core::ProposalQueueDirectory(project);
  const auto packet = temp_dir_.path / "packet";
  const auto draft = packet / "Draft.yazeproj";
  std::filesystem::create_directories(draft);
  std::ofstream(draft / "project.yaze") << "[files]\nrom_filename=room.sfc\n";
  std::filesystem::copy_file(candidate_path_, draft / "room.sfc");
  std::filesystem::copy_file(candidate_path_, packet / "baseline.rom");
  std::ofstream(packet / "baseline.json") << "{}";
  std::ofstream(packet / "baseline-files.json") << "{}";
  const auto inventory = core::ComputeSourceArtifactSha256("{}");
  const nlohmann::json manifest = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "treasury"},
      {"domain", "dungeon"},
      {"target", 54},
      {"graphics_entrance_slot", 0x31},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "room.sfc"},
      {"references", nlohmann::json::array()},
      {"baseline_rom_sha256",
       core::ComputeSourceArtifactSha256(ReadFile(candidate_path_))},
      {"baseline_inventory_sha256", inventory},
      {"baseline_files_inventory_sha256", inventory}};
  std::ofstream(packet / "proposal.json") << manifest.dump();
  const auto room = core::OfferProposalToQueue(dir, packet);
  ASSERT_TRUE(room.ok()) << room.status();
  const auto whole =
      core::OfferPrivateRomToQueue(dir, rom_path_, candidate_path_);
  ASSERT_TRUE(whole.ok()) << whole.status();
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  panel->Poll(&project, true);
  ASSERT_OK(panel->SelectRevision(*room));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1024, 768);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(450, 680), ImGuiCond_Always);
    ImGui::Begin("Queue test");
    panel->Draw(nullptr);
    ImGui::End();
    manager_->DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  ImGuiWindow* detail = nullptr;
  constexpr std::string_view kDetailPrefix = "Queue test/##proposal-detail";
  for (auto* window : ImGui::GetCurrentContext()->Windows) {
    const std::string_view name(window->Name);
    // The detail pane itself, not a child window opened inside it (a
    // multiline note field is named "<detail>/##note-to-agent_...").
    if (name.find(kDetailPrefix) == 0 &&
        name.find('/', std::string_view("Queue test/").size()) ==
            std::string_view::npos)
      detail = window;
  }
  ASSERT_NE(detail, nullptr);
  const auto row_seed = ImHashStr(room->id.c_str(), 0,
                                  ImHashStr(room->kind.c_str(), 0, detail->ID));
  const auto click_compare = [&] {
    ImGui::ActivateItemByID(ImHashStr("Compare whole ROM", 0, row_seed));
    draw();
  };
  constexpr char view_name[] = "Private ROM comparison###PrivateRomComparison";

  // A saved file edit after the offer invalidates the shortcut.
  std::ofstream(draft / "notes.txt") << "new room notes";
  click_compare();
  EXPECT_EQ(ImGui::FindWindowByName(view_name), nullptr);
  std::filesystem::remove(draft / "notes.txt");

  // A new matching offer after drawing makes the cached relationship ambiguous.
  core::ProposalQueueMetadata other_meta;
  other_meta.id = "second-baseline";
  const auto other =
      core::OfferPrivateRomToQueue(dir, rom_path_, candidate_path_, other_meta);
  ASSERT_TRUE(other.ok()) << other.status();
  click_compare();
  EXPECT_EQ(ImGui::FindWindowByName(view_name), nullptr);
  ASSERT_TRUE(core::SetProposalQueueState(dir, other->kind, other->id,
                                          core::ProposalQueueState::kDismissed,
                                          other->revision_sha256)
                  .ok());
  panel->Poll(&project, true);
  click_compare();
  EXPECT_NE(ImGui::FindWindowByName(view_name), nullptr);
  const auto entries = core::LoadProposalQueue(dir);
  ASSERT_TRUE(entries.ok());
  for (const auto& entry : *entries) {
    if (entry.kind == room->kind && entry.id == room->id)
      EXPECT_EQ(entry.state, core::ProposalQueueState::kQueued);
    if (entry.kind == whole->kind && entry.id == whole->id)
      EXPECT_EQ(entry.state, core::ProposalQueueState::kInReview);
  }
  panel->Poll(&project, true);
  ASSERT_OK(panel->SelectRevision(*whole));
  draw();
  const auto whole_seed = ImHashStr(
      whole->id.c_str(), 0, ImHashStr(whole->kind.c_str(), 0, detail->ID));
  const auto decision_file = core::ProposalMergeDecisionFile(dir);
  EXPECT_FALSE(std::filesystem::exists(decision_file));
  ImGui::ActivateItemByID(ImHashStr("Accept", 0, whole_seed));
  draw();
  auto decisions = core::LoadProposalMergeDecisions(dir);
  ASSERT_TRUE(decisions.ok());
  const auto* granted = core::FindProposalMergeDecision(*decisions, *whole);
  ASSERT_NE(granted, nullptr);
  EXPECT_TRUE(granted->approved);
  EXPECT_EQ(core::FindProposalMergeDecision(*decisions, *room), nullptr);
  panel->OnClose();
  panel->Poll(&project, true);
  draw();
  ImGui::ActivateItemByID(ImHashStr("Withdraw approval", 0, whole_seed));
  draw();
  decisions = core::LoadProposalMergeDecisions(dir);
  ASSERT_TRUE(decisions.ok());
  const auto* withdrawn = core::FindProposalMergeDecision(*decisions, *whole);
  ASSERT_NE(withdrawn, nullptr);
  EXPECT_FALSE(withdrawn->approved);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       ProposalInboxAppliesOnlyTheReviewedOverworldRevision) {
  using Action = ProposalInboxPanelTestPeer::Action;
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* world = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  auto& tile = world->overworld().GetMapTiles(0)[2][8];
  const int old = tile;
  const int next = old == 1 ? 2 : 1;
  const auto path = temp_dir_.path / "shore.json";
  std::ofstream(path)
      << nlohmann::json(
             {{"schema", "yaze.overworld_live_proposal.v1"},
              {"id", "shore"},
              {"title", "Shore path"},
              {"map_id", 0},
              {"cells",
               {{{"x", 2}, {"y", 8}, {"expected", old}, {"proposed", next}}}}})
             .dump();
  const auto& project = *manager_->GetCurrentProject();
  const auto directory = core::ProposalQueueDirectory(project);
  auto row = core::OfferProposalToQueue(directory, path);
  ASSERT_TRUE(row.ok()) << row.status();
  manager_->OpenProposalInbox();
  EXPECT_TRUE(manager_->GetWindowManager()->IsProjectViewWindow(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowPinned(
      manager_->GetCurrentSessionId(), "proposal.inbox"));
  auto* panel = dynamic_cast<ProposalInboxPanel*>(
      manager_->GetWindowManager()->GetWindowContent(
          manager_->GetCurrentSessionId(), "proposal.inbox"));
  ASSERT_NE(panel, nullptr);
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, *row, Action::kApply).ok());
  ASSERT_OK(ProposalInboxPanelTestPeer::Act(*panel, *row, Action::kOpen));
  ASSERT_EQ(tile, old);
  auto reviewed = core::LoadProposalQueue(directory);
  ASSERT_TRUE(reviewed.ok());
  ASSERT_EQ(reviewed->front().state, core::ProposalQueueState::kInReview);
  tile = old != 7 && next != 7 ? 7 : 8;
  EXPECT_FALSE(
      ProposalInboxPanelTestPeer::Act(*panel, reviewed->front(), Action::kApply)
          .ok());
  EXPECT_EQ(core::LoadProposalQueue(directory)->front().state,
            core::ProposalQueueState::kInReview);
  tile = old;
  ASSERT_OK(ProposalInboxPanelTestPeer::Act(*panel, reviewed->front(),
                                            Action::kApply));
  EXPECT_EQ(tile, next);
  EXPECT_EQ(core::LoadProposalQueue(directory)->front().state,
            core::ProposalQueueState::kApplied);
  EXPECT_EQ(ReadFile(rom_path_), ReadFile(fixture));
}

TEST_F(EditorControlRomSwapTest, WorkflowActionRefreshCacheSkipsSteadyFrames) {
  manager_->RefreshWorkflowActionsIfChanged();
  const int baseline = manager_->workflow_refresh_count_for_test();
  EXPECT_GT(baseline, 0);
  for (int i = 0; i < 10; ++i) {
    manager_->RefreshWorkflowActionsIfChanged();
  }
  EXPECT_EQ(manager_->workflow_refresh_count_for_test(), baseline);
}

TEST_F(EditorControlRomSwapTest,
       LiveNavigationAndWallKitPreviewAreReadOnlyOnRom) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  const auto rom_bytes_before = manager_->GetCurrentRom()->vector();
  const std::string rom_file_before = ReadFile(rom_path_);

  const auto ow_resp = Execute({{"command", "overworld.select"},
                                {"map_id", 2},
                                {"tile_x", 10},
                                {"tile_y", 12}});
  ASSERT_EQ(ow_resp["http_status"], 200) << ow_resp.dump();
  EXPECT_EQ(ow_resp["current_map_id"], 2);

  const auto gfx_resp =
      Execute({{"command", "graphics.select"}, {"sheet_id", 10}});
  ASSERT_EQ(gfx_resp["http_status"], 200) << gfx_resp.dump();
  EXPECT_EQ(gfx_resp["current_sheet_id"], 10);

  const auto spr_resp =
      Execute({{"command", "sprite.select"}, {"sprite_id", 5}});
  ASSERT_EQ(spr_resp["http_status"], 200) << spr_resp.dump();
  EXPECT_EQ(spr_resp["selected_sprite_id"], 5);

  const auto wk_prev = Execute(
      {{"command", "wall_kit.preview"}, {"room_id", 0x12}, {"profile_id", 1}});
  ASSERT_EQ(wk_prev["http_status"], 200) << wk_prev.dump();
  EXPECT_TRUE(wk_prev["read_only"].get<bool>());
  EXPECT_FALSE(wk_prev["room_dirty"].get<bool>());
  EXPECT_EQ(wk_prev["preview_mode"], "forced");
  EXPECT_EQ(wk_prev["profile_id"], 1);

  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  EXPECT_EQ(dungeon->rooms()[0x12].wall_kit_preview_mode(),
            zelda3::Room::WallKitPreviewMode::kForcedProfile);

  const auto wk_clear = Execute(
      {{"command", "wall_kit.preview"}, {"room_id", 0x12}, {"clear", true}});
  ASSERT_EQ(wk_clear["http_status"], 200) << wk_clear.dump();
  EXPECT_TRUE(wk_clear["cleared"].get<bool>());
  EXPECT_EQ(dungeon->rooms()[0x12].wall_kit_preview_mode(),
            zelda3::Room::WallKitPreviewMode::kAuto);
  EXPECT_EQ(wk_clear["preview_mode"], "auto");
  EXPECT_FALSE(wk_clear.contains("profile_id"));
  EXPECT_FALSE(wk_clear["room_dirty"].get<bool>());

  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_bytes_before);
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
}

TEST_F(EditorControlRomSwapTest, FocusedViewAndDockedPlacementContracts) {
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "room", 18, EditorManager::ProjectViewMode::kFocused),
            "dungeon.room.18");
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "map", 2, EditorManager::ProjectViewMode::kFocused),
            "overworld.map.2");
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "sheet", 10, EditorManager::ProjectViewMode::kFocused),
            "graphics.sheet.10");
  EXPECT_EQ(EditorManager::ProjectViewKey(
                "room", 18, EditorManager::ProjectViewMode::kWorkbench),
            "room");

  for (const auto& bad : std::vector<nlohmann::json>{
           {{"command", "workspace.view.open"},
            {"kind", "room"},
            {"id", 18},
            {"mode", "bogus"},
            {"expected", State()}},
           {{"command", "dungeon.select"}, {"room", 18}, {"mode", "bogus"}},
           {{"command", "dungeon.select"},
            {"room", 18},
            {"placement", "floating"}},
           {{"command", "overworld.select"}, {"map_id", 2}, {"mode", "bogus"}},
           {{"command", "overworld.select"},
            {"map_id", 2},
            {"placement", "floating"}},
       }) {
    const auto resp = Execute(bad);
    EXPECT_EQ(resp["http_status"], 400) << bad.dump() << " -> " << resp.dump();
  }

  ASSERT_EQ(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable, 0);
  const auto detached_blocked = Execute({{"command", "workspace.view.open"},
                                         {"kind", "room"},
                                         {"id", 18},
                                         {"placement", "detached"},
                                         {"expected", State()}});
  EXPECT_EQ(detached_blocked["http_status"], 409);

  const auto docked_attempt = Execute({{"command", "workspace.view.open"},
                                       {"kind", "room"},
                                       {"id", 18},
                                       {"placement", "docked"},
                                       {"mode", "focused"},
                                       {"expected", State()}});
  EXPECT_NE(docked_attempt["error"], "Native editor windows are disabled");

  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    return;
  }

  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());

  const auto room18_workbench =
      Execute({{"command", "dungeon.select"}, {"room", 18}});
  ASSERT_EQ(room18_workbench["http_status"], 200) << room18_workbench.dump();
  EXPECT_EQ(room18_workbench["room"].get<int>(), 18);
  EXPECT_EQ(room18_workbench["mode"].get<std::string>(), "workbench");

  // The wall-kit preview above opens the workbench. Close it so this check
  // proves the focused room view does not open that panel.
  manager_->GetWindowManager()->CloseWindow(manager_->GetCurrentSessionId(),
                                            "dungeon.workbench");
  const auto room18 = Execute({{"command", "dungeon.select"},
                               {"room", 18},
                               {"mode", "focused"},
                               {"placement", "docked"}});
  ASSERT_EQ(room18["http_status"], 200) << room18.dump();
  EXPECT_EQ(room18["room"].get<int>(), 18);
  EXPECT_EQ(room18["panel"], "dungeon.room.18");
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.workbench"));
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.room.18"));

  const auto room20 = Execute({{"command", "dungeon.select"},
                               {"room", 20},
                               {"mode", "focused"},
                               {"placement", "docked"}});
  ASSERT_EQ(room20["http_status"], 200) << room20.dump();
  EXPECT_EQ(room20["panel"], "dungeon.room.20");
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.room.18"));
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "dungeon.room.20"));

  // The workbench map select above opens the canvas. Close it so this check
  // proves the focused map view does not open that panel.
  manager_->GetWindowManager()->CloseWindow(manager_->GetCurrentSessionId(),
                                            "overworld.canvas");
  const auto map2 = Execute({{"command", "overworld.select"},
                             {"map_id", 2},
                             {"mode", "focused"},
                             {"placement", "docked"}});
  ASSERT_EQ(map2["http_status"], 200) << map2.dump();
  EXPECT_EQ(map2["current_map_id"].get<int>(), 2);
  EXPECT_EQ(map2["panel"], "overworld.map.2");
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "overworld.canvas"));
  EXPECT_TRUE(manager_->GetWindowManager()->IsWindowOpen(
      manager_->GetCurrentSessionId(), "overworld.map.2"));

  const auto sheet10 = Execute({{"command", "workspace.view.open"},
                                {"kind", "sheet"},
                                {"id", 10},
                                {"mode", "focused"},
                                {"placement", "docked"},
                                {"expected", State()}});
  ASSERT_EQ(sheet10["http_status"], 200) << sheet10.dump();

  const auto views = State()["workspace_views"];
  EXPECT_GE(views.size(), 4u);
}

TEST_F(EditorControlRomSwapTest,
       DungeonSelectMultiRoomOpensModularWorkspacesWithoutAutoSelector) {
  for (const auto& bad : std::vector<nlohmann::json>{
           {{"command", "dungeon.select"}, {"rooms", nlohmann::json::array()}},
           {{"command", "dungeon.select"}, {"rooms", {1, 2, 3, 4, 5}}},
           {{"command", "dungeon.select"}, {"room", 1}, {"rooms", {1, 2}}},
       }) {
    const auto resp = Execute(bad);
    EXPECT_EQ(resp["http_status"], 400) << bad.dump() << " -> " << resp.dump();
  }

  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    return;
  }

  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());

  const auto resp = Execute({{"command", "dungeon.select"},
                             {"rooms", {2, 5, 7}},
                             {"mode", "focused"}});
  ASSERT_EQ(resp["http_status"], 200) << resp.dump();
  EXPECT_EQ(resp["room"].get<int>(), 2);
  EXPECT_EQ(resp["rooms"], nlohmann::json::array({2, 5, 7}));
  EXPECT_EQ(resp["mode"], "focused");
  EXPECT_FALSE(resp["open_selector"].get<bool>());

  const size_t sid = manager_->GetCurrentSessionId();
  EXPECT_FALSE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.workbench"));
  EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
      sid, "dungeon.object_selector"));
  EXPECT_TRUE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_2"));
  EXPECT_TRUE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_5"));
  EXPECT_TRUE(
      manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_7"));
}

TEST_F(EditorControlRomSwapTest,
       ProposalOpenDraftSwitchesLightweightAndBlocksDirtySessionWith409) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  const bool has_fixture = fixture && *fixture;
  const std::filesystem::path source_rom =
      has_fixture ? std::filesystem::path(fixture) : rom_path_;

  const std::filesystem::path prop_root = temp_dir_.path / "draft_prop";
  const std::filesystem::path draft = prop_root / "Draft.yazeproj";
  std::filesystem::create_directories(draft);
  std::filesystem::create_directories(prop_root / "baseline-files");
  std::filesystem::copy_file(source_rom, draft / "rom");
  std::filesystem::copy_file(source_rom, prop_root / "baseline.rom");

  project::YazeProject draft_proj;
  draft_proj.filepath = (draft / "project.yaze").string();
  draft_proj.name = "Draft Control Test";
  draft_proj.metadata.project_id = "draft-control-test";
  draft_proj.rom_filename = (draft / "rom").string();
  draft_proj.rom_metadata.role = project::RomRole::kDev;
  draft_proj.rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  draft_proj.rom_metadata.expected_hash =
      util::ComputeFileSha1Hex(draft_proj.rom_filename);
  draft_proj.workspace_settings.backup_on_save = false;
  draft_proj.workspace_settings.autosave_enabled = false;
  ASSERT_TRUE(draft_proj.Save().ok());

  auto hash_file = [](const std::filesystem::path& p) {
    auto r = core::ComputeSourceArtifactFileSha256(p);
    EXPECT_TRUE(r.ok()) << r.status();
    return r.ok() ? *r : "";
  };

  nlohmann::json baseline = nlohmann::json::object();
  nlohmann::json sources = nlohmann::json::object();
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(draft)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const auto relative = std::filesystem::relative(entry.path(), draft);
    const auto h = hash_file(entry.path());
    baseline[relative.generic_string()] = h;
    if (relative == "rom") {
      continue;
    }
    const auto target = prop_root / "baseline-files" / relative;
    std::filesystem::create_directories(target.parent_path());
    std::filesystem::copy_file(entry.path(), target);
    sources[relative.generic_string()] = h;
  }
  {
    std::ofstream out(prop_root / "baseline.json", std::ios::binary);
    out << baseline.dump();
  }
  {
    std::ofstream out(prop_root / "baseline-files.json", std::ios::binary);
    out << sources.dump();
  }
  nlohmann::json packet = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "control-draft"},
      {"domain", has_fixture ? "dungeon" : "overworld"},
      {"target", has_fixture ? 0x25 : 0xA0},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", nlohmann::json::array()},
      {"baseline_rom_sha256", hash_file(prop_root / "baseline.rom")},
      {"baseline_inventory_sha256", hash_file(prop_root / "baseline.json")},
      {"baseline_files_inventory_sha256",
       hash_file(prop_root / "baseline-files.json")},
  };
  if (has_fixture) {
    packet["graphics_entrance_slot"] = 0x25;
  }
  {
    std::ofstream out(prop_root / "proposal.json", std::ios::binary);
    out << packet.dump();
  }

  ASSERT_TRUE(core::LoadProposalWorkspace(prop_root).ok());

  const auto request =
      nlohmann::json{{"command", "proposal.open_draft"},
                     {"path", (prop_root / "proposal.json").string()}};
  const auto preserved_source = prop_root / "baseline-files/project.yaze";
  std::ofstream(preserved_source, std::ios::app) << "\n# changed baseline\n";
  const auto rejected = Execute(request);
  EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
  EXPECT_EQ(rejected["error"], "Proposal source baseline changed");
  ExpectUnchanged();
  std::filesystem::copy_file(draft / "project.yaze", preserved_source,
                             std::filesystem::copy_options::overwrite_existing);

  const auto resp = Execute(request);
  ASSERT_EQ(resp["http_status"], 200) << resp.dump();
  EXPECT_EQ(std::filesystem::weakly_canonical(
                resp["proposal_root"].get<std::string>()),
            std::filesystem::weakly_canonical(prop_root));
  EXPECT_TRUE(manager_->auto_reload_clean_on_external_change());

  const size_t sid = manager_->GetCurrentSessionId();
  if (has_fixture) {
    EXPECT_EQ(resp["room"].get<int>(), 0x25);
    EXPECT_FALSE(
        manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.workbench"));
    EXPECT_FALSE(manager_->GetWindowManager()->IsWindowOpen(
        sid, "dungeon.object_selector"));
    EXPECT_TRUE(
        manager_->GetWindowManager()->IsWindowOpen(sid, "dungeon.room_37"));
  } else {
    EXPECT_EQ(resp["map_id"].get<int>(), 0xA0);
  }

  // Unsaved dungeon or ROM edits block live proposal switching with 409.
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  const std::string active_project = manager_->GetCurrentProject()->filepath;
  DungeonEditorV2* dungeon = nullptr;
  if (has_fixture) {
    dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
        EditorType::kDungeon);
    ASSERT_NE(dungeon, nullptr);
    dungeon->rooms()[0x25].SetPalette(0x2A);
    ASSERT_TRUE(dungeon->HasPendingDungeonChanges());
  } else {
    ASSERT_OK(manager_->GetCurrentRom()->WriteByte(
        0x30, manager_->GetCurrentRom()->vector()[0x30] ^ 0x55));
  }
  const auto blocked =
      Execute({{"command", "proposal.open_draft"},
               {"path", (temp_dir_.path / "other_prop").string()}});
  EXPECT_EQ(blocked["http_status"], 409) << blocked.dump();
  EXPECT_NE(blocked["error"].get<std::string>().find("Proposal switch blocked"),
            std::string::npos);
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, active_project);
  if (has_fixture) {
    EXPECT_TRUE(dungeon->HasPendingDungeonChanges());
  } else {
    EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  }
}

// RecentFilesManager is a process-wide singleton; keep each case's list from
// leaking into the next one.
struct ScopedRecentFiles {
  std::vector<std::string> saved;
  ScopedRecentFiles() {
    auto& recents = project::RecentFilesManager::GetInstance();
    saved = recents.GetRecentFiles();
    recents.Clear();
  }
  ~ScopedRecentFiles() {
    auto& recents = project::RecentFilesManager::GetInstance();
    recents.Clear();
    for (auto it = saved.rbegin(); it != saved.rend(); ++it) {
      recents.AddFile(*it);
    }
  }
};

bool InRecentFiles(const std::filesystem::path& path) {
  const auto& recents =
      project::RecentFilesManager::GetInstance().GetRecentFiles();
  return std::find(recents.begin(), recents.end(), path.string()) !=
         recents.end();
}

TEST(EditorManagerOpenPathTest, OpenRomRefusesProjectBuildOutputBeforeSwap) {
  ScopedImGuiContext imgui;
  ScopedRecentFiles recents;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir directory(::yaze::test::UniqueTempPath("yaze_open_policy"));
  const auto source_rom = directory.path / "source.sfc";
  const auto output_rom = directory.path / "output.sfc";
  const auto project_path = directory.path / "game.yaze";
  WriteRomFile(source_rom, "EDITING SOURCE");
  WriteRomFile(output_rom, "BUILD OUTPUT");
  WriteProjectFile(project_path, "Open Policy", source_rom);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->project_opened());
  manager->GetCurrentProject()->build_target = output_rom.string();
  ASSERT_EQ(manager->GetCurrentProject()->rom_metadata.write_policy,
            project::RomWritePolicy::kWarn);
  Rom* const source_session_rom = manager->GetCurrentRom();
  ASSERT_NE(source_session_rom, nullptr);
  const size_t sessions_before = manager->GetActiveSessionCount();

  const auto status = EditorManagerOpenPathTestPeer::OpenRomFromPicker(
      *manager, output_rom.string());

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(status.message().find("build output"), absl::string_view::npos)
      << status;
  EXPECT_EQ(manager->GetActiveSessionCount(), sessions_before);
  EXPECT_EQ(manager->GetCurrentRom(), source_session_rom);
  EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
            source_rom);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, project_path.string());
  EXPECT_FALSE(InRecentFiles(output_rom));
}

TEST(EditorManagerOpenPathTest, RawRomOpenRecordsRecentFileOnlyOnSuccess) {
  ScopedImGuiContext imgui;
  ScopedRecentFiles recents;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir directory(::yaze::test::UniqueTempPath("yaze_open_recents"));
  const auto opened_rom = directory.path / "opened.sfc";
  const auto missing_rom = directory.path / "missing.sfc";
  const auto scripted_rom = directory.path / "scripted.sfc";
  const auto backup_rom = directory.path / "opened_backup.sfc";
  WriteRomFile(opened_rom, "RECENT OPENED");
  WriteRomFile(scripted_rom, "RECENT SCRIPTED");
  WriteRomFile(backup_rom, "RECENT BACKUP");

  // A failed open leaves the list alone.
  EXPECT_FALSE(manager->OpenRomOrProject(missing_rom.string()).ok());
  EXPECT_FALSE(InRecentFiles(missing_rom));

  // Menu Recent Files and the WASM drop use the default prompt.
  ASSERT_OK(manager->OpenRomOrProject(opened_rom.string()));
  const auto& list =
      project::RecentFilesManager::GetInstance().GetRecentFiles();
  ASSERT_FALSE(list.empty());
  EXPECT_EQ(list.front(), opened_rom.string());

  // Scripted and automation opens stay out of the list.
  ASSERT_OK(manager->OpenRomOrProject(
      scripted_rom.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  EXPECT_FALSE(InRecentFiles(scripted_rom));
  EXPECT_EQ(list.front(), opened_rom.string());

  // Restore Points > Open leaves the list.
  ASSERT_OK(manager->OpenRomOrProject(
      backup_rom.string(), EditorManager::LoadOptionsPrompt::kAskBackupCopy));
  EXPECT_FALSE(InRecentFiles(backup_rom));
  EXPECT_EQ(list.front(), opened_rom.string());
}

// A first open of a ROM path that is not in Recent Files asks for load
// options with "Create associated project file" cleared and "Remember for this
// ROM file" checked, through File > Open ROM and through OpenRomOrProject.
TEST(EditorManagerOpenPathTest, FirstOpenOfNewPathLeavesCreateProjectCleared) {
  for (const bool from_picker : {true, false}) {
    SCOPED_TRACE(from_picker ? "File > Open ROM" : "OpenRomOrProject");
    ScopedImGuiContext imgui;
    ScopedRecentFiles recents;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);

    ScopedTempDir directory(
        ::yaze::test::UniqueTempPath("yaze_open_first_time"));
    const auto rom_path = directory.path / "first.sfc";
    WriteRomFile(rom_path, "FIRST TIME PATH");
    ASSERT_FALSE(InRecentFiles(rom_path));

    if (from_picker) {
      ASSERT_OK(EditorManagerOpenPathTestPeer::OpenRomFromPicker(
          *manager, rom_path.string()));
    } else {
      ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
    }
    ASSERT_TRUE(manager->IsRomLoadOptionsOpen());
    const auto& options = EditorManagerOpenPathTestPeer::LoadOptions(*manager);
    EXPECT_FALSE(options.create_project);
    EXPECT_TRUE(options.remember_for_rom);
  }
}

// The path the load options dialog shows under "Create associated project
// file" is the file FinalizeNewProject writes for that ROM.
TEST(EditorManagerOpenPathTest, ShownProjectPathIsTheFileFinalizeWrites) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir directory(::yaze::test::UniqueTempPath("yaze_shown_path"));
  const auto rom_path = directory.path / "shown.sfc";
  WriteRomFile(rom_path, "SHOWN PATH ROM");
  ASSERT_OK(manager->OpenRomOrProject(
      rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);

  const std::string shown = ProjectManager::ProjectCreationPathFor(
      "Shown Project", "", manager->GetCurrentRom()->filename());
  const auto expected = directory.path / "Shown_Project.yaze";
  EXPECT_FALSE(std::filesystem::exists(shown));

  ASSERT_OK(manager->FinalizeNewProject("Shown Project", ""));
  EXPECT_TRUE(std::filesystem::exists(shown));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      shown, expected.string()));
}

}  // namespace
}  // namespace yaze::editor
