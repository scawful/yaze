#include "app/editor/session_types.h"
#include "test_utils/rom_session_test_peer.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/editor/system/workspace/editor_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "gtest/gtest.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"

namespace yaze::editor {
namespace {

class LifecycleEditor final : public Editor {
 public:
  LifecycleEditor(EditorType type, std::vector<std::string>& calls,
                  absl::Status& load_status,
                  std::function<void(bool)> observe = {})
      : calls_(calls), load_status_(load_status), observe_(std::move(observe)) {
    type_ = type;
  }

  void Initialize() override {
    calls_.push_back("initialize");
    if (observe_)
      observe_(false);
  }
  absl::Status Load() override {
    calls_.push_back("load");
    if (observe_)
      observe_(true);
    return load_status_;
  }
  absl::Status Save() override { return absl::OkStatus(); }
  absl::Status Update() override { return absl::OkStatus(); }
  absl::Status Cut() override { return absl::OkStatus(); }
  absl::Status Copy() override { return absl::OkStatus(); }
  absl::Status Paste() override { return absl::OkStatus(); }
  absl::Status Undo() override { return absl::OkStatus(); }
  absl::Status Redo() override { return absl::OkStatus(); }
  absl::Status Find() override { return absl::OkStatus(); }

 private:
  std::vector<std::string>& calls_;
  absl::Status& load_status_;
  std::function<void(bool)> observe_;
};

class EditorAssetLifecycleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (const auto type :
         {EditorType::kAssembly, EditorType::kGraphics, EditorType::kDungeon,
          EditorType::kMessage, EditorType::kPlanning}) {
      registry_.RegisterFactory(type, [this, type](Rom*) {
        return std::make_unique<LifecycleEditor>(type, calls_, load_status_);
      });
    }
    session_ = std::make_unique<RomSession>(nullptr, 1, &registry_);
  }

  void LoadRom() {
    ASSERT_TRUE(
        session_->rom.LoadFromData(std::vector<uint8_t>(0x100000)).ok());
  }

  absl::StatusOr<bool> Ensure(EditorType type) {
    return session_->EnsureEditorAssetsLoaded(type, [this]() {
      // Match the shared loader's cached-data behavior.
      if (session_->IsGameDataLoaded()) {
        return absl::OkStatus();
      }
      calls_.push_back("game_data");
      if (data_status_.ok()) {
        RomSessionTestPeer::SetGameDataLoaded(*session_, true);
      }
      return data_status_;
    });
  }

  std::vector<std::string> calls_;
  absl::Status data_status_;
  absl::Status load_status_;
  EditorRegistry registry_;
  std::unique_ptr<RomSession> session_;
};

TEST_F(EditorAssetLifecycleTest, MessageLoadsSharedDataBeforeInitialization) {
  LoadRom();
  auto result = Ensure(EditorType::kMessage);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_,
            (std::vector<std::string>{"game_data", "initialize", "load"}));
}

TEST_F(EditorAssetLifecycleTest, GraphicsInitializesBeforeLoadingSharedData) {
  LoadRom();
  auto result = Ensure(EditorType::kGraphics);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_,
            (std::vector<std::string>{"initialize", "game_data", "load"}));
  calls_.clear();
  result = Ensure(EditorType::kGraphics);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_FALSE(*result);  // Must not replay the user's saved panel visibility.
  EXPECT_TRUE(calls_.empty());
}

TEST_F(EditorAssetLifecycleTest, RomlessEditorsInitializeWithoutLoadingAssets) {
  for (const auto type :
       {EditorType::kAssembly, EditorType::kGraphics, EditorType::kPlanning}) {
    calls_.clear();
    auto result = Ensure(type);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_TRUE(*result);
    EXPECT_EQ(calls_, (std::vector<std::string>{"initialize"}));
    EXPECT_FALSE(session_->GetEditorAssetState(type).loaded);
    result = Ensure(type);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_FALSE(*result);
  }
}

TEST_F(EditorAssetLifecycleTest, RomDependentEditorsStayLazyWithoutRom) {
  for (const auto type :
       {EditorType::kDungeon, EditorType::kMessage, EditorType::kUnknown}) {
    auto result = Ensure(type);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_FALSE(*result);
    EXPECT_EQ(session_->editors.GetExistingEditor(type), nullptr);
  }
  EXPECT_TRUE(calls_.empty());
}

TEST_F(EditorAssetLifecycleTest, RomlessInitializationCanLaterLoadRomAssets) {
  ASSERT_TRUE(Ensure(EditorType::kGraphics).ok());
  calls_.clear();
  LoadRom();
  auto result = Ensure(EditorType::kGraphics);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_, (std::vector<std::string>{"game_data", "load"}));
}

TEST_F(EditorAssetLifecycleTest, MessageDataFailureDoesNotInitializeEditor) {
  LoadRom();
  data_status_ = absl::DataLossError("shared data failure");
  auto result = Ensure(EditorType::kMessage);
  EXPECT_EQ(result.status(), data_status_);
  EXPECT_EQ(session_->editors.GetExistingEditor(EditorType::kMessage), nullptr);
  EXPECT_FALSE(session_->GetEditorAssetState(EditorType::kMessage).initialized);
  calls_.clear();
  data_status_ = absl::OkStatus();
  result = Ensure(EditorType::kMessage);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_,
            (std::vector<std::string>{"game_data", "initialize", "load"}));
}

TEST_F(EditorAssetLifecycleTest,
       DataFailureAfterInitializationRetriesOnlyLoad) {
  LoadRom();
  data_status_ = absl::DataLossError("shared data failure");
  auto result = Ensure(EditorType::kGraphics);
  EXPECT_EQ(result.status(), data_status_);
  EXPECT_TRUE(session_->GetEditorAssetState(EditorType::kGraphics).initialized);
  EXPECT_FALSE(session_->GetEditorAssetState(EditorType::kGraphics).loaded);
  calls_.clear();
  data_status_ = absl::OkStatus();
  result = Ensure(EditorType::kGraphics);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_, (std::vector<std::string>{"game_data", "load"}));
}

TEST_F(EditorAssetLifecycleTest, EditorLoadFailureRemainsRetryable) {
  LoadRom();
  load_status_ = absl::DataLossError("editor asset failure");
  auto result = Ensure(EditorType::kGraphics);
  EXPECT_EQ(result.status(), load_status_);
  EXPECT_TRUE(session_->GetEditorAssetState(EditorType::kGraphics).initialized);
  EXPECT_FALSE(session_->GetEditorAssetState(EditorType::kGraphics).loaded);
  calls_.clear();
  load_status_ = absl::OkStatus();
  result = Ensure(EditorType::kGraphics);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_, (std::vector<std::string>{"load"}));
}

TEST_F(EditorAssetLifecycleTest, SessionsDoNotShareInitializationState) {
  ASSERT_TRUE(Ensure(EditorType::kAssembly).ok());
  calls_.clear();
  RomSession second(nullptr, 2, &registry_);
  auto result = second.EnsureEditorAssetsLoaded(EditorType::kAssembly, []() {
    ADD_FAILURE() << "Assembly must not request shared game data";
    return absl::InternalError("unexpected shared data request");
  });
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(*result);
  EXPECT_EQ(calls_, (std::vector<std::string>{"initialize"}));
  EXPECT_NE(second.editors.GetExistingEditor(EditorType::kAssembly),
            session_->editors.GetExistingEditor(EditorType::kAssembly));
}

TEST_F(EditorAssetLifecycleTest, InvalidTypeCannotIndexSessionState) {
  LoadRom();
  for (const auto type : {static_cast<EditorType>(-1),
                          static_cast<EditorType>(kEditorTypeCount)}) {
    auto result = Ensure(type);
    EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
  }
  EXPECT_TRUE(calls_.empty());
}

class EditorAssetReloadTest : public EditorAssetLifecycleTest {
 protected:
  void SetUp() override {
    EditorAssetLifecycleTest::SetUp();
    for (const auto type : {EditorType::kAssembly, EditorType::kGraphics,
                            EditorType::kDungeon, EditorType::kMessage}) {
      registry_.RegisterFactory(type, [this, type](Rom*) {
        return std::make_unique<LifecycleEditor>(
            type, calls_, load_status_, [this, type](bool loading) {
              order_.push_back(EditorRegistry::GetEditorCategory(type) +
                               (loading ? ":load" : ":initialize"));
              if (loading) {
                EXPECT_TRUE(session_->IsGameDataLoaded());
              } else {
                initialized_with_graphics_.push_back(
                    !session_->game_data.graphics_buffer.empty());
              }
            });
      });
    }
  }

  void LoadFixture(bool expanded) {
    auto fixture = expanded ? test::BuildOracleGfxSheetTestRom()
                            : test::BuildGfxSheetTestRom();
    fixture.bytes[0x7FD9] = 1;  // US table layout for the synthetic ROM.
    ASSERT_TRUE(session_->rom.LoadFromData(fixture.bytes).ok());
    if (expanded) {
      session_->project_context.emplace();
      ASSERT_TRUE(
          session_->project_context->hack_manifest
              .LoadFromString(test::ExpandedGfxSheetTestManifest(session_->rom))
              .ok());
    }
  }

  std::vector<std::string> order_;
  std::vector<bool> initialized_with_graphics_;
};

TEST_F(EditorAssetReloadTest, FullLoadKeepsTwoPassOrderAndAssemblySpecialCase) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(false));
  const auto status = session_->ReloadEditorAssets(
      AssetLoadMode::kFull,
      {EditorType::kDungeon, EditorType::kAssembly, EditorType::kGraphics,
       EditorType::kMessage, EditorType::kGraphics});
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(order_, (std::vector<std::string>{
                        "Message:initialize", "Graphics:initialize",
                        "Assembly:initialize", "Dungeon:initialize",
                        "Dungeon:load", "Graphics:load", "Message:load"}));
  EXPECT_EQ(initialized_with_graphics_, (std::vector<bool>(4, false)));
  EXPECT_TRUE(session_->GetEditorAssetState(EditorType::kAssembly).loaded);
  EXPECT_EQ(session_->editors.GetExistingEditor(EditorType::kPlanning),
            nullptr);
  EXPECT_TRUE(session_->IsGameDataLoaded());
}

TEST_F(EditorAssetReloadTest,
       ExplicitFullLoadStagesGraphicsBeforeInitialization) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  std::vector<std::string> progress;
  const auto before = session_->rom.vector();
  const auto status = session_->ReloadEditorAssets(
      AssetLoadMode::kFull, {EditorType::kMessage},
      [&](const char* text) { progress.emplace_back(text); });
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(order_,
            (std::vector<std::string>{"Message:initialize", "Message:load"}));
  EXPECT_EQ(initialized_with_graphics_, (std::vector<bool>{true}));
  EXPECT_EQ(progress, (std::vector<std::string>{"Loading graphics sheets...",
                                                "Loading messages..."}));
  EXPECT_EQ(session_->rom.vector(), before);
}

TEST_F(EditorAssetReloadTest, LegacyLazyLoadResetsProgressAndDefersAllEditors) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(false));
  RomSessionTestPeer::SetAllEditorStates(*session_, {true, true});
  RomSessionTestPeer::SetGameDataLoaded(*session_, true);
  const auto before = session_->rom.vector();
  const auto status = session_->ReloadEditorAssets(AssetLoadMode::kLazy,
                                                   {EditorType::kGraphics});
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_TRUE(order_.empty());
  EXPECT_FALSE(session_->IsGameDataLoaded());
  EXPECT_TRUE(session_->game_data.graphics_buffer.empty());
  EXPECT_EQ(RomSessionTestPeer::EditorStates(*session_),
            (std::array<EditorAssetState, kEditorTypeCount>{}));
  EXPECT_EQ(session_->editors.GetExistingEditor(EditorType::kGraphics),
            nullptr);
  EXPECT_EQ(session_->rom.vector(), before);
}

TEST_F(EditorAssetReloadTest,
       FullAndLazyExpandedLoadsPublishEquivalentGraphics) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  ASSERT_TRUE(session_->ReloadEditorAssets(AssetLoadMode::kFull).ok());
  const auto pixels = session_->game_data.graphics_buffer;
  const auto diagnostics = session_->game_data.diagnostics.ToJson();
  ASSERT_TRUE(session_->ReloadEditorAssets(AssetLoadMode::kLazy).ok());
  EXPECT_TRUE(session_->IsGameDataLoaded());
  EXPECT_TRUE(order_.empty());
  EXPECT_EQ(session_->game_data.graphics_buffer, pixels);
  EXPECT_EQ(session_->game_data.diagnostics.ToJson(), diagnostics);
  EXPECT_EQ(gfx::Arena::Get().gfx_sheets_owner(), &session_->game_data);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(&session_->game_data));

  const auto activated =
      session_->EnsureEditorAssetsLoaded(EditorType::kGraphics, [this]() {
        EXPECT_TRUE(session_->IsGameDataLoaded());
        return absl::OkStatus();
      });
  ASSERT_TRUE(activated.ok()) << activated.status();
  EXPECT_TRUE(*activated);
  EXPECT_EQ(order_,
            (std::vector<std::string>{"Graphics:initialize", "Graphics:load"}));
  EXPECT_EQ(session_->game_data.graphics_buffer, pixels);
}

TEST_F(EditorAssetReloadTest, FailedFullEditorLoadCanRetryThroughActivation) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(false));
  load_status_ = absl::DataLossError("editor asset failure");
  const auto failed = session_->ReloadEditorAssets(AssetLoadMode::kFull,
                                                   {EditorType::kGraphics});
  EXPECT_EQ(failed, load_status_);
  EXPECT_TRUE(session_->IsGameDataLoaded());
  EXPECT_TRUE(session_->GetEditorAssetState(EditorType::kGraphics).initialized);
  EXPECT_FALSE(session_->GetEditorAssetState(EditorType::kGraphics).loaded);
  order_.clear();
  load_status_ = absl::OkStatus();
  const auto retry = Ensure(EditorType::kGraphics);
  ASSERT_TRUE(retry.ok()) << retry.status();
  EXPECT_TRUE(*retry);
  EXPECT_EQ(order_, (std::vector<std::string>{"Graphics:load"}));
}

TEST_F(EditorAssetReloadTest,
       MissingProjectBindingRefusesBeforeRetiringDisplay) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  ASSERT_TRUE(session_->ReloadEditorAssets(AssetLoadMode::kLazy).ok());
  ASSERT_TRUE(Ensure(EditorType::kGraphics).ok());
  const auto initialized = RomSessionTestPeer::EditorStates(*session_);
  auto* const display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
  ASSERT_NE(display, nullptr);
  const auto pixels = display->vector();
  session_->project_context.reset();
  for (const auto mode : {AssetLoadMode::kFull, AssetLoadMode::kLazy}) {
    const auto status = session_->ReloadEditorAssets(mode);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_NE(status.message().find("requires its bound project declaration"),
              absl::string_view::npos);
    EXPECT_TRUE(session_->IsGameDataLoaded());
    EXPECT_EQ(RomSessionTestPeer::EditorStates(*session_), initialized);
    EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
    EXPECT_EQ(display->vector(), pixels);
    EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(&session_->game_data));
  }
}

TEST_F(EditorAssetReloadTest, ResetDoesNotRetireAnotherSessionsDisplay) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  ASSERT_TRUE(session_->ReloadEditorAssets(AssetLoadMode::kLazy).ok());
  auto second = std::make_unique<RomSession>(nullptr, 2, &registry_);
  ASSERT_TRUE(second->rom.LoadFromData(session_->rom.vector()).ok());
  second->project_context = session_->project_context;
  ASSERT_TRUE(second->ReloadEditorAssets(AssetLoadMode::kLazy).ok());
  auto* const display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
  ASSERT_NE(display, nullptr);
  session_->ResetAssetState();
  EXPECT_FALSE(session_->IsGameDataLoaded());
  EXPECT_TRUE(second->IsGameDataLoaded());
  EXPECT_EQ(gfx::Arena::Get().gfx_sheets_owner(), &second->game_data);
  EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
}

TEST_F(EditorAssetReloadTest, OnDemandDataLoadRetriesAfterMissingRom) {
  bool layout_failed = true;
  const auto missing = session_->EnsureGameDataLoaded(&layout_failed);
  EXPECT_EQ(missing.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(layout_failed);
  EXPECT_FALSE(session_->IsGameDataLoaded());
  ASSERT_NO_FATAL_FAILURE(LoadFixture(false));
  ASSERT_TRUE(session_->EnsureGameDataLoaded().ok());
  EXPECT_TRUE(session_->IsGameDataLoaded());
  EXPECT_FALSE(session_->game_data.graphics_buffer.empty());
  EXPECT_TRUE(order_.empty());
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(&session_->game_data));
}

TEST_F(EditorAssetReloadTest, OnDemandDataLoadPreservesCachedEditsAndDisplay) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  const auto rom_bytes = session_->rom.vector();
  ASSERT_TRUE(session_->EnsureGameDataLoaded().ok());
  const auto pixels = session_->game_data.graphics_buffer;
  auto* const display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
  ASSERT_NE(display, nullptr);
  session_->game_data.graphics_buffer[0] ^= 1;
  bool layout_failed = true;
  ASSERT_TRUE(session_->EnsureGameDataLoaded(&layout_failed).ok());
  EXPECT_FALSE(layout_failed);
  EXPECT_EQ(session_->game_data.graphics_buffer[0], pixels[0] ^ 1);
  EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
  EXPECT_EQ(session_->rom.vector(), rom_bytes);
  EXPECT_EQ(session_->editors.GetExistingEditor(EditorType::kGraphics),
            nullptr);
}

TEST_F(EditorAssetReloadTest, OnDemandLayoutFailureDoesNotPublishAndCanRetry) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  session_->project_context->rom_metadata.expected_hash = std::string(40, '0');
  bool layout_failed = false;
  const auto failed = session_->EnsureGameDataLoaded(&layout_failed);
  EXPECT_EQ(failed.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(layout_failed);
  EXPECT_FALSE(session_->IsGameDataLoaded());
  EXPECT_TRUE(session_->game_data.graphics_buffer.empty());
  EXPECT_FALSE(gfx::PaletteManager::Get().IsManaging(&session_->game_data));
  session_->project_context->rom_metadata.expected_hash.clear();
  ASSERT_TRUE(session_->EnsureGameDataLoaded(&layout_failed).ok());
  EXPECT_FALSE(layout_failed);
  EXPECT_TRUE(session_->IsGameDataLoaded());
}

TEST_F(EditorAssetReloadTest, OnDemandDecodeFailureIsNotALayoutFailure) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  test::CorruptExpandedDfStream(fixture,
                                test::ExpandedDfStreamFailure::kWrongSize);
  ASSERT_TRUE(session_->rom.LoadFromData(fixture.bytes).ok());
  session_->project_context.emplace();
  ASSERT_TRUE(
      session_->project_context->hack_manifest
          .LoadFromString(test::ExpandedGfxSheetTestManifest(session_->rom))
          .ok());
  bool layout_failed = true;
  EXPECT_FALSE(session_->EnsureGameDataLoaded(&layout_failed).ok());
  EXPECT_FALSE(layout_failed);
  EXPECT_FALSE(session_->IsGameDataLoaded());
  EXPECT_TRUE(session_->game_data.graphics_buffer.empty());
  EXPECT_FALSE(gfx::PaletteManager::Get().IsManaging(&session_->game_data));
  ASSERT_NO_FATAL_FAILURE(LoadFixture(true));
  ASSERT_TRUE(session_->EnsureGameDataLoaded().ok());
  EXPECT_TRUE(session_->IsGameDataLoaded());
}

TEST_F(EditorAssetLifecycleTest, RestoringProgressDoesNotMaterializeEditors) {
  session_->RestoreRefreshedEditorAssetState(EditorType::kGraphics,
                                             {true, true});
  EXPECT_EQ(session_->GetEditorAssetState(EditorType::kGraphics),
            (EditorAssetState{}));
  EXPECT_EQ(session_->editors.GetExistingEditor(EditorType::kGraphics),
            nullptr);
  for (const auto type : {static_cast<EditorType>(-1),
                          static_cast<EditorType>(kEditorTypeCount)}) {
    session_->RestoreRefreshedEditorAssetState(type, {true, true});
    EXPECT_EQ(session_->GetEditorAssetState(type), (EditorAssetState{}));
  }
}

TEST_F(EditorAssetLifecycleTest, RestoringProgressKeepsNewlyLoadedState) {
  LoadRom();
  ASSERT_TRUE(Ensure(EditorType::kGraphics).ok());
  const auto previous = session_->GetEditorAssetState(EditorType::kGraphics);
  session_->ResetAssetState();
  session_->RestoreRefreshedEditorAssetState(EditorType::kGraphics, previous);
  EXPECT_EQ(session_->GetEditorAssetState(EditorType::kGraphics), previous);
  session_->RestoreRefreshedEditorAssetState(EditorType::kGraphics, {});
  EXPECT_EQ(session_->GetEditorAssetState(EditorType::kGraphics), previous);
  EXPECT_FALSE(session_->IsGameDataLoaded());
}

}  // namespace
}  // namespace yaze::editor
