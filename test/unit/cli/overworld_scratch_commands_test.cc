#include "cli/handlers/game/overworld_scratch_commands.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "cli/handlers/command_handlers.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "zelda3/overworld/scratch_workspace.h"

namespace yaze::cli::handlers {
namespace {

class OverworldScratchCommandsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> seq{0};
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    dir_ = std::filesystem::temp_directory_path() /
           ("yaze_cli_ow_scratch_" + std::to_string(stamp) + "_" +
            std::to_string(seq++));
    ASSERT_TRUE(std::filesystem::create_directories(dir_));
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  std::filesystem::path dir_;
};

TEST_F(OverworldScratchCommandsTest, HandlersRegisteredInCommandCatalog) {
  auto handlers = CreateCliCommandHandlers();
  auto has_cmd = [&](const std::string& name) {
    for (const auto& h : handlers) {
      if (h != nullptr && h->GetName() == name) {
        return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(has_cmd("overworld-scratch-list"));
  EXPECT_TRUE(has_cmd("overworld-scratch-import"));
  EXPECT_TRUE(has_cmd("overworld-scratch-validate"));
  EXPECT_TRUE(has_cmd("overworld-scratch-render"));
}

TEST_F(OverworldScratchCommandsTest, ImportAndListRoundTripV2PatternBook) {
  const auto book_path = dir_ / "incoming_book.json";
  const auto target_path = dir_ / "scratch_sets.json";

  {
    std::ofstream out(book_path, std::ios::binary);
    out << R"JSON({
      "schema": "yaze.overworld_pattern_book.v2",
      "sets": [
        {
          "name": "MC Hyrule Castle ($0B)",
          "category": "Castle",
          "preview_map": "0x0B",
          "lock_preview_map": true,
          "palette_override": null,
          "gfx_slot_overrides": {"5": "0x58", "6": "0x5A"},
          "width": 3,
          "height": 2,
          "tags": ["minish_cap", "castle"],
          "tiles_hex": [
            ["0x765", "0x771", "-1"],
            ["0x786", "0x7DC", "0x7DD"]
          ],
          "patterns": [
            {
              "name": "mc_portal_top",
              "role": "landmark",
              "rect": {"x": 0, "y": 0, "width": 2, "height": 2}
            }
          ]
        },
        {
          "name": "Lyra Reefs ($A3)",
          "category": "Lyra",
          "preview_map": "0xA3",
          "lock_preview_map": true,
          "width": 2,
          "height": 2,
          "tiles_hex": [
            ["0x100", "0x101"],
            ["0x102", "0x103"]
          ]
        }
      ],
      "tile16_labels": {
        "0x765": {"id": 1893, "name": "mc_portal_nw", "category": "structure"}
      }
    })JSON";
  }

  // Import into a brand-new scratch_sets.json file without a ROM.
  OverworldScratchImportCommandHandler import_handler;
  std::string import_out;
  auto status =
      import_handler.Run({"--file=" + target_path.string(),
                          "--from-json=" + book_path.string(), "--format=json"},
                         nullptr, &import_out);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_TRUE(std::filesystem::exists(target_path));

  // List all sets (must NOT leave a phantom empty "Scratch Space" page).
  OverworldScratchListCommandHandler list_handler;
  std::string list_out;
  status = list_handler.Run({"--file=" + target_path.string(), "--format=json"},
                            nullptr, &list_out);
  ASSERT_TRUE(status.ok()) << status;
  const auto list_json = nlohmann::json::parse(list_out);
  EXPECT_EQ(list_json["set_count"].get<int>(), 2);
  EXPECT_EQ(list_json["tile_label_count"].get<int>(), 1);

  // Replace mode (--merge=false) replaces existing sets cleanly.
  const auto replace_book = dir_ / "replace_book.json";
  {
    std::ofstream out(replace_book, std::ios::binary);
    out << R"JSON({
      "schema": "yaze.overworld_pattern_book.v2",
      "sets": [{
        "name": "Solo Sky Set",
        "category": "Sky",
        "preview_map": "0x84",
        "width": 1,
        "height": 1,
        "tiles_hex": [["0xA07"]]
      }]
    })JSON";
  }
  const auto replace_target = dir_ / "replace_target.json";
  std::filesystem::copy_file(target_path, replace_target);
  std::string replace_out;
  status = import_handler.Run({"--file=" + replace_target.string(),
                               "--from-json=" + replace_book.string(),
                               "--merge=false", "--format=json"},
                              nullptr, &replace_out);
  ASSERT_TRUE(status.ok()) << status;
  const auto replace_json = nlohmann::json::parse(replace_out);
  EXPECT_EQ(replace_json["set_count"].get<int>(), 1);

  // Filter by category=Castle.
  std::string castle_out;
  status = list_handler.Run(
      {"--file=" + target_path.string(), "--category=Castle", "--format=json"},
      nullptr, &castle_out);
  ASSERT_TRUE(status.ok()) << status;
  const auto castle_json = nlohmann::json::parse(castle_out);
  ASSERT_EQ(castle_json["set_count"].get<int>(), 1);
  ASSERT_EQ(castle_json["sets"].size(), 1u);
  EXPECT_EQ(castle_json["sets"][0]["name"], "MC Hyrule Castle ($0B)");
  EXPECT_EQ(castle_json["sets"][0]["preview_map"], "0x0B");
  EXPECT_EQ(castle_json["sets"][0]["opaque_cells"], 5);
  ASSERT_EQ(castle_json["sets"][0]["patterns"].size(), 1u);
  EXPECT_EQ(castle_json["sets"][0]["patterns"][0]["name"], "mc_portal_top");
}

TEST_F(OverworldScratchCommandsTest, ImportValidatesMutualExclusion) {
  OverworldScratchImportCommandHandler import_handler;
  std::string out;
  auto status = import_handler.Run({"--file=" + (dir_ / "s.json").string()},
                                   nullptr, &out);
  EXPECT_FALSE(status.ok());

  status = import_handler.Run(
      {"--file=" + (dir_ / "s.json").string(), "--from-map=0x0B"}, nullptr,
      &out);
  EXPECT_FALSE(status.ok());
}

TEST_F(OverworldScratchCommandsTest, RenderAndValidateDescriptorsArePopulated) {
  OverworldScratchValidateCommandHandler validate_handler;
  OverworldScratchRenderCommandHandler render_handler;
  EXPECT_TRUE(validate_handler.RequiresRom());
  EXPECT_TRUE(render_handler.RequiresRom());
  EXPECT_FALSE(validate_handler.Describe().entries.empty());
  EXPECT_FALSE(render_handler.Describe().entries.empty());
}

}  // namespace
}  // namespace yaze::cli::handlers
