#include "cli/handlers/game/dungeon_render_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_render_object_plan.h"
#include "cli/handlers/game/dungeon_room_states_commands.h"
#include "cli/handlers/game/dungeon_tile8_trace.h"
#include "cli/handlers/game/dungeon_tile_type_commands.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/game/overworld_tile16_catalog_commands.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/strings/str_format.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/util/compression.h"
#include "app/service/dungeon_render_project.h"
#include "app/service/render_service.h"
#include "cli/handlers/command_handlers.h"
#include "cli/service/rom/rom_sandbox_manager.h"
#include "cli/service/usage_schema.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "hacks/oracle/room_preview_rules.h"
#include "rom/snes.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "unit/zelda3/compiled_wall_profile_test_rom.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/indexed_png.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/custom_object_authoring.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/object_tile_editor.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/room_state_manifest.h"

ABSL_DECLARE_FLAG(bool, sandbox);

namespace yaze::cli {
namespace {

// Opt-in compiled-ROM acceptance through the production loader and renderer.
// The companion context supplies the exact external custom objects; it never
// installs or writes a project. Ordinary ROM-free runs skip this fixture.
TEST(CompiledWallProfileAcceptance, GlaciaRoomsUseCompiledKitAndRender) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  const char* context = std::getenv("YAZE_TEST_GLACIA_RENDER_CONTEXT");
  if (!fixture || !context)
    GTEST_SKIP()
        << "Supply candidate ROM and exact Glacia custom-object context";
  resources::CommandContext::Config config;
  config.rom_path = fixture;
  config.project_context_path = context;
  auto command = std::make_unique<resources::CommandContext>(config);
  ASSERT_TRUE(command->Initialize().ok());
  auto loaded = command->GetRom();
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  Rom* rom = *loaded;
  const auto original = rom->vector();
  auto data = std::make_unique<zelda3::GameData>();
  ASSERT_TRUE(zelda3::LoadGameData(*rom, *data).ok());
  zelda3::RoomEntrance entrance(rom, 0x34);
  ASSERT_TRUE(entrance.load_status().ok());
  ASSERT_EQ(entrance.blockset_, 0x0B);
  for (int room : {0xDB, 0xCB, 0xBB, 0xBC, 0xBD, 0xAD, 0xAC, 0xCC, 0x9E, 0x9F,
                   0xAE, 0xAF, 0xBE, 0xBF, 0xCD, 0xCE, 0xCF, 0xDC, 0xDD}) {
    SCOPED_TRACE(room);
    const bool estate = room == 0xDB || room == 0xCB || room == 0xBB ||
                        room == 0xBC || room == 0xBD || room == 0xAD ||
                        room == 0xAC || room == 0xCC;
    auto profile = zelda3::ReadCompiledWallProfile(*rom, room);
    ASSERT_TRUE(profile.ok()) << profile.status();
    ASSERT_TRUE(profile->has_value());
    EXPECT_EQ((*profile)->blockset, estate ? 0x17 : 0x18);
    EXPECT_EQ((*profile)->palette, estate ? 0x26 : 0x24);
    EXPECT_EQ((*profile)->class_words.size(), 24);
    EXPECT_EQ((*profile)->slot6_high_palette,
              estate ? 3ULL : 0x0000003002700070ULL);
    // Use the same CPU Room/compositor path as RenderService. The Windows
    // focused target has no libpng; SDL's lossless BMP output keeps the exact
    // indexed surface palette without claiming CLI PNG qualification.
    auto loaded_room =
        std::make_unique<zelda3::Room>(zelda3::LoadRoomFromRom(rom, room));
    loaded_room->SetGameData(data.get());
    loaded_room->SetRenderEntranceBlockset(entrance.blockset_);
    loaded_room->LoadRoomGraphics();
    ASSERT_TRUE(loaded_room->compiled_wall_profile_status().ok());
    loaded_room->RenderRoomGraphics();
    EXPECT_EQ(loaded_room->resolved_main_blockset(), 0x0B);
    EXPECT_EQ(loaded_room->blocks()[3], estate ? 0xFE : 0xFD);
    EXPECT_EQ(loaded_room->blocks()[6], estate ? 0xF3 : 0xF4);
    EXPECT_EQ(
        zelda3::CountProjectObjectsWithoutData(loaded_room->GetTileObjects()),
        0);
    zelda3::RoomLayerManager layers;
    layers.ApplyLayerMerging(loaded_room->layer_merging());
    layers.ApplyRoomEffect(loaded_room->effect());
    layers.ApplyGameLayerRegisters(loaded_room->GameLayerRegisters());
    auto& bitmap = loaded_room->GetCompositeBitmap(layers);
    ASSERT_TRUE(bitmap.is_active());
    ASSERT_NE(bitmap.surface(), nullptr);
    EXPECT_EQ(bitmap.width(), 512);
    EXPECT_EQ(bitmap.height(), 512);
    if (const char* output = std::getenv("YAZE_TEST_GLACIA_RENDER_OUTPUT")) {
      const auto path =
          std::filesystem::path(output) / (std::to_string(room) + ".bmp");
      EXPECT_EQ(SDL_SaveBMP(bitmap.surface(), path.string().c_str()), 0)
          << SDL_GetError();
    }
  }
  EXPECT_EQ(rom->vector(), original);
}

TEST(DungeonRenderScaleTest, RejectsMalformedNonFiniteAndOutOfRangeValues) {
  for (const char* value : {"", "nope", "1junk", "1 2", "nan", "NaN", "inf",
                            "-inf", "1e100", "0", "-1", "0.249", "8.001"}) {
    SCOPED_TRACE(value);
    EXPECT_TRUE(absl::IsInvalidArgument(
        app::service::ParseRenderScale(value).status()));
  }
}

TEST(DungeonRenderScaleTest, AcceptsBoundariesAndFractionalScales) {
  for (const char* value : {"0.25", "0.5", "1", "1.5", "8", "8e0"}) {
    SCOPED_TRACE(value);
    const auto scale = app::service::ParseRenderScale(value);
    ASSERT_TRUE(scale.ok()) << scale.status();
    EXPECT_FLOAT_EQ(*scale, std::stof(value));
  }
}

TEST(DungeonRenderServiceTest, RejectsUnsafeScalesBeforeRoomLoading) {
  app::service::RenderService service(nullptr, nullptr);
  for (float scale :
       {0.0f, -1.0f, 0.249f, 8.001f, std::numeric_limits<float>::denorm_min(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::quiet_NaN()}) {
    SCOPED_TRACE(scale);
    app::service::RenderRequest request;
    request.scale = scale;
    EXPECT_TRUE(
        absl::IsInvalidArgument(service.RenderDungeonRoom(request).status()));
  }
}

TEST(DungeonRenderServiceTest, ValidScaleStillRequiresLoadedRom) {
  app::service::RenderService service(nullptr, nullptr);
  for (float scale : {0.25f, 1.0f, 8.0f}) {
    app::service::RenderRequest request;
    request.scale = scale;
    EXPECT_TRUE(absl::IsFailedPrecondition(
        service.RenderDungeonRoom(request).status()));
  }
}

TEST(DungeonRenderServiceTest, RejectsInvalidAnimatedFramesBeforeRoomLoading) {
  app::service::RenderService service(nullptr, nullptr);
  for (int frame : {-1, 3, 99}) {
    SCOPED_TRACE(frame);
    app::service::RenderRequest request;
    request.animated_frame = frame;
    EXPECT_TRUE(
        absl::IsInvalidArgument(service.RenderDungeonRoom(request).status()));
  }
}

TEST(DungeonRenderServiceTest, RejectsOutOfRangeAnimatedSheetOverride) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::GameData game_data;
  game_data.graphics_buffer.assign(223 * 4096, 0);
  app::service::RenderService service(&rom, &game_data);

  app::service::RenderRequest request;
  request.room_id = 0;
  request.animated_sheet = 0xFE;
  const auto status = service.RenderDungeonRoom(request).status();
  EXPECT_TRUE(absl::IsOutOfRange(status)) << status;
}

TEST(DungeonRenderCommandsValidationTest,
     ValidatesAnimatedSheetAndFrameFlagsAndSchema) {
  handlers::DungeonRenderCommandHandler handler;
  const auto schema =
      UsageParametersToJsonSchema(ParseUsageParameters(handler.GetUsage()));
  ASSERT_TRUE(schema["properties"].contains("animated-sheet"));
  ASSERT_TRUE(schema["properties"].contains("animated-frame"));
  EXPECT_EQ(schema["properties"]["animated-frame"]["enum"],
            nlohmann::ordered_json({"0", "1", "2"}));

  for (const std::vector<std::string>& valid_args : {
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-sheet=0x5D"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-sheet=5D",
                                    "--animated-frame=2"},
           std::vector<std::string>{"--room=0x73", "--output=out.png",
                                    "--animated-frame=0"},
       }) {
    resources::ArgumentParser parser(valid_args);
    EXPECT_TRUE(handler.ValidateArgs(parser).ok());
  }

  for (const std::vector<std::string>& invalid_args : {
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-sheet"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-sheet=0x100"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-sheet=xyz"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-frame"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-frame=-1"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-frame=3"},
           std::vector<std::string>{"--room=0x53", "--output=out.png",
                                    "--animated-frame=abc"},
       }) {
    resources::ArgumentParser parser(invalid_args);
    EXPECT_FALSE(handler.ValidateArgs(parser).ok());
  }
}

class DungeonRenderCommandsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_sandbox_ = absl::GetFlag(FLAGS_sandbox);
    absl::SetFlag(&FLAGS_sandbox, false);
    previous_sandbox_root_ = RomSandboxManager::Instance().RootDirectory();
    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    directory_ = std::filesystem::temp_directory_path() /
                 ("yaze_render_safety_" + std::to_string(nonce));
    ASSERT_TRUE(std::filesystem::create_directories(directory_));
    RomSandboxManager::Instance().SetRootDirectory(directory_ / "sandboxes");

    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    source_ = directory_ / "source.sfc";
    std::ofstream out(source_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(rom_.data()),
              static_cast<std::streamsize>(rom_.size()));
    out.close();
    ASSERT_TRUE(out.good());
    rom_.set_filename(source_.string());
    original_bytes_ = ReadBytes(source_);
  }

  void TearDown() override {
    for (const auto& sandbox : RomSandboxManager::Instance().ListSandboxes()) {
      if (sandbox.directory.parent_path() == directory_ / "sandboxes") {
        RomSandboxManager::Instance().RemoveSandbox(sandbox.id).IgnoreError();
      }
    }
    RomSandboxManager::Instance().SetRootDirectory(previous_sandbox_root_);
    absl::SetFlag(&FLAGS_sandbox, previous_sandbox_);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  static std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  void ExpectRejectedAlias(const std::filesystem::path& output) {
    handlers::DungeonRenderCommandHandler handler;
    std::string formatted;
    const auto status = handler.Run({"--room=0", "--output", output.string()},
                                    &rom_, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_NE(status.message().find("aliases the active ROM"),
              absl::string_view::npos)
        << status;
    EXPECT_EQ(ReadBytes(source_), original_bytes_);
    EXPECT_EQ(ReadBytes(output), original_bytes_);
    EXPECT_EQ(rom_.vector(), original_bytes_);
  }

  void ExpectSymlinkParentAliasRejected(bool alias_is_source) {
    const auto logical = directory_ / "logical";
    const auto child = directory_ / "child";
    ASSERT_TRUE(std::filesystem::create_directory(logical));
    ASSERT_TRUE(std::filesystem::create_directory(child));
    auto decoy = logical / "source.sfc";
#ifdef _WIN32
    // Win32 normalizes '..' before following the directory symlink. Put the
    // active ROM at that native destination and the decoy at the target's
    // parent; both platforms must still reject an alias of the active ROM.
    ASSERT_TRUE(std::filesystem::copy_file(source_, decoy));
    std::swap(source_, decoy);
    rom_.set_filename(source_.string());
#endif
    const std::string sentinel = "decoy file must survive";
    {
      std::ofstream out(decoy, std::ios::binary);
      out << sentinel;
      ASSERT_TRUE(out.good());
    }
    std::error_code error;
    std::filesystem::create_directory_symlink(child, logical / "link", error);
    if (error) {
      GTEST_SKIP() << "Filesystem cannot create directory symlink: "
                   << error.message();
    }
    const auto alias = logical / "link" / ".." / "source.sfc";
    // Pin the native filesystem identity before exercising command safety.
    ASSERT_TRUE(std::filesystem::equivalent(alias, source_));
#ifdef _WIN32
    ASSERT_EQ(alias.lexically_normal(), source_);
#else
    // POSIX follows the link first, so premature lexical cleanup reaches the
    // distinct decoy instead of the active ROM.
    ASSERT_EQ(alias.lexically_normal(), decoy);
#endif
    ASSERT_FALSE(std::filesystem::equivalent(source_, decoy));
    ASSERT_EQ(ReadBytes(alias), original_bytes_);
    if (alias_is_source) {
      ASSERT_TRUE(rom_.LoadFromFile(alias.string()).ok());
      EXPECT_EQ(rom_.vector(), original_bytes_);
      ExpectRejectedAlias(source_);
    } else {
      ExpectRejectedAlias(alias);
    }
    EXPECT_EQ(ReadBytes(source_), original_bytes_);
    EXPECT_EQ(ReadBytes(alias), original_bytes_);
    EXPECT_EQ(ReadBytes(decoy),
              (std::vector<uint8_t>(sentinel.begin(), sentinel.end())));
    EXPECT_EQ(rom_.vector(), original_bytes_);
  }

  std::filesystem::path directory_;
  std::filesystem::path source_;
  std::filesystem::path previous_sandbox_root_;
  bool previous_sandbox_ = false;
  Rom rom_;
  std::vector<uint8_t> original_bytes_;
};

TEST_F(DungeonRenderCommandsTest,
       ProjectGraphicsLayoutRejectsStaleRomIdentity) {
  project::YazeProject project;
  project.rom_metadata.expected_hash = std::string(40, '0');
  handlers::DungeonRenderCommandHandler handler;
  handler.SetProjectContext(&project);
  resources::ArgumentParser parser(
      {"--room=0", "--output", (directory_ / "room.png").string()});
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  const auto status = handler.Execute(&rom_, parser, formatter);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(status.message().find("expected ROM identity"),
            absl::string_view::npos)
      << status;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "room.png"));
  EXPECT_EQ(rom_.vector(), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ProjectGraphicsLayoutRejectsConflictingRole) {
  project::YazeProject project;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(test::ExpandedGfxSheetTestManifest(rom_))
                  .ok());
  // The fixture declares development; a compiled project must not borrow it.
  project.rom_metadata.role = project::RomRole::kPatched;
  handlers::DungeonRenderCommandHandler handler;
  handler.SetProjectContext(&project);
  resources::ArgumentParser parser(
      {"--room=0", "--output", (directory_ / "room.png").string()});
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  const auto status = handler.Execute(&rom_, parser, formatter);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(status.message().find("role conflicts"), absl::string_view::npos)
      << status;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "room.png"));
  EXPECT_EQ(rom_.vector(), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest,
       ProjectGraphicsLayoutValidatesExpandedSheetBeforeRendering) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(0x200000);
  test::CorruptExpandedDfStream(fixture,
                                test::ExpandedDfStreamFailure::kMalformedCopy);
  ASSERT_TRUE(rom_.LoadFromData(fixture.bytes).ok());
  project::YazeProject project;
  std::string manifest = test::ExpandedGfxSheetTestManifest(rom_);
  manifest.replace(manifest.find("development"),
                   std::string("development").size(), "compiled");
  ASSERT_TRUE(project.hack_manifest.LoadFromString(manifest).ok());
  project.rom_metadata.role = project::RomRole::kPatched;
  project.rom_metadata.expected_hash =
      util::ComputeSha1Hex(rom_.data(), rom_.size());
  handlers::DungeonRenderCommandHandler handler;
  handler.SetProjectContext(&project);
  resources::ArgumentParser parser(
      {"--room=0", "--output", (directory_ / "room.png").string()});
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  const auto status = handler.Execute(&rom_, parser, formatter);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_NE(status.message().find("Graphics sheet 0xDF"),
            absl::string_view::npos)
      << status;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "room.png"));
  EXPECT_EQ(rom_.vector(), fixture.bytes);
  EXPECT_FALSE(rom_.dirty());
}

// An authoring project, its saved ROM and the receipt of a completed build
// whose output is the loaded ROM.
class DungeonRenderCompiledBuildTest : public DungeonRenderCommandsTest {
 protected:
  void SetUp() override {
    DungeonRenderCommandsTest::SetUp();
    root_ = std::filesystem::canonical(directory_);
    output_bytes_ = rom_.vector();
    output_bytes_[0x7FD9] = 1;  // US graphics tables.
    base_bytes_ = output_bytes_;
    base_bytes_[0x100] ^= 0xFF;
    ASSERT_TRUE(project_.Create("authoring", Text(root_)).ok());
    project_.rom_filename = Text(root_ / "authoring.sfc");
    target_ = root_ / "authoring" / "code" / "Roms" / "oos168x.sfc";
    project_.build_target = Text(target_);
    project_.rom_metadata.expected_hash =
        util::ComputeSha1Hex(base_bytes_.data(), base_bytes_.size());
    ASSERT_TRUE(project_.Save().ok());
    std::filesystem::create_directories(target_.parent_path());
    Write(root_ / "authoring.sfc", base_bytes_);
    Write(target_, output_bytes_);
    receipt_ = target_.parent_path() / "oos168x.build.json";
    const nlohmann::json receipt = {
        {"schema_version", 1},
        {"state", "completed"},
        {"root", Text(root_ / "authoring" / "code")},
        {"base_rom", Row(root_ / "authoring.sfc", base_bytes_)},
        {"artifacts", {{"output_rom", Row(target_, output_bytes_)}}},
        {"finish",
         {{"exit_code", 0}, {"required_gaps", nlohmann::json::array()}}}};
    const auto text = receipt.dump();
    Write(receipt_, std::vector<uint8_t>(text.begin(), text.end()));
    ASSERT_TRUE(rom_.LoadFromData(output_bytes_).ok());
    rom_.set_filename(target_.string());
    png_ = root_ / "room.png";
  }

  static std::string Text(const std::filesystem::path& path) {
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
  }

  static void Write(const std::filesystem::path& path,
                    const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  }

  static nlohmann::json Row(const std::filesystem::path& path,
                            const std::vector<uint8_t>& bytes) {
    return {{"path", Text(path)},
            {"sha256",
             core::ComputeSourceArtifactSha256(std::string_view(
                 reinterpret_cast<const char*>(bytes.data()), bytes.size()))},
            {"size", bytes.size()}};
  }

  std::vector<std::string> Args(bool with_receipt = true) const {
    std::vector<std::string> args{"--room=0", "--output", png_.string(),
                                  "--project-context=" + project_.filepath};
    if (with_receipt) {
      args.push_back("--compiled-build-receipt=" + receipt_.string());
    }
    return args;
  }

  void ExpectNothingWritten() {
    EXPECT_FALSE(std::filesystem::exists(png_));
    EXPECT_EQ(rom_.vector(), output_bytes_);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(ReadBytes(root_ / "authoring.sfc"), base_bytes_);
  }

  std::filesystem::path root_, target_, receipt_, png_;
  std::vector<uint8_t> base_bytes_, output_bytes_;
  project::YazeProject project_;
};

TEST_F(DungeonRenderCompiledBuildTest,
       ReceiptAdmitsTheCompiledOutputUnderAuthoringIdentity) {
  handlers::DungeonRenderCommandHandler handler;
  std::string formatted;
  const auto refused = handler.Run(Args(false), &rom_, &formatted);
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_NE(refused.message().find("expected ROM identity"),
            absl::string_view::npos)
      << refused;
  ExpectNothingWritten();

  const auto status = handler.Run(Args(), &rom_, &formatted);
  EXPECT_EQ(status.message().find("expected ROM identity"),
            absl::string_view::npos)
      << status;
  EXPECT_EQ(status.message().find("receipt"), absl::string_view::npos)
      << status;
  if (status.ok()) {
    EXPECT_NE(formatted.find("\"graphics_pixels\": \"compiled_rom\""),
              std::string::npos)
        << formatted;
    EXPECT_TRUE(std::filesystem::exists(png_));
  }
  EXPECT_EQ(rom_.vector(), output_bytes_);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(ReadBytes(target_), output_bytes_);
  EXPECT_EQ(ReadBytes(root_ / "authoring.sfc"), base_bytes_);
}

TEST_F(DungeonRenderCompiledBuildTest,
       MissingObjectDirectoryStopsAuthoredExport) {
  project_.custom_objects_folder = Text(root_ / "missing-objects");
  project_.custom_object_files[0x31] = {"track.bin"};
  ASSERT_TRUE(project_.Save().ok());
  handlers::DungeonRenderCommandHandler handler;
  std::string formatted;
  auto args = Args();
  args.push_back("--authored-placements");
  const auto status = handler.Run(args, &rom_, &formatted);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_NE(status.message().find("custom_objects_folder"),
            absl::string_view::npos)
      << status;
  ExpectNothingWritten();
}

TEST_F(DungeonRenderCompiledBuildTest, ProtectsMappedObjectHardlink) {
  const auto folder = root_ / "objects";
  std::filesystem::create_directories(folder);
  const auto input = folder / "track.bin";
  const std::vector<uint8_t> original{1, 128, 1, 0, 0, 0};
  Write(input, original);
  project_.custom_objects_folder = Text(folder);
  project_.custom_object_files[0x31] = {"track.bin"};
  ASSERT_TRUE(project_.Save().ok());
  const auto alias = root_ / "object-alias.png";
  std::error_code ec;
  std::filesystem::create_hard_link(input, alias, ec);
  if (ec)
    GTEST_SKIP() << ec.message();
  auto args = Args();
  args[2] = Text(alias);
  handlers::DungeonRenderCommandHandler handler;
  std::string formatted;
  const auto status = handler.Run(args, &rom_, &formatted);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("aliases"), absl::string_view::npos)
      << status;
  EXPECT_EQ(ReadBytes(input), original);
  ExpectNothingWritten();
}

TEST_F(DungeonRenderCompiledBuildTest, AuthoredPlacementsRequireBoundSymbols) {
  handlers::DungeonRenderCommandHandler handler;
  auto args = Args(false);
  args.push_back("--authored-placements");
  EXPECT_FALSE(handler.ValidateArgs(resources::ArgumentParser(args)).ok());
  args = Args();
  args.push_back("--authored-placements");
  ASSERT_TRUE(handler.ValidateArgs(resources::ArgumentParser(args)).ok());
  std::string formatted;
  EXPECT_FALSE(handler.Run(args, &rom_, &formatted).ok());
  ExpectNothingWritten();
}

TEST_F(DungeonRenderCommandsTest, AuthoredPlacementControlRooms) {
  const char* cart = std::getenv("YAZE_PLACEMENT_ROM");
  const char* context = std::getenv("YAZE_PLACEMENT_PROJECT");
  const char* receipt = std::getenv("YAZE_PLACEMENT_RECEIPT");
  if (!cart && !context && !receipt)
    GTEST_SKIP() << "Provide a matched placement ROM, project and receipt";
  ASSERT_TRUE(cart && context && receipt);
  ASSERT_TRUE(rom_.LoadFromFile(cart).ok());
  const auto original = rom_.vector();
  struct Expected {
    int room, count, stamps;
  };
  for (const auto& c : {Expected{0x03b, 2, 28},
                        {0x04a, 2, 24},
                        {0x04b, 5, 64},
                        {0x05b, 5, 126},
                        {0x14d, 12, 467},
                        {0x04c, 0, 0}}) {
    SCOPED_TRACE(c.room);
    std::vector<uint8_t> control;
    for (bool enabled : {false, true}) {
      const auto output =
          directory_ /
          absl::StrFormat("%03X-%d.png", c.room, static_cast<int>(enabled));
      std::vector<std::string> args{
          absl::StrFormat("--room=0x%03X", c.room),
          "--output=" + output.string(), "--overlays=collision",
          std::string("--project-context=") + context,
          std::string("--compiled-build-receipt=") + receipt};
      if (c.room == 0x04b)
        args.push_back("--graphics-entrance=0x26");
      if (enabled)
        args.push_back("--authored-placements");
      handlers::DungeonRenderCommandHandler handler;
      std::string formatted;
      const auto status = handler.Run(args, &rom_, &formatted);
      ASSERT_TRUE(status.ok()) << status;
      EXPECT_EQ(rom_.vector(), original);
      ASSERT_TRUE(std::filesystem::exists(output));
      const auto pixels = ReadBytes(output);
      ASSERT_FALSE(pixels.empty());
      if (!enabled) {
        control = pixels;
        EXPECT_EQ(formatted.find("authored_placements"), std::string::npos);
        continue;
      }
      EXPECT_EQ(control == pixels, c.count == 0);
      const auto result = nlohmann::json::parse(formatted);
      if (c.room == 0x04b || c.room == 0x14d) {
        const bool grotto = c.room == 0x04b;
        EXPECT_EQ(result.at("main_blockset"), grotto ? "0x07" : "0x03");
        const auto& slots = result.at("slots");
        ASSERT_GT(slots.size(), 6u);
        EXPECT_EQ(slots.at(5).at("sheet"), grotto ? "0x24" : "0x23");
        EXPECT_EQ(slots.at(6).at("sheet"), grotto ? "0x19" : "0x1C");
      }
      const auto& rows = result.at("authored_placements").at("records");
      ASSERT_EQ(rows.size(), static_cast<size_t>(c.count));
      int stamps = 0;
      for (int i = 0; i < c.count; ++i) {
        EXPECT_EQ(rows.at(i).at("ordinal"), i);
        const auto& cells = rows.at(i).at("upper_stamps");
        stamps += static_cast<int>(cells.size());
        if (c.room == 0x14d && (i == 1 || i == 2)) {
          ASSERT_EQ(cells.size(), 96u);
          for (const auto& cell : cells)
            EXPECT_EQ(cell.at("value"), "0x00");
        }
      }
      EXPECT_EQ(stamps, c.stamps);
      const auto& extra = result.at("authored_placements")
                              .at("upper_stamps_without_authored_art");
      if (c.room == 0x04b) {
        ASSERT_EQ(extra.size(), 2u);
        EXPECT_EQ(extra[0].at("x"), 19);
        EXPECT_EQ(extra[1].at("x"), 22);
        for (const auto& cell : extra) {
          EXPECT_EQ(cell.at("y"), 15);
          EXPECT_EQ(cell.at("value"), "0x27");
        }
      } else if (c.room == 0x14d) {
        EXPECT_EQ(extra.size(), 72u);
        for (const auto& cell : extra)
          EXPECT_EQ(cell.at("value"), "0x00");
      } else if (c.room == 0x04c || c.room == 0x04a) {
        EXPECT_TRUE(extra.empty());
      }
    }
  }
}

TEST_F(DungeonRenderCompiledBuildTest, KeepsAllBuildInputsReadOnly) {
  handlers::DungeonRenderCommandHandler handler;
  for (const auto& input : {std::filesystem::path(project_.filepath),
                            root_ / "authoring.sfc", receipt_}) {
    SCOPED_TRACE(input.string());
    const auto original = ReadBytes(input);
    auto args = Args();
    args[2] = input.string();
    std::string formatted;
    const auto status = handler.Run(args, &rom_, &formatted);
    EXPECT_FALSE(status.ok());
    EXPECT_NE(status.message().find("aliases"), absl::string_view::npos)
        << status;
    EXPECT_EQ(ReadBytes(input), original);
    ExpectNothingWritten();
  }
}

TEST_F(DungeonRenderCompiledBuildTest, ReceiptRefusesOtherBytesAndStaleOutput) {
  handlers::DungeonRenderCommandHandler handler;
  std::string formatted;
  Rom other;
  ASSERT_TRUE(other.LoadFromData(base_bytes_).ok());
  const auto wrong_rom = handler.Run(Args(), &other, &formatted);
  EXPECT_TRUE(absl::IsFailedPrecondition(wrong_rom)) << wrong_rom;
  EXPECT_NE(wrong_rom.message().find("not the receipt's output"),
            absl::string_view::npos)
      << wrong_rom;
  EXPECT_FALSE(std::filesystem::exists(png_));

  auto stale = output_bytes_;
  stale[0x200] ^= 1;
  Write(target_, stale);
  const auto changed = handler.Run(Args(), &rom_, &formatted);
  EXPECT_TRUE(absl::IsFailedPrecondition(changed)) << changed;
  EXPECT_NE(changed.message().find("changed since the build"),
            absl::string_view::npos)
      << changed;
  ExpectNothingWritten();
}

TEST_F(DungeonRenderCompiledBuildTest,
       ReceiptFollowsACartridgeMovedAfterBuild) {
  // The Build output was moved out of the target (row 593): the loaded copy
  // holds the receipt's bytes, so the receipt still binds it.
  std::filesystem::remove(target_);
  const auto moved = root_ / "review" / "cart.sfc";
  std::filesystem::create_directories(moved.parent_path());
  Write(moved, output_bytes_);
  rom_.set_filename(moved.string());
  handlers::DungeonRenderCommandHandler handler;
  std::string formatted;
  const auto status = handler.Run(Args(), &rom_, &formatted);
  EXPECT_EQ(status.message().find("receipt"), absl::string_view::npos)
      << status;
  if (status.ok()) {
    EXPECT_NE(formatted.find("\"graphics_pixels\": \"compiled_rom\""),
              std::string::npos)
        << formatted;
  }
  EXPECT_EQ(rom_.vector(), output_bytes_);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(ReadBytes(moved), output_bytes_);
  EXPECT_EQ(ReadBytes(root_ / "authoring.sfc"), base_bytes_);
}

// Use the same authored base and distinct compiled output for every reader.
// The synthetic image need not contain a decodable overworld to exercise the
// receipt checks and output protections before rendering begins.
TEST_F(DungeonRenderCompiledBuildTest, OverworldReceiptChecksBeforeExport) {
  handlers::OverworldRenderCommandHandler render;
  handlers::OverworldTile16CatalogCommandHandler catalog;
  const auto receipt_bytes = ReadBytes(receipt_);
  const auto descriptor_bytes = ReadBytes(project_.filepath);
  Rom other;
  ASSERT_TRUE(other.LoadFromData(base_bytes_).ok());
  const auto check_reader = [&](auto& handler, bool image) {
    SCOPED_TRACE(handler.GetName());
    EXPECT_NE(handler.GetUsage().find("--compiled-build-receipt"),
              std::string::npos);
    std::string formatted;
    const std::string output = image ? "--out=" : "--out-json=";
    const std::vector<std::string> args{
        image ? "--screen=0" : "--map=0",
        "--project-context=" + project_.filepath,
        "--compiled-build-receipt=" + receipt_.string(),
        output + png_.string()};
    // Calling Execute directly must not turn a compiled request into an
    // ordinary editable render by skipping the receipt verifier.
    resources::ArgumentParser parser(args);
    resources::OutputFormatter formatter(
        resources::OutputFormatter::Format::kJson);
    EXPECT_TRUE(
        absl::IsFailedPrecondition(handler.Execute(&rom_, parser, formatter)));
    const auto mismatch = handler.Run(args, &other, &formatted);
    EXPECT_TRUE(absl::IsFailedPrecondition(mismatch)) << mismatch;
    EXPECT_NE(mismatch.message().find("not the receipt's output"),
              absl::string_view::npos)
        << mismatch;
    for (const auto* flag :
         {"--write", "--write=true", "--sandbox", "--sandbox=true",
          "--graphics-preview=on", "--graphics-preview=unbound.json",
          "--source-root=."}) {
      SCOPED_TRACE(flag);
      auto unsafe = args;
      unsafe.emplace_back(flag);
      const auto status = handler.Run(unsafe, &rom_, &formatted);
      EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
      EXPECT_NE(status.message().find("compiled-build-receipt"),
                absl::string_view::npos)
          << status;
    }
    for (const auto& path : {receipt_, root_ / "authoring.sfc",
                             std::filesystem::path(project_.filepath)}) {
      SCOPED_TRACE(path.string());
      auto alias = args;
      alias.back() = output + path.string();
      const auto status = handler.Run(alias, &rom_, &formatted);
      EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
      EXPECT_NE(status.message().find("aliases"), absl::string_view::npos)
          << status;
    }
    ExpectNothingWritten();
    EXPECT_EQ(ReadBytes(target_), output_bytes_);
    EXPECT_EQ(ReadBytes(receipt_), receipt_bytes);
    EXPECT_EQ(ReadBytes(project_.filepath), descriptor_bytes);
  };
  check_reader(render, true);
  check_reader(catalog, false);
  std::string formatted;
  const auto collision =
      catalog.Run({"--map=0", "--project-context=" + project_.filepath,
                   "--compiled-build-receipt=" + receipt_.string(),
                   "--out-png=" + png_.string(), "--out-json=" + png_.string()},
                  &rom_, &formatted);
  EXPECT_TRUE(absl::IsInvalidArgument(collision)) << collision;
  EXPECT_NE(collision.message().find("different files"),
            absl::string_view::npos);
  ExpectNothingWritten();
}

TEST_F(DungeonRenderCompiledBuildTest, ReceiptIsReadOnlyAndRenderOnly) {
  std::string formatted;
  handlers::DungeonSetDoorTypeCommandHandler door;
  const auto mutating =
      door.Run({"--room=0", "--door-type=0", "--write",
                "--project-context=" + project_.filepath,
                "--compiled-build-receipt=" + receipt_.string()},
               &rom_, &formatted);
  EXPECT_TRUE(absl::IsInvalidArgument(mutating)) << mutating;
  EXPECT_NE(mutating.message().find("does not accept"), absl::string_view::npos)
      << mutating;

  handlers::DungeonRenderCommandHandler handler;
  const std::string receipt = "--compiled-build-receipt=" + receipt_.string();
  for (const auto& args : std::vector<std::vector<std::string>>{
           {"--room=0", "--output", png_.string(), receipt},
           {"--room=0", "--output", png_.string(),
            "--project-context=" + project_.filepath,
            "--compiled-build-receipt="},
           {"--room=0", "--output", png_.string(),
            "--project-context=" + project_.filepath, receipt, "--sandbox"},
           {"--room=0", "--output", png_.string(),
            "--project-context=" + project_.filepath, receipt, "--write"},
           {"--room=0", "--output", png_.string(),
            "--project-context=" + project_.filepath, receipt,
            "--object-plan=plan.json"}}) {
    SCOPED_TRACE(args.back());
    const auto status = handler.Run(args, &rom_, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  }
  ExpectNothingWritten();
  EXPECT_EQ(ReadBytes(target_), output_bytes_);
}

TEST_F(DungeonRenderCommandsTest, RejectsDirectAndNormalizedRomOutputAliases) {
  ExpectRejectedAlias(source_);
  ASSERT_TRUE(std::filesystem::create_directory(directory_ / "nested"));
  ExpectRejectedAlias(directory_ / "nested" / ".." / "source.sfc");
}

TEST_F(DungeonRenderCommandsTest, RejectsSymlinkRomOutputAlias) {
  const auto alias = directory_ / "symlink.png";
  std::error_code error;
  std::filesystem::create_symlink(source_, alias, error);
  if (error) {
    GTEST_SKIP() << "Filesystem cannot create test symlink: "
                 << error.message();
  }
  ExpectRejectedAlias(alias);
}

TEST_F(DungeonRenderCommandsTest, ResolvesSourceSymlinkBeforeParentTraversal) {
  ExpectSymlinkParentAliasRejected(/*alias_is_source=*/true);
}

TEST_F(DungeonRenderCommandsTest, ResolvesOutputSymlinkBeforeParentTraversal) {
  ExpectSymlinkParentAliasRejected(/*alias_is_source=*/false);
}

TEST_F(DungeonRenderCommandsTest, RejectsHardlinkRomOutputAlias) {
  const auto alias = directory_ / "hardlink.png";
  std::error_code error;
  std::filesystem::create_hard_link(source_, alias, error);
  if (error) {
    GTEST_SKIP() << "Filesystem cannot create test hardlink: "
                 << error.message();
  }
  ExpectRejectedAlias(alias);
}

TEST_F(DungeonRenderCommandsTest, DirectExecuteAlsoProtectsRomIdentity) {
  handlers::DungeonRenderCommandHandler handler;
  resources::ArgumentParser parser({"--room=0", "--output", source_.string()});
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  const auto status = handler.Execute(&rom_, parser, formatter);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, SandboxCannotOverwriteOriginalSourceRom) {
  handlers::DungeonRenderCommandHandler handler;
  std::string formatted;
  const auto status =
      handler.Run({"--room=0", "--output", source_.string(), "--sandbox"},
                  &rom_, &formatted);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_NE(status.message().find("aliases the sandbox source ROM"),
            absl::string_view::npos)
      << status;
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
  EXPECT_EQ(rom_.vector(), original_bytes_);
  const auto sandbox = RomSandboxManager::Instance().ActiveSandbox();
  ASSERT_TRUE(sandbox.ok()) << sandbox.status();
  EXPECT_EQ(ReadBytes(sandbox->rom_path), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, MalformedScaleDoesNotTouchExistingOutput) {
  const auto output = directory_ / "output.png";
  const std::string sentinel = "existing image must survive";
  {
    std::ofstream out(output, std::ios::binary);
    out << sentinel;
  }
  handlers::DungeonRenderCommandHandler handler;
  for (const char* scale : {"nan", "inf", "1junk", "0", "8.1"}) {
    SCOPED_TRACE(scale);
    std::string formatted;
    const auto status =
        handler.Run({"--room=0", "--output", output.string(), "--scale", scale},
                    nullptr, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(ReadBytes(output),
              (std::vector<uint8_t>(sentinel.begin(), sentinel.end())));
  }
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST(DungeonRenderEntranceTest, AcceptsOptionalRegularHexEntranceIds) {
  handlers::DungeonRenderCommandHandler handler;
  resources::ArgumentParser defaults({"--room=0", "--output=room.png"});
  EXPECT_TRUE(handler.ValidateArgs(defaults).ok());
  for (const char* value : {"0", "79", "0x79", "84", "0x84"}) {
    SCOPED_TRACE(value);
    resources::ArgumentParser parser(
        {"--room=0", "--output=room.png", "--entrance", value});
    EXPECT_TRUE(handler.ValidateArgs(parser).ok());
  }
}

TEST(DungeonRenderEntranceTest, InheritedGraphicsEntranceIsDiscoverable) {
  handlers::DungeonRenderCommandHandler handler;
  const auto schema =
      UsageParametersToJsonSchema(ParseUsageParameters(handler.GetUsage()));
  ASSERT_TRUE(schema["properties"].contains("graphics-entrance"));
  EXPECT_EQ(schema["properties"]["graphics-entrance"]["type"], "string");
  const auto descriptor = handler.Describe();
  const auto entry =
      std::find_if(descriptor.entries.begin(), descriptor.entries.end(),
                   [](const auto& candidate) {
                     return candidate.name == "graphics-entrance";
                   });
  ASSERT_NE(entry, descriptor.entries.end());
  EXPECT_NE(entry->description.find("mutually exclusive"), std::string::npos);
  for (const char* id : {"0", "29", "0x29", "84"}) {
    resources::ArgumentParser parser(
        {"--room=0x95", "--output=room.png", "--graphics-entrance", id});
    EXPECT_TRUE(handler.ValidateArgs(parser).ok());
  }
}

TEST_F(DungeonRenderCommandsTest,
       InvalidGraphicsEntrancePreservesExistingOutput) {
  const auto output = directory_ / "output.png";
  const std::string sentinel = "existing image must survive";
  {
    std::ofstream out(output);
    out << sentinel;
  }
  handlers::DungeonRenderCommandHandler handler;
  for (const char* id : {"", "nope", "0x29junk", "-1", "0x100000000", "100"}) {
    SCOPED_TRACE(id);
    std::string formatted;
    const auto status = handler.Run(
        {"--room=0x95", "--output", output.string(), "--graphics-entrance", id},
        nullptr, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status) || absl::IsOutOfRange(status))
        << status;
  }
  for (const char* id : {"85", "FF"}) {
    SCOPED_TRACE(id);
    std::string formatted;
    const auto status = handler.Run(
        {"--room=0x95", "--output", output.string(), "--graphics-entrance", id},
        &rom_, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status) || absl::IsOutOfRange(status))
        << status;
  }
  for (const std::vector<std::string>& context :
       {std::vector<std::string>{"--graphics-entrance"},
        std::vector<std::string>{"--entrance=29", "--graphics-entrance=29"}}) {
    std::vector<std::string> args = {"--room=0x95", "--output",
                                     output.string()};
    args.insert(args.end(), context.begin(), context.end());
    std::string formatted;
    EXPECT_TRUE(
        absl::IsInvalidArgument(handler.Run(args, nullptr, &formatted)));
  }
  EXPECT_EQ(ReadBytes(output),
            (std::vector<uint8_t>(sentinel.begin(), sentinel.end())));
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ServiceRejectsBothEntranceContexts) {
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  app::service::RenderRequest request;
  request.entrance_id = 0;
  request.graphics_entrance_id = 0;
  const auto result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("mutually exclusive"),
            absl::string_view::npos);
  EXPECT_EQ(rom_.vector(), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest,
       OriginalRoomsReadV2EntrancesWithoutEnablingSplitTableWrites) {
  auto bytes = rom_.vector();
  yaze::test::InstallExpandedEntranceLoader(bytes);
  constexpr uint8_t descriptor[] = {'O',  'O',  'S',  'R', 2,    0,    0x50, 1,
                                    0xBC, 0xEA, 9,    0,   0xA0, 0xFE, 0x0F, 0,
                                    0xFF, 0,    0x40, 1,   0,    0xFE, 0x22, 0,
                                    0,    0xEC, 9,    0,   0xF0, 0xFE, 0x0F, 0};
  std::copy(std::begin(descriptor), std::end(descriptor),
            bytes.begin() + zelda3::kExpandedRoomMetadataPc);
  ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
  const auto read = zelda3::ResolveEntranceLayout(
      bytes, zelda3::EntranceLayoutAccess::kInspect);
  ASSERT_TRUE(read.ok()) << read.status();
  EXPECT_EQ(zelda3::ActiveRegularEntranceCount(*read), 255);
  EXPECT_FALSE(zelda3::ResolveEntranceLayout(bytes).ok());
  EXPECT_FALSE(zelda3::RegularDungeonEntranceWriteRanges(rom_, 0xFE).ok());
  EXPECT_TRUE(zelda3::UsesExpandedEntranceTables(rom_));
  const auto target = zelda3::ReadDungeonEntranceTarget(rom_, 0xFE);
  ASSERT_TRUE(target.has_value());
  EXPECT_TRUE(target->expanded);
  ASSERT_TRUE(
      rom_.WriteByte(read->address(zelda3::EntranceField::kBlockset, 0xFE),
                     0xFF)
          .ok());
  const zelda3::RoomEntrance entrance(&rom_, 0xFE, false);
  ASSERT_TRUE(entrance.load_status().ok()) << entrance.load_status();
  EXPECT_EQ(entrance.blockset_, 0xFF);

  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  app::service::RenderRequest request;
  request.room_id = 0x64;
  request.graphics_entrance_id = 0xFE;
  const auto before = rom_.vector();
  auto result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsOutOfRange(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("main blockset"),
            absl::string_view::npos);
  // Expanded rooms are now inspected, but this fixture never staged 0x140
  // (null header slot), so the render fails clearly instead of drawing blank.
  request.room_id = 0x140;
  result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsFailedPrecondition(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("not staged"),
            absl::string_view::npos)
      << result.status();
  EXPECT_EQ(rom_.vector(), before);
  ASSERT_TRUE(rom_.WriteByte(zelda3::kExpandedRoomMetadataPc + 0x14, 1).ok());
  EXPECT_FALSE(zelda3::ResolveEntranceLayout(
                   rom_.vector(), zelda3::EntranceLayoutAccess::kInspect)
                   .ok());
}

TEST_F(DungeonRenderCommandsTest, ServiceChecksInheritedEntranceRange) {
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  for (int id : {-1, zelda3::kNumRegularDungeonEntrances, 0xFF}) {
    app::service::RenderRequest request;
    request.graphics_entrance_id = id;
    EXPECT_TRUE(
        absl::IsOutOfRange(service.RenderDungeonRoom(request).status()));
  }
  EXPECT_EQ(rom_.vector(), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest,
       InheritedEntranceStillValidatesActualBlocksetOnAnotherRoom) {
  const auto layout = zelda3::ResolveEntranceLayout(rom_.vector());
  ASSERT_TRUE(layout.ok()) << layout.status();
  ASSERT_TRUE(
      rom_.WriteByte(layout->address(zelda3::EntranceField::kBlockset, 0), 0xFF)
          .ok());
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  app::service::RenderRequest request;
  request.room_id = 1;  // Entrance0 actually leads into room0.
  request.graphics_entrance_id = 0;
  const auto before = rom_.vector();
  const auto result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsOutOfRange(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("main blockset"),
            absl::string_view::npos);
  EXPECT_EQ(rom_.vector(), before);
}

TEST_F(DungeonRenderCommandsTest,
       InheritedEntranceRejectsMalformedExpandedLoader) {
  ASSERT_TRUE(rom_.WriteByte(0x7F000, 0).ok());
  ASSERT_TRUE(rom_.WriteByte(0x7F001, 1).ok());
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  app::service::RenderRequest request;
  request.graphics_entrance_id = 0;
  const auto before = rom_.vector();
  const auto result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsFailedPrecondition(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("expanded dungeon entrance layout"),
            absl::string_view::npos);
  EXPECT_EQ(rom_.vector(), before);
}

TEST_F(DungeonRenderCommandsTest,
       InvalidEntranceWithValidScalePreservesExistingOutput) {
  const auto output = directory_ / "output.png";
  const std::string sentinel = "existing image must survive";
  {
    std::ofstream out(output, std::ios::binary);
    out << sentinel;
    ASSERT_TRUE(out.good());
  }
  handlers::DungeonRenderCommandHandler handler;
  for (const char* value :
       {"", "nope", "0x79junk", "-1", "0x100000000", "0x100"}) {
    SCOPED_TRACE(value);
    std::string formatted;
    const auto status = handler.Run({"--room=0", "--output", output.string(),
                                     "--scale=1", "--entrance", value},
                                    nullptr, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status) || absl::IsOutOfRange(status))
        << status;
    EXPECT_EQ(ReadBytes(output),
              (std::vector<uint8_t>(sentinel.begin(), sentinel.end())));
  }
  for (const char* value : {"85", "0xFF"}) {
    SCOPED_TRACE(value);
    std::string formatted;
    const auto status = handler.Run({"--room=0", "--output", output.string(),
                                     "--scale=1", "--entrance", value},
                                    &rom_, &formatted);
    EXPECT_TRUE(absl::IsInvalidArgument(status) || absl::IsOutOfRange(status))
        << status;
    EXPECT_EQ(ReadBytes(output),
              (std::vector<uint8_t>(sentinel.begin(), sentinel.end())));
  }
  std::string formatted;
  const auto missing =
      handler.Run({"--room=0", "--output", output.string(), "--entrance"},
                  nullptr, &formatted);
  EXPECT_TRUE(absl::IsInvalidArgument(missing)) << missing;
  EXPECT_EQ(ReadBytes(output),
            (std::vector<uint8_t>(sentinel.begin(), sentinel.end())));
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ServiceRejectsInvalidRegularEntranceIds) {
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  const auto before = rom_.vector();
  for (int entrance_id : {-1, zelda3::kNumRegularDungeonEntrances, 0xFF}) {
    SCOPED_TRACE(entrance_id);
    app::service::RenderRequest request;
    request.entrance_id = entrance_id;
    EXPECT_TRUE(
        absl::IsOutOfRange(service.RenderDungeonRoom(request).status()));
  }
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ServiceRejectsEntranceRoomMismatch) {
  const zelda3::RoomEntrance entrance(&rom_, 0, false);
  ASSERT_TRUE(entrance.load_status().ok()) << entrance.load_status();
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  const auto before = rom_.vector();
  app::service::RenderRequest request;
  request.room_id = entrance.room_ + 1;
  request.entrance_id = 0;
  const auto result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("leads to room"),
            absl::string_view::npos);
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ServiceRejectsInvalidEntranceMainBlockset) {
  const auto layout = zelda3::ResolveEntranceLayout(rom_.vector());
  ASSERT_TRUE(layout.ok()) << layout.status();
  ASSERT_TRUE(
      rom_.WriteByte(layout->address(zelda3::EntranceField::kBlockset, 0), 0xFF)
          .ok());
  const zelda3::RoomEntrance entrance(&rom_, 0, false);
  ASSERT_TRUE(entrance.load_status().ok()) << entrance.load_status();
  ASSERT_EQ(entrance.blockset_, 0xFF);
  zelda3::GameData game_data;
  app::service::RenderService service(&rom_, &game_data);
  const auto before = rom_.vector();
  app::service::RenderRequest request;
  request.room_id = entrance.room_;
  request.entrance_id = 0;
  const auto result = service.RenderDungeonRoom(request);
  EXPECT_TRUE(absl::IsOutOfRange(result.status())) << result.status();
  EXPECT_NE(result.status().message().find("main blockset"),
            absl::string_view::npos);
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, SharedPathGuardAllowsSeparateOutput) {
  const auto output = directory_ / "room.png";
  resources::CommandInvocationContext context;
  context.source_rom_path = source_;
  context.active_rom_path = source_;
  const auto resolved = resources::ResolveStableArtifactPath(output);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_TRUE(
      resources::RejectArtifactRomAliases("--output", *resolved, context).ok());
  EXPECT_FALSE(std::filesystem::exists(output));
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ObjectPlanPathsRequireValues) {
  handlers::DungeonRenderCommandHandler handler;
  for (const std::vector<std::string> extra :
       {std::vector<std::string>{"--object-plan"},
        {"--object-plan="},
        {"--manifest=layout.json"},
        {"--object-plan=plan.json", "--manifest"}}) {
    std::vector<std::string> args{"--room=0", "--output=room.png"};
    args.insert(args.end(), extra.begin(), extra.end());
    EXPECT_FALSE(handler.ValidateArgs(resources::ArgumentParser(args)).ok());
  }
  EXPECT_TRUE(
      handler
          .ValidateArgs(resources::ArgumentParser(
              {"--room=0", "--output=room.png", "--object-plan", "plan.json"}))
          .ok());
}

TEST_F(DungeonRenderCommandsTest, ObjectPlanRefusesMalformedJsonWithoutOutput) {
  const auto plan = directory_ / "bad.json";
  {
    std::ofstream stream(plan);
    stream << "{not-json";
  }
  handlers::DungeonRenderCommandHandler handler;
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  const auto status = handler.Execute(
      &rom_,
      resources::ArgumentParser({"--room=0", "--output",
                                 (directory_ / "room.png").string(),
                                 "--object-plan", plan.string()}),
      formatter);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "room.png"));
  EXPECT_EQ(rom_.vector(), original_bytes_);
  EXPECT_EQ(ReadBytes(source_), original_bytes_);
}

TEST_F(DungeonRenderCommandsTest, ObjectPlanCannotOverwriteItsInputOrRom) {
  const auto plan = directory_ / "plan.json";
  {
    std::ofstream stream(plan);
    stream << "{}";
  }
  const auto plan_bytes = ReadBytes(plan);
  for (const auto& output : {plan, source_}) {
    handlers::DungeonRenderCommandHandler handler;
    resources::OutputFormatter formatter(
        resources::OutputFormatter::Format::kJson);
    const auto status = handler.Execute(
        &rom_,
        resources::ArgumentParser({"--room=0", "--output", output.string(),
                                   "--object-plan", plan.string()}),
        formatter);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(ReadBytes(plan), plan_bytes);
    EXPECT_EQ(ReadBytes(source_), original_bytes_);
    EXPECT_EQ(rom_.vector(), original_bytes_);
  }
}

class DungeonRenderObjectPlanTest : public ::testing::Test {
 protected:
  static constexpr int kTable = 0x70000;
  static constexpr int kData = 0x60000;
  static constexpr int kOther = 0x60100;
  Rom rom_;
  std::vector<uint8_t> baseline_;

  static nlohmann::json Object(int id, int x, int y, int size = 0,
                               int list = 0) {
    return {{"id", id}, {"x", x}, {"y", y}, {"size", size}, {"list", list}};
  }

  static std::string Hash(const std::vector<uint8_t>& bytes) {
    return core::ComputeSourceArtifactSha256(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
  }

  void Long(int pc, uint32_t value) {
    for (int byte = 0; byte < 3; ++byte) {
      rom_.mutable_data()[pc + byte] = (value >> (byte * 8)) & 255;
    }
  }

  void SetUp() override {
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    Long(zelda3::kRoomObjectPointer, PcToSnes(kTable));
    Long(zelda3::kRoomHeaderPointer, PcToSnes(0x20000));
    rom_.mutable_data()[zelda3::kRoomHeaderPointerBank] =
        PcToSnes(0x21000) >> 16;
    for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
      Long(kTable + room * 3, PcToSnes(room == 0 ? kData : kOther));
      Long(zelda3::kDoorPointers + room * 3,
           PcToSnes(room == 0 ? kData + 14 : kOther + 8));
      rom_.mutable_data()[0x20000 + room * 2] = 0;
      rom_.mutable_data()[0x20001 + room * 2] = 0x90;
      const auto pot = PcToSnes(0xF000);
      rom_.mutable_data()[zelda3::kRoomItemsPointers + room * 2] = pot & 255;
      rom_.mutable_data()[zelda3::kRoomItemsPointers + room * 2 + 1] =
          (pot >> 8) & 255;
    }
    ASSERT_TRUE(rom_.WriteVector(0xF000, {0xFF, 0xFF}).ok());
    // Two stream objects in different stored lists plus an actual door.
    ASSERT_TRUE(rom_.WriteVector(
                        kData, {0x12, 0, 40, 12, 5, 0xFF, 0xFF, 20, 42, 0x63,
                                0xFF, 0xFF, 0xF0, 0xFF, 0x20, 0x38, 0xFF, 0xFF})
                    .ok());
    ASSERT_TRUE(rom_.WriteVector(kOther, {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                          0xFF, 0xFF, 0xFF})
                    .ok());
    rom_.set_dirty(false);
    rom_.set_filename("read-only-source.sfc");
    baseline_ = rom_.vector();
  }

  nlohmann::json Plan(nlohmann::json edits = nlohmann::json::array()) {
    const auto stream = zelda3::ReadDungeonObjectStream(rom_, 0);
    EXPECT_TRUE(stream.ok()) << stream.status();
    return {{"version", 1},
            {"room", 0},
            {"rom_sha256", Hash(rom_.vector())},
            {"object_stream_sha256",
             stream.ok() ? Hash(stream->encoded_stream) : ""},
            {"edits", std::move(edits)}};
  }

  void InstallCompiledObjectHook(uint32_t table_snes = PcToSnes(kTable)) {
    auto data = rom_.vector();
    data.resize(0x400000);
    ASSERT_TRUE(rom_.LoadFromData(data).ok());
    ASSERT_TRUE(rom_.WriteVector(0x8745, {0x22, 0x00, 0x80, 0x50, 0xEA, 0xEA,
                                          0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA})
                    .ok());
    ASSERT_TRUE(
        rom_.WriteVector(0x280000,
                         {0xAF, 0xA0, 0x00, 0x7E, 0xC9, 0x25, 0x00, 0xF0, 0x12,
                          0xC9, 0x37, 0x00, 0xF0, 0x35, 0xBF, 0x01, 0x80, 0x1F,
                          0x85, 0xB8, 0xBF, 0x00, 0x80, 0x1F, 0x85, 0xB7, 0x6B})
            .ok());
    Long(0x28000F, table_snes + 1);
    Long(0x280015, table_snes);
    rom_.set_dirty(false);
    rom_.set_filename("read-only-source.sfc");
    baseline_ = rom_.vector();
  }

  void InstallTestGraphics() {
    const auto gfx = test::BuildGfxSheetTestRom();
    const zelda3::GfxSheetPointerTables tables;
    auto& bytes = rom_.mutable_vector();
    for (const auto pc : {tables.bank, tables.high, tables.low}) {
      std::copy_n(gfx.bytes.begin() + pc, tables.usable_rows,
                  bytes.begin() + pc);
    }
    const auto start = test::GfxSheetTestRom::kSheetDataStart;
    std::copy(gfx.bytes.begin() + start, gfx.bytes.end(),
              bytes.begin() + start);
  }

  void ExpectSourceUnchanged() {
    EXPECT_EQ(rom_.vector(), baseline_);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(rom_.filename(), "read-only-source.sfc");
  }
};

TEST_F(DungeonRenderObjectPlanTest,
       SpriteArtUsesRoomAnchorsAndSkipsMissingSheets) {
  // A saved meeting at (14,24) and a second pose clipped by the north edge.
  constexpr int room = 0x28;
  ASSERT_TRUE(rom_.WriteVector(zelda3::kRoomsSpritePointer, {0x00, 0x80}).ok());
  ASSERT_TRUE(rom_.WriteVector(0x048000 + 2 * room, {0x00, 0x90}).ok());
  ASSERT_TRUE(
      rom_.WriteVector(0x049000, {0, 24, 14, 0x39, 0, 0, 0x39, 0xFF}).ok());
  rom_.set_dirty(false);
  baseline_ = rom_.vector();
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  std::array<uint8_t, 4096> sheet{};
  sheet[0] = 1;
  sheet[15 * 128 + 80 + 15] = 4;
  ASSERT_TRUE(data->sheet_store.WriteSheet(0xCC, sheet).ok());
  app::service::RenderService service(&rom_, data.get());
  app::service::RenderRequest request;
  request.room_id = room;
  request.scale = 1.5f;
  request.sprite_art.hack_name = "Oracle of Secrets";
  const auto plain = service.RenderDungeonRoom(request);
  ASSERT_TRUE(plain.ok()) << plain.status();
  EXPECT_TRUE(plain->sprite_art.empty());
  using namespace app::service::RenderOverlay;
  EXPECT_EQ(kAll & kSpriteArt, 0u);

  request.overlay_flags = kSpriteArt;
  const auto posed = service.RenderDungeonRoom(request);
  ASSERT_TRUE(posed.ok()) << posed.status();
  ASSERT_EQ(posed->sprite_art.size(), 2u);
  const auto& first = posed->sprite_art[0];
  EXPECT_EQ(first.id, 0x39);
  EXPECT_EQ(first.origin_x, 224);
  EXPECT_EQ(first.origin_y, 384);
  EXPECT_EQ(first.status, "ok") << first.reason;
  EXPECT_EQ(first.source, "oam_layout:Zora Baby");
  // At 1.5x an even source coordinate covers two samples and an odd one
  // covers one. The second head starts eight pixels above the room.
  EXPECT_EQ(first.painted_pixels, 5);
  EXPECT_EQ(posed->sprite_art[1].painted_pixels, 1);

  data->unclaimed_gfx_sheets.insert(0xCC);
  const auto missing = service.RenderDungeonRoom(request);
  ASSERT_TRUE(missing.ok()) << missing.status();
  ASSERT_EQ(missing->sprite_art.size(), 2u);
  for (const auto& entry : missing->sprite_art) {
    EXPECT_EQ(entry.status, "missing_resource");
    EXPECT_EQ(entry.painted_pixels, 0);
  }
  EXPECT_EQ(missing->png_data, plain->png_data);
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest, CollisionDistinguishesFloorFromAbsence) {
  constexpr int room = 0x38;
  constexpr int blob = zelda3::kCustomCollisionDataPosition;
  Long(zelda3::kCustomCollisionRoomPointers + room * 3, PcToSnes(blob));
  // At (1,1), three adjacent overrides: floor, solid and straight rail.
  ASSERT_TRUE(
      rom_.WriteVector(blob, {0x41, 0x00, 3, 1, 0, 0xFF, 0xB0, 0xFF, 0xFF})
          .ok());
  rom_.set_dirty(false);
  baseline_ = rom_.vector();
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  app::service::RenderService service(&rom_, data.get());
  app::service::RenderRequest request;
  request.room_id = room;
  const auto plain = service.RenderDungeonRoom(request);
  ASSERT_TRUE(plain.ok()) << plain.status();
  const auto base = util::DecodePng(plain->png_data);
  ASSERT_TRUE(base.ok()) << base.status();

  auto check = [&](uint32_t flags, bool floor, bool solid, bool rail) {
    request.overlay_flags = flags;
    const auto result = service.RenderDungeonRoom(request);
    ASSERT_TRUE(result.ok()) << result.status();
    const auto image = util::DecodePng(result->png_data);
    ASSERT_TRUE(image.ok()) << image.status();
    ASSERT_EQ(image->rgba.size(), base->rgba.size());
    for (int x = 0; x <= 4; ++x) {
      const size_t pixel = (12 * 512 + x * 8 + 4) * 4;
      const bool changed = !std::equal(base->rgba.begin() + pixel,
                                       base->rgba.begin() + pixel + 4,
                                       image->rgba.begin() + pixel);
      EXPECT_EQ(changed,
                (x == 1 && floor) || (x == 2 && solid) || (x == 3 && rail))
          << "cell " << x;
    }
  };
  using namespace app::service::RenderOverlay;
  check(kCollision, true, true, true);
  check(kTrack, false, false, true);
  check(kCollision | kTrack, true, true, true);
  request.room_state.emplace().room_id = room;
  check(kCollision, false, true, true);
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest, PrimaryWorldOverrideIsLocalAndReversible) {
  zelda3::WallKitRoomProfile profile;
  profile.sync_style = 0x85;
  profile.expanded_palette_words.assign(90, 0x1234);
  profile.class_words[0x33] = {0x1CC6};
  profile.sheet_overrides[0x22].assign(4096, 1);
  auto& patch = profile.primary_world_override.emplace();
  patch.room_id = 0x37;
  patch.class_words[0x33] = {0x18C6};
  patch.palette_words[72] = 0x18CD;
  patch.sheets[0x22].assign(4096, 2);
  auto data = std::make_unique<zelda3::GameData>();
  auto room =
      std::make_unique<zelda3::Room>(zelda3::LoadRoomFromRom(&rom_, 0x37));
  room->SetGameData(data.get());
  room->SetProjectWallProfileFallback(profile);
  for (bool abyss : {false, true, false}) {
    room->SetAbyssWorldPreview(abyss);
    EXPECT_FALSE(room->compiled_wall_profile_loaded());
    room->LoadRoomGraphics();
    ASSERT_TRUE(room->compiled_wall_profile_loaded());
    const auto& active = room->compiled_wall_profile();
    ASSERT_TRUE(active.has_value());
    EXPECT_EQ(active->class_words.at(0x33).front(), abyss ? 0x1CC6 : 0x18C6);
    EXPECT_EQ(active->expanded_palette_words.at(72), abyss ? 0x1234 : 0x18CD);
    EXPECT_EQ(active->sheet_overrides.at(0x22).front(), abyss ? 1 : 2);
  }
  auto neighbor =
      std::make_unique<zelda3::Room>(zelda3::LoadRoomFromRom(&rom_, 0x38));
  neighbor->SetProjectWallProfileFallback(profile);
  const auto other = neighbor->ResolveActiveWallProfile();
  ASSERT_TRUE(other.ok() && other->has_value());
  EXPECT_EQ(**other, profile);
  profile.expanded_palette_words.resize(72);
  room->SetProjectWallProfileFallback(profile);
  EXPECT_TRUE(
      absl::IsFailedPrecondition(room->ResolveActiveWallProfile().status()));
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderCommandsTest, GlovePotWordsFollowActiveObjectSource) {
  auto& manager = zelda3::CustomObjectManager::Get();
  const auto prior = manager.SnapshotState();
  const absl::Cleanup restore = [&] {
    manager.RestoreState(prior);
  };
  const auto data = zelda3::CustomObjectSourceDataFolder(directory_);
  std::filesystem::create_directories(data);
  std::filesystem::create_directories(directory_ / "Config");
  manager.Initialize(data.string());
  const auto main = directory_ / "Oracle_main.asm";
  const auto flags = directory_ / "Config/module_flags.asm";
  const auto modules = directory_ / "Dungeons/dungeons.asm";
  const auto handler = zelda3::CustomObjectHandlerSourcePath(directory_);
  const auto sync = [&] {
    zelda3::SyncCustomObjectSourceSlots(manager, directory_);
    return manager.glove_pot_words();
  };
  EXPECT_FALSE(sync());
  std::ofstream(main) << R"(incsrc "Config/module_flags.asm"
if !DISABLE_DUNGEON == 0
  %log_section("Dungeon", !LOG_DUNGEON)
  incsrc "Dungeons/dungeons.asm"
endif
)";
  std::ofstream(flags) << "!DISABLE_DUNGEON   = 0\n";
  std::ofstream(modules) << "incsrc \"Dungeons/Objects/object_handler.asm\"\n";
  constexpr auto patch = "org $00A9AC\ndw $0D28, $0D38, $4D28, $4D38\n";
  std::ofstream(handler) << patch;
  const std::array<uint16_t, 4> words{0x0D28, 0x0D38, 0x4D28, 0x4D38};
  EXPECT_EQ(sync(), words);
  const auto frozen = manager.CaptureRenderSnapshot(false);
  std::ofstream(modules, std::ios::app) << "incsrc \"Dungeons/d7.asm\"\n";
  std::ofstream(handler, std::ios::app) << "; harmless revision\n";
  EXPECT_EQ(sync(), words);
  std::ofstream(main) << R"(incsrc "Config/module_flags.asm"
if !DISABLE_DUNGEON == 0
  incsrc "Dungeons/dungeons.asm"
endif
)";
  std::ofstream(handler) << "org $00a9ac\ndw $0D28, $0D38\ndw $4D28, $4D38\n";
  EXPECT_EQ(sync(), words);
  std::ofstream(handler, std::ios::app) << patch;
  EXPECT_FALSE(sync());
  std::ofstream(handler) << patch;
  std::ofstream(flags) << "if 0\n!DISABLE_DUNGEON = 0\nendif\n";
  EXPECT_FALSE(sync());
  std::ofstream(flags) << "!DISABLE_DUNGEON = 1\n";
  EXPECT_FALSE(sync());
  EXPECT_EQ(frozen.glove_pot_words(), words);
  std::ofstream(flags) << "!DISABLE_DUNGEON = 0\n";
  std::ofstream(handler) << "if 0\n" << patch << "endif\n";
  EXPECT_FALSE(sync());
  std::ofstream(handler) << patch << patch;
  EXPECT_FALSE(sync());
  std::ofstream(handler) << "org $00A9AC\ndw $0D28, $0D38\n";
  EXPECT_FALSE(sync());
  std::ofstream(handler) << patch;
  std::ofstream(modules)
      << "; incsrc \"Dungeons/Objects/object_handler.asm\"\n";
  EXPECT_FALSE(sync());
  std::ofstream(modules) << "incsrc \"Dungeons/Objects/object_handler.asm\"\n";
  manager.Initialize((directory_ / "foreign").string());
  EXPECT_FALSE(sync());
}

TEST_F(DungeonRenderCommandsTest, InlineHoleSamplesUpperWallAtMovedAnchor) {
  auto& manager = zelda3::CustomObjectManager::Get();
  const auto prior = manager.SnapshotState();
  const absl::Cleanup restore = [&] {
    manager.RestoreState(prior);
  };
  manager.Initialize(directory_.string());
  manager.SetObjectFileMap(
      {{0x6E, {"prison_table.bin", "minish_wall_hole.bin"}}});
  test::native_overworld::WriteBytes(directory_ / "minish_wall_hole.bin",
                                     {1, 0, 0x30, 0x28, 0, 0});
  const auto binary = manager.CaptureRenderSnapshot(true);
  manager.SetInlineWallHole(true);
  const auto dynamic = manager.CaptureRenderSnapshot(true);
  manager.ClearSourceDeclaredSlots(0x6E);
  EXPECT_FALSE(manager.inline_wall_hole());
  for (int x : {7, 27, 33}) {
    gfx::BackgroundBuffer upper(512, 512), lower(512, 512), layout(512, 512);
    upper.SetTileAt(x, 27, 0xC123);
    layout.SetTileAt(x, 27, 0x0180);
    layout.SetTileAt(x + 1, 27, 0x4181);
    lower.SetTileAt(x, 27, 0x0004);
    zelda3::RoomObject hole(0x6E, x, 27, 1, 1);
    auto trace = [&](const auto& source) {
      zelda3::ObjectDrawer drawer(&rom_, 0x65, nullptr, &source);
      std::vector<zelda3::ObjectDrawer::TileTrace> cells;
      drawer.SetTraceCollector(&cells, true);
      EXPECT_TRUE(drawer
                      .DrawObject(hole, upper, lower, gfx::PaletteGroup{},
                                  nullptr, &layout)
                      .ok());
      return cells;
    };
    const auto cells = trace(dynamic);
    ASSERT_EQ(cells.size(), 10u);
    EXPECT_EQ(cells[0].tile_id, 0x123);
    EXPECT_EQ(cells[0].flags & 7, 7);
    EXPECT_EQ(cells[1].tile_id, 0x181);
    EXPECT_EQ(cells[1].flags & 7, 5);
    for (int i = 0; i < 10; ++i) {
      EXPECT_EQ(cells[i].layer, 1);
      if (i < 6) {
        EXPECT_NE(cells[i].flags & 4, 0);
      } else {
        EXPECT_EQ(cells[i].tile_id, 0x183 + i - 6);
        EXPECT_EQ(cells[i].x_tile, x + 1 + (i - 6) % 2);
        EXPECT_EQ(cells[i].y_tile, 29 + (i - 6) / 2);
      }
    }
    const auto ordinary = trace(binary);
    ASSERT_EQ(ordinary.size(), 1u);
    EXPECT_EQ(ordinary.front().tile_id, 0x30);
  }
}

TEST_F(DungeonRenderCommandsTest, GlovePotPreviewOnlyChangesNativeRaster) {
  auto& manager = zelda3::CustomObjectManager::Get();
  const auto prior = manager.SnapshotState();
  const absl::Cleanup restore = [&] {
    manager.RestoreState(prior);
  };
  manager.RestoreState({});
  constexpr int glove = zelda3::kRoomObjectSubtype3 + 2 * (0xFAB - 0xF80);
  constexpr int pot = zelda3::kRoomObjectSubtype3 + 2 * (0xFAF - 0xF80);
  constexpr std::array<uint16_t, 4> plain{0x0DE5, 0x0DF5, 0x4DE5, 0x4DF5};
  constexpr std::array<uint16_t, 4> art{0x0D28, 0x0D38, 0x4D28, 0x4D38};
  ASSERT_TRUE(
      rom_.WriteShort(glove, 0x29AC - zelda3::kRoomObjectTileAddress).ok());
  ASSERT_TRUE(
      rom_.WriteShort(pot, 0x29D4 - zelda3::kRoomObjectTileAddress).ok());
  ASSERT_TRUE(rom_.WriteShort(glove + 0x100, 0xB306).ok());
  ASSERT_TRUE(rom_.WriteVector(0xB306, {0xA9, 0x10, 0x10}).ok());
  for (size_t i = 0; i < 4; ++i) {
    ASSERT_TRUE(rom_.WriteShort(0x29AC + i * 2, plain[i]).ok());
    ASSERT_TRUE(rom_.WriteShort(0x29D4 + i * 2, art[i]).ok());
  }
  const auto original = rom_.vector();
  const auto base = manager.CaptureRenderSnapshot(false);
  manager.SetGlovePotWords(art);
  const auto preview = manager.CaptureRenderSnapshot(false);
  manager.SetGlovePotWords(std::nullopt);
  zelda3::RoomObject obj(0xFAB, 8, 12, 0);
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  const auto draw = [&](const zelda3::CustomObjectRenderSnapshot& snapshot,
                        const std::map<uint32_t, uint16_t>* overrides =
                            nullptr) {
    zelda3::ObjectDrawer drawer(&rom_, 0, nullptr, &snapshot);
    drawer.SetCompiledWallProfileOverride(std::nullopt);
    drawer.SetTilePatternWordOverrides(overrides);
    std::vector<zelda3::ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, true);
    EXPECT_TRUE(drawer.DrawObject(obj, bg1, bg2, gfx::PaletteGroup{}).ok());
    EXPECT_EQ(trace.size(), 4u);
    std::array<uint16_t, 4> raster{};
    for (const auto& cell : trace) {
      EXPECT_EQ(cell.object_id, 0xFAB);
      const int i = 2 * (cell.x_tile - 8) + cell.y_tile - 12;
      raster.at(i) =
          cell.tile_id | ((cell.flags >> 3) << 10) | ((cell.flags & 1) << 14);
    }
    return raster;
  };
  EXPECT_EQ(draw(base), plain);
  EXPECT_EQ(draw(preview), art);
  EXPECT_EQ(draw(base), plain);
  const std::map<uint32_t, uint16_t> staged{{0x29AC, 0x0D12}};
  auto edited = plain;
  edited[0] = 0x0D12;
  EXPECT_EQ(draw(preview, &staged), edited);
  EXPECT_EQ(rom_.vector(), original);
  for (int pc : {pot, glove + 0x100, 0xB306, 0x29D4}) {
    SCOPED_TRACE(pc);
    rom_.mutable_data()[pc] ^= 1;
    EXPECT_EQ(draw(preview), plain);
    rom_.mutable_data()[pc] ^= 1;
  }
  ASSERT_TRUE(rom_.WriteShort(0x29AC, edited[0]).ok());
  zelda3::RoomObject fresh(0xFAB, 8, 12, 0);
  obj = fresh;
  EXPECT_EQ(draw(preview), edited);
}

TEST_F(DungeonRenderCommandsTest, AbyssPotsUseTheGamesOtherWorldTiles) {
  auto& manager = zelda3::CustomObjectManager::Get();
  const auto prior = manager.SnapshotState();
  const absl::Cleanup restore = [&] {
    manager.RestoreState(prior);
  };
  manager.RestoreState({});
  constexpr int kLight = zelda3::kRoomObjectTileAddress + 0x0E82;
  constexpr int kDark = zelda3::kRoomObjectTileAddress + 0x0E92;
  constexpr std::array<uint16_t, 4> light{0x0D28, 0x0D38, 0x4D28, 0x4D38};
  constexpr std::array<uint16_t, 4> dark{0x0D01, 0x0D1C, 0x4D01, 0x4D1C};
  constexpr int kBlock = 0xF96;  // A 2x2 neighbor that never swaps.
  for (int entry : {zelda3::kRoomObjectSubtype1 + 2 * 0x95,
                    zelda3::kRoomObjectSubtype1 + 2 * 0xBC,
                    zelda3::kRoomObjectSubtype3 + 2 * (0xFAF - 0xF80),
                    zelda3::kRoomObjectSubtype3 + 2 * (kBlock - 0xF80)})
    ASSERT_TRUE(rom_.WriteShort(entry, 0x0E82).ok());
  for (size_t i = 0; i < 4; ++i) {
    ASSERT_TRUE(rom_.WriteShort(kLight + i * 2, light[i]).ok());
    ASSERT_TRUE(rom_.WriteShort(kDark + i * 2, dark[i]).ok());
  }
  // LDA.l $7EF3CA : BEQ +3 : LDX.w #$0E92
  ASSERT_TRUE(rom_.WriteVector(0xB3D5, {0xAF, 0xCA, 0xF3, 0x7E, 0xF0, 0x03,
                                        0xA2, 0x92, 0x0E})
                  .ok());
  ASSERT_TRUE(
      rom_.WriteShort(SnesToPc(zelda3::kRoomLayoutPointers[0]), 0xFFFF).ok());
  const auto original = rom_.vector();
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  const auto draw = [&](int id, bool abyss,
                        const std::map<uint32_t, uint16_t>* overrides =
                            nullptr) {
    zelda3::ObjectDrawer drawer(&rom_, 0, nullptr);
    drawer.SetCompiledWallProfileOverride(std::nullopt);
    drawer.SetTilePatternWordOverrides(overrides);
    drawer.SetAbyssWorldPreview(abyss);
    std::vector<zelda3::ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, true);
    zelda3::RoomObject obj(id, 8, 12, 0);
    EXPECT_TRUE(drawer.DrawObject(obj, bg1, bg2, gfx::PaletteGroup{}).ok());
    std::array<uint16_t, 4> first{};
    for (const auto& cell : trace) {
      const int x = cell.x_tile - 8, y = cell.y_tile - 12;
      if (x >= 0 && x < 2 && y >= 0 && y < 2)
        first[2 * x + y] =
            cell.tile_id | ((cell.flags >> 3) << 10) | ((cell.flags & 1) << 14);
    }
    return first;
  };
  for (int id : {0x095, 0x0BC, 0xFAF}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(draw(id, false), light);
    EXPECT_EQ(draw(id, true), dark);
  }
  EXPECT_EQ(draw(kBlock, true), light);
  const std::map<uint32_t, uint16_t> staged{{kDark, 0x0D12}};
  auto edited = dark;
  edited[0] = 0x0D12;
  EXPECT_EQ(draw(0xFAF, true, &staged), edited);
  EXPECT_EQ(draw(0xFAF, false, &staged), light);
  // Switching the same room back must restore the light-world reference.
  zelda3::Room room(0x0C, &rom_);
  room.SetLayoutId(0);
  room.AddTileObject(zelda3::RoomObject(0xFAF, 8, 12, 0));
  zelda3::ObjectTileEditor editor(&rom_);
  for (bool abyss : {true, false}) {
    room.SetAbyssWorldPreview(abyss);
    auto preview = editor.CaptureObjectLayout(0xFAF, room, gfx::PaletteGroup{});
    ASSERT_TRUE(preview.ok()) << preview.status();
    ASSERT_NE(preview->FindCell(0, 0), nullptr);
    EXPECT_EQ(preview->FindCell(0, 0)->original_word,
              (abyss ? dark : light)[0]);
    auto trace = handlers::TraceDungeonTile8Room(rom_, room, false);
    ASSERT_TRUE(trace.ok()) << trace.status();
    const auto uses = [&](int tile) {
      return std::any_of(trace->references.begin(), trace->references.end(),
                         [&](const auto& ref) {
                           return ref.object_id == 0xFAF &&
                                  ref.character == tile;
                         });
    };
    EXPECT_EQ(uses(dark[0] & 0x3FF), abyss);
    EXPECT_EQ(uses(light[0] & 0x3FF), !abyss);
  }
  EXPECT_EQ(rom_.vector(), original);
  // A rewritten pot routine keeps the object table's art.
  rom_.mutable_data()[0xB3D5] ^= 1;
  EXPECT_EQ(draw(0xFAF, true), light);
}

TEST_F(DungeonRenderObjectPlanTest, SpillwayRequiresSelectorAndVerifiedDonor) {
  zelda3::WallKitRoomProfile profile;
  EXPECT_FALSE(zelda3::room_preview_rules::MatchesProfile(0x37, profile));
  profile.profile_id = 10;
  profile.sync_style = 0x85;
  profile.expanded_palette_words.resize(
      zelda3::DungeonWallKitMetadata::kExpandedPaletteWordCount);
  profile.sheet_overrides[0x22].resize(4096);
  EXPECT_TRUE(zelda3::room_preview_rules::MatchesProfile(0x37, profile));
  EXPECT_FALSE(zelda3::room_preview_rules::MatchesProfile(0x38, profile));
  EXPECT_FALSE(
      zelda3::room_preview_rules::MatchesCompiledSelector(rom_.vector()));
  EXPECT_FALSE(zelda3::room_preview_rules::MatchesCompiledSelector(
      std::vector<uint8_t>(0x400000)));
  zelda3::room_preview_rules::AttachVerifiedSheet(std::vector<uint8_t>(4096),
                                                  profile);
  EXPECT_FALSE(profile.primary_world_override.has_value());
  profile.sheet_window_remaps[0x22] = {};
  EXPECT_FALSE(zelda3::room_preview_rules::MatchesProfile(0x37, profile));
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest, EmptyPlanPreservesEveryByte) {
  const auto preview = handlers::StageDungeonRenderObjectPlan(rom_, 0, Plan());
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_EQ(preview->rom->vector(), baseline_);
  EXPECT_EQ(preview->objects_before, 2);
  EXPECT_EQ(preview->objects_after, 2);
  EXPECT_EQ(preview->edit_count, 0);
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest,
       AppendGroupsListsAndPreservesHeaderDoorAndOtherRooms) {
  auto plan = Plan(nlohmann::json::array(
      {{{"op", "append"}, {"object", Object(5, 45, 3)}},
       {{"op", "append"}, {"object", Object(0x100, 12, 14, 0, 2)}}}));
  const auto preview = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_EQ(preview->objects_after, 4);
  auto room = std::make_unique<zelda3::Room>(
      zelda3::LoadRoomFromRom(preview->rom.get(), 0));
  room->LoadObjects();
  const auto& objects = room->GetTileObjects();
  ASSERT_EQ(objects.size(), 4);
  EXPECT_EQ(objects[0].x(), 10);
  EXPECT_EQ(objects[1].x(), 45);
  EXPECT_EQ(objects[2].GetLayerValue(), 1);
  EXPECT_EQ(objects[3].GetLayerValue(), 2);
  EXPECT_EQ(room->floor1(), 2);
  ASSERT_EQ(room->GetDoors().size(), 1);
  EXPECT_EQ(room->GetDoors()[0].byte1, 0x20);
  EXPECT_EQ(room->GetDoors()[0].byte2, 0x38);
  for (int other = 1; other < zelda3::kNumberOfRooms; ++other) {
    const auto old = zelda3::ReadDungeonObjectStream(rom_, other);
    const auto saved = zelda3::ReadDungeonObjectStream(*preview->rom, other);
    ASSERT_TRUE(old.ok() && saved.ok());
    EXPECT_EQ(old->data_pc, saved->data_pc);
    EXPECT_EQ(old->encoded_stream, saved->encoded_stream);
  }
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest, ReportsAppendedPitMaskOverEarlierFloor) {
  const nlohmann::json intent = "test floor on an empty layout";
  auto plan = Plan(nlohmann::json::array(
      {{{"op", "append"},
        {"object", Object(0x0C4, 8, 8, 15)},
        {"layout_intent", intent}},
       {{"op", "append"}, {"object", Object(0x0C2, 12, 12, 0)}}}));
  auto preview = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_EQ(preview->pit_mask_warnings.size(), 1u);
  const auto& warning = preview->pit_mask_warnings[0];
  EXPECT_EQ(warning.mask_index, 2);
  EXPECT_EQ(warning.floor_index, 1);
  EXPECT_EQ(warning.mask_id, 0x0C2);
  EXPECT_EQ(warning.floor_id, 0x0C4);
  EXPECT_EQ(warning.x, 12);
  EXPECT_EQ(warning.width, 4);

  // A mask clear of the floor erases nothing.
  plan = Plan(nlohmann::json::array(
      {{{"op", "append"},
        {"object", Object(0x0C4, 8, 8, 15)},
        {"layout_intent", intent}},
       {{"op", "append"}, {"object", Object(0x0C2, 40, 40, 0)}}}));
  preview = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_TRUE(preview->pit_mask_warnings.empty());
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest, RemoveAndReplaceUseOriginalIndices) {
  auto plan = Plan(nlohmann::json::array(
      {{{"op", "remove"}, {"index", 0}, {"before", Object(5, 10, 3)}},
       {{"op", "replace"},
        {"index", 1},
        {"before", Object(0x63, 5, 10, 2, 1)},
        {"object", Object(0x63, 7, 10, 3, 1)}}}));
  const auto preview = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(preview.ok()) << preview.status();
  auto room = std::make_unique<zelda3::Room>(
      zelda3::LoadRoomFromRom(preview->rom.get(), 0));
  room->LoadObjects();
  ASSERT_EQ(room->GetTileObjects().size(), 1);
  EXPECT_EQ(room->GetTileObjects()[0].x(), 7);
  EXPECT_EQ(room->GetTileObjects()[0].size(), 3);
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest, RejectsStaleIdentitiesAndObjectPreimages) {
  auto rom_hash = Plan();
  rom_hash["rom_sha256"] = std::string(64, '0');
  auto stream_hash = Plan();
  stream_hash["object_stream_sha256"] = std::string(64, '0');
  auto room_id = Plan();
  room_id["room"] = 1;
  auto stale_object =
      Plan(nlohmann::json::array({{{"op", "remove"},
                                   {"index", 1},
                                   {"before", Object(0x63, 6, 10, 2, 1)}}}));
  for (const auto& plan : {rom_hash, stream_hash, room_id, stale_object}) {
    EXPECT_TRUE(absl::IsFailedPrecondition(
        handlers::StageDungeonRenderObjectPlan(rom_, 0, plan).status()));
    ExpectSourceUnchanged();
  }
}

TEST_F(DungeonRenderObjectPlanTest,
       RejectsInvalidObjectNumbersBeforeNarrowing) {
  for (const auto& object :
       {Object(0xF8, 3, 4), Object(5, 256, 3), Object(5, 3, -1),
        Object(5, 63, 3), Object(5, 3, 4, 16), Object(0x100, 3, 4, 1),
        Object(5, 3, 4, 0, 3)}) {
    EXPECT_FALSE(handlers::StageDungeonRenderObjectPlan(
                     rom_, 0,
                     Plan(nlohmann::json::array(
                         {{{"op", "append"}, {"object", object}}})))
                     .ok());
    ExpectSourceUnchanged();
  }
  for (const nlohmann::json value :
       {nlohmann::json(true), nlohmann::json(1.5), nlohmann::json("5"),
        nlohmann::json(UINT64_MAX)}) {
    auto object = Object(5, 3, 4);
    object["id"] = value;
    EXPECT_FALSE(handlers::StageDungeonRenderObjectPlan(
                     rom_, 0,
                     Plan(nlohmann::json::array(
                         {{{"op", "append"}, {"object", object}}})))
                     .ok());
  }
}

TEST_F(DungeonRenderObjectPlanTest, RejectsUnknownFieldsAndRepeatedIndices) {
  auto unknown = Plan();
  unknown["memory_edits"] = nlohmann::json::array();
  auto duplicate = Plan(nlohmann::json::array(
      {{{"op", "remove"}, {"index", 0}, {"before", Object(5, 10, 3)}},
       {{"op", "remove"}, {"index", 0}, {"before", Object(5, 10, 3)}}}));
  auto unknown_op = Plan(nlohmann::json::array({{{"op", "write"}, {"pc", 0}}}));
  for (const auto& plan : {unknown, duplicate, unknown_op}) {
    EXPECT_TRUE(absl::IsInvalidArgument(
        handlers::StageDungeonRenderObjectPlan(rom_, 0, plan).status()));
    ExpectSourceUnchanged();
  }
}

TEST_F(DungeonRenderObjectPlanTest, SharedSourceNeedsDeclaredAllocation) {
  Long(kTable, PcToSnes(kOther));
  Long(zelda3::kDoorPointers, PcToSnes(kOther + 8));
  baseline_ = rom_.vector();
  const auto preview = handlers::StageDungeonRenderObjectPlan(
      rom_, 0,
      Plan(nlohmann::json::array(
          {{{"op", "append"}, {"object", Object(5, 10, 3)}}})));
  EXPECT_TRUE(absl::IsFailedPrecondition(preview.status())) << preview.status();
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest,
       DeclaredCopyOnWritePreservesSharedRoomsAndHonorsProtection) {
  Long(kTable, PcToSnes(kOther));
  Long(zelda3::kDoorPointers, PcToSnes(kOther + 8));
  baseline_ = rom_.vector();
  auto plan = Plan(nlohmann::json::array(
      {{{"op", "append"}, {"object", Object(5, 10, 3)}}}));
  const auto snes = [](int pc) {
    return absl::StrFormat("0x%06X", PcToSnes(pc));
  };
  nlohmann::json manifest = {
      {"manifest_version", 3},
      {"dungeon_stream_regions",
       {{"objects",
         {{"pointer_table", snes(kTable)},
          {"pointer_count", zelda3::kNumberOfRooms},
          {"pointer_encoding", "long24"},
          {"strategy", "copy_on_write"},
          {"data_regions",
           {{{"start", snes(kData)}, {"end", snes(kData + 0x1000)}}}},
          {"allocation_regions",
           {{{"start", snes(kData + 0x200)},
             {"end", snes(kData + 0x300)}}}}}}}}};
  core::HackManifest allocation;
  ASSERT_TRUE(allocation.LoadFromString(manifest.dump()).ok());
  const auto preview =
      handlers::StageDungeonRenderObjectPlan(rom_, 0, plan, &allocation);
  ASSERT_TRUE(preview.ok()) << preview.status();
  const auto room0 = zelda3::ReadDungeonObjectStream(*preview->rom, 0);
  ASSERT_TRUE(room0.ok()) << room0.status();
  EXPECT_EQ(room0->data_pc, kData + 0x200);
  for (int other = 1; other < zelda3::kNumberOfRooms; ++other) {
    const auto old = zelda3::ReadDungeonObjectStream(rom_, other);
    const auto saved = zelda3::ReadDungeonObjectStream(*preview->rom, other);
    ASSERT_TRUE(old.ok() && saved.ok());
    EXPECT_EQ(old->data_pc, saved->data_pc);
    EXPECT_EQ(old->encoded_stream, saved->encoded_stream);
  }
  manifest["protected_regions"] = {{"total_hooks", 1},
                                   {"regions",
                                    {{{"start", snes(kData + 0x200)},
                                      {"end", snes(kData + 0x201)},
                                      {"size", 1},
                                      {"hook_count", 1},
                                      {"module", "ObjectPreviewGuard"}}}}};
  core::HackManifest protected_allocation;
  ASSERT_TRUE(protected_allocation.LoadFromString(manifest.dump()).ok());
  EXPECT_TRUE(absl::IsPermissionDenied(handlers::StageDungeonRenderObjectPlan(
                                           rom_, 0, plan, &protected_allocation)
                                           .status()));
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest,
       ListObjectsDistinguishesFailedAndEmptyLoads) {
  InstallCompiledObjectHook();
  rom_.set_filename("");  // Use the in-memory ROM without a filesystem binding.
  handlers::DungeonListObjectsCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x37", "--format=json"}, &rom_, &output);
  ASSERT_TRUE(absl::IsFailedPrecondition(status)) << status;
  const auto failed = nlohmann::json::parse(output).at("Dungeon Room Objects");
  EXPECT_EQ(failed.at("status"), "error");
  EXPECT_EQ(failed.at("error"), status.ToString());
  EXPECT_NE(status.message().find("explicit runtime water state"),
            std::string_view::npos);
  EXPECT_FALSE(failed.contains("objects"));
  EXPECT_FALSE(failed.contains("total_objects"));

  for (const auto& [room, count] : {std::pair{"0x31", 0}, {"0x00", 2}}) {
    ASSERT_TRUE(handler
                    .Run({std::string("--room=") + room, "--format=json"},
                         &rom_, &output)
                    .ok())
        << output;
    const auto result =
        nlohmann::json::parse(output).at("Dungeon Room Objects");
    EXPECT_EQ(result.at("status"), "success");
    EXPECT_EQ(result.at("total_objects"), count);
    EXPECT_EQ(result.at("objects").size(), count);
  }
  EXPECT_EQ(rom_.vector(), baseline_);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(DungeonRenderObjectPlanTest, FailedNativeLoadDoesNotPublishPng) {
  // Supply valid graphics so the command reaches the compiled object loader.
  InstallTestGraphics();
  InstallCompiledObjectHook();

  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze_render_state_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(std::filesystem::create_directory(dir));
  const absl::Cleanup cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  };
  const auto manifest = dir / "room_states.json";
  std::ofstream(manifest)
      << R"({"version":1,"rooms":[{"room_id":"0x37","states":[
    {"name":"open","when":[],"objects":"native","collision":"native"},
    {"name":"closed","when":[],"objects":{"file":"closed.bin"},"collision":"native"}
  ]}]})";
  // Reuse the fixture's valid empty stream as the explicit state.
  std::ofstream(dir / "closed.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(rom_.data() + kOther), 10);
  const auto output = dir / "room.png";
  auto render = [&](std::string room, std::string state = "") {
    std::vector<std::string> args{"--room=" + room, "--output",
                                  output.string()};
    if (!state.empty()) {
      args.insert(args.end(), {"--room-state=" + state,
                               "--room-states=" + manifest.string(),
                               "--state-root=" + dir.string()});
    }
    handlers::DungeonRenderCommandHandler handler;
    resources::OutputFormatter formatter(
        resources::OutputFormatter::Format::kJson);
    return handler.Execute(&rom_, resources::ArgumentParser(args), formatter);
  };

  const auto missing = render("0x37");
  ASSERT_TRUE(absl::IsFailedPrecondition(missing)) << missing;
  EXPECT_NE(missing.message().find("explicit runtime water state"),
            std::string_view::npos);
  EXPECT_FALSE(std::filesystem::exists(output));

  const auto closed = render("0x37", "closed");
  ASSERT_TRUE(closed.ok()) << closed;
  ASSERT_GT(std::filesystem::file_size(output), 0u);

  // A named state can still delegate to the same failing native loader.
  const std::string sentinel = "preserve prior output";
  std::ofstream(output, std::ios::binary) << sentinel;
  const auto open = render("0x37", "open");
  ASSERT_TRUE(absl::IsFailedPrecondition(open)) << open;
  EXPECT_NE(open.message().find("explicit runtime water state"),
            std::string_view::npos);
  EXPECT_EQ(test::native_overworld::ReadBytes(output),
            std::vector<uint8_t>(sentinel.begin(), sentinel.end()));
  ASSERT_TRUE(std::filesystem::remove(output));
  const auto ordinary = render("0x38");
  ASSERT_TRUE(ordinary.ok()) << ordinary;
  EXPECT_GT(std::filesystem::file_size(output), 0u);
  ExpectSourceUnchanged();
}

TEST_F(DungeonRenderObjectPlanTest,
       CompiledHookRefusesStageAndAllowsReadOnlyPreview) {
  InstallCompiledObjectHook();
  const auto inspected = zelda3::InspectDungeonObjectStream(rom_, 0);
  ASSERT_TRUE(inspected.ok()) << inspected.status();
  const nlohmann::json plan = {
      {"version", 1},
      {"room", 0},
      {"rom_sha256", Hash(rom_.vector())},
      {"object_stream_sha256", Hash(inspected->encoded_stream)},
      {"edits",
       nlohmann::json::array(
           {{{"op", "replace"},
             {"index", 0},
             {"before", Object(5, 10, 3)},
             {"object", Object(5, 14, 5, 2, 0)}},
            {{"op", "append"}, {"object", Object(0x100, 12, 14, 0, 2)}}})}};

  // Persisted/authoring staging must still refuse compiled hooks with a clear
  // read-only error instead of decoding 0xEAEAEA as a LoROM pointer table.
  const auto staged = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  EXPECT_TRUE(absl::IsFailedPrecondition(staged.status())) << staged.status();
  EXPECT_NE(staged.status().message().find("read-only"), std::string_view::npos)
      << staged.status();

  // Read-only preview encodes and verifies the edited stream in memory without
  // mutating ROM bytes, both without and with a manifest.
  const auto preview = handlers::PreviewDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_EQ(preview->rom, nullptr);
  EXPECT_TRUE(preview->write_ranges.empty());
  ASSERT_TRUE(preview->encoded_object_stream.has_value());
  EXPECT_EQ(preview->objects_before, 2);
  EXPECT_EQ(preview->objects_after, 3);
  EXPECT_EQ(preview->edit_count, 2);

  auto reloaded =
      std::make_unique<zelda3::Room>(zelda3::LoadRoomHeaderFromRom(&rom_, 0));
  reloaded->LoadObjectsFromEncodedStream(*preview->encoded_object_stream);
  ASSERT_EQ(reloaded->GetTileObjects().size(), 3u);
  EXPECT_EQ(reloaded->GetTileObjects()[0].x(), 14);
  EXPECT_EQ(reloaded->GetTileObjects()[0].y(), 5);
  EXPECT_EQ(reloaded->GetTileObjects()[0].size(), 2);
  EXPECT_EQ(reloaded->GetTileObjects()[2].id_, 0x100);
  EXPECT_EQ(reloaded->GetTileObjects()[2].GetLayerValue(), 2);
  ASSERT_EQ(reloaded->GetDoors().size(), 1u);
  EXPECT_EQ(reloaded->GetDoors()[0].byte1, 0x20);
  EXPECT_EQ(reloaded->GetDoors()[0].byte2, 0x38);

  const auto snes = [](int pc) {
    return absl::StrFormat("0x%06X", PcToSnes(pc));
  };
  core::HackManifest manifest;
  ASSERT_TRUE(
      manifest
          .LoadFromString(nlohmann::json{
              {"manifest_version", 3},
              {"dungeon_stream_regions",
               {{"objects",
                 {{"pointer_table", snes(kTable)},
                  {"pointer_count", zelda3::kNumberOfRooms},
                  {"pointer_encoding", "long24"},
                  {"strategy", "copy_on_write"},
                  {"data_regions",
                   {{{"start", snes(kData)}, {"end", snes(kData + 0x1000)}}}},
                  {"allocation_regions",
                   {{{"start", snes(kData + 0x200)},
                     {"end", snes(kData + 0x300)}}}}}}}}}
                              .dump())
          .ok());
  const auto with_manifest =
      handlers::PreviewDungeonRenderObjectPlan(rom_, 0, plan, &manifest);
  ASSERT_TRUE(with_manifest.ok()) << with_manifest.status();
  EXPECT_EQ(with_manifest->encoded_object_stream,
            preview->encoded_object_stream);

  // RenderService accepts the read-only override stream and rejects combining
  // it with a room_state.
  auto game_data = std::make_unique<zelda3::GameData>();
  game_data->graphics_buffer.assign(256 * 4096, 0);
  game_data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 29 + c) & 0x7FFF)));
    }
    game_data->palette_groups.dungeon_main.AddPalette(pal);
  }
  app::service::RenderService render_service(&rom_, game_data.get());
  app::service::RenderRequest render_req;
  render_req.room_id = 0;
  render_req.object_stream_override = *preview->encoded_object_stream;
  const auto rendered = render_service.RenderDungeonRoom(render_req);
  ASSERT_TRUE(rendered.ok()) << rendered.status();
  EXPECT_FALSE(rendered->png_data.empty());
  render_req.room_state = zelda3::ResolvedRoomState{};
  EXPECT_TRUE(absl::IsInvalidArgument(
      render_service.RenderDungeonRoom(render_req).status()));

  // Runtime-dispatched state rooms still require an explicit runtime state.
  const nlohmann::json state_room_plan = {{"version", 1},
                                          {"room", 0x25},
                                          {"rom_sha256", Hash(rom_.vector())},
                                          {"edits", nlohmann::json::array()}};
  const auto state_room =
      handlers::PreviewDungeonRenderObjectPlan(rom_, 0x25, state_room_plan);
  EXPECT_TRUE(absl::IsFailedPrecondition(state_room.status()))
      << state_room.status();
  EXPECT_NE(state_room.status().message().find("explicit runtime water state"),
            std::string_view::npos)
      << state_room.status();

  handlers::DungeonTileTypesCommandHandler tile_types;
  std::string output;
  const auto replay =
      tile_types.Run({"--room=0x25", "--format=json"}, &rom_, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(replay)) << replay;
  EXPECT_NE(replay.message().find("explicit runtime water state"),
            std::string_view::npos);
  EXPECT_EQ(output.find("tile_types_replayed"), std::string::npos);
  const std::vector<std::string> named_args = {"--room=0x25",
                                               "--room-state=closed"};
  EXPECT_TRUE(absl::IsInvalidArgument(
      tile_types.ValidateArgs(resources::ArgumentParser(named_args))));

  // Corrupted fallback helper still fails closed.
  auto malformed_bytes = rom_.vector();
  malformed_bytes[0x28000F] ^= 1;
  Rom malformed;
  ASSERT_TRUE(malformed.LoadFromData(malformed_bytes).ok());
  nlohmann::json malformed_plan = plan;
  malformed_plan["rom_sha256"] = Hash(malformed.vector());
  EXPECT_TRUE(absl::IsFailedPrecondition(
      handlers::PreviewDungeonRenderObjectPlan(malformed, 0, malformed_plan)
          .status()));
  ExpectSourceUnchanged();
}

class DungeonApplyObjectPlanTest : public DungeonRenderObjectPlanTest {
 protected:
  std::filesystem::path directory_;
  std::filesystem::path source_;
  std::filesystem::path plan_path_;
  bool previous_sandbox_ = false;

  static std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
    return test::native_overworld::ReadBytes(path);
  }

  void SetUp() override {
    DungeonRenderObjectPlanTest::SetUp();
    previous_sandbox_ = absl::GetFlag(FLAGS_sandbox);
    absl::SetFlag(&FLAGS_sandbox, false);
    directory_ =
        std::filesystem::temp_directory_path() /
        ("yaze_apply_object_plan_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(std::filesystem::create_directory(directory_));
    source_ = directory_ / "source.sfc";
    plan_path_ = directory_ / "plan.json";
    FileBaseline();
  }

  void TearDown() override {
    Rom::SetStagingFailureForTesting(false);
    absl::SetFlag(&FLAGS_sandbox, previous_sandbox_);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  void FileBaseline() {
    test::native_overworld::WriteBytes(source_, rom_.vector());
    rom_.set_filename(source_.string());
    rom_.set_dirty(false);
    baseline_ = rom_.vector();
  }

  std::vector<uint8_t> HeaderedBaseline() {
    std::vector<uint8_t> bytes(512, 0xA5);
    bytes.insert(bytes.end(), baseline_.begin(), baseline_.end());
    test::native_overworld::WriteBytes(source_, bytes);
    EXPECT_TRUE(rom_.LoadFromFile(source_.string()).ok());
    EXPECT_TRUE(rom_.has_copier_header());
    return bytes;
  }

  nlohmann::json Edits() {
    return Plan(nlohmann::json::array(
        {{{"op", "remove"}, {"index", 0}, {"before", Object(5, 10, 3)}},
         {{"op", "replace"},
          {"index", 1},
          {"before", Object(0x63, 5, 10, 2, 1)},
          {"object", Object(0x63, 7, 10, 3, 1)}},
         {{"op", "append"}, {"object", Object(5, 45, 3)}}}));
  }

  absl::Status Apply(const nlohmann::json& plan, bool write,
                     std::string* output = nullptr,
                     std::vector<std::string> extra = {}) {
    {
      std::ofstream file(plan_path_);
      file << plan;
    }
    std::vector<std::string> args = {"--room=0",
                                     "--object-plan=" + plan_path_.string()};
    if (write)
      args.push_back("--write");
    args.insert(args.end(), extra.begin(), extra.end());
    std::string unused;
    handlers::DungeonApplyObjectPlanCommandHandler handler;
    return handler.Run(args, &rom_, output ? output : &unused);
  }

  void NativeBaseline() {
    test::native_overworld::NativeDirectoryFixture fixture;
    auto& image = fixture.bytes;
    // Keep the native descriptor and owned payloads intact. Only seed the
    // synthetic dungeon model, with object data outside native Tile16 storage.
    for (const auto& [begin, end] : std::vector<std::pair<int, int>>{
             {zelda3::kRoomObjectPointer, zelda3::kRoomObjectPointer + 3},
             {zelda3::kRoomHeaderPointer, zelda3::kRoomHeaderPointer + 3},
             {zelda3::kRoomHeaderPointerBank,
              zelda3::kRoomHeaderPointerBank + 1},
             {kTable, kTable + zelda3::kNumberOfRooms * 3},
             {zelda3::kDoorPointers,
              zelda3::kDoorPointers + zelda3::kNumberOfRooms * 3},
             {zelda3::kRoomItemsPointers,
              zelda3::kRoomItemsPointers + zelda3::kNumberOfRooms * 2},
             {0x20000, 0x20000 + zelda3::kNumberOfRooms * 2},
             {0xF000, 0xF002}}) {
      std::copy(baseline_.begin() + begin, baseline_.begin() + end,
                image.begin() + begin);
    }
    std::copy(baseline_.begin() + kData, baseline_.begin() + kData + 0x200,
              image.begin() + 0x90000);
    ASSERT_TRUE(rom_.LoadFromData(image).ok());
    for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
      Long(kTable + room * 3, PcToSnes(room == 0 ? 0x90000 : 0x90100));
      Long(zelda3::kDoorPointers + room * 3,
           PcToSnes(room == 0 ? 0x9000E : 0x90108));
    }
    FileBaseline();
    ASSERT_TRUE(handlers::IsNativeDungeonLayout(rom_));
  }
};

TEST_F(DungeonApplyObjectPlanTest, PreviewKeepsOneMiBPlanIdentity) {
  InstallTestGraphics();
  auto image = rom_.vector();
  image.resize(test::GfxSheetTestRom::kRomSize);
  ASSERT_TRUE(rom_.LoadFromData(image).ok());
  FileBaseline();
  const auto plan =
      Plan(nlohmann::json::array({{{"op", "replace"},
                                   {"index", 0},
                                   {"before", Object(5, 10, 3)},
                                   {"object", Object(5, 12, 3)}}}));
  std::ofstream(plan_path_) << plan;
  const auto png = directory_ / "preview.png";
  handlers::DungeonRenderCommandHandler render;
  std::string report;
  const auto status = render.Run({"--room=0", "--output=" + png.string(),
                                  "--object-plan=" + plan_path_.string()},
                                 &rom_, &report);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_GT(std::filesystem::file_size(png), 0u);
  EXPECT_EQ(rom_.vector(), image);
  EXPECT_EQ(ReadBytes(source_), image);
  EXPECT_TRUE(Apply(plan, true).ok());
}

TEST_F(DungeonApplyObjectPlanTest, DryRunAndOneSaveReopenMatchPreviewExactly) {
  const auto plan = Edits();
  const auto staged = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(staged.ok()) << staged.status();
  ASSERT_TRUE(Apply(plan, false).ok());
  EXPECT_EQ(rom_.vector(), baseline_);
  EXPECT_EQ(ReadBytes(source_), baseline_);
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(directory_),
                          std::filesystem::directory_iterator()),
            2);
  std::string output;
  const auto status = Apply(plan, true, &output);
  ASSERT_TRUE(status.ok()) << status << output;
  EXPECT_EQ(rom_.vector(), staged->rom->vector());
  Rom disk;
  ASSERT_TRUE(disk.LoadFromFile(source_.string()).ok());
  EXPECT_EQ(disk.vector(), staged->rom->vector());
  EXPECT_FALSE(rom_.dirty());
  int backups = 0;
  for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
    if (entry.path().filename().string().find("source.sfc_backup_") == 0) {
      ++backups;
      EXPECT_EQ(ReadBytes(entry.path()), baseline_);
    }
  }
  EXPECT_EQ(backups, 1);
  EXPECT_NE(output.find("verified_reload"), std::string::npos);
}

TEST_F(DungeonApplyObjectPlanTest, RefusesStalePlanStreamObjectAndRoom) {
  auto stale_rom = Edits();
  stale_rom["rom_sha256"] = std::string(64, '0');
  auto stale_stream = Edits();
  stale_stream["object_stream_sha256"] = std::string(64, '0');
  auto stale_object = Edits();
  stale_object["edits"][0]["before"]["x"] = 11;
  auto wrong_room = Edits();
  wrong_room["room"] = 1;
  for (const auto& plan : {stale_rom, stale_stream, stale_object, wrong_room}) {
    EXPECT_TRUE(absl::IsFailedPrecondition(Apply(plan, true)));
    EXPECT_EQ(ReadBytes(source_), baseline_);
    EXPECT_EQ(rom_.vector(), baseline_);
  }
}

TEST_F(DungeonApplyObjectPlanTest, RefusesDirtyAndStaleDiskBaselines) {
  const auto plan = Edits();
  rom_.set_dirty(true);
  EXPECT_TRUE(absl::IsFailedPrecondition(Apply(plan, true)));
  rom_.set_dirty(false);
  auto changed = baseline_;
  changed[0x100] ^= 1;
  test::native_overworld::WriteBytes(source_, changed);
  EXPECT_TRUE(absl::IsFailedPrecondition(Apply(plan, true)));
  EXPECT_EQ(ReadBytes(source_), changed);
  EXPECT_EQ(rom_.vector(), baseline_);
}

TEST_F(DungeonApplyObjectPlanTest, RefusesHeaderOnlyStaleDiskBaseline) {
  auto changed = HeaderedBaseline();
  const auto plan = Edits();
  changed[17] ^= 1;
  test::native_overworld::WriteBytes(source_, changed);
  const auto status = Apply(plan, true);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(ReadBytes(source_), changed);
  EXPECT_EQ(rom_.vector(), baseline_);
}

TEST_F(DungeonApplyObjectPlanTest, HeaderedSavePreservesHeaderBackupAndReopen) {
  const auto original = HeaderedBaseline();
  const auto header = rom_.copier_header();
  const auto plan = Edits();
  const auto staged = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(staged.ok()) << staged.status();
  const auto status = Apply(plan, true);
  ASSERT_TRUE(status.ok()) << status;
  auto expected = header;
  expected.insert(expected.end(), staged->rom->vector().begin(),
                  staged->rom->vector().end());
  EXPECT_EQ(ReadBytes(source_), expected);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(source_.string()).ok());
  EXPECT_EQ(reopened.copier_header(), header);
  EXPECT_EQ(reopened.vector(), staged->rom->vector());
  int backups = 0;
  for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
    if (entry.path().filename().string().find("source.sfc_backup_") == 0) {
      ++backups;
      EXPECT_EQ(ReadBytes(entry.path()), original);
    }
  }
  EXPECT_EQ(backups, 1);
}

TEST_F(DungeonApplyObjectPlanTest,
       FailedAtomicSavePreservesOriginalAndCleansStage) {
  Rom::SetStagingFailureForTesting(true);
  EXPECT_FALSE(Apply(Edits(), true).ok());
  EXPECT_EQ(ReadBytes(source_), baseline_);
  EXPECT_EQ(rom_.vector(), baseline_);
  EXPECT_FALSE(rom_.dirty());
  for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
    EXPECT_EQ(entry.path().filename().string().find(".tmp"), std::string::npos);
  }
}

TEST_F(DungeonApplyObjectPlanTest, Native192SaveMatchesSamePreview) {
  NativeBaseline();
  const auto plan = Edits();
  const auto staged = handlers::StageDungeonRenderObjectPlan(rom_, 0, plan);
  ASSERT_TRUE(staged.ok()) << staged.status();
  const auto status = Apply(plan, true);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(ReadBytes(source_), staged->rom->vector());
  EXPECT_TRUE(handlers::IsNativeDungeonLayout(rom_));
}

TEST_F(DungeonApplyObjectPlanTest, NativeAtomicSaveFailurePreservesOriginal) {
  NativeBaseline();
  Rom::SetStagingFailureForTesting(true);
  EXPECT_FALSE(Apply(Edits(), true).ok());
  EXPECT_EQ(rom_.vector(), baseline_);
  EXPECT_EQ(ReadBytes(source_), baseline_);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_TRUE(handlers::IsNativeDungeonLayout(rom_));
}

TEST_F(DungeonApplyObjectPlanTest,
       ExplicitManifestRequiresObjectAllocationContract) {
  const auto manifest = directory_ / "manifest.json";
  {
    std::ofstream file(manifest);
    file << R"({"manifest_version":3})";
  }
  const auto status =
      Apply(Edits(), true, nullptr, {"--manifest=" + manifest.string()});
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_EQ(ReadBytes(source_), baseline_);
}

TEST_F(DungeonApplyObjectPlanTest,
       NativeFenceRefusesManifestAllocationInDescriptor) {
  NativeBaseline();
  // A shared stream forces relocation. The manifest intentionally offers the
  // native directory as allocation space; its contract cannot grant ownership.
  Long(kTable, PcToSnes(0x90100));
  Long(zelda3::kDoorPointers, PcToSnes(0x90108));
  FileBaseline();
  const auto snes = [](int pc) {
    return absl::StrFormat("0x%06X", PcToSnes(pc));
  };
  const nlohmann::json manifest = {
      {"manifest_version", 3},
      {"dungeon_stream_regions",
       {{"objects",
         {{"pointer_table", snes(kTable)},
          {"pointer_count", zelda3::kNumberOfRooms},
          {"pointer_encoding", "long24"},
          {"strategy", "copy_on_write"},
          {"data_regions",
           {{{"start", snes(0x90000)}, {"end", snes(0x90200)}},
            {{"start", snes(0x147000)}, {"end", snes(0x147400)}}}},
          {"allocation_regions",
           {{{"start", snes(0x147000)}, {"end", snes(0x147400)}}}}}}}}};
  const auto path = directory_ / "manifest.json";
  {
    std::ofstream file(path);
    file << manifest;
  }
  const auto plan = Plan(nlohmann::json::array(
      {{{"op", "append"}, {"object", Object(5, 10, 3)}}}));
  const auto status =
      Apply(plan, true, nullptr, {"--manifest=" + path.string()});
  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(rom_.vector(), baseline_);
  EXPECT_EQ(ReadBytes(source_), baseline_);
}

TEST(DungeonApplyObjectPlanSchemaTest, RegisteredAndDiscoverable) {
  const auto all_handlers = handlers::CreateCliCommandHandlers();
  const auto found = std::find_if(
      all_handlers.begin(), all_handlers.end(), [](const auto& handler) {
        return handler->GetName() == "dungeon-apply-object-plan";
      });
  ASSERT_NE(found, all_handlers.end());
  const auto schema =
      UsageParametersToJsonSchema(ParseUsageParameters((*found)->GetUsage()));
  EXPECT_TRUE(schema["properties"].contains("object-plan"));
  EXPECT_TRUE(schema["properties"].contains("manifest"));
  EXPECT_EQ(schema["properties"]["write"]["type"], "boolean");
}

// The wall metadata fixture alone has no native room object table.
constexpr int kRenderObjectTablePc = 0x70000;

std::vector<uint8_t> RenderableWallProfileRom() {
  auto bytes = zelda3::test::CompiledWallProfileRom();
  const auto put_pointer = [&](int pc, int target) {
    const auto snes = PcToSnes(target);
    for (int i = 0; i < 3; ++i) {
      bytes[pc + i] = static_cast<uint8_t>(snes >> (8 * i));
    }
  };
  put_pointer(zelda3::kRoomObjectPointer, kRenderObjectTablePc);
  for (int room = 0; room < zelda3::kLegacyDungeonRoomCount; ++room) {
    put_pointer(kRenderObjectTablePc + room * 3, 0x100000);
  }
  constexpr uint8_t empty[] = {0,    0,    0xFF, 0xFF, 0xFF,
                               0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  std::copy(std::begin(empty), std::end(empty), bytes.begin() + 0x100000);
  put_pointer(zelda3::kRoomObjectLayoutPointer, 0x100100);
  bytes[0x100100] = bytes[0x100101] = 0xFF;
  return bytes;
}

TEST(DungeonRenderWallKitTest,
     RenderServicePopulatesWallKitMetadataAndVanillaLeavesEmpty) {
  auto bytes = RenderableWallProfileRom();
  for (uint16_t i = 0; i < 20; ++i) {
    const uint16_t word =
        static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
    bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
    bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 29 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  data->paletteset_ids[0] = {0x02, 0, 0, 0};  // vanilla -> palette 1
  data->room_blockset_ids[0x17] = {0xFE, 0, 0x27, 0xF3};

  app::service::RenderService service(&rom, data.get());
  app::service::RenderRequest profiled_req;
  profiled_req.room_id = 0xBD;
  auto profiled = service.RenderDungeonRoom(profiled_req);
  ASSERT_TRUE(profiled.ok()) << profiled.status();
  const auto decoded = util::DecodePng(profiled->png_data);
  ASSERT_TRUE(decoded.ok()) << decoded.status();
  EXPECT_EQ(decoded->width, profiled->width);
  EXPECT_EQ(decoded->height, profiled->height);
  ASSERT_TRUE(profiled->wall_kit_profile.has_value());
  EXPECT_EQ(profiled->wall_kit_profile->profile_id, 1);
  EXPECT_EQ(profiled->wall_kit_profile->blockset, 0x17);
  EXPECT_EQ(profiled->wall_kit_profile->palette, 0x26);
  EXPECT_EQ(profiled->wall_kit_profile->slot6_high_palette, 3u);
  EXPECT_EQ(profiled->wall_kit_profile->class_words.size(), 1u);
  EXPECT_EQ(profiled->effective_blockset, 0x17);
  EXPECT_EQ(profiled->resolved_palette_id, 19);
  EXPECT_EQ(profiled->graphics_sheets[3], 0xFE);
  EXPECT_EQ(profiled->graphics_sheets[6], 0xF3);

  app::service::RenderRequest unprofiled_req;
  unprofiled_req.room_id = 0xBC;
  auto unprofiled = service.RenderDungeonRoom(unprofiled_req);
  ASSERT_TRUE(unprofiled.ok()) << unprofiled.status();
  EXPECT_FALSE(unprofiled->wall_kit_profile.has_value());
  EXPECT_EQ(unprofiled->resolved_palette_id, 1);
}

TEST(DungeonRenderWallKitTest,
     RenderServiceAdmitsCompiledObject32SlotsAndRestoresManagerState) {
  const auto prev_state = zelda3::CustomObjectManager::Get().SnapshotState();
  const bool prev_flag = core::FeatureFlags::get().kEnableCustomObjects;
  const std::filesystem::path custom_dir =
      std::filesystem::temp_directory_path() /
      ("yaze_render_obj32_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(custom_dir);
  absl::Cleanup cleanup = [&]() {
    core::FeatureFlags::get().kEnableCustomObjects = prev_flag;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    zelda3::CustomObjectManager::Get().RestoreState(prev_state);
    std::error_code ec;
    std::filesystem::remove_all(custom_dir, ec);
  };

  std::vector<std::string> files = {
      "furnace.bin",         "firewood.bin",        "ice_chair.bin",
      "track_floor_T_N.bin", "track_floor_T_S.bin", "track_floor_T_E.bin",
      "track_floor_T_W.bin", "track_T_N.bin",       "track_T_S.bin",
      "track_T_E.bin",       "track_T_W.bin",       "slot_0b.bin",
      "slot_0c.bin",         "slot_0d.bin",         "slot_0e.bin",
      "slot_0f.bin",
  };
  std::vector<std::vector<uint8_t>> payloads;
  for (size_t i = 0; i < files.size(); ++i) {
    std::vector<uint8_t> bin = {0x01, 0x00, static_cast<uint8_t>(0x30 + i),
                                0x28, 0x00, 0x00};
    std::ofstream out(custom_dir / files[i],
                      std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bin.data()), bin.size());
    payloads.push_back(std::move(bin));
  }

  auto bytes = RenderableWallProfileRom();
  for (uint16_t i = 0; i < 20; ++i) {
    const uint16_t word =
        static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
    bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
    bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  auto put16 = [&](size_t addr, uint16_t val) {
    bytes[addr] = static_cast<uint8_t>(val & 0xFF);
    bytes[addr + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  };
  constexpr size_t kWrapper = 0xB541;
  put16(0x8264, static_cast<uint16_t>(kWrapper));
  bytes[kWrapper + 0] = 0x22;
  bytes[kWrapper + 1] = 0x00;
  bytes[kWrapper + 2] = 0x81;
  bytes[kWrapper + 3] = 0x2C;
  bytes[kWrapper + 4] = 0x60;

  constexpr size_t kBankPc = 0x2C * 0x8000;
  constexpr size_t kHandlerPc = kBankPc + 0x0100;
  const std::vector<uint8_t> prologue = {
      0x8B, 0x4B, 0xAB, 0xDA, 0x64, 0x03, 0xA5, 0x00, 0x48, 0xA5, 0x02,
      0x48, 0xA5, 0xB2, 0x0A, 0x0A, 0x05, 0xB4, 0x0A, 0xAA, 0xBD};
  std::copy(prologue.begin(), prologue.end(), bytes.begin() + kHandlerPc);
  constexpr uint16_t kTableSnes = 0x8200;
  const uint16_t objects_snes =
      static_cast<uint16_t>(kTableSnes + 2 * payloads.size());
  put16(kHandlerPc + 21, kTableSnes);
  bytes[kHandlerPc + 23] = 0xAA;
  bytes[kHandlerPc + 24] = 0xBD;
  put16(kHandlerPc + 25, objects_snes);
  const size_t table_pc = kBankPc + (kTableSnes & 0x7FFFu);
  const size_t objects_pc = kBankPc + (objects_snes & 0x7FFFu);
  size_t next_offset = 0;
  for (size_t i = 0; i < payloads.size(); ++i) {
    put16(table_pc + 2 * i, static_cast<uint16_t>(next_offset));
    std::copy(payloads[i].begin(), payloads[i].end(),
              bytes.begin() + objects_pc + next_offset);
    next_offset += payloads[i].size();
  }

  // Place object 0x32 subtype 0x0F in room 0xBC's object stream.
  constexpr size_t kRoomStreamPc = 0x100200;
  const uint32_t ptr_pc = kRenderObjectTablePc + 0xBC * 3;
  bytes[ptr_pc + 0] = 0x00;
  bytes[ptr_pc + 1] = 0x82;
  bytes[ptr_pc + 2] = 0x20;  // $20:8200 -> PC 0x100200
  const auto encoded =
      zelda3::RoomObject(0x32, 6, 8, 0x0F, 0).EncodeObjectToBytes();
  bytes[kRoomStreamPc + 0] = 0x00;
  bytes[kRoomStreamPc + 1] = 0x00;
  bytes[kRoomStreamPc + 2] = encoded.b1;
  bytes[kRoomStreamPc + 3] = encoded.b2;
  bytes[kRoomStreamPc + 4] = encoded.b3;
  // Include all three list terminators and the empty door list.
  std::copy_n(bytes.begin() + 0x100002, 8, bytes.begin() + kRoomStreamPc + 5);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 29 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  data->paletteset_ids[0] = {0x02, 0, 0, 0};

  core::FeatureFlags::get().kEnableCustomObjects = true;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  auto& custom = zelda3::CustomObjectManager::Get();
  custom.Initialize(custom_dir.string());
  custom.SetObjectFileMap({{0x32, files}});
  // Capacity stays 11 before scoped render admission.
  ASSERT_EQ(zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(0x32),
            11);

  app::service::RenderService service(&rom, data.get());
  app::service::RenderRequest req;
  req.room_id = 0xBC;
  auto res = service.RenderDungeonRoom(req);
  ASSERT_TRUE(res.ok()) << res.status();
  EXPECT_EQ(res->project_objects_without_data, 0);
  // Scoped admission restores prior manager count on exit.
  EXPECT_EQ(zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(0x32),
            11);
}

TEST(DungeonRenderWallKitTest,
     LegacyTilePatternsOverrideWallKitUnlessSuppressed) {
  const auto prev_state = zelda3::CustomObjectManager::Get().SnapshotState();
  const absl::Cleanup restore_custom = [&]() {
    zelda3::CustomObjectManager::Get().RestoreState(prev_state);
  };

  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("yaze_wall_kit_legacy_" + std::to_string(nonce));
  ASSERT_TRUE(std::filesystem::create_directories(dir));
  const absl::Cleanup cleanup_dir = [&]() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  };

  const std::filesystem::path patterns_path = dir / "house_walls.asm";
  {
    std::ofstream out(patterns_path);
    ASSERT_TRUE(out.is_open());
    // Patch object 0x002 (PC 0x1E1A -> SNES $009E1A) to use palette row 2
    // ($0802) instead of ROM's palette row 1 ($0402). Room 0xBD's WallSel
    // profile omits object 0x002 from class_words.
    out << "org $009E1A\ndw $0802, $0802\n";
  }

  auto build_bytes = [&]() {
    auto fixture = test::BuildOracleGfxSheetTestRom();
    auto bytes = std::move(fixture.bytes);
    const auto wkpm = zelda3::test::CompiledWallProfileRom();
    if (bytes.size() < wkpm.size()) {
      bytes.resize(wkpm.size(), 0);
    }
    // Copy WKPM hook ($00:E636) and metadata/tables in bank $44 ($220000..).
    std::copy_n(wkpm.begin() + 0x6636, 4, bytes.begin() + 0x6636);
    std::copy(wkpm.begin() + 0x226000, wkpm.begin() + 0x226800,
              bytes.begin() + 0x226000);

    // Point gfx groups main table to $00:E073 (PC 0x6073) safely before 0x6636.
    bytes[zelda3::kGfxGroupsPointer] = 0x73;
    bytes[zelda3::kGfxGroupsPointer + 1] = 0xE0;
    // Set non-zero sheet indices on room blockset 0x17 too.
    bytes[0x6073 + 0x17 * 4 + 0] = 0x00;

    // Distinct dungeon palettes so palette row 1 ($0402) vs row 2 ($0802)
    // render visibly different pixels.
    for (uint16_t i = 0; i < 20; ++i) {
      const uint16_t word =
          static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
      bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
      bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] =
          (word >> 8) & 0xFF;
    }
    for (int i = 0; i < 20; ++i) {
      for (int c = 0; c < 90; ++c) {
        const size_t pc = zelda3::kDungeonsPalettes +
                          static_cast<size_t>(i) * 180 +
                          static_cast<size_t>(c) * 2;
        const uint16_t color =
            static_cast<uint16_t>(((i + 1) * 0x0421 + c * 0x0143) & 0x7FFF);
        bytes[pc] = color & 0xFF;
        bytes[pc + 1] = (color >> 8) & 0xFF;
      }
    }

    // Room header pointer table at $01:8000 (PC 0x008000 -> no wait, put at
    // $02:8000 PC 0x010000 so it doesn't overlap kRoomObjectSubtype1=0x8000).
    bytes[zelda3::kRoomHeaderPointer] = 0x00;
    bytes[zelda3::kRoomHeaderPointer + 1] = 0x80;
    bytes[zelda3::kRoomHeaderPointer + 2] = 0x02;
    bytes[zelda3::kRoomHeaderPointerBank] = 0x02;
    for (int room : {0xBC, 0xBD}) {
      bytes[0x010000 + room * 2] = 0x00;
      bytes[0x010000 + room * 2 + 1] = 0x90;  // $02:9000 -> PC 0x011000
    }

    // Object 0x002: offset 0x02C8 from kRoomObjectTileAddress (0x1B52) ->
    // 0x1E1A ($00:9E1A), routine 0 (1x2 horizontal).
    bytes[zelda3::kRoomObjectSubtype1 + 0x002 * 2] = 0xC8;
    bytes[zelda3::kRoomObjectSubtype1 + 0x002 * 2 + 1] = 0x02;
    bytes[zelda3::kRoomObjectSubtype1 + 0x200 + 0x002 * 2] = 0x00;
    bytes[zelda3::kRoomObjectSubtype1 + 0x200 + 0x002 * 2 + 1] = 0x00;
    bytes[0x1E1A + 0] = 0x02;
    bytes[0x1E1A + 1] = 0x04;  // $0402
    bytes[0x1E1A + 2] = 0x02;
    bytes[0x1E1A + 3] = 0x04;  // $0402

    // Point kRoomObjectPointer (0x874C) -> $0E:8000 (PC 0x070000) and default
    // every room to an empty room stream at $20:8000 (PC 0x100000).
    bytes[zelda3::kRoomObjectPointer + 0] = 0x00;
    bytes[zelda3::kRoomObjectPointer + 1] = 0x80;
    bytes[zelda3::kRoomObjectPointer + 2] = 0x0E;
    constexpr int kRoomObjTablePc = 0x070000;
    for (int r = 0; r < zelda3::kLegacyDungeonRoomCount; ++r) {
      const int ptr_pc = kRoomObjTablePc + r * 3;
      bytes[ptr_pc + 0] = 0x00;
      bytes[ptr_pc + 1] = 0x80;
      bytes[ptr_pc + 2] = 0x20;
    }
    // Empty object stream (floor=0, layout=0, 3 lists terminated).
    bytes[0x100000] = 0x00;
    bytes[0x100001] = 0x00;
    bytes[0x100002] = 0xFF;
    bytes[0x100003] = 0xFF;
    bytes[0x100004] = 0xFF;
    bytes[0x100005] = 0xFF;
    bytes[0x100006] = 0xF0;
    bytes[0x100007] = 0xFF;
    bytes[0x100008] = 0xFF;
    bytes[0x100009] = 0xFF;

    // Layout 0 empty stream terminated cleanly at $20:8100 (PC 0x100100).
    const int layout_ptr_pc = zelda3::kRoomObjectLayoutPointer;
    for (int l = 0; l < 8; ++l) {
      bytes[layout_ptr_pc + l * 3 + 0] = 0x00;
      bytes[layout_ptr_pc + l * 3 + 1] = 0x81;
      bytes[layout_ptr_pc + l * 3 + 2] = 0x20;
    }
    bytes[0x100100] = 0xFF;
    bytes[0x100101] = 0xFF;

    // Room 0xBC & 0xBD object streams with object 0x002 at (4, 4).
    const auto encoded =
        zelda3::RoomObject(0x002, 4, 4, 2, 0).EncodeObjectToBytes();
    struct RoomStreamSpec {
      int room_id;
      int stream_pc;
      uint8_t addr_lo;
    };
    for (const auto& spec : std::array<RoomStreamSpec, 2>{
             {{0xBC, 0x100200, 0x02}, {0xBD, 0x100400, 0x04}}}) {
      const int ptr_pc = kRoomObjTablePc + spec.room_id * 3;
      bytes[ptr_pc + 0] = 0x00;
      bytes[ptr_pc + 1] = static_cast<uint8_t>(0x80 | spec.addr_lo);
      bytes[ptr_pc + 2] = 0x20;
      bytes[spec.stream_pc + 0] = 0x00;
      bytes[spec.stream_pc + 1] = 0x00;
      bytes[spec.stream_pc + 2] = encoded.b1;
      bytes[spec.stream_pc + 3] = encoded.b2;
      bytes[spec.stream_pc + 4] = encoded.b3;
      bytes[spec.stream_pc + 5] = 0xFF;
      bytes[spec.stream_pc + 6] = 0xFF;
      bytes[spec.stream_pc + 7] = 0xFF;
      bytes[spec.stream_pc + 8] = 0xFF;
    }
    return bytes;
  };

  const auto bytes = build_bytes();
  const std::filesystem::path rom_path = dir / "wallkit.sfc";
  {
    std::ofstream out(rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  }

  // 1. Direct RenderService check on room 0xBD (profile 1, unmapped obj 0x002).
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto data = std::make_unique<zelda3::GameData>();
  ASSERT_TRUE(zelda3::LoadGameData(rom, *data).ok());
  // Ensure nonzero pixels in tile 2 of sheet 0 and 0xFE for any blockset.
  for (int sheet : {0, 0xFE, 0xF3}) {
    std::fill_n(data->graphics_buffer.begin() + sheet * 4096 + 2 * 64, 64,
                static_cast<uint8_t>(3));
  }
  {
    auto& custom = zelda3::CustomObjectManager::Get();
    custom.SetTilePatternsSource("");
    app::service::RenderService service(&rom, data.get());
    app::service::RenderRequest baseline_req;
    baseline_req.room_id = 0xBD;
    auto baseline = service.RenderDungeonRoom(baseline_req);
    ASSERT_TRUE(baseline.ok()) << baseline.status();
    EXPECT_FALSE(baseline->legacy_tile_patterns_active);

    custom.SetTilePatternsSource(patterns_path.string());
    app::service::RenderRequest overridden_req;
    overridden_req.room_id = 0xBD;
    auto overridden = service.RenderDungeonRoom(overridden_req);
    ASSERT_TRUE(overridden.ok()) << overridden.status();
    EXPECT_TRUE(overridden->legacy_tile_patterns_active);
    EXPECT_NE(overridden->png_data, baseline->png_data);

    app::service::RenderRequest suppressed_req;
    suppressed_req.room_id = 0xBD;
    suppressed_req.ignore_legacy_tile_patterns = true;
    auto suppressed = service.RenderDungeonRoom(suppressed_req);
    ASSERT_TRUE(suppressed.ok()) << suppressed.status();
    EXPECT_TRUE(suppressed->legacy_tile_patterns_configured);
    EXPECT_FALSE(suppressed->legacy_tile_patterns_active);
    EXPECT_TRUE(suppressed->legacy_tile_patterns_ignored);
    EXPECT_EQ(suppressed->png_data, baseline->png_data);
    // CustomObjectManager tile patterns source restored on exit.
    ASSERT_TRUE(custom.GetTilePatterns().ok());
    EXPECT_NE(*custom.GetTilePatterns(), nullptr);
    custom.SetTilePatternsSource("");
  }

  // 2. End-to-end CLI dungeon-render JSON & PNG check with --project-context.
  project::YazeProject proj_legacy;
  ASSERT_TRUE(proj_legacy.Create("wall_sel_legacy", dir.string()).ok());
  proj_legacy.custom_objects_folder.clear();
  proj_legacy.custom_object_files.clear();
  proj_legacy.dungeon_tile_patterns = patterns_path.string();
  ASSERT_TRUE(proj_legacy.Save().ok());

  project::YazeProject proj_clean;
  ASSERT_TRUE(proj_clean.Create("wall_sel_clean", dir.string()).ok());
  proj_clean.custom_objects_folder.clear();
  proj_clean.custom_object_files.clear();
  proj_clean.dungeon_tile_patterns.clear();
  ASSERT_TRUE(proj_clean.Save().ok());

  handlers::DungeonRenderCommandHandler handler;
  const auto read_file = [](const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
  };

  const std::filesystem::path png_clean = dir / "bd_clean.png";
  const std::filesystem::path png_overridden = dir / "bd_overridden.png";
  const std::filesystem::path png_suppressed = dir / "bd_suppressed.png";
  const std::filesystem::path png_bc = dir / "bc_legacy.png";

  {
    std::string out;
    ASSERT_TRUE(
        handler
            .Run({"--rom=" + rom_path.string(),
                  "--project-context=" + proj_clean.filepath, "--room=0xBD",
                  "--output=" + png_clean.string(), "--format=json"},
                 nullptr, &out)
            .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "compiled_wall_kit");
    EXPECT_FALSE(json.at("legacy_tile_patterns_override_detected"));
    EXPECT_FALSE(json.at("legacy_tile_patterns_configured"));
    EXPECT_FALSE(json.at("legacy_tile_patterns_ignored"));
  }

  {
    std::string out;
    ASSERT_TRUE(
        handler
            .Run({"--rom=" + rom_path.string(),
                  "--project-context=" + proj_legacy.filepath, "--room=0xBD",
                  "--output=" + png_overridden.string(), "--format=json"},
                 nullptr, &out)
            .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"),
              "compiled_wall_kit_with_legacy_tile_patterns");
    EXPECT_TRUE(json.at("legacy_tile_patterns_override_detected"));
    EXPECT_TRUE(json.at("legacy_tile_patterns_configured"));
    EXPECT_FALSE(json.at("legacy_tile_patterns_ignored"));
  }

  {
    std::string out;
    ASSERT_TRUE(handler
                    .Run({"--rom=" + rom_path.string(),
                          "--project-context=" + proj_legacy.filepath,
                          "--room=0xBD", "--output=" + png_suppressed.string(),
                          "--ignore-legacy-tile-patterns", "--format=json"},
                         nullptr, &out)
                    .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "compiled_wall_kit");
    EXPECT_FALSE(json.at("legacy_tile_patterns_override_detected"));
    EXPECT_TRUE(json.at("legacy_tile_patterns_configured"));
    EXPECT_TRUE(json.at("legacy_tile_patterns_ignored"));
  }

  EXPECT_NE(read_file(png_overridden), read_file(png_clean));
  EXPECT_EQ(read_file(png_suppressed), read_file(png_clean));

  {
    std::string out;
    ASSERT_TRUE(
        handler
            .Run({"--rom=" + rom_path.string(),
                  "--project-context=" + proj_legacy.filepath, "--room=0xBC",
                  "--output=" + png_bc.string(), "--format=json"},
                 nullptr, &out)
            .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "legacy_tile_patterns");
    EXPECT_FALSE(json.at("legacy_tile_patterns_override_detected"));
    EXPECT_TRUE(json.at("legacy_tile_patterns_configured"));
    EXPECT_FALSE(json.at("legacy_tile_patterns_ignored"));
  }

  {
    std::string out;
    EXPECT_TRUE(absl::IsInvalidArgument(
        handler.Run({"--rom=" + rom_path.string(), "--room=0xBD",
                     "--output=" + (dir / "bad.png").string(),
                     "--ignore-legacy-tile-patterns=true"},
                    nullptr, &out)));
  }
}

TEST(DungeonRenderAnimatedSheetTest,
     RenderServiceReportsAndOverridesAnimatedSheetAndFrame) {
  auto bytes = RenderableWallProfileRom();
  constexpr size_t kOperandPc = 0x10275;  // LDA.l operand at USDASM $028275.
  constexpr size_t kTablePc = 0x180000;
  const uint32_t table_snes = PcToSnes(kTablePc);
  for (int byte = 0; byte < 3; ++byte) {
    bytes[kOperandPc + byte] = static_cast<uint8_t>(table_snes >> (byte * 8));
  }
  bytes[kTablePc + 0] = 0x5F;
  for (uint16_t i = 0; i < 20; ++i) {
    const uint16_t word =
        static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
    bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
    bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] = (word >> 8) & 0xFF;
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 29 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  data->paletteset_ids[0] = {0x02, 0, 0, 0};

  app::service::RenderService service(&rom, data.get());
  app::service::RenderRequest table_req;
  table_req.room_id = 0xBC;
  auto table_res = service.RenderDungeonRoom(table_req);
  ASSERT_TRUE(table_res.ok()) << table_res.status();
  EXPECT_EQ(table_res->resolved_animated_sheet, 0x5F);
  EXPECT_EQ(table_res->animated_frame, 0);

  app::service::RenderRequest override_req;
  override_req.room_id = 0xBC;
  override_req.animated_sheet = 0x5D;
  override_req.animated_frame = 2;
  auto override_res = service.RenderDungeonRoom(override_req);
  ASSERT_TRUE(override_res.ok()) << override_res.status();
  EXPECT_EQ(override_res->resolved_animated_sheet, 0x5D);
  EXPECT_EQ(override_res->animated_frame, 2);
}

TEST(DungeonRenderOosr2Test, RendersExpandedRoomsAndRejectsUnstagedSlots) {
  std::vector<uint8_t> bytes(0x240000, 0);
  const auto put16 = [&](size_t pc, uint32_t v) {
    bytes[pc] = v & 0xFF;
    bytes[pc + 1] = (v >> 8) & 0xFF;
  };
  const auto put24 = [&](size_t pc, uint32_t v) {
    put16(pc, v);
    bytes[pc + 2] = (v >> 16) & 0xFF;
  };
  // Descriptor: OOSR v2, 0x150 rooms, split at 0x140.
  constexpr uint8_t descriptor[] = {'O',  'O',  'S',  'R', 2,    0,    0x50, 1,
                                    0xBC, 0xEA, 9,    0,   0xA0, 0xFE, 0x0F, 0,
                                    0xFF, 0,    0x40, 1,   0,    0xFE, 0x22, 0,
                                    0,    0xEC, 9,    0,   0xF0, 0xFE, 0x0F, 0};
  std::copy(std::begin(descriptor), std::end(descriptor),
            bytes.begin() + zelda3::kExpandedRoomMetadataPc);
  // Contiguous object table (rooms 0x000..0x13F) at $1F:8000, sprite table
  // at $09:8000.
  put24(zelda3::kRoomObjectPointer, PcToSnes(0x0F8000));
  put16(zelda3::kRoomsSpritePointer, 0x8000);
  for (uint16_t i = 0; i < 20; ++i) {
    put16(zelda3::kDungeonPalettePointerTable + i * 2,
          i * zelda3::kDungeonPaletteBytes);
  }

  // 0x045: original; 0x130: v1 extension (contiguous object table, extended
  // sprite table); 0x14C: high split half. 0x14D stays unstaged.
  struct Staged {
    int room;
    uint8_t palette;
    uint8_t blockset;
    uint8_t object_x;
  };
  const Staged staged[] = {
      {0x045, 2, 3, 0x08}, {0x130, 3, 4, 0x0C}, {0x14C, 4, 5, 0x10}};
  for (size_t i = 0; i < std::size(staged); ++i) {
    const auto& s = staged[i];
    const bool high = s.room >= zelda3::Oosr2RoomInspection::kSplit;
    const uint32_t header_snes = 0x9000 + 0x20 * i;
    const uint32_t stream_pc = 0x0F9000 + 0x40 * i;
    const uint32_t door_pc = 0x0F9800;
    const uint32_t sprite_pc = 0x049000 + 0x10 * i;
    put16(zelda3::Oosr2RoomInspection::HeaderSlot(s.room), header_snes);
    const size_t header_pc = SnesToPc(0x220000 | header_snes);
    bytes[header_pc + 1] = s.palette;
    bytes[header_pc + 2] = s.blockset;
    put24(zelda3::Oosr2RoomInspection::ObjectSlot(s.room), PcToSnes(stream_pc));
    put24(zelda3::Oosr2RoomInspection::DoorSlot(s.room), PcToSnes(door_pc));
    const size_t sprite_slot = s.room < zelda3::kLegacyDungeonRoomCount
                                   ? 0x048000 + 2 * s.room
                                   : (high ? 0x04EC00 + 2 * (s.room - 0x140)
                                           : 0x04EABC + 2 * (s.room - 0x128));
    put16(sprite_slot, 0x8000 | (sprite_pc & 0x7FFF));
    // floor/layout, one layer-1 wall object, three layer terminators.
    const uint8_t stream[] = {0,    0,    s.object_x, 0x08, 0x01, 0xFF,
                              0xFF, 0xFF, 0xFF,       0xFF, 0xFF};
    std::copy(std::begin(stream), std::end(stream), bytes.begin() + stream_pc);
    const uint8_t sprites[] = {0x00, 0x08, 0x0A, 0x01, 0xFF};
    std::copy(std::begin(sprites), std::end(sprites),
              bytes.begin() + sprite_pc);
  }
  bytes[0x0F9800] = 0xFF;
  bytes[0x0F9801] = 0xFF;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const auto before = rom.vector();

  const auto inspection = zelda3::Oosr2RoomInspection::Open(rom.vector());
  ASSERT_TRUE(inspection.ok()) << inspection.status();
  for (const int room : {0x130, 0x14C}) {
    const auto info = inspection->Read(room);
    ASSERT_TRUE(info.ok()) << info.status();
    EXPECT_TRUE(info->staged) << std::hex << room;
  }
  const auto unstaged_info = inspection->Read(0x14D);
  ASSERT_TRUE(unstaged_info.ok()) << unstaged_info.status();
  EXPECT_FALSE(unstaged_info->staged);

  // The CPU loader reads the right header/object/sprite slot for each half.
  for (const auto& s : staged) {
    SCOPED_TRACE(s.room);
    auto room = zelda3::LoadRoomFromRom(&rom, s.room);
    room.LoadSprites();
    EXPECT_EQ(room.palette(), s.palette);
    EXPECT_EQ(room.blockset(), s.blockset);
    ASSERT_EQ(room.GetTileObjects().size(), 1u);
    EXPECT_EQ(room.GetTileObjects()[0].id_, 0x01);
    EXPECT_EQ(room.GetSprites().size(), 1u);
  }
  // Unstaged and fixed-cap table rooms load as empty without failing.
  auto unstaged_room = zelda3::LoadRoomFromRom(&rom, 0x14D);
  unstaged_room.LoadSprites();
  EXPECT_TRUE(unstaged_room.GetTileObjects().empty());
  EXPECT_TRUE(unstaged_room.GetSprites().empty());

  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 29 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  app::service::RenderService service(&rom, data.get());
  for (const auto& s : staged) {
    SCOPED_TRACE(s.room);
    app::service::RenderRequest request;
    request.room_id = s.room;
    const auto result = service.RenderDungeonRoom(request);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_GT(result->width, 0);
    EXPECT_FALSE(result->png_data.empty());
  }

  app::service::RenderRequest unstaged;
  unstaged.room_id = 0x14D;
  const auto unstaged_result = service.RenderDungeonRoom(unstaged);
  EXPECT_TRUE(absl::IsFailedPrecondition(unstaged_result.status()))
      << unstaged_result.status();
  EXPECT_NE(unstaged_result.status().message().find(
                "OOSR v2 expanded room 0x14D is not staged (null header)"),
            absl::string_view::npos)
      << unstaged_result.status();

  app::service::RenderRequest outside;
  outside.room_id = 0x150;
  EXPECT_TRUE(
      absl::IsInvalidArgument(service.RenderDungeonRoom(outside).status()));
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonRenderWallKitTest, ProjectWallKitFallbackAndWsr2RenderCleanly) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("yaze_proj_wallkit_cli_" + std::to_string(now));
  std::filesystem::create_directories(dir / "Dungeons" / "Data" /
                                      "wall_profiles");
  std::filesystem::create_directories(dir / "Dungeons" / "Data" / "kits");
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  };

  auto read_file = [](const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
  };

  auto build_base_rom = [&]() {
    auto fixture = test::BuildOracleGfxSheetTestRom();
    auto bytes = std::move(fixture.bytes);
    if (bytes.size() < 0x240000) {
      bytes.resize(0x240000, 0);
    }
    bytes[zelda3::kGfxGroupsPointer] = 0x73;
    bytes[zelda3::kGfxGroupsPointer + 1] = 0xE0;
    for (uint16_t i = 0; i < 20; ++i) {
      const uint16_t word =
          static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
      bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
      bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] =
          (word >> 8) & 0xFF;
    }
    for (int i = 0; i < 20; ++i) {
      for (int c = 0; c < 90; ++c) {
        const size_t pc = zelda3::kDungeonsPalettes +
                          static_cast<size_t>(i) * 180 +
                          static_cast<size_t>(c) * 2;
        const uint16_t color =
            static_cast<uint16_t>(((i + 1) * 0x0421 + c * 0x0143) & 0x7FFF);
        bytes[pc] = color & 0xFF;
        bytes[pc + 1] = (color >> 8) & 0xFF;
      }
    }
    bytes[zelda3::kRoomHeaderPointer] = 0x00;
    bytes[zelda3::kRoomHeaderPointer + 1] = 0x80;
    bytes[zelda3::kRoomHeaderPointer + 2] = 0x02;
    bytes[zelda3::kRoomHeaderPointerBank] = 0x02;
    bytes[0x010000 + 0x05 * 2] = 0x00;
    bytes[0x010000 + 0x05 * 2 + 1] = 0x90;  // $02:9000

    bytes[zelda3::kRoomObjectSubtype1 + 0x002 * 2] = 0xC8;
    bytes[zelda3::kRoomObjectSubtype1 + 0x002 * 2 + 1] = 0x02;
    bytes[zelda3::kRoomObjectSubtype1 + 0x200 + 0x002 * 2] = 0x00;
    bytes[zelda3::kRoomObjectSubtype1 + 0x200 + 0x002 * 2 + 1] = 0x00;
    for (int i = 0; i < 8; ++i) {
      bytes[0x1E1A + i * 2 + 0] = 0x02;
      bytes[0x1E1A + i * 2 + 1] = 0x0C;
    }

    bytes[zelda3::kRoomObjectPointer + 0] = 0x00;
    bytes[zelda3::kRoomObjectPointer + 1] = 0x80;
    bytes[zelda3::kRoomObjectPointer + 2] = 0x0E;
    constexpr int kRoomObjTablePc = 0x070000;
    for (int r = 0; r < zelda3::kLegacyDungeonRoomCount; ++r) {
      bytes[kRoomObjTablePc + r * 3 + 0] = 0x00;
      bytes[kRoomObjTablePc + r * 3 + 1] = 0x80;
      bytes[kRoomObjTablePc + r * 3 + 2] = 0x20;
    }
    bytes[0x100000] = 0x00;
    bytes[0x100001] = 0x00;
    bytes[0x100002] = 0xFF;
    bytes[0x100003] = 0xFF;
    bytes[0x100004] = 0xFF;
    bytes[0x100005] = 0xFF;
    bytes[0x100006] = 0xF0;
    bytes[0x100007] = 0xFF;
    bytes[0x100008] = 0xFF;
    bytes[0x100009] = 0xFF;
    for (int l = 0; l < 8; ++l) {
      bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 0] = 0x00;
      bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 1] = 0x81;
      bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 2] = 0x20;
    }
    bytes[0x100100] = 0xFF;
    bytes[0x100101] = 0xFF;

    const auto encoded =
        zelda3::RoomObject(0x002, 4, 4, 2, 0).EncodeObjectToBytes();
    bytes[kRoomObjTablePc + 0x05 * 3 + 0] = 0x00;
    bytes[kRoomObjTablePc + 0x05 * 3 + 1] = 0x82;
    bytes[kRoomObjTablePc + 0x05 * 3 + 2] = 0x20;
    bytes[0x100200] = 0x00;
    bytes[0x100201] = 0x00;
    bytes[0x100202] = encoded.b1;
    bytes[0x100203] = encoded.b2;
    bytes[0x100204] = encoded.b3;
    bytes[0x100205] = 0xFF;
    bytes[0x100206] = 0xFF;
    bytes[0x100207] = 0xFF;
    bytes[0x100208] = 0xFF;
    bytes[0x100209] = 0xFF;
    bytes[0x10020A] = 0xFF;
    return bytes;
  };

  {
    std::ofstream out(dir / "Dungeons" / "Data" / "wall_profiles" /
                      "wall_profiles.json");
    out << R"({
      "profiles": [
        {"id": 1, "name": "test_kit", "words": "test_kit.words.json", "kit": "test_kit"}
      ],
      "groups": [
        {"name": "test_group", "profile": "test_kit", "rooms": ["005"]}
      ]
    })";
  }
  {
    std::ofstream out(dir / "Dungeons" / "Data" / "wall_profiles" /
                      "test_kit.words.json");
    out << R"({"profile": "test_kit", "classes": {"001": ["$0C00", "$0C00", "$0C00", "$0C00", "$0C00", "$0C00", "$0C00", "$0C00"]}})";
  }
  {
    std::ofstream out(dir / "Dungeons" / "Data" / "kits" /
                      "test_kit.slot0.txt");
    for (int r = 0; r < 32; ++r) {
      out << std::string(128, '5') << '\n';
    }
  }
  {
    std::ofstream out(dir / "Dungeons" / "Data" / "kits" / "test_kit.kit.json");
    out << R"({
      "kit": "test_kit",
      "sync_style": "0x83",
      "sheets": [
        {"slot": 0, "sheet": null, "remap_from": "0x00", "copy_of": "0x00", "source": "test_kit.slot0.txt"}
      ],
      "expanded_palette": {
        "copy_of": "0x00",
        "copy_offset": "0x0000",
        "splices": [{"first": 15, "words": ["$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00", "$7C00"]}]
      }
    })";
  }

  project::YazeProject proj;
  proj.filepath = (dir / "test.yaze").string();
  proj.code_folder = dir.string();
  ASSERT_TRUE(proj.Save().ok());

  const auto base_bytes = build_base_rom();
  const std::filesystem::path base_rom_path = dir / "base.sfc";
  {
    std::ofstream out(base_rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(base_bytes.data()),
              static_cast<std::streamsize>(base_bytes.size()));
    ASSERT_TRUE(out.good());
  }

  handlers::DungeonRenderCommandHandler handler;
  const auto png_proj = dir / "proj.png";
  const auto png_disabled = dir / "no_kit.png";
  {
    std::string out;
    ASSERT_TRUE(handler
                    .Run({"--rom=" + base_rom_path.string(),
                          "--project-context=" + proj.filepath, "--room=0x05",
                          "--output=" + png_proj.string(), "--format=json"},
                         nullptr, &out)
                    .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "project_wall_kit");
    EXPECT_EQ(json.at("wall_kit_profile").at("profile_name"), "test_kit");
    EXPECT_EQ(json.at("wall_kit_profile").at("kit_name"), "test_kit");
    EXPECT_EQ(json.at("wall_kit_profile").at("sync_style"), "0x83");
    EXPECT_EQ(json.at("wall_kit_profile").at("sheet_overrides"), 1);
    EXPECT_TRUE(json.at("wall_kit_profile").at("expanded_palette"));
  }
  {
    std::string out;
    ASSERT_TRUE(handler
                    .Run({"--rom=" + base_rom_path.string(),
                          "--project-context=" + proj.filepath, "--room=0x05",
                          "--output=" + png_disabled.string(),
                          "--no-project-wall-kits", "--format=json"},
                         nullptr, &out)
                    .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "vanilla");
    EXPECT_FALSE(json.contains("wall_kit_profile"));
  }
  EXPECT_NE(read_file(png_proj), read_file(png_disabled));

  {
    std::string out;
    EXPECT_TRUE(absl::IsInvalidArgument(
        handler.Run({"--rom=" + base_rom_path.string(), "--room=0x05",
                     "--output=" + (dir / "bad.png").string(),
                     "--no-project-wall-kits=true"},
                    nullptr, &out)));
  }

  // Upgrade copy of base ROM with compiled WSR2 header + compressed row remap
  // and expanded palette; verify it renders natively without --project-context.
  auto wsr2_bytes = base_bytes;
  auto pc = [](uint32_t snes) {
    return ((snes >> 16) & 0x7Fu) * 0x8000u + (snes & 0x7FFFu);
  };
  auto put = [&](uint32_t snes, uint32_t val, int n) {
    const uint32_t offset = pc(snes);
    for (int i = 0; i < n; ++i) {
      wsr2_bytes[offset + i] = static_cast<uint8_t>((val >> (8 * i)) & 0xFF);
    }
  };
  const auto wkpm = zelda3::test::CompiledWallProfileRom();
  std::copy_n(wkpm.begin() + 0x6636, 4, wsr2_bytes.begin() + 0x6636);
  std::copy(wkpm.begin() + 0x226000, wkpm.begin() + 0x226800,
            wsr2_bytes.begin() + 0x226000);
  // Point room 0x05 (note: CompiledWallProfileRom binds 0xBD to profile 1;
  // also bind room 0x05 to profile 1 and upgrade WSR1->WSR2).
  put(0x44E005, 1, 1);
  std::copy_n("WSR2", 4, wsr2_bytes.begin() + pc(0x44E600));
  put(0x44E600 + 40, 1, 1);         // row_remap_count = 1
  put(0x44E600 + 41, 0, 1);         // sync_remap_count = 0
  put(0x44E600 + 42, 1, 1);         // expanded_palette_count = 1
  put(0x44E600 + 43, 0x44E800, 3);  // profile_sync_style
  put(0x44E600 + 46, 0x44E810, 3);  // row_remap_table
  put(0x44E600 + 49, 0x44E820, 3);  // sync_remap_table
  put(0x44E600 + 52, 0x44E830, 3);  // expanded_palette_table
  put(0x44E800, 0x83, 1);           // Profile 1 sync_style = 0x83

  std::vector<uint8_t> raw_3bpp(0x600, 0x77);
  int packed_size = 0;
  auto packed = gfx::HyruleMagicCompress(
      raw_3bpp.data(), static_cast<int>(raw_3bpp.size()), &packed_size, 0);
  ASSERT_GT(packed_size, 0);
  std::copy(packed.begin(), packed.begin() + packed_size,
            wsr2_bytes.begin() + pc(0x44E900));
  put(0x44E810, 0x17, 1);      // row 0x17
  put(0x44E811, 0x00, 1);      // remap_from 0x00
  put(0x44E812, 0x44E900, 3);  // stream

  put(0x44E830, 0x83, 1);      // sync_style 0x83
  put(0x44E831, 0x44EA00, 3);  // 90-word palette
  for (size_t i = 0; i < 90; ++i) {
    put(0x44EA00 + static_cast<uint32_t>(i * 2),
        static_cast<uint32_t>(0x3800 + i), 2);
  }

  const std::filesystem::path wsr2_rom_path = dir / "wsr2.sfc";
  {
    std::ofstream out(wsr2_rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(wsr2_bytes.data()),
              static_cast<std::streamsize>(wsr2_bytes.size()));
    ASSERT_TRUE(out.good());
  }
  const auto png_wsr2 = dir / "wsr2.png";
  {
    std::string out;
    ASSERT_TRUE(handler
                    .Run({"--rom=" + wsr2_rom_path.string(), "--room=0x05",
                          "--output=" + png_wsr2.string(), "--format=json"},
                         nullptr, &out)
                    .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "compiled_wall_kit");
    EXPECT_EQ(json.at("wall_kit_profile").at("sync_style"), "0x83");
    EXPECT_EQ(json.at("wall_kit_profile").at("sheet_overrides"), 1);
    EXPECT_TRUE(json.at("wall_kit_profile").at("expanded_palette"));
  }
  EXPECT_NE(read_file(png_wsr2), read_file(png_disabled));

  // Under --abyss-gbc, runtime $7EF3CA==$40 drops Light-World sync_style,
  // sync streams, expanded palettes, and door frames while keeping compiled
  // wall words and unguarded row/room sheet remaps.
  const auto abyss_dir = dir / "abyss_gbc";
  std::filesystem::create_directories(abyss_dir);
  {
    std::ofstream out(abyss_dir / "styles.json");
    out << R"({"schema_version": 1, "styles": [{"name": "house", "rooms": ["0x005"]}]})";
  }
  {
    std::vector<uint8_t> raw_abyss(0x600, 0x33);
    int abyss_packed_size = 0;
    auto abyss_packed = gfx::HyruleMagicCompress(
        raw_abyss.data(), static_cast<int>(raw_abyss.size()),
        &abyss_packed_size, /*flag=*/0);
    ASSERT_GT(abyss_packed_size, 0);
    std::ofstream lz_out(abyss_dir / "house.0E.lz2", std::ios::binary);
    lz_out.write(reinterpret_cast<const char*>(abyss_packed.data()),
                 abyss_packed_size);
  }
  {
    std::string pal_json = "[";
    for (int i = 0; i < 90; ++i) {
      if (i > 0)
        pal_json += ",";
      pal_json += absl::StrFormat("\"%04X\"", ((i + 3) * 0x0211) & 0x7FFF);
    }
    pal_json += "]";
    std::ofstream out(abyss_dir / "coverage.json");
    out << "{\"styles\": {\"house\": {\"rooms\": [\"005\"], \"palette_words\": "
        << pal_json
        << ", \"sheets\": {\"0E\": {\"slot\": 3, \"remapped\": true, "
           "\"stream\": \"house.0E\"}}}}}";
  }

  const auto png_base_abyss = dir / "base_abyss.png";
  const auto png_wsr2_abyss = dir / "wsr2_abyss.png";
  {
    std::string out;
    const auto st =
        handler.Run({"--rom=" + base_rom_path.string(), "--room=0x05",
                     "--abyss-gbc", "--abyss-dir=" + abyss_dir.string(),
                     "--output=" + png_base_abyss.string(), "--format=json"},
                    nullptr, &out);
    ASSERT_TRUE(st.ok()) << st << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "vanilla");
  }
  {
    std::string out;
    const auto st =
        handler.Run({"--rom=" + wsr2_rom_path.string(), "--room=0x05",
                     "--abyss-gbc", "--abyss-dir=" + abyss_dir.string(),
                     "--output=" + png_wsr2_abyss.string(), "--format=json"},
                    nullptr, &out);
    ASSERT_TRUE(st.ok()) << st << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "compiled_wall_kit");
    ASSERT_TRUE(json.contains("wall_kit_profile"));
    EXPECT_EQ(json.at("wall_kit_profile").at("profile_id"), 1);
    EXPECT_EQ(json.at("wall_kit_profile").at("class_word_overrides"), 1);
    EXPECT_FALSE(json.at("wall_kit_profile").contains("sync_style"));
    EXPECT_EQ(json.at("wall_kit_profile").at("sheet_overrides"), 1);
    EXPECT_FALSE(json.at("wall_kit_profile").at("expanded_palette"));
  }
  EXPECT_NE(read_file(png_wsr2_abyss), read_file(png_base_abyss));
  EXPECT_NE(read_file(png_wsr2_abyss), read_file(png_wsr2));

  // A project kit with Light World graphics must not override the style.
  auto project_abyss = [&](const std::string& name, bool disabled,
                           bool expect_words) {
    const auto png = dir / (name + ".png");
    std::vector<std::string> args = {"--rom=" + base_rom_path.string(),
                                     "--room=0x05",
                                     "--project-context=" + proj.filepath,
                                     "--abyss-gbc",
                                     "--abyss-dir=" + abyss_dir.string(),
                                     "--output=" + png.string(),
                                     "--format=json"};
    if (disabled)
      args.push_back("--no-project-wall-kits");
    std::string out;
    const auto status = handler.Run(args, nullptr, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    if (expect_words) {
      EXPECT_EQ(json.at("wall_profile_source"), "project_wall_kit");
      EXPECT_EQ(json.at("wall_kit_profile").at("profile_id"), 1);
      EXPECT_EQ(json.at("wall_kit_profile").at("class_word_overrides"), 1);
    } else {
      EXPECT_FALSE(json.contains("wall_kit_profile"));
      EXPECT_EQ(read_file(png), read_file(png_base_abyss));
    }
  };
  project_abyss("light_kit", false, false);

  // The same wall words without the kit still apply in the Abyss.
  {
    const auto manifest =
        dir / "Dungeons" / "Data" / "wall_profiles" / "wall_profiles.json";
    auto doc = nlohmann::json::parse(read_file(manifest));
    doc.at("profiles").at(0).erase("kit");
    std::ofstream(manifest) << doc.dump();
  }
  project_abyss("project_words", false, true);
  project_abyss("disabled_words", true, false);

  // Words-only Abyss WallSel profile (sync_style == 0, no kit overrides)
  // remains active under --abyss-gbc.
  auto abyss_words_bytes = wsr2_bytes;
  auto put_words = [&](uint32_t snes, uint32_t val, int n) {
    const uint32_t offset = pc(snes);
    for (int i = 0; i < n; ++i) {
      abyss_words_bytes[offset + i] =
          static_cast<uint8_t>((val >> (8 * i)) & 0xFF);
    }
  };
  put_words(0x44E609, 0, 1);       // routed_kits = 0
  put_words(0x44E600 + 40, 0, 1);  // row_remap_count = 0
  put_words(0x44E600 + 42, 0, 1);  // expanded_palette_count = 0
  put_words(0x44E440, 0xFF, 1);    // profile_blockset[0] = kNoOverride
  put_words(0x44E450, 0xFF, 1);    // profile_palette[0] = kNoOverride
  put_words(0x44E800, 0, 1);       // sync_style = 0
  const auto abyss_words_rom_path = dir / "wsr2_abyss_words.sfc";
  {
    std::ofstream out(abyss_words_rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(abyss_words_bytes.data()),
              static_cast<std::streamsize>(abyss_words_bytes.size()));
    ASSERT_TRUE(out.good());
  }
  {
    std::string out;
    ASSERT_TRUE(
        handler
            .Run({"--rom=" + abyss_words_rom_path.string(), "--room=0x05",
                  "--abyss-gbc", "--abyss-dir=" + abyss_dir.string(),
                  "--output=" + (dir / "abyss_words.png").string(),
                  "--format=json"},
                 nullptr, &out)
            .ok())
        << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("wall_profile_source"), "compiled_wall_kit");
    EXPECT_EQ(json.at("wall_kit_profile").at("profile_id"), 1);
    EXPECT_EQ(json.at("wall_kit_profile").at("class_word_overrides"), 1);
  }
}

TEST(DungeonRenderWallKitTest,
     AbyssFallthroughKeepsRoomSheetsAndLightWorldStaysUnchanged) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  auto bytes = std::move(fixture.bytes);
  if (bytes.size() < 0x240000) {
    bytes.resize(0x240000, 0);
  }
  bytes[zelda3::kGfxGroupsPointer] = 0x73;
  bytes[zelda3::kGfxGroupsPointer + 1] = 0xE0;
  for (uint16_t i = 0; i < 20; ++i) {
    const uint16_t word =
        static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
    bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
    bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  for (int i = 0; i < 20; ++i) {
    for (int c = 0; c < 90; ++c) {
      const size_t pal_pc = zelda3::kDungeonsPalettes +
                            static_cast<size_t>(i) * 180 +
                            static_cast<size_t>(c) * 2;
      const uint16_t color =
          static_cast<uint16_t>(((i + 1) * 0x0421 + c * 0x0143) & 0x7FFF);
      bytes[pal_pc] = color & 0xFF;
      bytes[pal_pc + 1] = (color >> 8) & 0xFF;
    }
  }
  bytes[zelda3::kRoomHeaderPointer] = 0x00;
  bytes[zelda3::kRoomHeaderPointer + 1] = 0x80;
  bytes[zelda3::kRoomHeaderPointer + 2] = 0x02;
  bytes[zelda3::kRoomHeaderPointerBank] = 0x02;
  bytes[0x010000 + 0x05 * 2] = 0x00;
  bytes[0x010000 + 0x05 * 2 + 1] = 0x90;
  bytes[zelda3::kRoomObjectPointer + 0] = 0x00;
  bytes[zelda3::kRoomObjectPointer + 1] = 0x80;
  bytes[zelda3::kRoomObjectPointer + 2] = 0x0E;
  constexpr int kRoomObjTablePc = 0x070000;
  for (int r = 0; r < zelda3::kLegacyDungeonRoomCount; ++r) {
    bytes[kRoomObjTablePc + r * 3 + 0] = 0x00;
    bytes[kRoomObjTablePc + r * 3 + 1] = 0x80;
    bytes[kRoomObjTablePc + r * 3 + 2] = 0x20;
  }
  bytes[0x100002] = 0xFF;
  bytes[0x100003] = 0xFF;
  bytes[0x100004] = 0xFF;
  bytes[0x100005] = 0xFF;
  bytes[0x100006] = 0xF0;
  bytes[0x100007] = 0xFF;
  bytes[0x100008] = 0xFF;
  bytes[0x100009] = 0xFF;
  for (int l = 0; l < 8; ++l) {
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 0] = 0x00;
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 1] = 0x81;
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 2] = 0x20;
  }
  bytes[0x100100] = 0xFF;
  bytes[0x100101] = 0xFF;

  const auto pc = [](uint32_t snes) {
    return ((snes >> 16) & 0x7Fu) * 0x8000u + (snes & 0x7FFFu);
  };
  const auto put = [&](uint32_t snes, uint32_t val, int n) {
    const uint32_t offset = pc(snes);
    for (int i = 0; i < n; ++i) {
      bytes[offset + i] = static_cast<uint8_t>((val >> (8 * i)) & 0xFF);
    }
  };

  const auto wkpm = zelda3::test::CompiledWallProfileRom();
  std::copy_n(wkpm.begin() + 0x6636, 4, bytes.begin() + 0x6636);
  std::copy(wkpm.begin() + 0x226000, wkpm.begin() + 0x226800,
            bytes.begin() + 0x226000);
  put(0x44E005, 1, 1);     // room 0x05 -> profile 1
  put(0x44E609, 0, 1);     // routed_kits = 0
  put(0x44E440, 0xFF, 1);  // profile_blockset[0] = kNoOverride
  put(0x44E450, 0xFF, 1);  // profile_palette[0] = kNoOverride
  std::copy_n("WSR3", 4, bytes.begin() + pc(0x44E600));
  put(0x44E600 + 40, 0, 1);         // row_remap_count = 0
  put(0x44E600 + 41, 0, 1);         // sync_remap_count = 0
  put(0x44E600 + 42, 1, 1);         // expanded_palette_count = 1
  put(0x44E600 + 43, 0x44E800, 3);  // profile_sync_style
  put(0x44E600 + 46, 0x44E810, 3);  // row_remap_table
  put(0x44E600 + 49, 0x44E820, 3);  // sync_remap_table
  put(0x44E600 + 52, 0x44E830, 3);  // expanded_palette_table
  put(0x44E600 + 55, 1, 1);         // sync_stream_count = 1
  put(0x44E600 + 56, 0, 1);         // door_frame_style_count = 0
  put(0x44E600 + 57, 0x44E840, 3);  // sync_stream_table
  put(0x44E600 + 60, 0x44E860, 3);  // door_frame_style_table
  put(0x44E800, 0xAA, 1);           // profile 1 sync_style = 0xAA
  put(0x44E830, 0xAA, 1);           // expanded_palette sync_style
  put(0x44E831, 0x44EA00, 3);       // expanded_palette words
  for (size_t i = 0; i < 90; ++i) {
    put(0x44EA00 + static_cast<uint32_t>(i * 2),
        static_cast<uint32_t>(0x3800 + i), 2);
  }
  std::vector<uint8_t> raw_sync(0x600, 0x77);
  int sync_size = 0;
  auto packed_sync = gfx::HyruleMagicCompress(
      raw_sync.data(), static_cast<int>(raw_sync.size()), &sync_size, 0);
  ASSERT_GT(sync_size, 0);
  std::copy(packed_sync.begin(), packed_sync.begin() + sync_size,
            bytes.begin() + pc(0x44E900));
  put(0x44E840, 0xAA, 1);      // sync_stream sync_style
  put(0x44E841, 0x01, 1);      // sync_stream remap_from = 0x01
  put(0x44E842, 0x44E900, 3);  // sync_stream stream

  // Wire $00:E78F -> GfxSheet_GetPtr_BgCA -> WallSel_RemapBg -> RoomSheetTable
  // with an unguarded room-sheet entry for room 0x05 sheet 0x00 (pixel 7).
  put(0x00E78F, 0x44EC0022, 4);
  const std::array<uint8_t, 9> bg_ca = {0x22, 0x20, 0xEC, 0x44, 0xC2,
                                        0x10, 0xFA, 0x28, 0x6B};
  std::copy(bg_ca.begin(), bg_ca.end(), bytes.begin() + pc(0x44EC00));
  const std::array<uint8_t, 71> remap_bg = {
      0xAF, 0x1B, 0x00, 0x7E, 0xD0, 0x01, 0x6B, 0x5A, 0xDA, 0xE0, 0x00, 0x01,
      0xB0, 0x3E, 0xA2, 0x00, 0x00, 0xE0, 0x06, 0x00, 0xB0, 0x34, 0xAF, 0xA0,
      0x00, 0x7E, 0xDF, 0x00, 0xED, 0x44, 0xD0, 0x28, 0xAF, 0xA1, 0x00, 0x7E,
      0xDF, 0x01, 0xED, 0x44, 0xD0, 0x1E, 0xA3, 0x01, 0xDF, 0x02, 0xED, 0x44,
      0xD0, 0x16, 0xBF, 0x03, 0xED, 0x44, 0x85, 0xC8, 0xBF, 0x04, 0xED, 0x44,
      0x85, 0xC9, 0xBF, 0x05, 0xED, 0x44, 0x85, 0xCA, 0xFA, 0x7A, 0x6B};
  std::copy(remap_bg.begin(), remap_bg.end(), bytes.begin() + pc(0x44EC20));
  put(0x44ED00, 0x0005, 2);
  put(0x44ED02, 0x00, 1);
  put(0x44ED03, 0x44EE00, 3);
  std::vector<uint8_t> raw_room(0x600, 0xFF);
  int room_size = 0;
  auto packed_room = gfx::HyruleMagicCompress(
      raw_room.data(), static_cast<int>(raw_room.size()), &room_size, 0);
  ASSERT_GT(room_size, 0);
  std::copy(packed_room.begin(), packed_room.begin() + room_size,
            bytes.begin() + pc(0x44EE00));

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto meta_or = zelda3::LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta_or.ok() && meta_or->has_value()) << meta_or.status();

  // Light World stays unchanged: sync_stream (0x01) applies; RoomSheetTable
  // (0x00) is gated to Abyss only.
  auto lw = (*meta_or)->ResolveRoom(rom, 0x05, std::nullopt, false);
  ASSERT_TRUE(lw.ok() && lw->has_value()) << lw.status();
  EXPECT_EQ((*lw)->sync_style, 0xAA);
  EXPECT_EQ((*lw)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*lw)->sheet_overrides.size(), 1u);
  EXPECT_TRUE((*lw)->sheet_overrides.contains(0x01));
  EXPECT_FALSE((*lw)->sheet_overrides.contains(0x00));

  // Abyss keeps wall words and RoomSheetTable (0x00) while dropping sync_style,
  // sync_stream (0x01), and expanded_palette.
  auto abyss = (*meta_or)->ResolveRoom(rom, 0x05, std::nullopt, true);
  ASSERT_TRUE(abyss.ok() && abyss->has_value()) << abyss.status();
  EXPECT_EQ((*abyss)->sync_style, 0);
  EXPECT_TRUE((*abyss)->expanded_palette_words.empty());
  EXPECT_EQ((*abyss)->sheet_overrides.size(), 1u);
  EXPECT_TRUE((*abyss)->sheet_overrides.contains(0x00));
  EXPECT_FALSE((*abyss)->sheet_overrides.contains(0x01));

  // In Abyss, WallSel_RoomSheetTable sheet 0x00 overrides the Abyss GBC style
  // sheet 0x00 (matching Core/gfx_sheet_table.asm).
  auto data = std::make_unique<zelda3::GameData>();
  ASSERT_TRUE(zelda3::LoadGameData(rom, *data).ok());
  auto style = std::make_shared<zelda3::abyss_gbc::StyleView>();
  style->sheet_overrides[0x00] = std::vector<uint8_t>(4096, 3);
  zelda3::Room loaded_room = zelda3::LoadRoomFromRom(&rom, 0x05);
  loaded_room.SetGameData(data.get());
  loaded_room.SetAbyssWorldPreview(true);
  loaded_room.SetAbyssStylePreview(style);
  loaded_room.LoadRoomGraphics();
  ASSERT_TRUE(loaded_room.compiled_wall_profile_status().ok());
  loaded_room.CopyRoomGraphicsToBuffer();
  EXPECT_EQ(loaded_room.get_gfx_buffer()[0] & 0x07, 7);
}

TEST(CompiledWallProfileAcceptance, CompiledAbyssRoomsMatchOracleRuntime) {
  const char* rom_env = std::getenv("YAZE_ORACLE_COMPILED_ROM");
  if (!rom_env || *rom_env == '\0' || !std::filesystem::exists(rom_env)) {
    GTEST_SKIP() << "Set YAZE_ORACLE_COMPILED_ROM to a compiled Oracle cart";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_env).ok());
  const auto original = rom.vector();
  auto data = std::make_unique<zelda3::GameData>();
  ASSERT_TRUE(zelda3::LoadGameData(rom, *data).ok());
  auto meta_or = zelda3::LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta_or.ok() && meta_or->has_value()) << meta_or.status();
  const auto& meta = **meta_or;

  // $0AC in Abyss: profile 4 with pre-crystal volcanic header $0D/$0D/$18.
  EXPECT_EQ(zelda3::room_preview_rules::CompiledAbyssProfile(rom.vector(), meta,
                                                             0x0AC),
            std::optional<uint8_t>(4));
  const auto ac_hdr =
      zelda3::room_preview_rules::AbyssHeader(0x0AC, rom.vector(), meta, "");
  ASSERT_TRUE(ac_hdr.has_value());
  EXPECT_EQ(ac_hdr->main_blockset, 0x0D);
  EXPECT_EQ(ac_hdr->secondary_blockset, 0x0D);
  EXPECT_EQ(ac_hdr->palette, 0x18);
  {
    zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0x0AC);
    room.SetGameData(data.get());
    room.SetAbyssWorldPreview(true);
    room.LoadRoomGraphics();
    ASSERT_TRUE(room.compiled_wall_profile_status().ok());
    ASSERT_TRUE(room.compiled_wall_profile().has_value());
    EXPECT_EQ(room.compiled_wall_profile()->profile_id, 4);
    EXPECT_EQ(room.compiled_wall_profile()->sync_style, 0);
    EXPECT_FALSE(room.compiled_wall_profile()->class_words.empty());
  }

  // $114 in Abyss: shared-cave binding resolves to profile 4.
  EXPECT_EQ(zelda3::room_preview_rules::CompiledAbyssProfile(rom.vector(), meta,
                                                             0x114),
            std::optional<uint8_t>(4));
  {
    zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0x114);
    room.SetGameData(data.get());
    room.SetAbyssWorldPreview(true);
    room.LoadRoomGraphics();
    ASSERT_TRUE(room.compiled_wall_profile_status().ok());
    ASSERT_TRUE(room.compiled_wall_profile().has_value());
    EXPECT_EQ(room.compiled_wall_profile()->profile_id, 4);
    EXPECT_EQ(room.compiled_wall_profile()->sync_style, 0);
    EXPECT_FALSE(room.compiled_wall_profile()->class_words.empty());
  }

  // $14D: Abyss falls through to profile 46 with unguarded RoomSheetTable
  // sheets ($23/$1C) and no sync_style; Light World stays unchanged ($01/$13).
  EXPECT_FALSE(zelda3::room_preview_rules::CompiledAbyssProfile(rom.vector(),
                                                                meta, 0x14D)
                   .has_value());
  {
    zelda3::Room abyss_14d = zelda3::LoadRoomFromRom(&rom, 0x14D);
    abyss_14d.SetGameData(data.get());
    abyss_14d.SetAbyssWorldPreview(true);
    abyss_14d.LoadRoomGraphics();
    ASSERT_TRUE(abyss_14d.compiled_wall_profile_status().ok());
    ASSERT_TRUE(abyss_14d.compiled_wall_profile().has_value());
    EXPECT_EQ(abyss_14d.compiled_wall_profile()->profile_id, 46);
    EXPECT_EQ(abyss_14d.compiled_wall_profile()->sync_style, 0);
    EXPECT_TRUE(
        abyss_14d.compiled_wall_profile()->expanded_palette_words.empty());
    EXPECT_TRUE(
        abyss_14d.compiled_wall_profile()->sheet_overrides.contains(0x23));
    EXPECT_TRUE(
        abyss_14d.compiled_wall_profile()->sheet_overrides.contains(0x1C));
    EXPECT_FALSE(
        abyss_14d.compiled_wall_profile()->sheet_overrides.contains(0x01));
    EXPECT_FALSE(
        abyss_14d.compiled_wall_profile()->sheet_overrides.contains(0x13));

    zelda3::Room lw_14d = zelda3::LoadRoomFromRom(&rom, 0x14D);
    lw_14d.SetGameData(data.get());
    lw_14d.LoadRoomGraphics();
    ASSERT_TRUE(lw_14d.compiled_wall_profile_status().ok());
    ASSERT_TRUE(lw_14d.compiled_wall_profile().has_value());
    EXPECT_EQ(lw_14d.compiled_wall_profile()->profile_id, 46);
    EXPECT_EQ(lw_14d.compiled_wall_profile()->sync_style, 0xAA);
    EXPECT_TRUE(lw_14d.compiled_wall_profile()->sheet_overrides.contains(0x01));
    EXPECT_TRUE(lw_14d.compiled_wall_profile()->sheet_overrides.contains(0x13));
    EXPECT_FALSE(
        lw_14d.compiled_wall_profile()->sheet_overrides.contains(0x23));
    EXPECT_FALSE(
        lw_14d.compiled_wall_profile()->sheet_overrides.contains(0x1C));
  }

  // $00C unchanged Abyss control: profile 4 words-only.
  EXPECT_FALSE(zelda3::room_preview_rules::CompiledAbyssProfile(rom.vector(),
                                                                meta, 0x00C)
                   .has_value());
  {
    zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0x00C);
    room.SetGameData(data.get());
    room.SetAbyssWorldPreview(true);
    room.LoadRoomGraphics();
    ASSERT_TRUE(room.compiled_wall_profile_status().ok());
    ASSERT_TRUE(room.compiled_wall_profile().has_value());
    EXPECT_EQ(room.compiled_wall_profile()->profile_id, 4);
    EXPECT_EQ(room.compiled_wall_profile()->sync_style, 0);
    EXPECT_TRUE(room.compiled_wall_profile()->sheet_overrides.empty());
    EXPECT_FALSE(room.compiled_wall_profile()->class_words.empty());
  }

  // $000 in Abyss: vanilla (no compiled wall profile).
  EXPECT_EQ(zelda3::room_preview_rules::CompiledAbyssProfile(rom.vector(), meta,
                                                             0x000),
            std::optional<uint8_t>(0));
  {
    zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0x000);
    room.SetGameData(data.get());
    room.SetAbyssWorldPreview(true);
    room.LoadRoomGraphics();
    ASSERT_TRUE(room.compiled_wall_profile_status().ok());
    EXPECT_FALSE(room.compiled_wall_profile().has_value());
  }
  EXPECT_EQ(rom.vector(), original);
}

namespace {

struct ScopedRoomStateBinFixture {
  std::filesystem::path root;
  explicit ScopedRoomStateBinFixture(const std::string& tag) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root = std::filesystem::temp_directory_path() /
           ("yaze_d4_room_state_bin_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(root / "Dungeons");
    std::filesystem::create_directories(root / "Data" / "Rooms" / "d4_water");
    std::filesystem::create_directories(root / "Data" / "dungeons");
  }
  ~ScopedRoomStateBinFixture() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
  void WriteBytes(const std::filesystem::path& rel,
                  const std::vector<uint8_t>& bytes) const {
    const auto full = root / rel;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream out(full, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }
  void WriteText(const std::filesystem::path& rel,
                 const std::string& text) const {
    const auto full = root / rel;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream out(full, std::ios::trunc);
    out << text;
  }
  std::vector<uint8_t> ReadBytes(const std::filesystem::path& rel) const {
    std::ifstream in(root / rel, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
  }
};

std::string Sha256Bytes(const std::vector<uint8_t>& bytes) {
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

const std::vector<uint8_t> kD4TestStream = {0x21, 0x04, 0x10, 0x14, 0x61,
                                            0xFF, 0xFF, 0xFF, 0xFF, 0xF0,
                                            0xFF, 0xFF, 0xFF};

void BuildMockRoom25Rom(Rom* rom, const std::vector<uint8_t>& room25_stream) {
  constexpr int kTable = 0x70000;
  constexpr int kData = 0x60000;
  constexpr int kOther = 0x60100;
  ASSERT_TRUE(rom->LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto write_long = [rom](int pc, uint32_t value) {
    for (int byte = 0; byte < 3; ++byte) {
      rom->mutable_data()[pc + byte] = (value >> (byte * 8)) & 0xFF;
    }
  };
  write_long(zelda3::kRoomObjectPointer, PcToSnes(kTable));
  write_long(zelda3::kRoomHeaderPointer, PcToSnes(0x20000));
  rom->mutable_data()[zelda3::kRoomHeaderPointerBank] = PcToSnes(0x21000) >> 16;
  const auto pot = PcToSnes(0xF000);
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    write_long(kTable + room * 3, PcToSnes(room == 0x25 ? kData : kOther));
    write_long(zelda3::kDoorPointers + room * 3,
               PcToSnes(room == 0x25 ? kData + 11 : kOther + 8));
    rom->mutable_data()[0x20000 + room * 2] = 0x00;
    rom->mutable_data()[0x20001 + room * 2] = 0x90;
    rom->mutable_data()[zelda3::kRoomItemsPointers + room * 2] = pot & 0xFF;
    rom->mutable_data()[zelda3::kRoomItemsPointers + room * 2 + 1] =
        (pot >> 8) & 0xFF;
  }
  ASSERT_TRUE(rom->WriteVector(0xF000, {0xFF, 0xFF}).ok());
  ASSERT_TRUE(rom->WriteVector(kData, room25_stream).ok());
  ASSERT_TRUE(rom->WriteVector(kOther, {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                        0xF0, 0xFF, 0xFF, 0xFF})
                  .ok());
  rom->set_dirty(false);
}

constexpr char kD4TestWaterAsm[] = R"asm(
!D4Water_High = $04
!D4Water_Inlet = $10
D4Water_SelectObjects:
{
  LDA.l $7E00A0 : CMP.w #$0025 : BEQ .dam
  CMP.w #$0026 : BEQ .reservoir
  CMP.w #$0037 : BEQ .spillway
  .original
  RTL
  .dam
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .dam_low
  LDA.w #D4Water25High : RTL
  .dam_low
  LDA.w #D4Water25Low : RTL
  .reservoir
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .reservoir_low
  LDA.w #D4Water26High : RTL
  .reservoir_low
  LDA.w #D4Water26Low : RTL
  .spillway
  LDA.l WaterGateStates : AND.b #!D4Water_Inlet : BNE .spill_open
  LDA.w #D4Water37Closed : RTL
  .spill_open
  JMP .original
}
D4Water_ApplyCollision:
{
  LDA.b $A0 : CMP.w #$0025 : BNE .check26
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .low25
  LDA.w #D4Water25HighCollision : BRA .done
  .low25
  LDA.w #D4Water25LowCollision : BRA .done
  .check26
  CMP.w #$0026 : BNE .room37
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .low26
  JMP .done
  .low26
  LDA.w #D4Water26LowCollision : BRA .done
  .room37
  LDA.l WaterGateStates : AND.b #!D4Water_Inlet : BEQ .closed37
  JMP .done
  .closed37
  LDA.w #D4Water37ClosedCollision
  .done
  RTS
}
D4Water25Low:  incbin "Data/Rooms/d4_water/25-low.bin"
D4Water25High: incbin "Data/Rooms/d4_water/25-high.bin"
D4Water25LowCollision:  incbin "Data/Rooms/d4_water/25-low-collision.bin"
D4Water25HighCollision: incbin "Data/Rooms/d4_water/25-high-collision.bin"
D4Water26LowCollision:  incbin "Data/Rooms/d4_water/26-low-collision.bin"
D4Water26Low:
  incbin "Data/Rooms/d4_water/26-low.bin":$0..$3
  db $76
  incbin "Data/Rooms/d4_water/26-low.bin":$4..$D
D4Water26High:
  incbin "Data/Rooms/d4_water/26-high.bin":$0..$D
D4Water37Closed: incbin "Data/Rooms/d4_water/37-closed.bin"
D4Water37ClosedCollision:
  incbin "Data/Rooms/d4_water/37-closed-collision.bin":0..$20
  dw $1CF7 : db $04, $08
  dw $FFFF
)asm";

constexpr char kD4GeneratedWaterAsm[] = R"asm(
!D4Water_High = $04
D4Water_SelectObjects:
{
  LDA.l $7E00A0 : CMP.w #$0025 : BEQ .dam
  RTL
  .dam
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .dam_low
  LDA.w #D4Water25High : RTL
  .dam_low
  LDA.w #D4Water25Low : RTL
}
D4Water_ApplyCollision:
{
  LDA.b $A0 : CMP.w #$0025 : BNE .done
  LDA.l WaterGateStates : AND.b #!D4Water_High : BEQ .low25
  LDA.w #D4Water25HighCollision : BRA .done
  .low25
  LDA.w #D4Water25LowCollision : BRA .done
  .done
  RTS
}
D4Water25Low:  incbin "Dungeons/generated/d4_water/25-low.bin"
D4Water25High: incbin "Dungeons/generated/d4_water/25-high.bin"
D4Water25LowCollision:  incbin "Dungeons/generated/d4_water/25-low-collision.bin"
D4Water25HighCollision: incbin "Dungeons/generated/d4_water/25-high-collision.bin"
)asm";

}  // namespace

TEST(DungeonApplyObjectPlanRoomStateTest,
     WritesShaPinnedBinAtomicallyWithoutBakAndSupportsExpandedSlugs) {
  ScopedRoomStateBinFixture fx("write_ok");
  fx.WriteText("Dungeons/d4_water_control.asm", kD4TestWaterAsm);
  fx.WriteBytes("Data/Rooms/d4_water/25-low.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/25-high.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/25-low-collision.bin", {0xFF, 0xFF});
  fx.WriteBytes("Data/Rooms/d4_water/25-high-collision.bin", {0xFF, 0xFF});
  fx.WriteBytes("Data/Rooms/d4_water/37-closed.bin", kD4TestStream);
  fx.WriteText("Data/dungeons/expanded_objects.json", R"json({
    "schema_version": 1,
    "objects": [
      {
        "id": "0x001",
        "slug": "d4.water_valve",
        "display_name": "Water Valve",
        "default_param": 2
      }
    ]
  })json");

  const std::string initial_sha = Sha256Bytes(kD4TestStream);
  const nlohmann::json plan = {
      {"version", 1},
      {"room", 0x25},
      {"object_stream_sha256", initial_sha},
      {"edits",
       nlohmann::json::array({
           {{"op", "append"},
            {"object",
             {{"id", 0x061}, {"x", 8}, {"y", 6}, {"size", 0}, {"list", 0}}}},
           {{"op", "append"},
            {"object",
             {{"expanded", "d4.water_valve"},
              {"x", 10},
              {"y", 12},
              {"list", 0}}}},
       })},
  };
  fx.WriteText("plan.json", plan.dump());

  handlers::DungeonApplyObjectPlanCommandHandler handler;
  const std::string asm_arg =
      "--room-states=" + (fx.root / "Dungeons/d4_water_control.asm").string();
  const std::string plan_arg =
      "--object-plan=" + (fx.root / "plan.json").string();
  const std::string obj_json_arg =
      "--objects-json=" +
      (fx.root / "Data/dungeons/expanded_objects.json").string();

  // Dry-run by default: succeeds ROM-less and leaves target .bin untouched.
  {
    std::string out;
    const auto status =
        handler.Run({"--room=0x25", "--room-state=high", asm_arg, plan_arg,
                     obj_json_arg, "--format=json"},
                    nullptr, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("mode"), "dry-run");
    EXPECT_EQ(json.at("target_kind"), "room_state_bin");
    EXPECT_EQ(json.at("bin_file_written"), false);
    EXPECT_EQ(json.at("objects_before"), 1);
    EXPECT_EQ(json.at("objects_after"), 3);
    EXPECT_EQ(fx.ReadBytes("Data/Rooms/d4_water/25-high.bin"), kD4TestStream);
  }

  // In-place --write: writes atomically, verifies reload, leaves ZERO .bak/.tmp files.
  {
    std::string out;
    const auto status =
        handler.Run({"--room=0x25", "--room-state=high", asm_arg, plan_arg,
                     obj_json_arg, "--write", "--format=json"},
                    nullptr, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("mode"), "write");
    EXPECT_EQ(json.at("bin_file_written"), true);
    EXPECT_EQ(json.at("verified_reload"), true);
    EXPECT_EQ(json.at("objects_after"), 3);

    const auto written = fx.ReadBytes("Data/Rooms/d4_water/25-high.bin");
    EXPECT_NE(written, kD4TestStream);
    EXPECT_EQ(Sha256Bytes(written),
              json.at("output_stream_sha256").get<std::string>());

    zelda3::Room reopened(0x25, nullptr);
    reopened.LoadObjectsFromEncodedStream(written);
    ASSERT_EQ(reopened.GetTileObjects().size(), 3u);
    EXPECT_TRUE(reopened.GetTileObjects()[2].is_expanded_);
    EXPECT_EQ(reopened.GetTileObjects()[2].expanded_id_, 0x001);
    EXPECT_EQ(reopened.GetTileObjects()[2].x(), 10);
    EXPECT_EQ(reopened.GetTileObjects()[2].y(), 12);

    for (const auto& entry :
         std::filesystem::directory_iterator(fx.root / "Data/Rooms/d4_water")) {
      const std::string name = entry.path().filename().string();
      EXPECT_EQ(name.find(".bak"), std::string::npos) << name;
      EXPECT_EQ(name.find(".tmp."), std::string::npos) << name;
    }
  }

  // Standalone --bin with --out leaves source untouched and writes output bin.
  {
    const auto out_bin = fx.root / "out_25_low.bin";
    std::string out;
    const auto status = handler.Run(
        {"--room=0x25",
         "--bin=" + (fx.root / "Data/Rooms/d4_water/25-low.bin").string(),
         "--out=" + out_bin.string(), plan_arg, obj_json_arg, "--write",
         "--format=json"},
        nullptr, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    EXPECT_EQ(fx.ReadBytes("Data/Rooms/d4_water/25-low.bin"), kD4TestStream);
    EXPECT_TRUE(std::filesystem::is_regular_file(out_bin));
    EXPECT_FALSE(std::filesystem::exists(out_bin.string() + ".bak"));
  }

  // Room 0x37 closed has clean single-incbin objects even though collision is sliced.
  {
    nlohmann::json plan37 = plan;
    plan37["room"] = 0x37;
    fx.WriteText("plan37.json", plan37.dump());
    std::string out;
    const auto status =
        handler.Run({"--room=0x37", "--room-state=closed", asm_arg,
                     "--object-plan=" + (fx.root / "plan37.json").string(),
                     obj_json_arg, "--write", "--format=json"},
                    nullptr, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    EXPECT_NE(fx.ReadBytes("Data/Rooms/d4_water/37-closed.bin"), kD4TestStream);
  }
}

TEST(DungeonApplyObjectPlanRoomStateTest,
     RefusesMissingOrMismatchedShaZeroByteBinCompositeAsmAndNativeState) {
  ScopedRoomStateBinFixture fx("refusals");
  fx.WriteText("Dungeons/d4_water_control.asm", kD4TestWaterAsm);
  fx.WriteBytes("Data/Rooms/d4_water/25-high.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/26-low.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/26-high.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/empty.bin", {});

  handlers::DungeonApplyObjectPlanCommandHandler handler;
  const std::string asm_arg =
      "--room-states=" + (fx.root / "Dungeons/d4_water_control.asm").string();

  // 1. Missing object_stream_sha256 is refused.
  {
    fx.WriteText("no_sha.json",
                 R"json({"version":1,"room":37,"edits":[]})json");
    std::string out;
    const auto status = handler.Run(
        {"--room=0x25", "--room-state=high", asm_arg,
         "--object-plan=" + (fx.root / "no_sha.json").string(), "--write"},
        nullptr, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_EQ(fx.ReadBytes("Data/Rooms/d4_water/25-high.bin"), kD4TestStream);
  }

  // 2. Mismatched object_stream_sha256 is refused.
  {
    fx.WriteText(
        "bad_sha.json",
        R"json({"version":1,"room":37,"object_stream_sha256":"0000","edits":[]})json");
    std::string out;
    const auto status = handler.Run(
        {"--room=0x25", "--room-state=high", asm_arg,
         "--object-plan=" + (fx.root / "bad_sha.json").string(), "--write"},
        nullptr, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  }

  // 3. 0-byte .bin is refused both ROM-less AND when a ROM is loaded (never falls back).
  {
    const std::string empty_sha = Sha256Bytes({});
    const nlohmann::json empty_plan = {
        {"version", 1},
        {"room", 0x25},
        {"object_stream_sha256", empty_sha},
        {"edits", nlohmann::json::array()},
    };
    fx.WriteText("empty_plan.json", empty_plan.dump());
    std::string out;
    const auto no_rom = handler.Run(
        {"--room=0x25",
         "--bin=" + (fx.root / "Data/Rooms/d4_water/empty.bin").string(),
         "--object-plan=" + (fx.root / "empty_plan.json").string()},
        nullptr, &out);
    EXPECT_EQ(no_rom.code(), absl::StatusCode::kInvalidArgument) << no_rom;

    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    out.clear();
    const auto with_rom = handler.Run(
        {"--room=0x25",
         "--bin=" + (fx.root / "Data/Rooms/d4_water/empty.bin").string(),
         "--object-plan=" + (fx.root / "empty_plan.json").string()},
        &rom, &out);
    EXPECT_EQ(with_rom.code(), absl::StatusCode::kInvalidArgument) << with_rom;

    handlers::DungeonObjectStreamPlanOptions opts;
    opts.encoded_stream = std::vector<uint8_t>{};
    opts.source_rom = &rom;
    const auto staged =
        handlers::StageDungeonObjectStreamPlan(0x25, empty_plan, opts);
    EXPECT_EQ(staged.status().code(), absl::StatusCode::kInvalidArgument)
        << staged.status();
  }

  // 4. Composite ASM labels (incbin slices / inline db) are refused with a clear note.
  {
    const nlohmann::json plan26 = {
        {"version", 1},
        {"room", 0x26},
        {"object_stream_sha256", Sha256Bytes(kD4TestStream)},
        {"edits", nlohmann::json::array()},
    };
    fx.WriteText("plan26.json", plan26.dump());
    std::string out;
    const auto low = handler.Run(
        {"--room=0x26", "--room-state=low", asm_arg,
         "--object-plan=" + (fx.root / "plan26.json").string(), "--write"},
        nullptr, &out);
    EXPECT_EQ(low.code(), absl::StatusCode::kFailedPrecondition) << low;
    EXPECT_NE(low.message().find("D4Water26Low"), std::string::npos) << low;
    EXPECT_NE(low.message().find("incbin slices"), std::string::npos) << low;

    out.clear();
    const auto high = handler.Run(
        {"--room=0x26", "--room-state=high", asm_arg,
         "--object-plan=" + (fx.root / "plan26.json").string(), "--write"},
        nullptr, &out);
    EXPECT_EQ(high.code(), absl::StatusCode::kFailedPrecondition) << high;
    EXPECT_NE(high.message().find("D4Water26High"), std::string::npos) << high;
  }

  // 5. Native state is refused for --room-state bin editing.
  {
    const nlohmann::json plan37 = {
        {"version", 1},
        {"room", 0x37},
        {"object_stream_sha256", Sha256Bytes(kD4TestStream)},
        {"edits", nlohmann::json::array()},
    };
    fx.WriteText("plan37_open.json", plan37.dump());
    std::string out;
    const auto open = handler.Run(
        {"--room=0x37", "--room-state=open", asm_arg,
         "--object-plan=" + (fx.root / "plan37_open.json").string()},
        nullptr, &out);
    EXPECT_EQ(open.code(), absl::StatusCode::kFailedPrecondition) << open;
    EXPECT_NE(open.message().find("native"), std::string::npos) << open;
  }
}

TEST(DungeonApplyObjectPlanRoomStateTest,
     RefusesBuildGeneratedRoomStateWriteAndReportsProducer) {
  ScopedRoomStateBinFixture fx("build_generated");
  fx.WriteText("Dungeons/d4_water_control.asm", kD4GeneratedWaterAsm);
  // Tracked templates exist on disk while Dungeons/generated/ is absent.
  fx.WriteBytes("Data/Rooms/d4_water/25-low.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/25-high.bin", kD4TestStream);

  const nlohmann::json plan = {
      {"version", 1},
      {"room", 0x25},
      {"object_stream_sha256", Sha256Bytes(kD4TestStream)},
      {"edits",
       nlohmann::json::array({
           {{"op", "append"},
            {"object",
             {{"id", 0x061}, {"x", 8}, {"y", 6}, {"size", 0}, {"list", 0}}}},
       })},
  };
  fx.WriteText("plan25.json", plan.dump());

  handlers::DungeonApplyObjectPlanCommandHandler apply_handler;
  const std::string asm_arg =
      "--room-states=" + (fx.root / "Dungeons/d4_water_control.asm").string();
  const std::string plan_arg =
      "--object-plan=" + (fx.root / "plan25.json").string();

  // Absent Dungeons/generated/: --write refuses with build_generated + producer
  // and leaves tracked template Data/Rooms/d4_water/25-high.bin untouched.
  {
    std::string out;
    const auto status = apply_handler.Run(
        {"--room=0x25", "--room-state=high", asm_arg, plan_arg, "--write"},
        nullptr, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_NE(status.message().find("build_generated"), std::string::npos)
        << status;
    EXPECT_NE(status.message().find("z3ed dungeon-room-states-derive"),
              std::string::npos)
        << status;
    EXPECT_EQ(fx.ReadBytes("Data/Rooms/d4_water/25-high.bin"), kD4TestStream);
  }

  // Absent Dungeons/generated/: dry-run fails NotFound naming build_generated
  // and producer rather than substituting the tracked template.
  {
    std::string out;
    const auto status = apply_handler.Run(
        {"--room=0x25", "--room-state=high", asm_arg, plan_arg}, nullptr, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kNotFound) << status;
    EXPECT_NE(status.message().find("build_generated"), std::string::npos)
        << status;
    EXPECT_NE(status.message().find("z3ed dungeon-room-states-derive"),
              std::string::npos)
        << status;
  }

  // Present Dungeons/generated/: read-only inspection and dry-run succeed and
  // report build_generated metadata, while --write (both --room-state and
  // --bin) still refuses and leaves generated bytes unchanged.
  fx.WriteBytes("Dungeons/generated/d4_water/25-low.bin", kD4TestStream);
  fx.WriteBytes("Dungeons/generated/d4_water/25-high.bin", kD4TestStream);
  fx.WriteBytes("Dungeons/generated/d4_water/25-low-collision.bin",
                {0xFF, 0xFF});
  fx.WriteBytes("Dungeons/generated/d4_water/25-high-collision.bin",
                {0xFF, 0xFF});

  {
    handlers::DungeonRoomStatesCommandHandler list_handler;
    std::string out;
    const auto status = list_handler.Run(
        {"--room=0x25", asm_arg, "--format=json"}, nullptr, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    bool found_high = false;
    for (const auto& state : json.at("states")) {
      if (state.at("name").get<std::string>() == "high") {
        found_high = true;
        EXPECT_EQ(state.at("objects").get<std::string>(),
                  "build_generated:Dungeons/generated/d4_water/25-high.bin");
        EXPECT_TRUE(state.at("build_generated").get<bool>());
        EXPECT_TRUE(state.at("read_only").get<bool>());
        EXPECT_NE(state.at("build_producer")
                      .get<std::string>()
                      .find("z3ed dungeon-room-states-derive"),
                  std::string::npos);
      }
    }
    EXPECT_TRUE(found_high);
  }

  {
    std::string out;
    const auto dry = apply_handler.Run({"--room=0x25", "--room-state=high",
                                        asm_arg, plan_arg, "--format=json"},
                                       nullptr, &out);
    ASSERT_TRUE(dry.ok()) << dry << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_TRUE(json.at("build_generated").get<bool>());
    EXPECT_TRUE(json.at("read_only").get<bool>());
    EXPECT_NE(json.at("build_producer")
                  .get<std::string>()
                  .find("z3ed dungeon-room-states-derive"),
              std::string::npos);
    EXPECT_FALSE(json.at("bin_file_written").get<bool>());
  }

  {
    std::string out;
    const auto write_state = apply_handler.Run(
        {"--room=0x25", "--room-state=high", asm_arg, plan_arg, "--write"},
        nullptr, &out);
    EXPECT_EQ(write_state.code(), absl::StatusCode::kFailedPrecondition)
        << write_state;
    EXPECT_NE(write_state.message().find("build_generated"), std::string::npos)
        << write_state;
    EXPECT_NE(write_state.message().find("z3ed dungeon-room-states-derive"),
              std::string::npos)
        << write_state;
    EXPECT_EQ(fx.ReadBytes("Dungeons/generated/d4_water/25-high.bin"),
              kD4TestStream);
  }

  {
    std::string out;
    const auto write_bin = apply_handler.Run(
        {"--room=0x25",
         "--bin=" +
             (fx.root / "Dungeons/generated/d4_water/25-high.bin").string(),
         plan_arg, "--write"},
        nullptr, &out);
    EXPECT_EQ(write_bin.code(), absl::StatusCode::kFailedPrecondition)
        << write_bin;
    EXPECT_NE(write_bin.message().find("build_generated"), std::string::npos)
        << write_bin;
    EXPECT_NE(write_bin.message().find("z3ed dungeon-room-states-derive"),
              std::string::npos)
        << write_bin;
    EXPECT_EQ(fx.ReadBytes("Dungeons/generated/d4_water/25-high.bin"),
              kD4TestStream);
  }
}

TEST(DungeonApplyObjectPlanRoomStateTest,
     RefusesJsonManifestPointingAtSlicedAsmBin) {
  ScopedRoomStateBinFixture fx("json_sliced");
  fx.WriteText("Dungeons/d4_water_control.asm", kD4TestWaterAsm);
  fx.WriteBytes("Data/Rooms/d4_water/26-low.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/26-low-collision.bin", {0xFF, 0xFF});
  fx.WriteBytes("Data/Rooms/d4_water/37-closed.bin", kD4TestStream);
  fx.WriteBytes("Data/Rooms/d4_water/37-closed-collision.bin", {0xFF, 0xFF});
  fx.WriteText("Dungeons/room_states.json", R"json({
    "version": 1,
    "source": "Dungeons/d4_water_control.asm",
    "rooms": [
      {
        "room_id": "0x26",
        "states": [
          {
            "name": "low",
            "when": [{"address": "0x7EF411", "mask": "0x04", "set": false}],
            "objects": {"file": "Data/Rooms/d4_water/26-low.bin"},
            "collision": {"file": "Data/Rooms/d4_water/26-low-collision.bin"}
          }
        ]
      },
      {
        "room_id": "0x37",
        "states": [
          {
            "name": "closed",
            "when": [{"address": "0x7EF411", "mask": "0x10", "set": false}],
            "objects": {"file": "Data/Rooms/d4_water/37-closed.bin"},
            "collision": {"file": "Data/Rooms/d4_water/37-closed-collision.bin"}
          }
        ]
      }
    ]
  })json");

  const nlohmann::json plan26 = {
      {"version", 1},
      {"room", 0x26},
      {"object_stream_sha256", Sha256Bytes(kD4TestStream)},
      {"edits",
       nlohmann::json::array({
           {{"op", "append"},
            {"object",
             {{"id", 0x061}, {"x", 8}, {"y", 6}, {"size", 0}, {"list", 0}}}},
       })},
  };
  fx.WriteText("plan26.json", plan26.dump());

  handlers::DungeonApplyObjectPlanCommandHandler handler;
  const std::string json_arg =
      "--room-states=" + (fx.root / "Dungeons/room_states.json").string();
  const std::string root_arg = "--state-root=" + fx.root.string();

  // Both dry-run and --write refuse the JSON route when project ASM slices
  // Data/Rooms/d4_water/26-low.bin under D4Water26Low.
  {
    std::string out;
    const auto dry =
        handler.Run({"--room=0x26", "--room-state=low", json_arg, root_arg,
                     "--object-plan=" + (fx.root / "plan26.json").string()},
                    nullptr, &out);
    EXPECT_EQ(dry.code(), absl::StatusCode::kFailedPrecondition) << dry;
    EXPECT_NE(dry.message().find("D4Water26Low"), std::string::npos) << dry;
    EXPECT_NE(dry.message().find("incbin slices"), std::string::npos) << dry;
  }
  {
    std::string out;
    const auto write = handler.Run(
        {"--room=0x26", "--room-state=low", json_arg, root_arg,
         "--object-plan=" + (fx.root / "plan26.json").string(), "--write"},
        nullptr, &out);
    EXPECT_EQ(write.code(), absl::StatusCode::kFailedPrecondition) << write;
    EXPECT_NE(write.message().find("D4Water26Low"), std::string::npos) << write;
    EXPECT_NE(write.message().find("incbin slices"), std::string::npos)
        << write;
    EXPECT_EQ(fx.ReadBytes("Data/Rooms/d4_water/26-low.bin"), kD4TestStream);
  }

  // Same JSON manifest + project ASM allows clean whole-bin state (0x37 closed).
  {
    nlohmann::json plan37 = plan26;
    plan37["room"] = 0x37;
    fx.WriteText("plan37.json", plan37.dump());
    std::string out;
    const auto ok =
        handler.Run({"--room=0x37", "--room-state=closed", json_arg, root_arg,
                     "--object-plan=" + (fx.root / "plan37.json").string(),
                     "--write", "--format=json"},
                    nullptr, &out);
    ASSERT_TRUE(ok.ok()) << ok << "\n" << out;
    const auto json = nlohmann::json::parse(out);
    EXPECT_EQ(json.at("room_state_source_kind").get<std::string>(), "json");
    EXPECT_TRUE(json.at("bin_file_written").get<bool>());
    EXPECT_NE(fx.ReadBytes("Data/Rooms/d4_water/37-closed.bin"), kD4TestStream);
  }
}

TEST(DungeonApplyObjectPlanRoomStateTest,
     ControlJsonManifestReadPathWithMockRomUnchanged) {
  ScopedRoomStateBinFixture fx("control_rom");
  fx.WriteBytes("states/25-high.bin", kD4TestStream);
  fx.WriteBytes("states/25-high-collision.bin", {0xFF, 0xFF});
  fx.WriteText("Dungeons/room_states.json", R"json({
    "version": 1,
    "rooms": [
      {
        "room_id": "0x25",
        "states": [
          {
            "name": "high",
            "when": [{"address": "0x7EF411", "mask": "0x04", "set": true}],
            "objects": {"file": "states/25-high.bin"},
            "collision": {"file": "states/25-high-collision.bin"}
          }
        ]
      }
    ]
  })json");

  // Master-compatible control: JSON manifest read path with a loaded mock ROM
  // and ordinary ROM apply without a ROM remain unchanged.
  Rom rom;
  BuildMockRoom25Rom(&rom, kD4TestStream);

  handlers::DungeonRoomStatesCommandHandler list_handler;
  std::string out;
  const auto status = list_handler.Run(
      {"--room=0x25",
       "--room-states=" + (fx.root / "Dungeons/room_states.json").string(),
       "--state-root=" + fx.root.string(), "--format=json"},
      &rom, &out);
  ASSERT_TRUE(status.ok()) << status << "\n" << out;
  const auto json = nlohmann::json::parse(out);
  EXPECT_EQ(json.at("state_count").get<int>(), 1);
  EXPECT_TRUE(json.at("states").at(0).at("decodes").get<bool>());
  EXPECT_TRUE(json.at("states").at(0).at("objects_match_saved").get<bool>());

  handlers::DungeonApplyObjectPlanCommandHandler apply_handler;
  fx.WriteText("plan.json", R"json({"version":1,"room":37,"edits":[]})json");
  out.clear();
  const auto no_rom = apply_handler.Run(
      {"--room=0x25", "--object-plan=" + (fx.root / "plan.json").string()},
      nullptr, &out);
  EXPECT_EQ(no_rom.code(), absl::StatusCode::kFailedPrecondition) << no_rom;
}

TEST(DungeonApplyObjectPlanRoomStateTest,
     RomlessJsonManifestReadPathAndOutFlagGuard) {
  ScopedRoomStateBinFixture fx("control_romless");
  fx.WriteBytes("states/25-high.bin", kD4TestStream);
  fx.WriteBytes("states/25-high-collision.bin", {0xFF, 0xFF});
  fx.WriteText("Dungeons/room_states.json", R"json({
    "version": 1,
    "rooms": [
      {
        "room_id": "0x25",
        "states": [
          {
            "name": "high",
            "when": [{"address": "0x7EF411", "mask": "0x04", "set": true}],
            "objects": {"file": "states/25-high.bin"},
            "collision": {"file": "states/25-high-collision.bin"}
          }
        ]
      }
    ]
  })json");

  handlers::DungeonRoomStatesCommandHandler list_handler;
  std::string out;
  const auto status = list_handler.Run(
      {"--room=0x25",
       "--room-states=" + (fx.root / "Dungeons/room_states.json").string(),
       "--state-root=" + fx.root.string(), "--format=json"},
      nullptr, &out);
  ASSERT_TRUE(status.ok()) << status << "\n" << out;
  const auto json = nlohmann::json::parse(out);
  EXPECT_EQ(json.at("source_kind").get<std::string>(), "json");
  EXPECT_FALSE(json.at("rom_loaded").get<bool>());
  EXPECT_EQ(json.at("state_count").get<int>(), 1);
  EXPECT_TRUE(json.at("states").at(0).at("decodes").get<bool>());

  handlers::DungeonApplyObjectPlanCommandHandler apply_handler;
  fx.WriteText("plan.json", R"json({"version":1,"room":37,"edits":[]})json");
  out.clear();
  const auto bad_out = apply_handler.Run(
      {"--room=0x25", "--object-plan=" + (fx.root / "plan.json").string(),
       "--out=" + (fx.root / "unused.bin").string()},
      nullptr, &out);
  EXPECT_EQ(bad_out.code(), absl::StatusCode::kInvalidArgument) << bad_out;
}

class DungeonRenderBaselineOfTest : public DungeonRenderCommandsTest {
 protected:
  static constexpr uint32_t kSpriteTableSnes = 0xD62E;
  static constexpr uint32_t kSpriteTablePc = 0x4D62E;
  static constexpr uint32_t kEmptyStreamSnes = 0xD8AE;
  static constexpr uint32_t kEmptyStreamPc = 0x4D8AE;
  static constexpr uint32_t kRoom0StreamSnes = 0xD8B0;
  static constexpr uint32_t kRoom0StreamPc = 0x4D8B0;
  static constexpr uint32_t kRelocStreamSnes = 0xDA00;
  static constexpr uint32_t kRelocStreamPc = 0x4DA00;

  void SetUp() override {
    DungeonRenderCommandsTest::SetUp();
    root_ = std::filesystem::canonical(directory_);
    saved_bytes_.assign(0x200000, 0);
    saved_bytes_[0x7FD9] = 1;  // US graphics tables.
    // Seed bank-$09 sprite pointer table at PC 0x4D62E (table source 0x4C298).
    saved_bytes_[zelda3::kRoomsSpritePointer] =
        static_cast<uint8_t>(kSpriteTableSnes & 0xFF);
    saved_bytes_[zelda3::kRoomsSpritePointer + 1] =
        static_cast<uint8_t>((kSpriteTableSnes >> 8) & 0xFF);
    for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
      const uint32_t ptr = room == 0 ? kRoom0StreamSnes : kEmptyStreamSnes;
      const uint32_t slot = kSpriteTablePc + static_cast<uint32_t>(room) * 2u;
      saved_bytes_[slot] = static_cast<uint8_t>(ptr & 0xFF);
      saved_bytes_[slot + 1] = static_cast<uint8_t>((ptr >> 8) & 0xFF);
    }
    saved_bytes_[kEmptyStreamPc] = 0x00;
    saved_bytes_[kEmptyStreamPc + 1] = 0xFF;
    const std::vector<uint8_t> room0 = {0x00, 0x05, 0x10, 0x47,
                                        0x06, 0x11, 0x49, 0xFF};
    std::copy(room0.begin(), room0.end(),
              saved_bytes_.begin() + kRoom0StreamPc);
    const auto write_long = [&](int pc, uint32_t value) {
      for (int byte = 0; byte < 3; ++byte) {
        saved_bytes_[pc + byte] =
            static_cast<uint8_t>((value >> (byte * 8)) & 0xFF);
      }
    };
    constexpr int kObjTable = 0x70000;
    constexpr int kObjData = 0x60000;
    constexpr int kObjOther = 0x60100;
    write_long(zelda3::kRoomObjectPointer, PcToSnes(kObjTable));
    write_long(zelda3::kRoomHeaderPointer, PcToSnes(0x20000));
    saved_bytes_[zelda3::kRoomHeaderPointerBank] =
        static_cast<uint8_t>(PcToSnes(0x21000) >> 16);
    for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
      write_long(kObjTable + room * 3,
                 PcToSnes(room == 0 ? kObjData : kObjOther));
      write_long(zelda3::kDoorPointers + room * 3,
                 PcToSnes(room == 0 ? kObjData + 14 : kObjOther + 8));
      saved_bytes_[0x20000 + room * 2] = 0;
      saved_bytes_[0x20001 + room * 2] = 0x90;
      const auto pot = PcToSnes(0xF000);
      saved_bytes_[zelda3::kRoomItemsPointers + room * 2] =
          static_cast<uint8_t>(pot & 0xFF);
      saved_bytes_[zelda3::kRoomItemsPointers + room * 2 + 1] =
          static_cast<uint8_t>((pot >> 8) & 0xFF);
    }
    saved_bytes_[0xF000] = 0xFF;
    saved_bytes_[0xF001] = 0xFF;
    const std::vector<uint8_t> room0_obj = {0x12, 0,    40,   12,   5,    0xFF,
                                            0xFF, 20,   42,   0x63, 0xFF, 0xFF,
                                            0xF0, 0xFF, 0x20, 0x38, 0xFF, 0xFF};
    std::copy(room0_obj.begin(), room0_obj.end(),
              saved_bytes_.begin() + kObjData);
    const std::vector<uint8_t> other_obj = {0,    0,    0xFF, 0xFF, 0xFF,
                                            0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
    std::copy(other_obj.begin(), other_obj.end(),
              saved_bytes_.begin() + kObjOther);
    const auto gfx = test::BuildGfxSheetTestRom();
    const zelda3::GfxSheetPointerTables tables;
    for (const auto pc : {tables.bank, tables.high, tables.low}) {
      std::copy_n(gfx.bytes.begin() + pc, tables.usable_rows,
                  saved_bytes_.begin() + pc);
    }
    const auto gfx_start = test::GfxSheetTestRom::kSheetDataStart;
    std::copy(gfx.bytes.begin() + gfx_start, gfx.bytes.end(),
              saved_bytes_.begin() + gfx_start);

    ASSERT_TRUE(project_.Create("baseline_proj", Text(root_)).ok());
    saved_path_ = root_ / "saved.sfc";
    draft_path_ = root_ / "draft.sfc";
    project_.rom_filename = Text(saved_path_);
    project_.rom_metadata.expected_hash =
        util::ComputeSha1Hex(saved_bytes_.data(), saved_bytes_.size());
    ASSERT_TRUE(project_.Save().ok());
    Write(saved_path_, saved_bytes_);
    ASSERT_TRUE(baseline_rom_.LoadFromData(saved_bytes_).ok());
    baseline_rom_.set_filename(saved_path_.string());
    png_ = root_ / "room0.png";
  }

  static std::string Text(const std::filesystem::path& path) {
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
  }

  static void Write(const std::filesystem::path& path,
                    const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  }

  std::vector<uint8_t> MakeInPlaceSpriteDraft() const {
    auto draft = saved_bytes_;
    // Swap sprite IDs inside room 0's existing stream [0x4D8B0, 0x4D8B8).
    draft[kRoom0StreamPc + 3] = 0x4D;
    draft[kRoom0StreamPc + 6] = 0x47;
    return draft;
  }

  std::vector<uint8_t> MakeRelocatedSpriteDraft() const {
    auto draft = saved_bytes_;
    draft[kSpriteTablePc] = static_cast<uint8_t>(kRelocStreamSnes & 0xFF);
    draft[kSpriteTablePc + 1] =
        static_cast<uint8_t>((kRelocStreamSnes >> 8) & 0xFF);
    const std::vector<uint8_t> expanded = {0x00, 0x05, 0x10, 0x47, 0x06, 0x11,
                                           0x49, 0x07, 0x12, 0x4D, 0xFF};
    std::copy(expanded.begin(), expanded.end(), draft.begin() + kRelocStreamPc);
    return draft;
  }

  std::vector<std::string> Args(const std::filesystem::path& baseline,
                                bool include_baseline = true) const {
    std::vector<std::string> args{"--room=0", "--output=" + png_.string(),
                                  "--project-context=" + project_.filepath};
    if (include_baseline) {
      args.push_back("--baseline-of=" + baseline.string());
    }
    return args;
  }

  std::filesystem::path root_, saved_path_, draft_path_, png_;
  std::vector<uint8_t> saved_bytes_;
  Rom baseline_rom_;
  project::YazeProject project_;
};

TEST_F(DungeonRenderBaselineOfTest,
       OmittedBaselineRefusesWhileInPlaceAndRelocatedDraftsPass) {
  const auto in_place = MakeInPlaceSpriteDraft();
  Write(draft_path_, in_place);
  ASSERT_TRUE(rom_.LoadFromData(in_place).ok());
  rom_.set_filename(draft_path_.string());

  // (1) Omitted --baseline-of still refuses mismatched draft clone.
  handlers::DungeonRenderCommandHandler handler;
  std::string out;
  const auto refused = handler.Run(Args(saved_path_, false), &rom_, &out);
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_NE(refused.message().find("expected ROM identity"),
            absl::string_view::npos)
      << refused;
  EXPECT_FALSE(std::filesystem::exists(png_));

  // (2a) Valid in-place room sprite edit passes proof and guard.
  const auto in_place_proof = resources::VerifyRenderDraftBaseline(
      rom_, baseline_rom_, saved_path_.string(), project_, 0);
  ASSERT_TRUE(in_place_proof.ok()) << in_place_proof.status();
  EXPECT_EQ(in_place_proof->changed_bytes, 2u);
  ASSERT_EQ(in_place_proof->allowed_ranges.size(), 1u);
  EXPECT_EQ(in_place_proof->allowed_ranges[0].begin, kRoom0StreamPc);
  EXPECT_EQ(in_place_proof->allowed_ranges[0].end, kRoom0StreamPc + 8u);

  out.clear();
  const auto status = handler.Run(Args(saved_path_, true), &rom_, &out);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_NE(out.find("\"baseline_of\""), std::string::npos) << out;
  EXPECT_NE(out.find("\"changed_bytes\": 2"), std::string::npos) << out;
  EXPECT_TRUE(std::filesystem::exists(png_));
  EXPECT_EQ(rom_.vector(), in_place);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(ReadBytes(saved_path_), saved_bytes_);

  // (2b) Valid relocated (copy-on-write) sprite edit passes proof.
  const auto relocated = MakeRelocatedSpriteDraft();
  Rom reloc_rom;
  ASSERT_TRUE(reloc_rom.LoadFromData(relocated).ok());
  const auto reloc_proof = resources::VerifyRenderDraftBaseline(
      reloc_rom, baseline_rom_, saved_path_.string(), project_, 0);
  ASSERT_TRUE(reloc_proof.ok()) << reloc_proof.status();
  ASSERT_EQ(reloc_proof->allowed_ranges.size(), 2u);
  EXPECT_EQ(reloc_proof->allowed_ranges[0].begin, kSpriteTablePc);
  EXPECT_EQ(reloc_proof->allowed_ranges[0].end, kSpriteTablePc + 2u);
  EXPECT_EQ(reloc_proof->allowed_ranges[1].begin, kRelocStreamPc);
  EXPECT_EQ(reloc_proof->allowed_ranges[1].end, kRelocStreamPc + 11u);
}

TEST_F(DungeonRenderBaselineOfTest, RejectsSharedAndUnownedSpriteStorage) {
  auto reject = [&](const std::vector<uint8_t>& bytes, int room) {
    Rom draft;
    ASSERT_TRUE(draft.LoadFromData(bytes).ok());
    const auto proof = resources::VerifyRenderDraftBaseline(
        draft, baseline_rom_, saved_path_.string(), project_, room);
    EXPECT_TRUE(absl::IsFailedPrecondition(proof.status())) << proof.status();
  };

  // Rooms 1 and 2 share the empty list. Even its sort header is shared.
  auto empty = saved_bytes_;
  empty[kEmptyStreamPc] = 1;
  reject(empty, 1);

  // Pointer-only relocation into another room's live list must fail too.
  auto occupied = saved_bytes_;
  std::copy_n(occupied.begin() + kSpriteTablePc + 2, 2,
              occupied.begin() + kSpriteTablePc);
  reject(occupied, 0);

  auto outside = saved_bytes_;
  outside[kSpriteTablePc] = 0;
  outside[kSpriteTablePc + 1] = 0xF0;
  outside[0x4F001] = 0xFF;
  reject(outside, 0);

  // Give room 1 a second reference to room 0's populated list.
  std::copy_n(saved_bytes_.begin() + kSpriteTablePc, 2,
              saved_bytes_.begin() + kSpriteTablePc + 2);
  ASSERT_TRUE(baseline_rom_.LoadFromData(saved_bytes_).ok());
  project_.rom_metadata.expected_hash =
      util::ComputeSha1Hex(saved_bytes_.data(), saved_bytes_.size());
  reject(MakeInPlaceSpriteDraft(), 0);
  Rom detached;
  ASSERT_TRUE(detached.LoadFromData(MakeRelocatedSpriteDraft()).ok());
  const auto proof = resources::VerifyRenderDraftBaseline(
      detached, baseline_rom_, saved_path_.string(), project_, 0);
  EXPECT_TRUE(proof.ok()) << proof.status();
}

TEST_F(DungeonRenderBaselineOfTest,
       ForeignByteDiffAndMismatchedBaselineFailClosed) {
  // (3) Draft with a foreign byte outside room 0 sprite bytes fails closed.
  auto foreign = MakeInPlaceSpriteDraft();
  foreign[0x000100] ^= 0xFF;
  ASSERT_TRUE(rom_.LoadFromData(foreign).ok());
  rom_.set_filename(draft_path_.string());
  handlers::DungeonRenderCommandHandler handler;
  std::string out;
  const auto foreign_status = handler.Run(Args(saved_path_, true), &rom_, &out);
  EXPECT_TRUE(absl::IsFailedPrecondition(foreign_status)) << foreign_status;
  EXPECT_NE(foreign_status.message().find("1 unauthorized of 3 changed"),
            absl::string_view::npos)
      << foreign_status;
  EXPECT_NE(foreign_status.message().find("0x000100"), absl::string_view::npos)
      << foreign_status;
  EXPECT_FALSE(std::filesystem::exists(png_));

  // (4) --baseline-of ROM not matching project expected_hash fails closed.
  auto bad_saved = saved_bytes_;
  bad_saved[0x000200] ^= 0xFF;
  const auto bad_saved_path = root_ / "wrong_saved.sfc";
  Write(bad_saved_path, bad_saved);
  const auto valid_draft = MakeInPlaceSpriteDraft();
  ASSERT_TRUE(rom_.LoadFromData(valid_draft).ok());
  out.clear();
  const auto bad_base_status =
      handler.Run(Args(bad_saved_path, true), &rom_, &out);
  EXPECT_TRUE(absl::IsFailedPrecondition(bad_base_status)) << bad_base_status;
  EXPECT_NE(bad_base_status.message().find("differs from --project-context"),
            absl::string_view::npos)
      << bad_base_status;
  EXPECT_FALSE(std::filesystem::exists(png_));
  EXPECT_EQ(ReadBytes(saved_path_), saved_bytes_);

  // Read-only / mutual-exclusion / alias guards.
  EXPECT_TRUE(absl::IsInvalidArgument(
      handler.Run({"--room=0", "--output=" + png_.string(),
                   "--project-context=" + project_.filepath, "--baseline-of="},
                  &rom_, &out)));
  EXPECT_TRUE(absl::IsInvalidArgument(
      handler.Run({"--room=0", "--output=" + png_.string(),
                   "--baseline-of=" + saved_path_.string()},
                  &rom_, &out)));
  EXPECT_TRUE(absl::IsInvalidArgument(
      handler.Run({"--room=0", "--output=" + png_.string(),
                   "--project-context=" + project_.filepath,
                   "--baseline-of=" + saved_path_.string(), "--write"},
                  &rom_, &out)));
  EXPECT_TRUE(absl::IsInvalidArgument(
      handler.Run({"--room=0", "--output=" + png_.string(),
                   "--project-context=" + project_.filepath,
                   "--baseline-of=" + saved_path_.string(), "--sandbox"},
                  &rom_, &out)));
  EXPECT_TRUE(absl::IsInvalidArgument(
      handler.Run({"--room=0", "--output=" + saved_path_.string(),
                   "--project-context=" + project_.filepath,
                   "--baseline-of=" + saved_path_.string()},
                  &rom_, &out)));
}

TEST(DungeonRenderAccuracyTest,
     MainBlocksetSourcePrecedenceAndObject32StateRestore) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  auto bytes = std::move(fixture.bytes);
  if (bytes.size() < 0x240000) {
    bytes.resize(0x240000, 0);
  }
  bytes[zelda3::kGfxGroupsPointer] = 0x73;
  bytes[zelda3::kGfxGroupsPointer + 1] = 0xE0;
  for (uint16_t i = 0; i < 20; ++i) {
    const uint16_t word =
        static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
    bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
    bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  for (int i = 0; i < 20; ++i) {
    for (int c = 0; c < 90; ++c) {
      const size_t pc = zelda3::kDungeonsPalettes +
                        static_cast<size_t>(i) * 180 +
                        static_cast<size_t>(c) * 2;
      const uint16_t color =
          static_cast<uint16_t>(((i + 1) * 0x0421 + c * 0x0143) & 0x7FFF);
      bytes[pc] = color & 0xFF;
      bytes[pc + 1] = (color >> 8) & 0xFF;
    }
  }
  bytes[zelda3::kRoomHeaderPointer] = 0x00;
  bytes[zelda3::kRoomHeaderPointer + 1] = 0x80;
  bytes[zelda3::kRoomHeaderPointer + 2] = 0x02;
  bytes[zelda3::kRoomHeaderPointerBank] = 0x02;
  bytes[0x010000 + 0x05 * 2] = 0x00;
  bytes[0x010000 + 0x05 * 2 + 1] = 0x90;
  bytes[0x011000 + 2] = 0x02;  // header blockset = 2
  bytes[zelda3::kRoomObjectSubtype1 + 0x002 * 2] = 0xC8;
  bytes[zelda3::kRoomObjectSubtype1 + 0x002 * 2 + 1] = 0x02;
  bytes[zelda3::kRoomObjectPointer + 0] = 0x00;
  bytes[zelda3::kRoomObjectPointer + 1] = 0x80;
  bytes[zelda3::kRoomObjectPointer + 2] = 0x0E;
  constexpr int kRoomObjTablePc = 0x070000;
  for (int r = 0; r < zelda3::kLegacyDungeonRoomCount; ++r) {
    bytes[kRoomObjTablePc + r * 3 + 0] = 0x00;
    bytes[kRoomObjTablePc + r * 3 + 1] = 0x80;
    bytes[kRoomObjTablePc + r * 3 + 2] = 0x20;
  }
  bytes[0x100000] = 0x00;
  bytes[0x100001] = 0x00;
  bytes[0x100002] = 0xFF;
  bytes[0x100003] = 0xFF;
  bytes[0x100004] = 0xFF;
  bytes[0x100005] = 0xFF;
  bytes[0x100006] = 0xF0;
  bytes[0x100007] = 0xFF;
  bytes[0x100008] = 0xFF;
  bytes[0x100009] = 0xFF;
  for (int l = 0; l < 8; ++l) {
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 0] = 0x00;
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 1] = 0x81;
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 2] = 0x20;
  }
  bytes[0x100100] = 0xFF;
  bytes[0x100101] = 0xFF;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  zelda3::GameData game_data;
  ASSERT_TRUE(zelda3::LoadGameData(rom, game_data).ok());
  ASSERT_GT(game_data.main_blockset_ids.size(), 5u);
  game_data.room_default_entrances.assign(zelda3::kLegacyDungeonRoomCount, {});

  // Seed a stale Object 0x32 runtime count and verify RenderDungeonRoom
  // restores the CustomObjectManager state cleanly even without compiled slots.
  auto& manager = zelda3::CustomObjectManager::Get();
  const auto orig_state = manager.SnapshotState();
  absl::Cleanup restore = [&]() {
    manager.RestoreState(orig_state);
  };
  auto stale_state = orig_state;
  stale_state.custom_file_map[0x32] = {"slot0.bin"};
  stale_state.object32_runtime_count = 10;
  manager.RestoreState(stale_state);
  const bool saved_prison =
      core::FeatureFlags::get().kEnableObject32PrisonSlots;
  absl::Cleanup restore_flag = [&]() {
    core::FeatureFlags::get().kEnableObject32PrisonSlots = saved_prison;
  };
  core::FeatureFlags::get().kEnableObject32PrisonSlots = false;

  app::service::RenderService service(&rom, &game_data);

  // 1. No default entrance -> header_fallback.
  {
    app::service::RenderRequest req;
    req.room_id = 0x05;
    auto res = service.RenderDungeonRoom(req);
    ASSERT_TRUE(res.ok()) << res.status();
    EXPECT_EQ(res->main_blockset_source, "header_fallback");
    EXPECT_EQ(manager.SnapshotState().object32_runtime_count, 10);
  }

  // 2. Dungeon-map default -> inferred_default.
  game_data.room_default_entrances[0x05].source =
      zelda3::RoomEntranceSource::kDungeonMap;
  game_data.room_default_entrances[0x05].main_blockset = 3;
  {
    app::service::RenderRequest req;
    req.room_id = 0x05;
    auto res = service.RenderDungeonRoom(req);
    ASSERT_TRUE(res.ok()) << res.status();
    EXPECT_EQ(res->main_blockset_source, "inferred_default");
    EXPECT_EQ(res->main_blockset, 3);
  }

  // 3. Direct default -> direct_default.
  game_data.room_default_entrances[0x05].source =
      zelda3::RoomEntranceSource::kDirect;
  game_data.room_default_entrances[0x05].main_blockset = 4;
  {
    app::service::RenderRequest req;
    req.room_id = 0x05;
    auto res = service.RenderDungeonRoom(req);
    ASSERT_TRUE(res.ok()) << res.status();
    EXPECT_EQ(res->main_blockset_source, "direct_default");
    EXPECT_EQ(res->main_blockset, 4);
  }

  // 4. preview_header -> preview_header.
  {
    app::service::RenderRequest req;
    req.room_id = 0x05;
    req.preview_header = app::service::RenderRequest::PreviewHeader{
        .main_blockset = 1, .secondary_blockset = 2, .palette = 0};
    auto res = service.RenderDungeonRoom(req);
    ASSERT_TRUE(res.ok()) << res.status();
    EXPECT_EQ(res->main_blockset_source, "preview_header");
    EXPECT_EQ(res->main_blockset, 1);
  }

  // 5. Abyss profile-4 header override -> abyss_header.
  {
    app::service::RenderRequest req;
    req.room_id = 0x05;
    req.abyss_world_preview = true;
    auto style = std::make_shared<zelda3::abyss_gbc::StyleView>();
    style->header = zelda3::abyss_gbc::StyleView::Header{
        .main_blockset = 5, .secondary_blockset = 2, .palette = 0};
    req.abyss_style_preview = style;
    zelda3::WallKitRoomProfile fallback;
    fallback.profile_id = 4;
    req.project_wall_profile_fallback = fallback;
    auto res = service.RenderDungeonRoom(req);
    ASSERT_TRUE(res.ok()) << res.status();
    EXPECT_EQ(res->main_blockset_source, "abyss_header");
    EXPECT_EQ(res->main_blockset, 5);
  }
}

TEST(DungeonRenderAccuracyTest,
     ScopedCustomObjectBindingRestoresOnExitAndFailure) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   ("yaze_scoped_co_bind_" + std::to_string(now));
  std::filesystem::create_directories(dir / "custom_objects");
  absl::Cleanup rm = [&]() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  };

  auto& manager = zelda3::CustomObjectManager::Get();
  const auto orig_state = manager.SnapshotState();
  const bool orig_prison = core::FeatureFlags::get().kEnableObject32PrisonSlots;
  absl::Cleanup restore = [&]() {
    manager.RestoreState(orig_state);
    core::FeatureFlags::get().kEnableObject32PrisonSlots = orig_prison;
  };

  auto sentinel = orig_state;
  sentinel.base_path = "/sentinel/path";
  sentinel.dungeon_tile_patterns = "/sentinel/patterns.json";
  sentinel.custom_file_map[0x32] = {"sentinel.bin"};
  sentinel.object32_runtime_count = 10;
  manager.RestoreState(sentinel);
  core::FeatureFlags::get().kEnableObject32PrisonSlots = true;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());

  project::YazeProject proj;
  proj.filepath = (dir / "test.yaze").string();
  proj.custom_objects_folder = "custom_objects";
  proj.custom_object_files[0x32] = {"slot0.bin"};
  proj.feature_flags.kEnableObject32PrisonSlots = false;
  {
    app::service::ScopedCustomObjectProjectBinding binding;
    ASSERT_TRUE(binding.Bind(proj, &rom).ok());
    EXPECT_FALSE(core::FeatureFlags::get().kEnableObject32PrisonSlots);
    EXPECT_EQ(manager.SnapshotState().object32_runtime_count, 11);
  }
  EXPECT_TRUE(core::FeatureFlags::get().kEnableObject32PrisonSlots);
  EXPECT_EQ(manager.SnapshotState().base_path, "/sentinel/path");
  EXPECT_EQ(manager.SnapshotState().dungeon_tile_patterns,
            "/sentinel/patterns.json");
  EXPECT_EQ(manager.SnapshotState().object32_runtime_count, 10);

  // Failure path (invalid tile patterns path) also restores cleanly.
  proj.dungeon_tile_patterns = "missing_patterns.json";
  {
    app::service::ScopedCustomObjectProjectBinding binding;
    EXPECT_FALSE(binding.Bind(proj, &rom).ok());
  }
  EXPECT_TRUE(core::FeatureFlags::get().kEnableObject32PrisonSlots);
  EXPECT_EQ(manager.SnapshotState().base_path, "/sentinel/path");
  EXPECT_EQ(manager.SnapshotState().object32_runtime_count, 10);
}

TEST(DungeonRenderAccuracyTest,
     BindDungeonRenderProjectSurfacesCorruptCatalogError) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   ("yaze_bind_corrupt_cat_" + std::to_string(now));
  std::filesystem::create_directories(dir / "Data" / "dungeons");
  absl::Cleanup rm = [&]() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  };
  {
    std::ofstream out(dir / "Data" / "dungeons" / "expanded_objects.json");
    out << "{not valid json";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  project::YazeProject proj;
  proj.filepath = (dir / "test.yaze").string();
  proj.code_folder = dir.string();
  app::service::RenderRequest req;
  req.room_id = 0x05;
  std::optional<zelda3::ExpandedEntityCatalog> catalog;
  std::string profile;
  std::string kit;
  const auto st = app::service::BindDungeonRenderProject(
      rom, &proj, nullptr, /*allow_wall_fallback=*/false, req, catalog, profile,
      kit);
  EXPECT_FALSE(st.ok());
}

TEST(DungeonRenderAccuracyTest, AbyssGbcStaleCoverageEmitsWarning) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   ("yaze_abyss_stale_cov_" + std::to_string(now));
  const auto abyss_dir = dir / "abyss_gbc";
  std::filesystem::create_directories(abyss_dir);
  absl::Cleanup rm = [&]() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  };

  auto fixture = test::BuildOracleGfxSheetTestRom();
  auto bytes = std::move(fixture.bytes);
  if (bytes.size() < 0x240000) {
    bytes.resize(0x240000, 0);
  }
  bytes[zelda3::kGfxGroupsPointer] = 0x73;
  bytes[zelda3::kGfxGroupsPointer + 1] = 0xE0;
  for (uint16_t i = 0; i < 20; ++i) {
    const uint16_t word =
        static_cast<uint16_t>(i * zelda3::kDungeonPaletteBytes);
    bytes[zelda3::kDungeonPalettePointerTable + i * 2] = word & 0xFF;
    bytes[zelda3::kDungeonPalettePointerTable + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  bytes[zelda3::kRoomHeaderPointer] = 0x00;
  bytes[zelda3::kRoomHeaderPointer + 1] = 0x80;
  bytes[zelda3::kRoomHeaderPointer + 2] = 0x02;
  bytes[zelda3::kRoomHeaderPointerBank] = 0x02;
  bytes[0x010000 + 0x05 * 2] = 0x00;
  bytes[0x010000 + 0x05 * 2 + 1] = 0x90;
  bytes[zelda3::kRoomObjectPointer] = 0x00;
  bytes[zelda3::kRoomObjectPointer + 1] = 0x80;
  bytes[zelda3::kRoomObjectPointer + 2] = 0x0E;
  constexpr int kRoomObjTablePc = 0x070000;
  for (int r = 0; r < zelda3::kLegacyDungeonRoomCount; ++r) {
    bytes[kRoomObjTablePc + r * 3 + 0] = 0x00;
    bytes[kRoomObjTablePc + r * 3 + 1] = 0x80;
    bytes[kRoomObjTablePc + r * 3 + 2] = 0x20;
  }
  bytes[0x100000] = 0x00;
  bytes[0x100001] = 0x00;
  bytes[0x100002] = 0xFF;
  bytes[0x100003] = 0xFF;
  bytes[0x100004] = 0xFF;
  bytes[0x100005] = 0xFF;
  bytes[0x100006] = 0xF0;
  bytes[0x100007] = 0xFF;
  bytes[0x100008] = 0xFF;
  bytes[0x100009] = 0xFF;
  for (int l = 0; l < 8; ++l) {
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 0] = 0x00;
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 1] = 0x81;
    bytes[zelda3::kRoomObjectLayoutPointer + l * 3 + 2] = 0x20;
  }
  bytes[0x100100] = 0xFF;
  bytes[0x100101] = 0xFF;

  const auto rom_path = dir / "base.sfc";
  {
    std::ofstream out(rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good());
  }
  {
    std::ofstream out(abyss_dir / "styles.json");
    out << R"({"schema_version": 1, "styles": [{"name": "house", "rooms": ["0x005"]}]})";
  }
  {
    std::string pal_json = "[";
    for (int i = 0; i < 90; ++i) {
      if (i > 0) {
        pal_json += ",";
      }
      pal_json += absl::StrFormat("\"%04X\"", ((i + 3) * 0x0211) & 0x7FFF);
    }
    pal_json += "]";
    std::ofstream out(abyss_dir / "coverage.json");
    out << "{\"styles\": {\"house\": {\"rooms\": [], \"palette_words\": "
        << pal_json << ", \"sheets\": {}}}}";
  }

  handlers::DungeonRenderCommandHandler handler;
  std::string out;
  const auto st =
      handler.Run({"--rom=" + rom_path.string(), "--room=0x05", "--abyss-gbc",
                   "--abyss-dir=" + abyss_dir.string(),
                   "--output=" + (dir / "out.png").string(), "--format=json"},
                  nullptr, &out);
  ASSERT_TRUE(st.ok()) << st << "\n" << out;
  const auto json = nlohmann::json::parse(out);
  ASSERT_TRUE(json.contains("abyss_gbc"));
  EXPECT_FALSE(json.at("abyss_gbc").at("generated").get<bool>());
  EXPECT_TRUE(json.at("abyss_gbc").contains("warning"));
  EXPECT_TRUE(json.contains("main_blockset_source"));
}

}  // namespace
}  // namespace yaze::cli
