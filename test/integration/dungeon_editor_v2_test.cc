#include "integration/dungeon_editor_v2_test.h"

#include <string_view>

#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"
#include "app/editor/system/workspace/panel_admission.h"
#include "core/features.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"

namespace yaze {
namespace test {

namespace {

struct DungeonFeatureFlagsGuard {
  decltype(core::FeatureFlags::get().dungeon) prev =
      core::FeatureFlags::get().dungeon;
  bool custom_objects_enabled = core::FeatureFlags::get().kEnableCustomObjects;
  ~DungeonFeatureFlagsGuard() {
    core::FeatureFlags::get().dungeon = prev;
    core::FeatureFlags::get().kEnableCustomObjects = custom_objects_enabled;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }
};

}  // namespace

// ============================================================================
// Basic Initialization Tests
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, RomLoadStatus) {
  EXPECT_TRUE(dungeon_editor_v2_->IsRomLoaded());
  std::string status = dungeon_editor_v2_->GetRomStatus();
  EXPECT_FALSE(status.empty());
  EXPECT_NE(status, "No ROM loaded");
}

// ============================================================================
// Load Tests - Component Delegation
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, LoadAllRooms) {
  // Test that Load() properly delegates to room_loader_
  dungeon_editor_v2_->Initialize();
  auto status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(status.ok()) << "Load failed: " << status.message();
}

TEST_F(DungeonEditorV2IntegrationTest, LoadSequence) {
  // Test the full initialization sequence
  dungeon_editor_v2_->Initialize();

  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok());

  // After loading, Update() should work
  (void)dungeon_editor_v2_->Update();
}

TEST_F(DungeonEditorV2IntegrationTest,
       LateCustomObjectEnableDoesNotInventMinecartProjectCapability) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().kEnableCustomObjects = false;
  auto& draw_registry = zelda3::DrawRoutineRegistry::Get();
  draw_registry.RefreshFeatureFlagMappings();
  ASSERT_EQ(draw_registry.GetRoutineIdForObject(0x31),
            zelda3::DrawRoutineIds::kNothing);

  dungeon_editor_v2_->Initialize();
  ASSERT_TRUE(dungeon_editor_v2_->Load().ok());
  const size_t session_id = window_manager_->GetActiveSessionId();
  ASSERT_EQ(window_manager_->GetWindowContent(
                session_id, editor::DungeonEditorV2::kMinecartTrackEditorId),
            nullptr);

  core::FeatureFlags::get().kEnableCustomObjects = true;
  const absl::Status registration =
      dungeon_editor_v2_->EnsureMinecartTrackEditorPanel();
  EXPECT_EQ(registration.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(registration.message()).find("hack_manifest"),
            std::string::npos);
  EXPECT_EQ(window_manager_->GetWindowContent(
                session_id, editor::DungeonEditorV2::kMinecartTrackEditorId),
            nullptr);

  // The feature flag still changes runtime custom-object behavior; it simply
  // cannot manufacture a project-specific authoring surface without the
  // corresponding manifest capability.
  ASSERT_TRUE(dungeon_editor_v2_->Update().ok());
  EXPECT_EQ(draw_registry.GetRoutineIdForObject(0x31),
            zelda3::DrawRoutineIds::kCustomObject);

  core::FeatureFlags::get().kEnableCustomObjects = false;
  ASSERT_TRUE(dungeon_editor_v2_->Update().ok());
  EXPECT_EQ(draw_registry.GetRoutineIdForObject(0x31),
            zelda3::DrawRoutineIds::kNothing);
}

// ============================================================================
// Update Tests - UI Coordination
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, UpdateBeforeLoad) {
  // Update before Load should show loading message but not crash
  auto status = dungeon_editor_v2_->Update();
  EXPECT_TRUE(status.ok());
}

TEST_F(DungeonEditorV2IntegrationTest, UpdateAfterLoad) {
  dungeon_editor_v2_->Initialize();
  (void)dungeon_editor_v2_->Load();

  // Update should delegate to components
  auto status = dungeon_editor_v2_->Update();
  EXPECT_TRUE(status.ok());
}

TEST_F(DungeonEditorV2IntegrationTest,
       QueueWorkbenchWorkflowModeDefersDisableUntilUpdate) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  const size_t session_id = window_manager_->GetActiveSessionId();
  const auto* legacy_room_list = window_manager_->GetWindowDescriptor(
      session_id, editor::DungeonEditorV2::kRoomSelectorId);
  ASSERT_NE(legacy_room_list, nullptr);
  EXPECT_FALSE(legacy_room_list->IsListedInWindowBrowser());

  ASSERT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomMatrixId));

  dungeon_editor_v2_->QueueWorkbenchWorkflowMode(false, /*show_toast=*/false);

  // Queued mode changes are deferred to Update().
  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));

  auto status = dungeon_editor_v2_->Update();
  ASSERT_TRUE(status.ok());

  EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));
  EXPECT_TRUE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomMatrixId));
  EXPECT_TRUE(
      window_manager_->IsWindowOpen(session_id, "dungeon.entrance_properties"));
}

TEST_F(DungeonEditorV2IntegrationTest,
       QueueWorkbenchWorkflowModeDefersEnableUntilUpdate) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  const size_t session_id = window_manager_->GetActiveSessionId();

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
  ASSERT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  ASSERT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));
  ASSERT_TRUE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomMatrixId));
  ASSERT_TRUE(
      window_manager_->IsWindowOpen(session_id, "dungeon.entrance_properties"));

  dungeon_editor_v2_->QueueWorkbenchWorkflowMode(true, /*show_toast=*/false);

  // Mode does not flip until the next update tick.
  EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_TRUE(
      window_manager_->IsWindowOpen(session_id, "dungeon.entrance_properties"));

  auto status = dungeon_editor_v2_->Update();
  ASSERT_TRUE(status.ok());

  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomMatrixId));
  EXPECT_FALSE(
      window_manager_->IsWindowOpen(session_id, "dungeon.entrance_properties"));
}

TEST_F(DungeonEditorV2IntegrationTest,
       WorkbenchModeClosesNavigationButPreservesStandaloneTools) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok()) << load_status.message();
  const size_t session_id = window_manager_->GetActiveSessionId();

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
  ASSERT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));

  const char* navigation_windows[] = {
      editor::DungeonEditorV2::kRoomSelectorId,
      editor::DungeonEditorV2::kEntranceListId,
      editor::DungeonEditorV2::kRoomMatrixId,
      "dungeon.room_0",
  };
  const char* standalone_tools[] = {
      editor::DungeonEditorV2::kObjectSelectorId,
      editor::DungeonEditorV2::kDoorEditorId,
      "dungeon.sprite_editor",
      "dungeon.item_editor",
      editor::DungeonEditorV2::kPaletteEditorId,
      editor::DungeonEditorV2::kRoomGraphicsId,
      "dungeon.room_tags",
      "dungeon.custom_collision",
      "dungeon.water_fill",
  };

  for (const char* window_id : navigation_windows) {
    window_manager_->OpenWindow(session_id, window_id);
    ASSERT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }
  for (const char* window_id : standalone_tools) {
    window_manager_->OpenWindow(session_id, window_id);
    ASSERT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);

  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  for (const char* window_id : navigation_windows) {
    EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }
  for (const char* window_id : standalone_tools) {
    EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }

  // A tool the user closes while in Workbench mode must stay closed when the
  // Windows workflow is restored; it was never owned by the suspension set.
  window_manager_->CloseWindow(session_id,
                               editor::DungeonEditorV2::kObjectSelectorId);

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(false, /*show_toast=*/false);

  EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  for (const char* window_id : navigation_windows) {
    EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kObjectSelectorId));
  for (const char* window_id : standalone_tools) {
    if (std::string_view(window_id) ==
        editor::DungeonEditorV2::kObjectSelectorId) {
      continue;
    }
    EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }
}

TEST_F(DungeonEditorV2IntegrationTest,
       WorkbenchModePreservesUnrelatedAuxiliaryWindows) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok()) << load_status.message();
  const size_t session_id = window_manager_->GetActiveSessionId();

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
  ASSERT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));

  const char* auxiliary_windows[] = {
      "dungeon.object_tile_editor",
      "dungeon.overlay_manager",
  };
  for (const char* window_id : auxiliary_windows) {
    window_manager_->OpenWindow(session_id, window_id);
    ASSERT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);

  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  for (const char* window_id : auxiliary_windows) {
    EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, window_id))
        << window_id;
  }
}

TEST_F(DungeonEditorV2IntegrationTest,
       WorkbenchModePreservesPinnedNavigationWindow) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok()) << load_status.message();
  const size_t session_id = window_manager_->GetActiveSessionId();

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
  ASSERT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));

  const char* pinned_navigation = editor::DungeonEditorV2::kRoomSelectorId;
  window_manager_->OpenWindow(session_id, pinned_navigation);
  window_manager_->SetWindowPinned(session_id, pinned_navigation, true);

  dungeon_editor_v2_->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);

  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, pinned_navigation));
  EXPECT_TRUE(window_manager_->IsWindowPinned(session_id, pinned_navigation));
}

TEST_F(DungeonEditorV2IntegrationTest,
       ToggleWorkbenchWorkflowModeDefersFlipUntilUpdate) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  const size_t session_id = window_manager_->GetActiveSessionId();
  ASSERT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));

  dungeon_editor_v2_->ToggleWorkbenchWorkflowMode(/*show_toast=*/false);
  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));

  auto status = dungeon_editor_v2_->Update();
  ASSERT_TRUE(status.ok());
  EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_TRUE(
      window_manager_->IsWindowOpen(session_id, "dungeon.entrance_properties"));

  dungeon_editor_v2_->ToggleWorkbenchWorkflowMode(/*show_toast=*/false);
  EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));

  status = dungeon_editor_v2_->Update();
  ASSERT_TRUE(status.ok());
  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_FALSE(
      window_manager_->IsWindowOpen(session_id, "dungeon.entrance_properties"));
}

TEST_F(DungeonEditorV2IntegrationTest,
       WorkbenchPopOutDefersStandaloneWindowUntilUpdate) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok()) << load_status.message();
  const size_t session_id = window_manager_->GetActiveSessionId();

  auto* workbench = dynamic_cast<editor::DungeonWorkbenchContent*>(
      window_manager_->GetWindowContent("dungeon.workbench"));
  ASSERT_NE(workbench, nullptr);
  ASSERT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kObjectSelectorId));

  workbench->OpenObjectSelectorTool();
  ASSERT_TRUE(workbench->IsToolInspectorActiveForTesting());

  ImGui::Begin("DungeonWorkbenchPopOutHost");
  ImGui::BeginChild("##DungeonWorkbenchPopOutChild");
  const bool pop_out_requested = workbench->PopOutActiveTool();

  // Avoid fatal assertions while an ImGui scope is open: failures must still
  // reach EndChild()/End() so the test reports the Workbench defect directly.
  EXPECT_TRUE(pop_out_requested);
  EXPECT_FALSE(workbench->IsToolInspectorActiveForTesting());
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kObjectSelectorId));
  ImGui::EndChild();
  ImGui::End();

  auto status = dungeon_editor_v2_->Update();
  ASSERT_TRUE(status.ok());
  EXPECT_TRUE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kObjectSelectorId));
}

TEST_F(DungeonEditorV2IntegrationTest,
       SetAgentModeOpensWorkbenchWhenWorkbenchWorkflowEnabled) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  const size_t session_id = window_manager_->GetActiveSessionId();

  dungeon_editor_v2_->SetAgentMode(true);

  EXPECT_TRUE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kObjectToolsId));
  EXPECT_FALSE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomGraphicsId));

  auto* workbench = dynamic_cast<editor::DungeonWorkbenchContent*>(
      window_manager_->GetWindowContent("dungeon.workbench"));
  ASSERT_NE(workbench, nullptr);
  EXPECT_TRUE(workbench->IsToolInspectorActiveForTesting());
  EXPECT_STREQ(workbench->GetInspectorModeIdForTesting(), "tools");
  EXPECT_STREQ(workbench->GetActiveToolIdForTesting(), "object_selector");
}

TEST_F(DungeonEditorV2IntegrationTest,
       SetAgentModeOpensRoomSelectorWhenWorkbenchWorkflowDisabled) {
  DungeonFeatureFlagsGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;

  dungeon_editor_v2_->Initialize();
  dungeon_editor_v2_->SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
  const size_t session_id = window_manager_->GetActiveSessionId();

  dungeon_editor_v2_->SetAgentMode(true);

  EXPECT_FALSE(window_manager_->IsWindowOpen(session_id, "dungeon.workbench"));
  EXPECT_TRUE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomSelectorId));
  EXPECT_TRUE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kObjectToolsId));
  EXPECT_TRUE(window_manager_->IsWindowOpen(
      session_id, editor::DungeonEditorV2::kRoomGraphicsId));
}

// ============================================================================
// Save Tests - Component Delegation
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, SaveAfterLoad) {
  dungeon_editor_v2_->Initialize();
  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok());

  // Save should delegate to room objects
  auto save_status = dungeon_editor_v2_->Save();
  EXPECT_TRUE(save_status.ok());
}

// ============================================================================
// Room Management Tests
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, AddRoomTab) {
  dungeon_editor_v2_->Initialize();
  (void)dungeon_editor_v2_->Load();

  // Add a room tab
  dungeon_editor_v2_->add_room(kTestRoomId);

  // This should not crash or fail
  auto status = dungeon_editor_v2_->Update();
  EXPECT_TRUE(status.ok());
}

TEST_F(DungeonEditorV2IntegrationTest, AddMultipleRoomTabs) {
  dungeon_editor_v2_->Initialize();
  (void)dungeon_editor_v2_->Load();

  // Add multiple rooms
  dungeon_editor_v2_->add_room(0x00);
  dungeon_editor_v2_->add_room(0x01);
  dungeon_editor_v2_->add_room(0x02);

  auto status = dungeon_editor_v2_->Update();
  EXPECT_TRUE(status.ok());
}

// ============================================================================
// Component Delegation Tests
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, RoomLoaderDelegation) {
  // Verify that Load() delegates to room_loader_
  dungeon_editor_v2_->Initialize();
  auto status = dungeon_editor_v2_->Load();

  // If Load succeeds, room_loader_ must have worked
  EXPECT_TRUE(status.ok());
}

// ============================================================================
// Unimplemented Methods Tests
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest,
       EditingCommandsRequireActiveCanvasContext) {
  dungeon_editor_v2_->Initialize();
  ASSERT_TRUE(dungeon_editor_v2_->Load().ok());
  dungeon_editor_v2_->add_room(0);

  // Undo/Redo should report precondition when history is empty
  EXPECT_EQ(dungeon_editor_v2_->Undo().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(dungeon_editor_v2_->Redo().code(),
            absl::StatusCode::kFailedPrecondition);

  // Cut/Copy reject a command until a canvas draw has bound its room context.
  EXPECT_EQ(dungeon_editor_v2_->Cut().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(dungeon_editor_v2_->Copy().code(),
            absl::StatusCode::kFailedPrecondition);
  // Empty paste remains a no-op.
  EXPECT_EQ(dungeon_editor_v2_->Paste().code(), absl::StatusCode::kOk);

  // Find remains unimplemented
  EXPECT_EQ(dungeon_editor_v2_->Find().code(),
            absl::StatusCode::kUnimplemented);
}

// ============================================================================
// Stress Testing
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, MultipleUpdateCycles) {
  dungeon_editor_v2_->Initialize();
  auto load_status = dungeon_editor_v2_->Load();
  ASSERT_TRUE(load_status.ok());

  // Run multiple update cycles
  for (int i = 0; i < 10; i++) {
    (void)dungeon_editor_v2_->Update();
  }
}

// ============================================================================
// Edge Cases
// ============================================================================

TEST_F(DungeonEditorV2IntegrationTest, InvalidRoomId) {
  dungeon_editor_v2_->Initialize();
  (void)dungeon_editor_v2_->Load();

  // Add invalid room ID (beyond 0x128)
  dungeon_editor_v2_->add_room(0x200);

  // Update should handle gracefully
  auto status = dungeon_editor_v2_->Update();
  EXPECT_TRUE(status.ok());
}

TEST_F(DungeonEditorV2IntegrationTest, NegativeRoomId) {
  dungeon_editor_v2_->Initialize();
  (void)dungeon_editor_v2_->Load();

  // Add negative room ID
  dungeon_editor_v2_->add_room(-1);

  // Update should handle gracefully
  auto status = dungeon_editor_v2_->Update();
  EXPECT_TRUE(status.ok());
}

TEST_F(DungeonEditorV2IntegrationTest, LoadTwice) {
  dungeon_editor_v2_->Initialize();

  // Load twice
  auto status1 = dungeon_editor_v2_->Load();
  auto status2 = dungeon_editor_v2_->Load();

  // Both should succeed
  EXPECT_TRUE(status1.ok());
  EXPECT_TRUE(status2.ok());
}

TEST_F(DungeonEditorV2IntegrationTest,
       ModularSidebarExposesOptionalPanelsAndPassesAdmission) {
  dungeon_editor_v2_->Initialize();
  ASSERT_TRUE(dungeon_editor_v2_->Load().ok());
  const size_t session_id = window_manager_->GetActiveSessionId();

  for (const char* modular_id : {
           "dungeon.room_properties",
           editor::DungeonEditorV2::kObjectSelectorId,
           editor::DungeonEditorV2::kDoorEditorId,
           editor::DungeonEditorV2::kRoomGraphicsId,
           editor::DungeonEditorV2::kPaletteEditorId,
           "dungeon.wall_kit_studio",
           "dungeon.room_tags",
           "dungeon.custom_collision",
           "dungeon.water_fill",
       }) {
    const auto* desc =
        window_manager_->GetWindowDescriptor(session_id, modular_id);
    ASSERT_NE(desc, nullptr) << modular_id;
    EXPECT_TRUE(desc->IsListedInWindowBrowser()) << modular_id;
    EXPECT_TRUE(desc->presentation.allow_popout) << modular_id;
  }

  // Legacy room list stays omitted from window browser.
  const auto* legacy_room_list = window_manager_->GetWindowDescriptor(
      session_id, editor::DungeonEditorV2::kRoomSelectorId);
  ASSERT_NE(legacy_room_list, nullptr);
  EXPECT_FALSE(legacy_room_list->IsListedInWindowBrowser());

  // All registered dungeon panels continue to satisfy panel admission.
  const auto findings =
      editor::AuditPanelAdmission(*window_manager_, session_id);
  EXPECT_TRUE(findings.empty())
      << editor::FormatPanelAdmissionFindings(findings);
}

}  // namespace test
}  // namespace yaze
