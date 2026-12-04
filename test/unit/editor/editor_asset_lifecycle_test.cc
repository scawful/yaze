#include "app/editor/session_types.h"

#include <memory>
#include <string>
#include <vector>

#include "app/editor/system/workspace/editor_registry.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

class LifecycleEditor final : public Editor {
 public:
  LifecycleEditor(EditorType type, std::vector<std::string>& calls,
                  absl::Status& load_status)
      : calls_(calls), load_status_(load_status) {
    type_ = type;
  }

  void Initialize() override { calls_.push_back("initialize"); }
  absl::Status Load() override {
    calls_.push_back("load");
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

}  // namespace
}  // namespace yaze::editor
