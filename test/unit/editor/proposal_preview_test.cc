#include "app/editor/shell/windows/proposal_preview.h"
#include "app/editor/shell/windows/proposal_preview_data.h"

#include <chrono>
#include <filesystem>
#include <fstream>

#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {
namespace fs = std::filesystem;
class ProposalPreviewTest : public testing::Test {
 protected:
  void SetUp() override {
    root = fs::temp_directory_path() /
           ("yaze-preview-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "previews");
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  fs::path root;
};

TEST_F(ProposalPreviewTest, ReadsAPictureHeldInMemory) {
  const auto data =
      util::EncodeRgbaPng(2, 1, {12, 34, 56, 255, 78, 90, 123, 255});
  ASSERT_TRUE(data.ok());
  ProposalPreviewPage page;
  page.image_png = *data;
  const auto image = ReadProposalPreviewImage(page);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->width, 2);
  EXPECT_EQ(image->rgba,
            (std::vector<uint8_t>{12, 34, 56, 255, 78, 90, 123, 255}));
}

TEST_F(ProposalPreviewTest,
       RevisionBoundImageKeepsActualPixelsAndRejectsStaleContent) {
  core::ProposalQueueEntry row;
  row.revision_sha256 = std::string(64, 'a');
  auto data = util::EncodeRgbaPng(2, 1, {12, 34, 56, 255, 78, 90, 123, 255});
  ASSERT_TRUE(data.ok());
  const std::string bytes(data->begin(), data->end());
  const auto digest = core::ComputeSourceArtifactSha256(bytes);
  const auto png = root / "previews" / "room.png";
  std::ofstream(png, std::ios::binary) << bytes;
  std::ofstream(root / "outside.png", std::ios::binary) << bytes;
  nlohmann::json manifest = {
      {"schema", "yaze.proposal-preview.v1"},
      {"revision_sha256", row.revision_sha256},
      {"images",
       {{{"file", "../outside.png"}, {"sha256", digest}, {"label", "wrong"}},
        {{"file", "room.png"},
         {"sha256", digest},
         {"label", "Room reference"}}}}};
  auto index = root / "previews" / (row.revision_sha256 + ".json");
  std::ofstream(index) << manifest.dump();
  auto pages = LoadProposalPreviewPages(row, root);
  ASSERT_EQ(pages.size(), 1u);
  EXPECT_EQ(pages[0].label, "Room reference");
  auto image = ReadProposalPreviewImage(pages[0]);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->rgba,
            (std::vector<uint8_t>{12, 34, 56, 255, 78, 90, 123, 255}));
  std::ofstream(png, std::ios::binary) << "replaced image";
  EXPECT_FALSE(ReadProposalPreviewImage(pages[0]).ok());
  manifest["revision_sha256"] = std::string(64, 'b');
  std::ofstream(index) << manifest.dump();
  EXPECT_TRUE(LoadProposalPreviewPages(row, root).empty());
}

TEST_F(ProposalPreviewTest,
       PrivateRomMapUsesTheOfferedBytesAndIncludesExtensions) {
  const auto base = root / "base.sfc";
  const auto draft = root / "draft.sfc";
  std::ofstream(base, std::ios::binary) << "abcdef";
  std::ofstream(draft, std::ios::binary) << "abcDefG";
  const auto row = core::OfferPrivateRomToQueue(root / "queue", base, draft);
  ASSERT_TRUE(row.ok()) << row.status();
  EXPECT_TRUE(
      LoadIndexedProposalPreviewPages(root / "queue", row->revision_sha256)
          .empty());
  auto pages = LoadProposalPreviewPages(*row, root / "queue");
  ASSERT_EQ(pages.size(), 1u);
  EXPECT_TRUE(pages[0].byte_map);
  EXPECT_EQ(pages[0].changed_bytes[128 * 3 / 7], 1u);
  EXPECT_EQ(pages[0].changed_bytes[128 * 6 / 7], 1u);
  EXPECT_NE(pages[0].label.find("2 changed bytes"), std::string::npos);
  std::ofstream(draft, std::ios::binary) << "different";
  EXPECT_TRUE(LoadProposalPreviewPages(*row, root / "queue").empty());
}

TEST_F(ProposalPreviewTest, DrawHandlesEmptyByteMapAndPngAcrossWidths) {
  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->AddFontDefault();
  io.DisplaySize = ImVec2(1280.0f, 800.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  const auto base = root / "base.sfc";
  const auto draft = root / "draft.sfc";
  std::ofstream(base, std::ios::binary) << "abcdef";
  std::ofstream(draft, std::ios::binary) << "abcDef";
  const auto byte_entry =
      core::OfferPrivateRomToQueue(root / "queue", base, draft);
  ASSERT_TRUE(byte_entry.ok()) << byte_entry.status();

  core::ProposalQueueEntry empty_entry;
  empty_entry.revision_sha256 = std::string(64, 'c');

  ProposalPreview preview;
  for (const float width : {320.0f, 920.0f}) {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(width, 480.0f), ImGuiCond_Always);
    ImGui::Begin("Preview Smoke");
    preview.Draw(empty_entry, root / "queue");
    preview.Draw(*byte_entry, root / "queue");
    ImGui::End();
    ImGui::Render();
  }
  preview.Clear();

  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(previous);
}
}  // namespace
}  // namespace yaze::editor
