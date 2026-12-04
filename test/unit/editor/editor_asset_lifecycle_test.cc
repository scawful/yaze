#include "app/editor/session_types.h"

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
      if (session_->game_data_loaded) {
        return absl::OkStatus();
      }
      calls_.push_back("game_data");
      if (data_status_.ok()) {
        session_->game_data_loaded = true;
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
    EXPECT_FALSE(session_->editor_assets_loaded[EditorTypeIndex(type)]);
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
  EXPECT_FALSE(
      session_->editor_initialized[EditorTypeIndex(EditorType::kMessage)]);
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
  EXPECT_TRUE(
      session_->editor_initialized[EditorTypeIndex(EditorType::kGraphics)]);
  EXPECT_FALSE(
      session_->editor_assets_loaded[EditorTypeIndex(EditorType::kGraphics)]);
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
  EXPECT_TRUE(
      session_->editor_initialized[EditorTypeIndex(EditorType::kGraphics)]);
  EXPECT_FALSE(
      session_->editor_assets_loaded[EditorTypeIndex(EditorType::kGraphics)]);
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
                EXPECT_TRUE(session_->game_data_loaded);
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
  EXPECT_TRUE(
      session_->editor_assets_loaded[EditorTypeIndex(EditorType::kAssembly)]);
  EXPECT_EQ(session_->editors.GetExistingEditor(EditorType::kPlanning),
            nullptr);
  EXPECT_TRUE(session_->game_data_loaded);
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
  session_->editor_initialized.fill(true);
  session_->editor_assets_loaded.fill(true);
  session_->game_data_loaded = true;
  const auto before = session_->rom.vector();
  const auto status = session_->ReloadEditorAssets(AssetLoadMode::kLazy,
                                                   {EditorType::kGraphics});
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_TRUE(order_.empty());
  EXPECT_FALSE(session_->game_data_loaded);
  EXPECT_TRUE(session_->game_data.graphics_buffer.empty());
  EXPECT_EQ(session_->editor_initialized,
            (std::array<bool, kEditorTypeCount>{}));
  EXPECT_EQ(session_->editor_assets_loaded,
            (std::array<bool, kEditorTypeCount>{}));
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
  EXPECT_TRUE(session_->game_data_loaded);
  EXPECT_TRUE(order_.empty());
  EXPECT_EQ(session_->game_data.graphics_buffer, pixels);
  EXPECT_EQ(session_->game_data.diagnostics.ToJson(), diagnostics);
  EXPECT_EQ(gfx::Arena::Get().gfx_sheets_owner(), &session_->game_data);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsManaging(&session_->game_data));

  const auto activated =
      session_->EnsureEditorAssetsLoaded(EditorType::kGraphics, [this]() {
        EXPECT_TRUE(session_->game_data_loaded);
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
  EXPECT_TRUE(session_->game_data_loaded);
  EXPECT_TRUE(
      session_->editor_initialized[EditorTypeIndex(EditorType::kGraphics)]);
  EXPECT_FALSE(
      session_->editor_assets_loaded[EditorTypeIndex(EditorType::kGraphics)]);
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
  const auto initialized = session_->editor_initialized;
  const auto loaded = session_->editor_assets_loaded;
  auto* const display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
  ASSERT_NE(display, nullptr);
  const auto pixels = display->vector();
  session_->project_context.reset();
  for (const auto mode : {AssetLoadMode::kFull, AssetLoadMode::kLazy}) {
    const auto status = session_->ReloadEditorAssets(mode);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_NE(status.message().find("requires its bound project declaration"),
              absl::string_view::npos);
    EXPECT_TRUE(session_->game_data_loaded);
    EXPECT_EQ(session_->editor_initialized, initialized);
    EXPECT_EQ(session_->editor_assets_loaded, loaded);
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
  EXPECT_FALSE(session_->game_data_loaded);
  EXPECT_TRUE(second->game_data_loaded);
  EXPECT_EQ(gfx::Arena::Get().gfx_sheets_owner(), &second->game_data);
  EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
}

}  // namespace
}  // namespace yaze::editor
