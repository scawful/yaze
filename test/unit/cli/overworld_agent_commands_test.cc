#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/game/overworld_sprite_edit_commands.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "oracle_rom_fixture.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/expanded_overworld_terrain_source.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/physical_page_display.h"

namespace yaze::cli {
namespace {

template <size_t N>
std::string WordFingerprint(const std::array<uint16_t, N>& words) {
  std::string bytes;
  bytes.reserve(N * 2);
  for (const auto word : words) {
    bytes.push_back(static_cast<char>(word));
    bytes.push_back(static_cast<char>(word >> 8));
  }
  return core::ComputeSourceArtifactSha256(bytes);
}

std::string ByteFingerprint(const std::vector<uint8_t>& bytes, size_t offset,
                            size_t count) {
  return core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(bytes.data() + offset), count});
}

TEST(LyraNativeAssetDescriptionTest, RejectsIncompleteSourceWithoutRom) {
  core::LyraMapProperties properties;
  zelda3::LyraNativeMapAssets missing{zelda3::OverworldMap{}, ""};
  for (const int state : {-1, 0, 3}) {
    EXPECT_FALSE(
        zelda3::DescribeLyraNativeMapAssets(properties, state, missing).ok())
        << "state=" << state;
  }
}

TEST(OverworldExportNativeSourceCommandTest,
     RequiresSavedNativeRomWithoutWrites) {
  handlers::OverworldExportNativeSourceCommandHandler command;
  resources::ArgumentParser args({});
  resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
  EXPECT_TRUE(command.ValidateArgs(args).ok());
  EXPECT_TRUE(absl::IsFailedPrecondition(command.Execute(nullptr, args, out)));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto before = rom.vector();
  EXPECT_TRUE(absl::IsFailedPrecondition(command.Execute(&rom, args, out)));
  EXPECT_EQ(rom.vector(), before);
}

TEST(LyraVerifyProjectCommandTest, RequiresLoadedRomAndProjectContext) {
  handlers::LyraVerifyProjectCommandHandler command;
  resources::ArgumentParser args({});
  resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
  EXPECT_TRUE(absl::IsFailedPrecondition(command.Execute(nullptr, args, out)));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto before = rom.vector();
  auto status = command.Execute(&rom, args, out);
  EXPECT_TRUE(absl::IsFailedPrecondition(status));
  EXPECT_NE(status.message().find("--project-context"), std::string::npos);
  EXPECT_EQ(rom.vector(), before);
}

TEST(LyraVerifyProjectCommandTest,
     RequiresSavedManagedTerrainBeforeLoadingAssets) {
  handlers::LyraVerifyProjectCommandHandler command;
  resources::ArgumentParser args({});
  resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto before = rom.vector();
  project::YazeProject project;
  project.name = "Native build inputs";
  project.filepath = "/nonexistent/lyra-project/Game.yaze";
  command.SetProjectContext(&project);
  auto status = command.Execute(&rom, args, out);
  EXPECT_TRUE(absl::IsFailedPrecondition(status));
  EXPECT_NE(status.message().find("before building"), std::string::npos);
  project.lyra_terrain_file = "Game.lyra-terrain.json";
  status = command.Execute(&rom, args, out);
  EXPECT_TRUE(absl::IsFailedPrecondition(status));
  EXPECT_NE(status.message().find("missing"), std::string::npos);
  EXPECT_EQ(rom.vector(), before);
}

std::filesystem::path UniqueDir(const std::string& tag) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("yaze_ow_agent_" + tag + "_" + std::to_string(stamp));
}

TEST(LyraVerifyProjectCommandTest,
     VerifiesNativeBindingsAndScopedRelocatedDefinitionsWithoutWrites) {
  const auto fixture = test::FindOracleRomFixture();
  if (fixture.empty())
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to the main-project Oracle ROM";
  const auto root = UniqueDir("lyra_verify");
  std::filesystem::create_directories(root);
  const auto previous_addresses = core::RomSettings::Get().address_overrides();
  const auto previous_flags = core::FeatureFlags::get();
  absl::Cleanup cleanup = [&]() {
    core::RomSettings::Get().SetAddressOverrides(previous_addresses);
    core::FeatureFlags::get() = previous_flags;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  };
  core::RomSettings::Get().ClearOverrides();
  core::FeatureFlags::get().overworld.kLoadCustomOverworld = true;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(fixture).ok());
  const auto layout = zelda3::DetectOverworldRomProfile(rom);
  ASSERT_TRUE(layout.has_expanded_tile32);
  const auto original_tr = zelda3::GetMap32TileTRExpanded();
  const auto table_bytes = zelda3::Map32StorageBytesForProfile(layout);
  auto image = rom.vector();
  ASSERT_LE(static_cast<size_t>(original_tr + table_bytes), image.size());
  const size_t relocated_tr = (image.size() + 0x7FFF) & ~size_t{0x7FFF};
  image.resize(relocated_tr + table_bytes);
  std::copy_n(image.begin() + original_tr, table_bytes,
              image.begin() + relocated_tr);
  // The first definition's TR quadrant differs only in the project-owned table.
  image[relocated_tr] ^= 1;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  project::YazeProject project;
  project.name = "Lyra native verification";
  project.filepath = (root / "Game.yaze").string();
  project.lyra_terrain_file = (root / "Game.lyra-terrain.json").string();
  project.rom_address_overrides
      .addresses[core::RomAddressKey::kOverworldMap32TrExpanded] =
      static_cast<uint32_t>(relocated_tr);
  core::RomSettings::Get().SetAddressOverrides(project.rom_address_overrides);
  zelda3::GameData data;
  zelda3::LoadOptions options;
  options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(rom, data, options).ok());
  auto source = std::make_unique<zelda3::Overworld>(&rom, &data);
  const auto source_status = source->Load(&rom);
  ASSERT_TRUE(source_status.ok()) << source_status;
  core::LyraTerrainProfile profile;
  ASSERT_TRUE(zelda3::BindLyraTerrainSource(*source, &profile).ok());
  auto document = core::LyraTerrainDocument::Create(profile);
  ASSERT_TRUE(document.ok()) << document.status();
  auto authoring = document->authoring();
  authoring.maps[0].properties.message_id = 0x42;
  authoring.maps[0].properties.graphics_sheets[3] = 0;
  // Keep the static lower half distinct from the animated sheet so the
  // descriptor cannot label the entire composite slot as animation bytes.
  authoring.maps[0].properties.graphics_sheets[7] = 0x3E;
  std::array<uint16_t, 128> background;
  for (size_t i = 0; i < background.size(); ++i)
    background[i] = static_cast<uint16_t>((i * 47 + 0x123) & 0x7FFF);
  authoring.maps[0].properties.background_palette = background;
  auto native_properties = authoring.maps[0].properties;
  native_properties.background_palette.reset();
  std::array<std::array<uint16_t, 256>, 3> expected_palettes;
  for (int state = 0; state < 3; ++state) {
    const auto native =
        zelda3::ResolveLyraMapAssets(*source, native_properties, state);
    ASSERT_TRUE(native.ok()) << native.status();
    const auto assets = zelda3::ResolveLyraMapAssets(
        *source, authoring.maps[0].properties, state);
    ASSERT_TRUE(assets.ok()) << assets.status();
    ASSERT_EQ(assets->source.current_palette().size(), 256);
    ASSERT_EQ(native->source.current_palette().size(), 256);
    for (size_t color = 0; color < 256; ++color) {
      expected_palettes[state][color] =
          color < 128 ? background[color]
                      : native->source.current_palette()[color].snes();
      EXPECT_EQ(assets->source.current_palette()[color].snes(),
                expected_palettes[state][color]);
    }
    const auto description = zelda3::DescribeLyraNativeMapAssets(
        authoring.maps[0].properties, state, *assets);
    ASSERT_TRUE(description.ok()) << description.status();
    const auto described = nlohmann::json::parse(*description);
    EXPECT_EQ(described["palette"]["words"],
              nlohmann::json(expected_palettes[state]));
    EXPECT_EQ(described["palette"]["uint16le_sha256"],
              WordFingerprint(expected_palettes[state]));
    EXPECT_EQ(described["palette"]["background_override_words"],
              nlohmann::json(background));
    EXPECT_EQ(described["palette"]["background_override_uint16le_sha256"],
              WordFingerprint(background));
    EXPECT_EQ(described["palette"]["runtime_consumer"], "unsupported");
    const auto& import_plan = described["palette"]["native_import_plan"];
    EXPECT_EQ(import_plan["assignment"], "unassigned");
    EXPECT_FALSE(import_plan["uniform_background_color"].get<bool>());
    EXPECT_FALSE(import_plan["shared_hud_matches"].get<bool>());
    ASSERT_EQ(import_plan["components"].size(), 4u);
    EXPECT_EQ(import_plan["components"][0]["colors"].size(), 35u);
    EXPECT_EQ(import_plan["components"][1]["colors"].size(), 7u);
    EXPECT_EQ(import_plan["components"][2]["colors"].size(), 21u);
    EXPECT_EQ(import_plan["components"][3]["colors"].size(), 21u);
    EXPECT_EQ(import_plan["components"][0]["colors"][0], background[33]);
    EXPECT_EQ(import_plan["components"][3]["colors"][20], background[127]);
    EXPECT_EQ(described["effective_sprite_graphics"],
              assets->source.sprite_graphics(state));
    EXPECT_EQ(described["effective_sprite_palette"],
              assets->source.sprite_palette(state));
    const auto& pixels = assets->source.current_graphics();
    ASSERT_EQ(pixels.size(), 0x10000);
    EXPECT_EQ(described["graphics"]["sha256"],
              ByteFingerprint(pixels, 0, pixels.size()));
    ASSERT_EQ(described["slots"].size(), 16);
    for (int slot = 0; slot < 16; ++slot) {
      const auto& row = described["slots"][slot];
      const auto sheet = row["sheet_id"].get<uint16_t>();
      EXPECT_EQ(row["slot"], slot);
      EXPECT_EQ(sheet, slot == 3 ? 0 : assets->source.static_graphics(slot));
      EXPECT_EQ(row["loader_sheet_id"], assets->source.static_graphics(slot));
      EXPECT_EQ(row["decoded_byte_count"], 4096);
      EXPECT_EQ(row["decoded_format"], "indexed8");
      EXPECT_EQ(row["decoded_sheet_sha256"],
                ByteFingerprint(data.graphics_buffer, sheet * 0x1000, 0x1000));
      EXPECT_EQ(row["resolved_offset"], slot * 0x1000);
      EXPECT_EQ(row["resolved_byte_count"], 4096);
      EXPECT_EQ(row["resolved_slot_sha256"],
                ByteFingerprint(pixels, slot * 0x1000, 0x1000));
      EXPECT_EQ(row["composite"], slot == 7);
    }
    const auto& animation = described["animation"];
    const auto animated = assets->source.animated_sheet();
    EXPECT_EQ(animation["sheet_id"], animated);
    EXPECT_EQ(animation["decoded_sheet_sha256"],
              ByteFingerprint(data.graphics_buffer, animated * 0x1000, 0x1000));
    EXPECT_EQ(animation["frame"], 0);
    EXPECT_EQ(animation["source_offset"], 0);
    EXPECT_EQ(animation["destination_offset"], 0x7000);
    EXPECT_EQ(animation["byte_count"], 0x800);
    EXPECT_EQ(animation["frame0_sha256"],
              ByteFingerprint(data.graphics_buffer, animated * 0x1000, 0x800));
    EXPECT_EQ(animation["composite_slot7_sha256"],
              ByteFingerprint(pixels, 0x7000, 0x1000));
    EXPECT_EQ(animation["static_lower_sheet_id"], 0x3E);
    EXPECT_EQ(animation["static_lower_source_offset"], 0x800);
    EXPECT_EQ(animation["static_lower_destination_offset"], 0x7800);
    EXPECT_EQ(animation["static_lower_byte_count"], 0x800);
    EXPECT_EQ(
        ByteFingerprint(pixels, 0x7800, 0x800),
        ByteFingerprint(data.graphics_buffer, 0x3E * 0x1000 + 0x800, 0x800));
    if (state == 0) {
      auto incomplete = *assets;
      incomplete.source.mutable_current_graphics()->pop_back();
      EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                       authoring.maps[0].properties, state, incomplete)
                       .ok());
      incomplete = *assets;
      incomplete.source.mutable_current_palette()->set_size(255);
      EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                       authoring.maps[0].properties, state, incomplete)
                       .ok());
      auto inconsistent = *assets;
      (*inconsistent.source.mutable_current_graphics())[0] ^= 1;
      EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                       authoring.maps[0].properties, state, inconsistent)
                       .ok());
      inconsistent = *assets;
      auto* palette = inconsistent.source.mutable_current_palette();
      (*palette)[0] =
          gfx::SnesColor(static_cast<uint16_t>((*palette)[0].snes() ^ 1));
      EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                       authoring.maps[0].properties, state, inconsistent)
                       .ok());
      inconsistent = *assets;
      inconsistent.binding.assign(64, '0');
      EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                       authoring.maps[0].properties, state, inconsistent)
                       .ok());
      auto wrong_properties = authoring.maps[0].properties;
      wrong_properties.palette_set ^= 1;
      EXPECT_FALSE(
          zelda3::DescribeLyraNativeMapAssets(wrong_properties, state, *assets)
              .ok());
      for (const int wrong_state : {-1, 1, 3})
        EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                         authoring.maps[0].properties, wrong_state, *assets)
                         .ok());
      {
        auto& decoded_pixel =
            data.graphics_buffer
                [authoring.maps[0].properties.graphics_sheets[0] * 0x1000];
        const uint8_t original_pixel = decoded_pixel;
        absl::Cleanup restore_pixel = [&]() {
          decoded_pixel = original_pixel;
        };
        decoded_pixel ^= 1;
        const auto drifted = zelda3::DescribeLyraNativeMapAssets(
            authoring.maps[0].properties, state, *assets);
        EXPECT_TRUE(absl::IsFailedPrecondition(drifted.status()));
      }
      {
        auto* donor = source->mutable_overworld_map(0x3A);
        ASSERT_NE(donor, nullptr);
        const uint16_t sheet = authoring.maps[0].properties.graphics_sheets[0];
        auto begin = data.graphics_buffer.begin() + sheet * 0x1000;
        std::vector<uint8_t> preview(begin, begin + 0x1000);
        preview[0] ^= 1;
        donor->SetGraphicsSheetOverrides({{sheet, std::move(preview)}});
        absl::Cleanup reset_overrides = [&]() {
          donor->SetGraphicsSheetOverrides({});
        };
        const auto overridden = zelda3::ResolveLyraMapAssets(
            *source, authoring.maps[0].properties, state);
        ASSERT_TRUE(overridden.ok()) << overridden.status();
        EXPECT_NE(overridden->binding, assets->binding);
        const auto unsafe_description = zelda3::DescribeLyraNativeMapAssets(
            authoring.maps[0].properties, state, *overridden);
        EXPECT_TRUE(absl::IsFailedPrecondition(unsafe_description.status()));
      }
      // A complete composite raster cannot conceal a missing decoded source.
      auto decoded = std::move(data.graphics_buffer);
      absl::Cleanup restore_decoded = [&]() {
        data.graphics_buffer = std::move(decoded);
      };
      EXPECT_FALSE(zelda3::DescribeLyraNativeMapAssets(
                       authoring.maps[0].properties, state, *assets)
                       .ok());
    }
    authoring.maps[0].asset_bindings[state] = assets->binding;
  }
  ASSERT_TRUE(document->SetAuthoring(document->authoring(), authoring).ok());
  const auto terrain_bytes = document->Serialize();
  std::ofstream(project.lyra_terrain_file) << terrain_bytes;

  core::RomAddressOverrides unrelated;
  unrelated.addresses[core::RomAddressKey::kOverworldMap32TrExpanded] =
      rom.size() + 0x20000;
  core::RomSettings::Get().SetAddressOverrides(unrelated);
  const auto before = rom.vector();
  handlers::LyraVerifyProjectCommandHandler command;
  command.SetProjectContext(&project);
  resources::ArgumentParser args({});
  resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
  out.BeginObject();
  const auto status = command.Execute(&rom, args, out);
  ASSERT_TRUE(status.ok()) << status;
  out.EndObject();
  const auto verified = nlohmann::json::parse(out.GetOutput());
  EXPECT_EQ(verified["map_count"], 32);
  EXPECT_EQ(verified["profile"]["tile16_definition_fingerprint"],
            profile.tile16_definition_fingerprint);
  EXPECT_EQ(verified["verified_asset_bindings"][0],
            nlohmann::json(authoring.maps[0].asset_bindings));
  EXPECT_EQ(verified["verified_asset_bindings"][1],
            nlohmann::json::array({"", "", ""}));
  const auto definitions = source->tiles32_unique();
  EXPECT_EQ(verified["native_tile32_capacity"], definitions.size());
  EXPECT_EQ(verified["native_definitions"][0][1], definitions[0].tile1_);
  EXPECT_EQ(core::RomSettings::Get().address_overrides().addresses,
            unrelated.addresses);
  EXPECT_EQ(rom.vector(), before);
  std::ifstream saved(project.lyra_terrain_file);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(saved), {}),
            terrain_bytes);

  auto changed = document->authoring();
  auto& stale = changed.maps[0].asset_bindings[1];
  stale[0] = stale[0] == '0' ? '1' : '0';
  ASSERT_TRUE(document->SetAuthoring(document->authoring(), changed).ok());
  saved.close();
  std::ofstream(project.lyra_terrain_file) << document->Serialize();
  resources::OutputFormatter rejected(
      resources::OutputFormatter::Format::kJson);
  const auto stale_status = command.Execute(&rom, args, rejected);
  EXPECT_TRUE(absl::IsFailedPrecondition(stale_status));
  EXPECT_NE(stale_status.message().find("state 1 native asset binding changed"),
            std::string::npos);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(core::RomSettings::Get().address_overrides().addresses,
            unrelated.addresses);

  handlers::LyraInspectProjectCommandHandler inspection;
  inspection.SetProjectContext(&project);
  resources::OutputFormatter inspected_output(
      resources::OutputFormatter::Format::kJson);
  inspected_output.BeginObject();
  const auto inspect_status = inspection.Execute(&rom, args, inspected_output);
  ASSERT_TRUE(inspect_status.ok()) << inspect_status;
  inspected_output.EndObject();
  const auto inspected = nlohmann::json::parse(inspected_output.GetOutput());
  EXPECT_EQ(inspected["inspection_only"], true);
  EXPECT_EQ(inspected["asset_binding_mismatches"], 1);
  EXPECT_TRUE(inspected["project_descriptor_sha256"].is_null());
  ASSERT_TRUE(inspected["rom_address_overrides"].is_object());
  EXPECT_FALSE(inspected["rom_address_overrides"].empty());
  EXPECT_EQ(inspected["rom_address_overrides_sha256"],
            core::ComputeSourceArtifactSha256(
                inspected["rom_address_overrides"].dump()));
  ASSERT_EQ(inspected["map_assets"].size(), 96);
  for (int map = 0; map < core::LyraTerrainDocument::kMapCount; ++map) {
    for (int state = 0; state < 3; ++state) {
      SCOPED_TRACE("map=" + std::to_string(map + 0xA0) +
                   " state=" + std::to_string(state));
      const auto& row = inspected["map_assets"][map * 3 + state];
      EXPECT_EQ(row["map_id"], map + 0xA0);
      EXPECT_EQ(row["state"], state);
      EXPECT_EQ(row["stored_binding"], changed.maps[map].asset_bindings[state]);
      EXPECT_EQ(row["binding_changed"], map == 0 && state == 1);
      EXPECT_EQ(row["runtime_assignment"], "unassigned");
      const auto& native = row["native_assets"];
      EXPECT_EQ(native["schema"], "yaze.lyra-native-resolution.v1");
      EXPECT_EQ(native["resolution_mode"], "native-only");
      EXPECT_EQ(native["resolver_seed_map"], 0x3A);
      EXPECT_EQ(native["state"], state);
      EXPECT_EQ(native["inspection_only"], true);
      EXPECT_EQ(native["runtime_assignment"], "unassigned");
      EXPECT_TRUE(native["custom_catalog_binding"].is_null());
      EXPECT_EQ(native["custom_transfers"], nlohmann::json::array());
      EXPECT_EQ(native["native_base_binding"], row["current_binding"]);
      EXPECT_EQ(row["native_base_binding"], row["current_binding"]);
      EXPECT_FALSE(native.contains("gameplay_parent"));
      EXPECT_FALSE(native.contains("footprint"));
      const auto& properties = native["saved_properties"];
      EXPECT_EQ(properties["graphics_sheets"],
                nlohmann::json(changed.maps[map].properties.graphics_sheets));
      EXPECT_EQ(properties["sprite_graphics"],
                nlohmann::json::array({-1, -1, -1}));
      EXPECT_EQ(properties["sprite_palettes"],
                nlohmann::json::array({-1, -1, -1}));
      ASSERT_EQ(native["slots"].size(), 16);
      EXPECT_EQ(native["graphics"]["format"], "indexed8");
      EXPECT_EQ(native["graphics"]["byte_count"], 65536);
      EXPECT_EQ(native["palette"]["words"], row["palette_words"]);
      ASSERT_EQ(row["palette_words"].size(), 256);
      if (map == 0) {
        EXPECT_EQ(native["native_base_binding"],
                  authoring.maps[0].asset_bindings[state]);
        EXPECT_EQ(native["palette"]["words"],
                  nlohmann::json(expected_palettes[state]));
        EXPECT_EQ(native["palette"]["uint16le_sha256"],
                  WordFingerprint(expected_palettes[state]));
        EXPECT_EQ(native["palette"]["background_override_words"],
                  nlohmann::json(background));
        EXPECT_EQ(native["palette"]["background_override_uint16le_sha256"],
                  WordFingerprint(background));
        EXPECT_EQ(native["palette"]["runtime_consumer"], "unsupported");
      } else {
        EXPECT_TRUE(native["palette"]["background_override_words"].is_null());
        EXPECT_TRUE(
            native["palette"]["background_override_uint16le_sha256"].is_null());
        EXPECT_EQ(native["palette"]["runtime_consumer"], "unassigned");
      }
    }
  }
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(core::RomSettings::Get().address_overrides().addresses,
            unrelated.addresses);
  std::ifstream inspected_sidecar(project.lyra_terrain_file);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(inspected_sidecar), {}),
            document->Serialize());

  // LoadGameData's normal expansion must stay disabled on a failing input too.
  auto small_image = before;
  small_image.resize(0x100000);
  Rom small;
  ASSERT_TRUE(small.LoadFromData(small_image).ok());
  const auto small_before = small.vector();
  resources::OutputFormatter failed(resources::OutputFormatter::Format::kJson);
  EXPECT_FALSE(command.Execute(&small, args, failed).ok());
  EXPECT_EQ(small.vector(), small_before);
  EXPECT_EQ(core::RomSettings::Get().address_overrides().addresses,
            unrelated.addresses);
}

TEST(OverworldSpriteEditGuardTest, DetectsRomInsideOracleCheckout) {
  const auto root = UniqueDir("guard");
  std::filesystem::create_directories(root / "checkout" / "Roms");
  std::filesystem::create_directories(root / "copy" / "Roms");
  std::ofstream(root / "checkout" / "Oracle_main.asm") << "; main\n";
  std::ofstream(root / "checkout" / "Roms" / "oos168.sfc") << "rom";
  std::ofstream(root / "copy" / "Roms" / "oos168.sfc") << "rom";

  EXPECT_TRUE(handlers::IsOracleProjectRomPath(root / "checkout" / "Roms" /
                                               "oos168.sfc"));
  // Relative-looking paths with .. still resolve to the checkout.
  EXPECT_TRUE(handlers::IsOracleProjectRomPath(
      root / "copy" / ".." / "checkout" / "Roms" / "oos168.sfc"));
  EXPECT_FALSE(
      handlers::IsOracleProjectRomPath(root / "copy" / "Roms" / "oos168.sfc"));
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST(OverworldRenderServiceTest, RejectsBadRequestsBeforeLoading) {
  app::service::RenderService service(nullptr, nullptr);
  app::service::OverworldRenderRequest request;
  request.scale = 0.0f;
  EXPECT_TRUE(
      absl::IsInvalidArgument(service.RenderOverworldArea(request).status()));
  request.scale = 1.0f;
  EXPECT_TRUE(absl::IsFailedPrecondition(
      service.RenderOverworldArea(request).status()));

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::GameData data;
  app::service::RenderService loaded_service(&rom, &data);
  for (const int screen : {-1, 0xC0, 0x100}) {
    request.screen_id = screen;
    EXPECT_TRUE(absl::IsInvalidArgument(
        loaded_service.RenderOverworldArea(request).status()));
  }
}

TEST(OverworldRenderServiceTest, AddedScreenUsesMaterializedMapCount) {
  const auto fixture = test::FindOracleRomFixture();
  if (fixture.empty()) {
    GTEST_SKIP()
        << "Set YAZE_TEST_ROM_OOS to a native192 or legacy160 Oracle ROM";
  }
  const auto previous_addresses = core::RomSettings::Get().address_overrides();
  const auto previous_flags = core::FeatureFlags::get();
  absl::Cleanup restore = [&] {
    core::RomSettings::Get().SetAddressOverrides(previous_addresses);
    core::FeatureFlags::get() = previous_flags;
  };
  core::RomSettings::Get().ClearOverrides();
  core::FeatureFlags::get().overworld.kLoadCustomOverworld = true;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(fixture).ok());
  // A raw fixture has no project descriptor. Respect the same explicit
  // revision-5 read opt-in as z3ed, leaving ordinary fixtures unchanged.
  if (rom::EnvRequestsExperimentalPageTile16())
    rom.EnableExperimentalPageTile16();
  const auto layout = rom.InspectLyraLayout();
  const bool expanded = rom::IsNativeSpecialOverworldLayout(layout) &&
                        layout.capacity == zelda3::kExpandedMapCount;
  const auto before = rom.vector();
  zelda3::GameData data;
  zelda3::LoadOptions options;
  options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(rom, data, options).ok());
  app::service::RenderService service(&rom, &data);
  app::service::OverworldRenderRequest request;
  request.screen_id = expanded ? 0xA2 : 0xA0;
  request.area_overlay = false;
  const auto result = service.RenderOverworldArea(request);
  if (expanded) {
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->requested_screen, 0xA2);
    EXPECT_FALSE(result->png_data.empty());
    EXPECT_GE(result->width, 512);
    EXPECT_GE(result->height, 512);
    EXPECT_NE(std::find(result->screens.begin(), result->screens.end(), 0xA2),
              result->screens.end());
    for (const int screen : result->screens) {
      EXPECT_GE(screen, 0);
      EXPECT_LT(screen, 192);
    }
  } else {
    EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
  }
  EXPECT_EQ(rom.vector(), before);
}

// A project whose manifest DMAs one 4bpp tile to VRAM word 0x2C00 (BG
// character 0xC0) in the area keyed by parent_map, like Oracle's Dragon Ship.
class OverworldRenderGraphicsPreviewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = UniqueDir("preview");
    std::filesystem::create_directories(root_ / "Data" / "gfx");
    std::vector<char> tile(32, 0);
    // Row 0 sets all four bitplanes: pixel value 15 across the row.
    tile[0] = tile[1] = tile[16] = tile[17] = static_cast<char>(0xFF);
    std::ofstream(root_ / "Data" / "gfx" / "boat.bin", std::ios::binary)
        .write(tile.data(), static_cast<std::streamsize>(tile.size()));
    WriteManifest(0x30);
    project_.filepath = (root_ / "Game.yaze").string();
    project_.overworld_graphics_preview = "Data/preview.json";
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }
  void WriteManifest(int parent_map) {
    const nlohmann::json document = {{"schema_version", 1},
                                     {"areas",
                                      {{{"parent_map", parent_map},
                                        {"bg_character_base_word", 0x2000},
                                        {"transfers",
                                         {{{"path", "gfx/boat.bin"},
                                           {"format", "snes4bpp"},
                                           {"byte_count", 32},
                                           {"vram_word_address", 0x2C00}}}}}}}};
    std::ofstream(root_ / "Data" / "preview.json") << document.dump();
  }
  std::string Manifest() const {
    return (root_ / "Data" / "preview.json").lexically_normal().string();
  }
  std::filesystem::path root_;
  project::YazeProject project_;
};

TEST_F(OverworldRenderGraphicsPreviewTest,
       PhysicalDisplayIsPageLocalAndGuarded) {
  const nlohmann::json rule = {
      {"parent_map", 0x90},
      {"page", 0x90},
      {"tile16", 2},
      {"source_words", {5, 6, 7, 8}},
      {"donor_tile16", 1},
      {"donor_source_words", {1, 0x4002, 0x8003, 0x2004}},
      {"transform", "mirror_x"}};
  nlohmann::json manifest = {
      {"schema_version", 1},
      {"areas", nlohmann::json::array()},
      {"physical_page_display_words", nlohmann::json::array({rule})}};
  auto load = [&]() {
    std::ofstream(Manifest()) << manifest.dump();
    return handlers::ResolveOverworldRenderGraphicsPreview(&project_,
                                                           std::nullopt);
  };
  const auto preview = load();
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_TRUE(preview->preview.empty());
  auto parent = preview->display_overrides.at(0x90);
  parent.display_words[3] = {9, 10, 11, 12};
  const auto page = parent.ForPage(0x90);
  const auto sibling = parent.ForPage(0x91);
  EXPECT_EQ(page.display_words.at(2),
            (std::array<uint16_t, 4>{2, 0x4001, 0x6004, 0xC003}));
  EXPECT_FALSE(sibling.display_words.contains(2));
  EXPECT_TRUE(sibling.physical_pages.empty());
  EXPECT_EQ(page.display_words.at(3), sibling.display_words.at(3));
  EXPECT_FALSE(parent.display_words.contains(2));
  const auto& rules = page.physical_pages.at(0x90);
  std::vector<gfx::Tile16> defs(3);
  auto tile = [](int a, int b, int c, int d) {
    return gfx::Tile16(gfx::WordToTileInfo(a), gfx::WordToTileInfo(b),
                       gfx::WordToTileInfo(c), gfx::WordToTileInfo(d));
  };
  defs[1] = tile(1, 0x4002, 0x8003, 0x2004);
  defs[2] = tile(5, 6, 7, 8);
  EXPECT_TRUE(zelda3::ValidateDisplaySources(rules, defs, 0x90).ok());
  defs[2] = tile(5, 6, 7, 9);
  EXPECT_FALSE(zelda3::ValidateDisplaySources(rules, defs, 0x90).ok());
  defs[2] = tile(5, 6, 7, 8);
  defs[1] = tile(1, 2, 0x8003, 0x2004);
  EXPECT_FALSE(zelda3::ValidateDisplaySources(rules, defs, 0x90).ok());

  auto& entries = manifest["physical_page_display_words"];
  entries[0]["page"] = 0x91;
  auto child = load();
  ASSERT_TRUE(child.ok()) << child.status();
  const auto& inherited = child->display_overrides.at(0x90);
  EXPECT_TRUE(inherited.ForPage(0x90).empty());
  EXPECT_TRUE(inherited.ForPage(0x91).display_words.contains(2));
  entries = nlohmann::json::array({rule, rule});
  EXPECT_FALSE(load().ok());
  entries[1]["tile16"] = 1;
  EXPECT_FALSE(load().ok());
  for (const auto& [field, value] :
       std::vector<std::pair<std::string, nlohmann::json>>{
           {"page", 127},
           {"parent_map", 192},
           {"page", true},
           {"tile16", -1},
           {"tile16", 4096},
           {"donor_tile16", 2},
           {"transform", "rotate"},
           {"source_words", {1, 2, 3}},
           {"donor_source_words", {1, 2, 3, 65536}},
           {"source_words", {1, 2, 3, false}},
           {"typo", true}}) {
    entries = nlohmann::json::array({rule});
    entries[0][field] = value;
    EXPECT_FALSE(load().ok()) << field;
  }
}

TEST_F(OverworldRenderGraphicsPreviewTest, ProjectManifestLoadsByDefault) {
  for (const auto& flag :
       {std::optional<std::string>(), std::optional<std::string>("on")}) {
    auto resolved =
        handlers::ResolveOverworldRenderGraphicsPreview(&project_, flag);
    ASSERT_TRUE(resolved.ok()) << resolved.status();
    EXPECT_EQ(resolved->mode, "project");
    EXPECT_EQ(resolved->manifest, Manifest());
    ASSERT_TRUE(resolved->preview.contains(0x30));
    const auto& tiles = resolved->preview.at(0x30);
    ASSERT_EQ(tiles.size(), 1u);
    EXPECT_EQ(tiles.at(0xC0)[0], 15);
    EXPECT_EQ(tiles.at(0xC0)[8], 0);
  }
}

TEST_F(OverworldRenderGraphicsPreviewTest, AreaKeyIsManifestData) {
  // Moving the ship to a wide map at $38/$39 only edits the manifest.
  WriteManifest(0x38);
  auto resolved =
      handlers::ResolveOverworldRenderGraphicsPreview(&project_, std::nullopt);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_FALSE(resolved->preview.contains(0x30));
  EXPECT_TRUE(resolved->preview.contains(0x38));
}

TEST_F(OverworldRenderGraphicsPreviewTest, OffSkipsTheManifestEntirely) {
  project_.overworld_graphics_preview = "Data/missing.json";
  auto resolved = handlers::ResolveOverworldRenderGraphicsPreview(
      &project_, std::string("off"));
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_EQ(resolved->mode, "off");
  EXPECT_TRUE(resolved->manifest.empty());
  EXPECT_TRUE(resolved->preview.empty());
}

TEST_F(OverworldRenderGraphicsPreviewTest, ExplicitManifestNeedsNoProject) {
  auto resolved =
      handlers::ResolveOverworldRenderGraphicsPreview(nullptr, Manifest());
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_EQ(resolved->mode, "file");
  EXPECT_TRUE(resolved->preview.contains(0x30));
}

TEST_F(OverworldRenderGraphicsPreviewTest, MissingConfigurationFailsOnRequest) {
  auto none =
      handlers::ResolveOverworldRenderGraphicsPreview(nullptr, std::nullopt);
  ASSERT_TRUE(none.ok()) << none.status();
  EXPECT_EQ(none->mode, "none");
  EXPECT_TRUE(none->preview.empty());

  EXPECT_TRUE(absl::IsFailedPrecondition(
      handlers::ResolveOverworldRenderGraphicsPreview(nullptr,
                                                      std::string("on"))
          .status()));
  project::YazeProject unconfigured;
  unconfigured.filepath = project_.filepath;
  EXPECT_TRUE(absl::IsFailedPrecondition(
      handlers::ResolveOverworldRenderGraphicsPreview(&unconfigured,
                                                      std::string("on"))
          .status()));

  project_.overworld_graphics_preview = "Data/missing.json";
  auto broken =
      handlers::ResolveOverworldRenderGraphicsPreview(&project_, std::nullopt);
  ASSERT_FALSE(broken.ok());
  EXPECT_NE(broken.status().message().find("missing.json"), std::string::npos);
}

TEST(OverworldRenderServiceTest, GraphicsPreviewRedrawsOnlyItsArea) {
  const auto rom_path = test::FindOracleRomFixture();
  if (rom_path.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  // A raw fixture has no project descriptor. Respect the same explicit
  // revision-5 read opt-in as z3ed, leaving ordinary fixtures unchanged.
  if (rom::EnvRequestsExperimentalPageTile16())
    rom.EnableExperimentalPageTile16();
  zelda3::GameData game_data;
  ASSERT_TRUE(zelda3::LoadGameData(rom, game_data).ok());
  app::service::RenderService service(&rom, &game_data);

  zelda3::PreviewTile8 pixels{};
  pixels.fill(13);
  zelda3::AreaGraphicsPreview tiles;
  for (uint16_t id = 0xC0; id < 0x1C0; ++id) {
    tiles.emplace(id, pixels);
  }
  app::service::OverworldRenderRequest plain;
  plain.area_overlay = false;
  // Resolve the fixture's parent: the relocated wide ship uses $38/$39,
  // while older Oracle fixtures used the large $30 area.
  plain.screen_id = 0x39;
  auto without = service.RenderOverworldArea(plain);
  ASSERT_TRUE(without.ok()) << without.status();
  const int parent = without->parent_screen;
  ASSERT_NE(parent, plain.screen_id);
  ASSERT_NE(parent, 0x00);
  auto previewed = plain;
  previewed.graphics_preview = {{parent, tiles}};
  auto with = service.RenderOverworldArea(previewed);
  ASSERT_TRUE(with.ok()) << with.status();
  ASSERT_EQ(with->parent_screen, parent);
  EXPECT_FALSE(without->graphics_preview);
  EXPECT_TRUE(with->graphics_preview);
  EXPECT_NE(with->png_data, without->png_data);

  // Areas outside the manifest render exactly as before.
  plain.screen_id = previewed.screen_id = 0x00;
  without = service.RenderOverworldArea(plain);
  with = service.RenderOverworldArea(previewed);
  ASSERT_TRUE(without.ok()) << without.status();
  ASSERT_TRUE(with.ok()) << with.status();
  ASSERT_NE(with->parent_screen, parent);
  EXPECT_FALSE(with->graphics_preview);
  EXPECT_EQ(with->png_data, without->png_data);
}

// overworld-render must use LoadNativeSourceGameData so --project-context
// source-only sheets (Sea Zora F6..) are present; plain LoadGameData omits them.
TEST(OverworldRenderNativeSourceTest,
     ProjectSourceBindsSheetAndRefusesStaleIdentity) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze-ow-render-source-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "Data/graphics");
  const absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };

  std::vector<uint8_t> pixels(4096, 0);
  pixels[0] = 3;
  pixels[136] = 7;
  const auto sheet_name = "246.txt";  // 0xF6
  {
    std::ofstream out(root / "Data/graphics" / sheet_name, std::ios::binary);
    out << core::GfxSheetSource::EncodeText(pixels);
    ASSERT_TRUE(out.good());
  }
  nlohmann::json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "lz2"},
      {"sheets",
       nlohmann::json::array(
           {{{"global_sheet", 0xF6},
             {"source", sheet_name},
             {"decoded_sha256", core::GfxSheetSource::DecodedSha256(pixels)},
             {"why", "source-only render fixture"}}})}};
  const auto spec_path = root / "Data/graphics/source_sprite_sheets.json";
  {
    std::ofstream out(spec_path, std::ios::binary);
    out << spec.dump(2) << '\n';
    ASSERT_TRUE(out.good());
  }
  const std::string spec_text = [&] {
    std::ifstream in(spec_path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(in), {}};
  }();

  project::YazeProject project;
  project.filepath = (root / "render.yaze").string();
  project.code_folder = root.string();
  project.name = "Overworld render source fixture";
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec_text);
  ASSERT_TRUE(project.Save().ok());

  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] =
      1;  // US tables; LoadNativeSource refuses JP without layout
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  {
    zelda3::GameData plain;
    zelda3::LoadOptions options;
    options.expand_rom = false;
    ASSERT_TRUE(zelda3::LoadGameData(rom, plain, options).ok());
    EXPECT_FALSE(plain.HasGraphicsSheet(0xF6));
  }

  {
    zelda3::GameData bound;
    const auto bound_status =
        handlers::LoadNativeSourceGameData(rom, &project, bound);
    ASSERT_TRUE(bound_status.ok()) << bound_status;
    ASSERT_TRUE(bound.gfx_sheet_source.has_value());
    EXPECT_TRUE(bound.HasGraphicsSheet(0xF6));
    EXPECT_EQ(bound.gfx_sheet_source->sheets().at(0xF6).pixels, pixels);
    const auto* begin = bound.graphics_buffer.data() + 0xF6 * 4096;
    EXPECT_EQ(std::vector<uint8_t>(begin, begin + 4096), pixels);
  }

  {
    project.graphics_sheets.source_spec_sha1 = std::string(40, '0');
    zelda3::GameData refused;
    const auto status =
        handlers::LoadNativeSourceGameData(rom, &project, refused);
    EXPECT_FALSE(status.ok());
    EXPECT_THAT(std::string(status.message()),
                ::testing::HasSubstr("SHA1 mismatch"));
    EXPECT_FALSE(refused.gfx_sheet_source.has_value());
  }

  {
    project.graphics_sheets.source_spec_sha1 =
        core::GfxSheetSource::SpecSha1(spec_text);
    // Still a legal 3bpp index, but not the declared decoded hash.
    pixels[0] = 4;
    {
      std::ofstream out(root / "Data/graphics" / sheet_name, std::ios::binary);
      out << core::GfxSheetSource::EncodeText(pixels);
      ASSERT_TRUE(out.good());
    }
    zelda3::GameData refused;
    const auto status =
        handlers::LoadNativeSourceGameData(rom, &project, refused);
    EXPECT_FALSE(status.ok());
    EXPECT_THAT(std::string(status.message()),
                ::testing::HasSubstr("SHA256 mismatch"));
  }
}

TEST(OverworldRenderSourceTest,
     NativeSourceGraphicsProvenanceOmitsLegacySpriteSheets) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze-ow-provenance-global-only-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "Data/graphics");
  fs::create_directories(root / "Util");
  const absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };

  auto write_text = [](const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), content.size());
    ASSERT_TRUE(out.good());
  };

  std::vector<uint8_t> legacy_png_pixels(4096, 1);
  legacy_png_pixels[0] = 5;
  std::vector<uint8_t> legacy_txt_pixels(4096, 2);
  std::vector<uint8_t> df_pixels(4096, 3);
  df_pixels[4] = 6;
  std::vector<uint8_t> eb_pixels(4096, 4);
  eb_pixels[7] = 7;

  auto encoded_png = util::EncodeIndexedPng(
      128, 32, legacy_png_pixels,
      std::vector<std::array<uint8_t, 4>>(8, {16, 32, 48, 255}));
  ASSERT_TRUE(encoded_png.ok()) << encoded_png.status();
  ASSERT_TRUE(
      util::WriteBinaryFile((root / "Data/graphics/legacy-100.png").string(),
                            *encoded_png)
          .ok());
  write_text(root / "Data/graphics/legacy-64.txt",
             core::GfxSheetSource::EncodeText(legacy_txt_pixels));
  write_text(root / "Data/graphics/df.txt",
             core::GfxSheetSource::EncodeText(df_pixels));
  write_text(root / "Data/graphics/eb.txt",
             core::GfxSheetSource::EncodeText(eb_pixels));
  write_text(root / "Util/macros.asm", "!ENABLE_SKY_OVERWORLD_GRAPHICS = 1\n");

  const nlohmann::json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "lz2"},
      {"sheets",
       nlohmann::json::array(
           {{{"sprite_sheet", "0x64"},
             {"source", "legacy-100.png"},
             {"base_sha256", std::string(64, 'a')},
             {"identity", false},
             {"why", "Legacy PNG sprite override ($D7)"}},
            {{"sprite_sheet", "0x40"},
             {"source", "legacy-64.txt"},
             {"base_sha256", std::string(64, 'b')},
             {"identity", false},
             {"why", "Legacy text sprite override ($B3)"}},
            {{"global_sheet", "0xDF"},
             {"source", "df.txt"},
             {"decoded_sha256", core::GfxSheetSource::DecodedSha256(df_pixels)},
             {"why", "Expanded unflagged global sheet"}},
            {{"global_sheet", "0xEB"},
             {"source", "eb.txt"},
             {"decoded_sha256", core::GfxSheetSource::DecodedSha256(eb_pixels)},
             {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
             {"why", "Expanded flagged global sheet"}}})}};
  const std::string spec_text = spec.dump(2) + "\n";
  write_text(root / "Data/graphics/source_sprite_sheets.json", spec_text);

  project::YazeProject project;
  project.filepath = (root / "provenance.yaze").string();
  project.code_folder = root.string();
  project.name = "Mixed legacy and global source fixture";
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec_text);
  ASSERT_TRUE(project.Save().ok());

  auto source = core::GfxSheetSource::Load(project);
  ASSERT_TRUE(source.ok()) << source.status();
  // Graphics editor loads both legacy sprite_sheet overrides and expanded globals.
  ASSERT_TRUE(source->sheets().contains(0xB3));
  ASSERT_TRUE(source->sheets().contains(0xD7));
  ASSERT_TRUE(source->sheets().contains(0xDF));
  ASSERT_TRUE(source->sheets().contains(0xEB));

  const auto provenance = handlers::BuildNativeSourceGraphicsProvenance(
      project.graphics_sheets.source_spec, *source);
  EXPECT_EQ(provenance.at("spec"), "Data/graphics/source_sprite_sheets.json");
  EXPECT_EQ(provenance.at("spec_sha1"), source->spec_sha1());

  const auto df_sha = core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(df_pixels.data()), df_pixels.size()});
  const auto eb_sha = core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(eb_pixels.data()), eb_pixels.size()});
  EXPECT_EQ(provenance.at("sheets"),
            nlohmann::json::array({{{"sheet_id", 0xDF},
                                    {"source", "df.txt"},
                                    {"flag", nullptr},
                                    {"decoded_sheet_sha256", df_sha}},
                                   {{"sheet_id", 0xEB},
                                    {"source", "eb.txt"},
                                    {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
                                    {"decoded_sheet_sha256", eb_sha}}}));
}

TEST(OverworldExportNativeSourceCommandTest, SourceRootValidation) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  handlers::OverworldExportNativeSourceCommandHandler command;

  // Missing --project-context must fail cleanly when --source-root is passed.
  {
    resources::ArgumentParser args({"--source-root=/tmp"});
    resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
    // Construct a minimal fake-valid ROM check isn't reached until layout check;
    // test missing-dir first via project context set, and missing context via a
    // render handler where ResolveEffectiveProjectForSourceRoot runs before layout.
    (void)args;
    (void)out;
  }

  const auto root = UniqueDir("source_root_val");
  std::filesystem::create_directories(root);
  absl::Cleanup cleanup = [&]() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  };
  const auto render_out = root / "out.png";

  // overworld-render --source-root without --project-context returns FailedPrecondition.
  {
    handlers::OverworldRenderCommandHandler render_cmd;
    resources::ArgumentParser args({"--screen=0x00",
                                    "--out=" + render_out.string(),
                                    "--source-root=" + root.string()});
    resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
    auto status = render_cmd.Execute(&rom, args, out);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  }

  // Nonexistent --source-root directory returns InvalidArgument.
  {
    project::YazeProject project;
    project.filepath = (root / "project.yaze").string();
    handlers::OverworldRenderCommandHandler render_cmd;
    render_cmd.SetProjectContext(&project);
    resources::ArgumentParser args(
        {"--screen=0x00", "--out=" + render_out.string(),
         "--source-root=" + (root / "does_not_exist").string()});
    resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
    auto status = render_cmd.Execute(&rom, args, out);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  }

  // Valid --source-root directory updates effective code_folder without touching
  // project.code_folder; missing Data spec keeps source_spec_sha1 and fails only later
  // when rendering uninitialized ROM data, proving acceptance of the dir itself.
  {
    const auto worktree = root / "worktree";
    std::filesystem::create_directories(worktree / "Data" / "graphics");
    {
      std::ofstream spec(worktree / "Data" / "graphics" /
                         "source_sprite_sheets.json");
      spec << "{}\n";
    }
    project::YazeProject project;
    project.filepath = (root / "project.yaze").string();
    project.code_folder = "/original/unchanged";
    project.graphics_sheets.source_spec =
        "Data/graphics/source_sprite_sheets.json";
    project.graphics_sheets.source_spec_sha1 = std::string(40, '0');
    handlers::OverworldRenderCommandHandler render_cmd;
    render_cmd.SetProjectContext(&project);
    resources::ArgumentParser args(
        {"--screen=0x00", "--out=" + render_out.string(),
         "--source-root=" + worktree.string(), "--graphics-preview=off"});
    resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
    auto status = render_cmd.Execute(&rom, args, out);
    EXPECT_FALSE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(status.message().find("--source-root"), std::string::npos)
        << status;
    EXPECT_EQ(project.code_folder, "/original/unchanged");
  }
}

TEST(OverworldRenderPriorityOverlayTest, ParsesPriorityAndPreservesAllCompat) {
  namespace ow = app::service::OverworldOverlay;

  auto priority_only = handlers::ParseOverworldOverlays("priority");
  ASSERT_TRUE(priority_only.ok()) << priority_only.status();
  EXPECT_EQ(*priority_only, ow::kPriority);

  auto combined = handlers::ParseOverworldOverlays("sprites, priority");
  ASSERT_TRUE(combined.ok()) << combined.status();
  EXPECT_EQ(*combined, ow::kSprites | ow::kPriority);

  // `all` stays backward-compatible: grid and priority remain opt-in.
  auto all_only = handlers::ParseOverworldOverlays("all");
  ASSERT_TRUE(all_only.ok()) << all_only.status();
  EXPECT_EQ(*all_only, ow::kAll & ~ow::kGrid);
  EXPECT_EQ(*all_only & ow::kPriority, 0u);
  EXPECT_EQ(*all_only & ow::kGrid, 0u);

  // Combining `all` with `priority` works in either order.
  auto all_then_priority = handlers::ParseOverworldOverlays("all,priority");
  ASSERT_TRUE(all_then_priority.ok()) << all_then_priority.status();
  EXPECT_EQ(*all_then_priority, (ow::kAll & ~ow::kGrid) | ow::kPriority);

  auto priority_then_all = handlers::ParseOverworldOverlays("priority,all");
  ASSERT_TRUE(priority_then_all.ok()) << priority_then_all.status();
  EXPECT_EQ(*priority_then_all, (ow::kAll & ~ow::kGrid) | ow::kPriority);

  auto unknown = handlers::ParseOverworldOverlays("bogus");
  EXPECT_TRUE(absl::IsInvalidArgument(unknown.status()));
  EXPECT_THAT(std::string(unknown.status().message()),
              ::testing::HasSubstr("priority"));

  handlers::OverworldRenderCommandHandler render_cmd;
  EXPECT_THAT(render_cmd.GetUsage(), ::testing::HasSubstr("priority"));
  resources::ArgumentParser valid_args(
      {"--screen=0x23", "--out=/tmp/ow-priority.png", "--overlays=priority"});
  EXPECT_TRUE(render_cmd.ValidateArgs(valid_args).ok());
  resources::ArgumentParser combo_args({"--screen=0x23",
                                        "--out=/tmp/ow-priority.png",
                                        "--overlays=priority,entrances"});
  EXPECT_TRUE(render_cmd.ValidateArgs(combo_args).ok());
}

// A published Oracle cartridge can use palette rows beyond the built-in
// range. Bind just the descriptor's addresses for both overlay paths. Keep
// standalone fixtures independent of external sheets and global settings.
absl::Status LoadOverlayFixture(const std::string& path, Rom& rom,
                                project::YazeProject& layout,
                                zelda3::GameData& data) {
  const auto bundle = project::YazeProject::ResolveBundleRoot(path);
  if (!bundle.empty()) {
    const auto file = std::filesystem::path(bundle) / "project.yaze";
    std::ifstream stream(file);
    if (!stream)
      return absl::NotFoundError(file.string());
    const std::string text{std::istreambuf_iterator<char>(stream), {}};
    project::YazeProject descriptor;
    const auto status =
        descriptor.LoadDescriptorFromString(text, file.string());
    if (!status.ok())
      return status;
    layout.rom_address_overrides = descriptor.rom_address_overrides;
  }
  return handlers::LoadNativeSourceGameData(rom, &layout, data);
}

TEST(OverworldRenderPriorityOverlayTest,
     HighlightsPriorityQuadrantsAndLeavesNonPriorityUnchanged) {
  const auto rom_path = test::FindOracleRomFixture();
  if (rom_path.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM fixture";
  }

  const auto previous_addresses = core::RomSettings::Get().address_overrides();
  const auto previous_flags = core::FeatureFlags::get();
  absl::Cleanup restore = [&] {
    core::RomSettings::Get().SetAddressOverrides(previous_addresses);
    core::FeatureFlags::get() = previous_flags;
  };
  core::RomSettings::Get().ClearOverrides();
  core::FeatureFlags::get().overworld.kLoadCustomOverworld = true;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  if (rom::InspectLyraLayout(rom.data(), rom.size()).revision == 5) {
    rom.EnableExperimentalPageTile16();
  }
  project::YazeProject layout;
  zelda3::GameData game_data;
  auto loaded = LoadOverlayFixture(rom_path, rom, layout, game_data);
  ASSERT_TRUE(loaded.ok()) << loaded;

  zelda3::Overworld overworld(&rom, &game_data);
  ASSERT_TRUE(overworld.Load(&rom).ok());

  app::service::RenderService service(&rom, &game_data);
  constexpr int kScreen = 0x23;  // Wayward Village

  for (const int scale : {1, 2}) {
    app::service::OverworldRenderRequest base_req;
    base_req.screen_id = kScreen;
    base_req.scale = static_cast<float>(scale);
    base_req.area_overlay = false;
    base_req.overlay_flags = app::service::OverworldOverlay::kNone;
    auto base_res_or = service.RenderOverworldArea(base_req);
    ASSERT_TRUE(base_res_or.ok()) << base_res_or.status();
    const auto& base_res = *base_res_or;

    app::service::OverworldRenderRequest prio_req = base_req;
    prio_req.overlay_flags = app::service::OverworldOverlay::kPriority;
    auto prio_res_or = service.RenderOverworldArea(prio_req);
    ASSERT_TRUE(prio_res_or.ok()) << prio_res_or.status();
    const auto& prio_res = *prio_res_or;

    ASSERT_EQ(base_res.width, prio_res.width);
    ASSERT_EQ(base_res.height, prio_res.height);
    EXPECT_NE(base_res.png_data, prio_res.png_data);

    auto base_img_or = util::DecodePng(base_res.png_data);
    ASSERT_TRUE(base_img_or.ok()) << base_img_or.status();
    const auto& base_img = *base_img_or;
    auto prio_img_or = util::DecodePng(prio_res.png_data);
    ASSERT_TRUE(prio_img_or.ok()) << prio_img_or.status();
    const auto& prio_img = *prio_img_or;
    ASSERT_FALSE(base_img.indexed);
    ASSERT_FALSE(prio_img.indexed);
    ASSERT_EQ(base_img.width, prio_img.width);
    ASSERT_EQ(base_img.height, prio_img.height);

    const int parent = base_res.parent_screen;
    const int cols = base_img.width / (512 * scale);
    const int rows = base_img.height / (512 * scale);
    ASSERT_GE(cols, 1);
    ASSERT_GE(rows, 1);

    int p1_quadrants = 0;
    int p0_quadrants = 0;
    int p1_changed_quadrants = 0;
    int p0_changed_quadrants = 0;

    for (int dy = 0; dy < rows; ++dy) {
      for (int dx = 0; dx < cols; ++dx) {
        const int screen = parent + dx + dy * 8;
        const int world = zelda3::WorldForOverworldMap(screen);
        const int local_index = screen - (world * zelda3::kNumMapsPerWorld);
        const int super_y = local_index / 8;
        const int super_x = local_index % 8;
        const auto& world_blockset = overworld.GetMapTiles(world);
        const auto tiles16 = overworld.Tiles16ForMap(screen);

        for (int ty = 0; ty < 32; ++ty) {
          for (int tx = 0; tx < 32; ++tx) {
            const uint16_t tile16_id =
                world_blockset[tx + super_x * 32][ty + super_y * 32];
            ASSERT_LT(tile16_id, tiles16.size());
            for (int q = 0; q < 4; ++q) {
              const bool priority = tiles16[tile16_id].tiles_info[q].over_;
              const int px0 = (dx * 512 + tx * 16 + (q & 1) * 8) * scale;
              const int py0 = (dy * 512 + ty * 16 + (q >> 1) * 8) * scale;
              const int q_size = 8 * scale;

              bool any_diff = false;
              for (int py = py0; py < py0 + q_size && !any_diff; ++py) {
                for (int px = px0; px < px0 + q_size; ++px) {
                  const size_t idx =
                      (static_cast<size_t>(py) * base_img.width + px) * 4;
                  if (base_img.rgba[idx + 0] != prio_img.rgba[idx + 0] ||
                      base_img.rgba[idx + 1] != prio_img.rgba[idx + 1] ||
                      base_img.rgba[idx + 2] != prio_img.rgba[idx + 2] ||
                      base_img.rgba[idx + 3] != prio_img.rgba[idx + 3]) {
                    any_diff = true;
                    break;
                  }
                }
              }

              if (priority) {
                ++p1_quadrants;
                if (any_diff)
                  ++p1_changed_quadrants;
              } else {
                ++p0_quadrants;
                if (any_diff)
                  ++p0_changed_quadrants;
              }
            }
          }
        }
      }
    }

    EXPECT_GT(p1_quadrants, 0) << "scale=" << scale;
    EXPECT_GT(p0_quadrants, 0) << "scale=" << scale;
    EXPECT_EQ(p1_changed_quadrants, p1_quadrants) << "scale=" << scale;
    EXPECT_EQ(p0_changed_quadrants, 0) << "scale=" << scale;

    // Toggle the priority of one displayed quadrant in the eastern child
    // only. The map's collision words and every other page must stay intact.
    if (scale == 1 && cols > 1) {
      const int child = parent + 1;
      const int world = zelda3::WorldForOverworldMap(child);
      const int local = child - world * zelda3::kNumMapsPerWorld;
      const auto& cells = overworld.GetMapTiles(world);
      const int x0 = (local % 8) * 32;
      const int y0 = (local / 8) * 32;
      const uint16_t id = cells[x0][y0];
      const auto defs = overworld.Tiles16ForMap(child);
      ASSERT_LT(id, defs.size());
      auto& words =
          prio_req.graphics_display_overrides[child].display_words[id];
      for (int q = 0; q < 4; ++q) {
        words[q] = gfx::TileInfoToWord(defs[id].tiles_info[q]);
      }
      words[0] ^= 0x2000;
      const auto altered = service.RenderOverworldArea(prio_req);
      ASSERT_TRUE(altered.ok()) << altered.status();
      const auto image = util::DecodePng(altered->png_data);
      ASSERT_TRUE(image.ok()) << image.status();
      ASSERT_EQ(image->rgba.size(), prio_img.rgba.size());
      int changed = 0;
      for (int y = 0; y < prio_img.height; ++y) {
        for (int x = 0; x < prio_img.width; ++x) {
          const size_t offset =
              (static_cast<size_t>(y) * prio_img.width + x) * 4;
          if (std::equal(prio_img.rgba.begin() + offset,
                         prio_img.rgba.begin() + offset + 4,
                         image->rgba.begin() + offset))
            continue;
          ++changed;
          ASSERT_TRUE(x >= 512 && x < 1024 && y < 512 && (x % 16) < 8 &&
                      (y % 16) < 8);
          ASSERT_EQ(cells[x0 + (x - 512) / 16][y0 + y / 16], id);
        }
      }
      EXPECT_GT(changed, 0);
    }
  }

  // End-to-end CLI handler smoke check with --overlays=priority.
  const auto root = UniqueDir("ow_priority_cli");
  std::filesystem::create_directories(root);
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  };
  const auto out_path = root / "wayward_priority.png";
  handlers::OverworldRenderCommandHandler render_cmd;
  render_cmd.SetProjectContext(&layout);
  resources::ArgumentParser args({"--screen=0x23", "--scale=2",
                                  "--overlays=priority", "--area-overlay=off",
                                  "--graphics-preview=off",
                                  "--out=" + out_path.string()});
  resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
  const auto status = render_cmd.Execute(&rom, args, out);
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_TRUE(std::filesystem::exists(out_path));
  auto disk_bytes_or = util::ReadBinaryFile(out_path.string());
  ASSERT_TRUE(disk_bytes_or.ok()) << disk_bytes_or.status();
  auto disk_img_or = util::DecodePng(*disk_bytes_or);
  ASSERT_TRUE(disk_img_or.ok()) << disk_img_or.status();
  EXPECT_GE(disk_img_or->width, 1024);
  EXPECT_GE(disk_img_or->height, 1024);
}

TEST(OverworldRenderCollisionOverlayTest,
     ParsesCollisionAndPreservesAllCompat) {
  namespace ow = app::service::OverworldOverlay;

  auto collision_only = handlers::ParseOverworldOverlays("collision");
  ASSERT_TRUE(collision_only.ok()) << collision_only.status();
  EXPECT_EQ(*collision_only, ow::kCollision);

  auto combined = handlers::ParseOverworldOverlays("sprites, collision");
  ASSERT_TRUE(combined.ok()) << combined.status();
  EXPECT_EQ(*combined, ow::kSprites | ow::kCollision);

  auto prio_and_collision =
      handlers::ParseOverworldOverlays("priority,collision");
  ASSERT_TRUE(prio_and_collision.ok()) << prio_and_collision.status();
  EXPECT_EQ(*prio_and_collision, ow::kPriority | ow::kCollision);

  // `all` stays backward-compatible: grid, priority, and collision are opt-in.
  auto all_only = handlers::ParseOverworldOverlays("all");
  ASSERT_TRUE(all_only.ok()) << all_only.status();
  EXPECT_EQ(*all_only, ow::kAll & ~ow::kGrid);
  EXPECT_EQ(*all_only & ow::kCollision, 0u);
  EXPECT_EQ(*all_only & ow::kPriority, 0u);
  EXPECT_EQ(*all_only & ow::kGrid, 0u);

  // Combining `all` with `collision` works in either order.
  auto all_then_collision = handlers::ParseOverworldOverlays("all,collision");
  ASSERT_TRUE(all_then_collision.ok()) << all_then_collision.status();
  EXPECT_EQ(*all_then_collision, (ow::kAll & ~ow::kGrid) | ow::kCollision);

  auto collision_then_all = handlers::ParseOverworldOverlays("collision,all");
  ASSERT_TRUE(collision_then_all.ok()) << collision_then_all.status();
  EXPECT_EQ(*collision_then_all, (ow::kAll & ~ow::kGrid) | ow::kCollision);

  auto unknown = handlers::ParseOverworldOverlays("bogus");
  EXPECT_TRUE(absl::IsInvalidArgument(unknown.status()));
  EXPECT_THAT(std::string(unknown.status().message()),
              ::testing::HasSubstr("collision"));

  handlers::OverworldRenderCommandHandler render_cmd;
  EXPECT_THAT(render_cmd.GetUsage(), ::testing::HasSubstr("collision"));
  resources::ArgumentParser valid_args(
      {"--screen=0x23", "--out=/tmp/ow-collision.png", "--overlays=collision"});
  EXPECT_TRUE(render_cmd.ValidateArgs(valid_args).ok());
  resources::ArgumentParser combo_args({"--screen=0x23",
                                        "--out=/tmp/ow-collision.png",
                                        "--overlays=priority,collision"});
  EXPECT_TRUE(render_cmd.ValidateArgs(combo_args).ok());
}

TEST(OverworldRenderCollisionOverlayTest,
     TintsNonWalkableQuadrantsAndComposesWithPriority) {
  const auto rom_path = test::FindOracleRomFixture();
  if (rom_path.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM fixture";
  }

  const auto previous_addresses = core::RomSettings::Get().address_overrides();
  const auto previous_flags = core::FeatureFlags::get();
  absl::Cleanup restore = [&] {
    core::RomSettings::Get().SetAddressOverrides(previous_addresses);
    core::FeatureFlags::get() = previous_flags;
  };
  core::RomSettings::Get().ClearOverrides();
  core::FeatureFlags::get().overworld.kLoadCustomOverworld = true;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  if (rom::InspectLyraLayout(rom.data(), rom.size()).revision == 5) {
    rom.EnableExperimentalPageTile16();
  }
  project::YazeProject layout;
  zelda3::GameData game_data;
  auto loaded = LoadOverlayFixture(rom_path, rom, layout, game_data);
  ASSERT_TRUE(loaded.ok()) << loaded;

  zelda3::Overworld overworld(&rom, &game_data);
  ASSERT_TRUE(overworld.Load(&rom).ok());

  app::service::RenderService service(&rom, &game_data);
  constexpr int kScreen = 0x23;  // Wayward Village

  auto quadrant_has_diff = [](const util::PngImage& a, const util::PngImage& b,
                              int px0, int py0, int q_size) {
    for (int py = py0; py < py0 + q_size; ++py) {
      for (int px = px0; px < px0 + q_size; ++px) {
        const size_t idx = (static_cast<size_t>(py) * a.width + px) * 4;
        if (a.rgba[idx + 0] != b.rgba[idx + 0] ||
            a.rgba[idx + 1] != b.rgba[idx + 1] ||
            a.rgba[idx + 2] != b.rgba[idx + 2] ||
            a.rgba[idx + 3] != b.rgba[idx + 3]) {
          return true;
        }
      }
    }
    return false;
  };

  for (const int scale : {1, 2}) {
    app::service::OverworldRenderRequest base_req;
    base_req.screen_id = kScreen;
    base_req.scale = static_cast<float>(scale);
    base_req.area_overlay = false;
    base_req.overlay_flags = app::service::OverworldOverlay::kNone;
    auto base_res_or = service.RenderOverworldArea(base_req);
    ASSERT_TRUE(base_res_or.ok()) << base_res_or.status();
    const auto& base_res = *base_res_or;

    app::service::OverworldRenderRequest col_req = base_req;
    col_req.overlay_flags = app::service::OverworldOverlay::kCollision;
    auto col_res_or = service.RenderOverworldArea(col_req);
    ASSERT_TRUE(col_res_or.ok()) << col_res_or.status();
    const auto& col_res = *col_res_or;

    ASSERT_EQ(base_res.width, col_res.width);
    ASSERT_EQ(base_res.height, col_res.height);
    EXPECT_NE(base_res.png_data, col_res.png_data);

    auto base_img_or = util::DecodePng(base_res.png_data);
    ASSERT_TRUE(base_img_or.ok()) << base_img_or.status();
    const auto& base_img = *base_img_or;
    auto col_img_or = util::DecodePng(col_res.png_data);
    ASSERT_TRUE(col_img_or.ok()) << col_img_or.status();
    const auto& col_img = *col_img_or;
    ASSERT_FALSE(base_img.indexed);
    ASSERT_FALSE(col_img.indexed);
    ASSERT_EQ(base_img.width, col_img.width);
    ASSERT_EQ(base_img.height, col_img.height);

    const int parent = base_res.parent_screen;
    const int cols = base_img.width / (512 * scale);
    const int rows = base_img.height / (512 * scale);
    ASSERT_GE(cols, 1);
    ASSERT_GE(rows, 1);

    int walkable_quadrants = 0;
    int walkable_changed = 0;
    int non_walkable_quadrants = 0;
    int non_walkable_changed = 0;
    int solid_red_dominant = 0;
    int water_blue_dominant = 0;
    int doorway_green_dominant = 0;

    for (int dy = 0; dy < rows; ++dy) {
      for (int dx = 0; dx < cols; ++dx) {
        const int screen = parent + dx + dy * 8;
        const int world = zelda3::WorldForOverworldMap(screen);
        const int local_index = screen - (world * zelda3::kNumMapsPerWorld);
        const int super_y = local_index / 8;
        const int super_x = local_index % 8;
        const auto& world_blockset = overworld.GetMapTiles(world);
        const auto tiles16 = overworld.Tiles16ForMap(screen);
        auto tile_types_or = overworld.GetTile8CollisionTypes(screen);
        const auto tile_types =
            tile_types_or.ok() ? *tile_types_or : overworld.all_tiles_types();

        for (int ty = 0; ty < 32; ++ty) {
          for (int tx = 0; tx < 32; ++tx) {
            const uint16_t tile16_id =
                world_blockset[tx + super_x * 32][ty + super_y * 32];
            ASSERT_LT(tile16_id, tiles16.size());
            for (int q = 0; q < 4; ++q) {
              const uint16_t tile8_id = tiles16[tile16_id].tiles_info[q].id_;
              const uint8_t tt = tile_types[tile8_id & 0x1FFu];
              const bool walkable =
                  zelda3::ClassifyOverworldTileType(tt) ==
                  zelda3::OverworldCollisionCategory::kWalkable;
              const int px0 = (dx * 512 + tx * 16 + (q & 1) * 8) * scale;
              const int py0 = (dy * 512 + ty * 16 + (q >> 1) * 8) * scale;
              const int q_size = 8 * scale;
              const bool any_diff =
                  quadrant_has_diff(base_img, col_img, px0, py0, q_size);

              if (walkable) {
                ++walkable_quadrants;
                if (any_diff)
                  ++walkable_changed;
              } else {
                ++non_walkable_quadrants;
                if (any_diff)
                  ++non_walkable_changed;
                // Sample quadrant center pixel channel deltas to verify
                // distinct semantic tinting (solid=red, deep water=blue,
                // doorway=green).
                const size_t cidx =
                    (static_cast<size_t>(py0 + q_size / 2) * base_img.width +
                     (px0 + q_size / 2)) *
                    4;
                const int dr = static_cast<int>(col_img.rgba[cidx + 0]) -
                               static_cast<int>(base_img.rgba[cidx + 0]);
                const int dg = static_cast<int>(col_img.rgba[cidx + 1]) -
                               static_cast<int>(base_img.rgba[cidx + 1]);
                const int db = static_cast<int>(col_img.rgba[cidx + 2]) -
                               static_cast<int>(base_img.rgba[cidx + 2]);
                if (tt == 0x01 && dr > dg && dr > db) {
                  ++solid_red_dominant;
                } else if (tt == 0x08 && db > dr && db > dg) {
                  ++water_blue_dominant;
                } else if (tt == 0x27 && dg > dr && dg > db) {
                  ++doorway_green_dominant;
                }
              }
            }
          }
        }
      }
    }

    EXPECT_GT(walkable_quadrants, 0) << "scale=" << scale;
    EXPECT_GT(non_walkable_quadrants, 0) << "scale=" << scale;
    EXPECT_EQ(walkable_changed, 0) << "scale=" << scale;
    EXPECT_EQ(non_walkable_changed, non_walkable_quadrants)
        << "scale=" << scale;
    EXPECT_GT(solid_red_dominant, 0) << "scale=" << scale;
    EXPECT_GT(water_blue_dominant, 0) << "scale=" << scale;
    EXPECT_GT(doorway_green_dominant, 0) << "scale=" << scale;
  }

  // Composition check: priority + collision composes cleanly and leaves
  // walkable P=0 quadrants untouched while combining both overlays on P=1
  // non-walkable quadrants.
  app::service::OverworldRenderRequest base_req;
  base_req.screen_id = kScreen;
  base_req.scale = 2.0f;
  base_req.area_overlay = false;
  base_req.overlay_flags = app::service::OverworldOverlay::kNone;
  auto base_res = service.RenderOverworldArea(base_req);
  ASSERT_TRUE(base_res.ok()) << base_res.status();

  auto col_req = base_req;
  col_req.overlay_flags = app::service::OverworldOverlay::kCollision;
  auto col_res = service.RenderOverworldArea(col_req);
  ASSERT_TRUE(col_res.ok()) << col_res.status();

  auto prio_req = base_req;
  prio_req.overlay_flags = app::service::OverworldOverlay::kPriority;
  auto prio_res = service.RenderOverworldArea(prio_req);
  ASSERT_TRUE(prio_res.ok()) << prio_res.status();

  auto combo_req = base_req;
  combo_req.overlay_flags = app::service::OverworldOverlay::kPriority |
                            app::service::OverworldOverlay::kCollision;
  auto combo_res = service.RenderOverworldArea(combo_req);
  ASSERT_TRUE(combo_res.ok()) << combo_res.status();

  EXPECT_NE(combo_res->png_data, base_res->png_data);
  EXPECT_NE(combo_res->png_data, col_res->png_data);
  EXPECT_NE(combo_res->png_data, prio_res->png_data);

  auto base_img = util::DecodePng(base_res->png_data);
  auto col_img = util::DecodePng(col_res->png_data);
  auto prio_img = util::DecodePng(prio_res->png_data);
  auto combo_img = util::DecodePng(combo_res->png_data);
  ASSERT_TRUE(base_img.ok() && col_img.ok() && prio_img.ok() && combo_img.ok());

  const int parent = base_res->parent_screen;
  const int cols = base_img->width / (512 * 2);
  const int rows = base_img->height / (512 * 2);
  int walkable_p0_total = 0;
  int walkable_p0_changed = 0;
  int both_overlaid_quadrants = 0;
  for (int dy = 0; dy < rows; ++dy) {
    for (int dx = 0; dx < cols; ++dx) {
      const int screen = parent + dx + dy * 8;
      const int world = zelda3::WorldForOverworldMap(screen);
      const int local_index = screen - (world * zelda3::kNumMapsPerWorld);
      const int super_y = local_index / 8;
      const int super_x = local_index % 8;
      const auto& world_blockset = overworld.GetMapTiles(world);
      const auto tiles16 = overworld.Tiles16ForMap(screen);
      auto tile_types_or = overworld.GetTile8CollisionTypes(screen);
      const auto tile_types =
          tile_types_or.ok() ? *tile_types_or : overworld.all_tiles_types();
      for (int ty = 0; ty < 32; ++ty) {
        for (int tx = 0; tx < 32; ++tx) {
          const uint16_t tile16_id =
              world_blockset[tx + super_x * 32][ty + super_y * 32];
          for (int q = 0; q < 4; ++q) {
            const auto& info = tiles16[tile16_id].tiles_info[q];
            const uint8_t tt = tile_types[info.id_ & 0x1FFu];
            const bool walkable = zelda3::ClassifyOverworldTileType(tt) ==
                                  zelda3::OverworldCollisionCategory::kWalkable;
            const bool priority = info.over_;
            const int px0 = (dx * 512 + tx * 16 + (q & 1) * 8) * 2;
            const int py0 = (dy * 512 + ty * 16 + (q >> 1) * 8) * 2;
            if (walkable && !priority) {
              ++walkable_p0_total;
              if (quadrant_has_diff(*base_img, *combo_img, px0, py0, 16)) {
                ++walkable_p0_changed;
              }
            } else if (!walkable && priority) {
              if (quadrant_has_diff(*col_img, *combo_img, px0, py0, 16) &&
                  quadrant_has_diff(*prio_img, *combo_img, px0, py0, 16)) {
                ++both_overlaid_quadrants;
              }
            }
          }
        }
      }
    }
  }
  EXPECT_GT(walkable_p0_total, 0);
  EXPECT_EQ(walkable_p0_changed, 0);
  EXPECT_GT(both_overlaid_quadrants, 0);

  // End-to-end CLI handler smoke check with --overlays=collision and
  // --overlays=priority,collision.
  const auto root = UniqueDir("ow_collision_cli");
  std::filesystem::create_directories(root);
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  };
  handlers::OverworldRenderCommandHandler render_cmd;
  render_cmd.SetProjectContext(&layout);
  for (const std::string& overlay_arg : {"collision", "priority,collision"}) {
    const auto out_path = root / ("wayward_" + overlay_arg + ".png");
    resources::ArgumentParser args(
        {"--screen=0x23", "--scale=2", "--overlays=" + overlay_arg,
         "--area-overlay=off", "--graphics-preview=off",
         "--out=" + out_path.string()});
    resources::OutputFormatter out(resources::OutputFormatter::Format::kJson);
    const auto status = render_cmd.Execute(&rom, args, out);
    ASSERT_TRUE(status.ok()) << overlay_arg << ": " << status;
    ASSERT_TRUE(std::filesystem::exists(out_path));
    auto disk_bytes_or = util::ReadBinaryFile(out_path.string());
    ASSERT_TRUE(disk_bytes_or.ok()) << disk_bytes_or.status();
    auto disk_img_or = util::DecodePng(*disk_bytes_or);
    ASSERT_TRUE(disk_img_or.ok()) << disk_img_or.status();
    EXPECT_GE(disk_img_or->width, 1024);
    EXPECT_GE(disk_img_or->height, 1024);
  }
}

}  // namespace
}  // namespace yaze::cli
