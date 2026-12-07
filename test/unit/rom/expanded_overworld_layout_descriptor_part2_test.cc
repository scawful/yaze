#include "unit/rom/expanded_overworld_layout_descriptor_test_support.h"

namespace yaze {
namespace {

using namespace expanded_overworld_layout_test_support;

TEST(LyraA0TerrainTest, Revision2CapabilityDoesNotEnableGenericWrites) {
  auto bytes = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto offline = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(offline.presence, rom::LyraLayoutPresence::kValid) << offline.error;
  EXPECT_TRUE(offline.a0_terrain_write_supported);
  EXPECT_TRUE(offline.offline_only);
  EXPECT_FALSE(offline.write_supported);
  ASSERT_EQ(offline.entries.size(), 36u);
  EXPECT_EQ(offline.entries.back().pc_address, 0x132000u);
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(bytes).ok());
  EXPECT_FALSE(loaded.CheckLayoutWritable().ok());
  EXPECT_FALSE(loaded.WriteByte(0x100, 1).ok());
  EXPECT_FALSE(loaded.WriteWord(0x132002, 1).ok());
  EXPECT_FALSE(loaded.SaveToFile({}).ok());

  bytes[0x147015] = 2;
  bytes[0x147010] = 161;
  bytes[offline.entries[28].pc_address + 0xA0] = 0;
  Reseal(&bytes, offline);
  const auto runtime = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(runtime.presence, rom::LyraLayoutPresence::kValid) << runtime.error;
  EXPECT_FALSE(runtime.offline_only);
  EXPECT_FALSE(runtime.a0_terrain_write_supported);
  EXPECT_FALSE(runtime.write_supported);
  EXPECT_FALSE(
      rom::SerializeLyraA0Terrain(bytes, DecodePilotLiterals(bytes)).ok());
  for (const auto [flags, active] : {std::pair{2, 160}, std::pair{3, 161},
                                     std::pair{7, 161}, std::pair{3, 192}}) {
    auto invalid = bytes;
    invalid[0x147015] = flags;
    invalid[0x147010] = active;
    Reseal(&invalid, offline);
    EXPECT_EQ(rom::InspectLyraLayout(invalid.data(), invalid.size()).presence,
              rom::LyraLayoutPresence::kInvalid);
  }
}

TEST(LyraA0TerrainTest, RejectsSlotAliasesConsumedOverlapsAndOverflow) {
  const auto bytes = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto layout = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid);
  auto invalid = bytes;
  // A legacy stream starts before the reservation but consumes its first bytes.
  const size_t start = 0x131F00;
  invalid[start] = 0xE0;
  invalid[start + 1] = 0xFF;
  std::fill_n(invalid.begin() + start + 2, 256, 0);
  invalid[start + 258] = 0xFF;
  const size_t pointer = layout.entries[19].pc_address;
  const uint32_t snes = 0x269F00;
  for (int i = 0; i < 3; ++i)
    invalid[pointer + i] = static_cast<uint8_t>(snes >> (8 * i));
  Reseal(&invalid, layout);
  auto checked = rom::InspectLyraLayout(invalid.data(), invalid.size());
  EXPECT_EQ(checked.presence, rom::LyraLayoutPresence::kInvalid);
  EXPECT_NE(checked.error.find("overlaps another map"), std::string::npos);

  invalid = bytes;
  // Both A0 halves must point to their own exact slot, without aliasing.
  const size_t low_pointer = layout.entries[20].pc_address + 0xA0 * 3;
  std::copy_n(bytes.begin() + layout.entries[19].pc_address + 0xA0 * 3, 3,
              invalid.begin() + low_pointer);
  Reseal(&invalid, layout);
  EXPECT_EQ(rom::InspectLyraLayout(invalid.data(), invalid.size()).presence,
            rom::LyraLayoutPresence::kInvalid);

  invalid = bytes;
  for (size_t i = 0; i < 256; ++i) {
    invalid[0x132000 + i * 2] = 0;  // 256 one-byte literal commands.
    invalid[0x132001 + i * 2] = 0x21;
  }
  invalid[0x132200] =
      0xFF;  // Consumed extent is 513, beyond the 512-byte slot.
  Reseal(&invalid, layout);
  checked = rom::InspectLyraLayout(invalid.data(), invalid.size());
  EXPECT_EQ(checked.presence, rom::LyraLayoutPresence::kInvalid);
  EXPECT_NE(checked.error.find("dedicated slot"), std::string::npos);

  invalid = bytes;
  invalid[0x147020 + 35 * 16 + 10] = 1;  // 513-byte stride.
  Reseal(&invalid, layout);
  EXPECT_EQ(rom::InspectLyraLayout(invalid.data(), invalid.size()).presence,
            rom::LyraLayoutPresence::kInvalid);
}

TEST(LyraA0TerrainTest, AtomicSaveAsGuardsSourceSnapshotAndEntryAnchors) {
  const auto bytes = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto source = test::UniqueTempPath("lyra_a0_source", ".sfc");
  const auto target = test::UniqueTempPath("lyra_a0_target", ".sfc");
  WriteBytes(source, bytes);
  WriteBytes(target, bytes);
  const auto cleanup = absl::MakeCleanup([&] {
    std::filesystem::remove(source);
    std::filesystem::remove(target);
    for (const auto& entry :
         std::filesystem::directory_iterator(target.parent_path())) {
      if (entry.path().string().starts_with(target.string() + "_backup_"))
        std::filesystem::remove(entry.path());
    }
  });
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromFile(source.string()).ok());
  auto tiles = DecodePilotLiterals(bytes);
  tiles[5 * 16 + 5] = 0x20B2;
  loaded.set_dirty(true);
  {
    ScopedRomReadOnly read_only(loaded);
    const auto refused = loaded.SaveLyraA0TerrainAs(tiles, target.string());
    EXPECT_EQ(refused.code(), absl::StatusCode::kPermissionDenied);
    EXPECT_EQ(loaded.vector(), bytes);
    EXPECT_EQ(loaded.filename(), source.string());
    EXPECT_EQ(ReadBytes(source), bytes);
    EXPECT_EQ(ReadBytes(target), bytes);
  }
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(tiles, source.string()).ok());
  loaded.mutable_vector()[0x100] ^= 1;
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(tiles, target.string()).ok());
  EXPECT_EQ(ReadBytes(target), bytes);
  loaded.mutable_vector()[0x100] ^= 1;
  auto blocked = tiles;
  blocked[7 * 16 + 7] = 0x20B2;
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(blocked, target.string()).ok());
  EXPECT_EQ(ReadBytes(target), bytes);
  Rom::SetStagingFailureForTesting(true);
  const auto reset_staging =
      absl::MakeCleanup([] { Rom::SetStagingFailureForTesting(false); });
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(tiles, target.string()).ok());
  EXPECT_EQ(loaded.vector(), bytes);
  EXPECT_EQ(loaded.filename(), source.string());
  EXPECT_TRUE(loaded.dirty());
  EXPECT_EQ(ReadBytes(source), bytes);
  EXPECT_EQ(ReadBytes(target), bytes);
}

TEST(LyraLayoutDescriptorTest, NativeTerrainPublicationKeepsGuardsAndMirrors) {
  NativeDirectoryFixture fixture;
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto original = document.vector();
  ASSERT_TRUE(document.CheckLayoutSaveable().ok());
  EXPECT_FALSE(document.CheckLayoutWritable().ok());
  EXPECT_FALSE(document.WriteByte(fixture.Entry(400).pc_address, 1).ok());
  EXPECT_FALSE(document.WriteWord(fixture.Entry(400).pc_address, 1).ok());
  EXPECT_EQ(document.vector(), original);
  for (size_t pc : {size_t{0x1234}, size_t{fixture.Entry(200).pc_address},
                    size_t{fixture.Entry(300).pc_address}, size_t{0x14701C},
                    fixture.EntryPc(20) + 4}) {
    auto candidate = original;
    candidate[pc] ^= 1;
    EXPECT_FALSE(document.CommitNativeTerrainImage(original, candidate).ok())
        << std::hex << pc;
    EXPECT_EQ(document.vector(), original);
    EXPECT_FALSE(document.dirty());
  }
  auto candidate = original;
  candidate[fixture.Entry(400).pc_address] ^= 1;
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(document.CommitNativeTerrainImage(original, candidate).ok());
    EXPECT_FALSE(document.CheckLayoutSaveable().ok());
  }
  {
    rom::WriteFence fence;
    ASSERT_TRUE(fence
                    .Allow(fixture.Entry(400).pc_address,
                           fixture.Entry(400).pc_address + 32768,
                           "dictionary only, no CRC permission")
                    .ok());
    rom::ScopedWriteFence scope(&document, &fence);
    EXPECT_FALSE(document.CommitNativeTerrainImage(original, candidate).ok());
    EXPECT_TRUE(fence.written_ranges().empty());
  }
  EXPECT_EQ(document.vector(), original);
  auto stale = original;
  stale[0x1234] ^= 1;
  EXPECT_FALSE(document.CommitNativeTerrainImage(stale, candidate).ok());
  auto divergent = original;
  divergent[fixture.Entry(20).pc_address] ^= 1;
  EXPECT_FALSE(document.CommitNativeTerrainImage(original, divergent).ok());
  auto broken = original;
  // Both tables agree but the stream is outside all declared pools.
  for (size_t pc : {size_t{0x1794D}, size_t{fixture.Entry(20).pc_address}}) {
    broken[pc] = 0;
    broken[pc + 1] = 0x80;
    broken[pc + 2] = 0x7E;
  }
  EXPECT_FALSE(document.CommitNativeTerrainImage(original, broken).ok());
  EXPECT_EQ(document.vector(), original);
  ASSERT_TRUE(document.CommitNativeTerrainImage(original, candidate).ok());
  EXPECT_TRUE(document.dirty());
  EXPECT_EQ(document.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);
  const auto saved = document.vector();
  // A stale descriptor CRC alone loads with a warning; Save reseals it.
  auto damaged_crc = saved;
  damaged_crc[0x14701C] ^= 1;
  Rom stale_descriptor;
  ASSERT_TRUE(stale_descriptor.LoadFromData(damaged_crc).ok());
  const auto stale_layout = stale_descriptor.InspectLyraLayout();
  EXPECT_EQ(stale_layout.presence, rom::LyraLayoutPresence::kValid)
      << stale_layout.error;
  EXPECT_TRUE(stale_layout.descriptor_crc_stale);
  EXPECT_TRUE(stale_descriptor.CheckLayoutSaveable().ok());
}

TEST(LyraLayoutDescriptorTest, NativeDirectoryLoadsStaleDataCrcAndSaveReseals) {
  NativeDirectoryFixture fixture;
  const uint32_t pc = fixture.Entry(400).pc_address;
  fixture.bytes[pc] ^= 1;  // Another tool edited the Tile16 table payload.
  const auto layout =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  EXPECT_EQ(layout.stale_crc_entry_ids, std::vector<uint16_t>{400});
  EXPECT_FALSE(layout.descriptor_crc_stale);

  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(loaded.CheckLayoutSaveable().ok());
  const auto target = yaze::test::UniqueTempPath("lyra_stale_crc", ".sfc");
  ASSERT_TRUE(loaded.SaveToFile({.filename = target.string()}).ok());
  const auto written = ReadBytes(target);
  std::filesystem::remove(target);
  ASSERT_EQ(written.size(), fixture.bytes.size());
  EXPECT_EQ(written[pc], fixture.bytes[pc]);
  const auto resealed = rom::InspectLyraLayout(written.data(), written.size());
  ASSERT_EQ(resealed.presence, rom::LyraLayoutPresence::kValid)
      << resealed.error;
  EXPECT_FALSE(resealed.has_stale_crcs());
  auto report = rom::CheckLyraLayoutCrcs(written.data(), written.size());
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->stale());
}

TEST(LyraLayoutDescriptorTest, NativeTerrainPlannerUsesCompleteDirectory) {
  for (int capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    auto storage = zelda3::ResolveNativeOverworldTerrainStorage(document);
    ASSERT_TRUE(storage.ok()) << storage.status();
    std::vector<zelda3::OverworldTerrainPage> pages(capacity);
    const auto layout = document.InspectLyraLayout();
    for (int map = 0; map < capacity; ++map) {
      const auto decoded =
          rom::LyraMapTile32(layout, document.data(), document.size(), map);
      ASSERT_TRUE(decoded.has_value());
      pages[map] = *decoded;
    }
    pages[0][5] = 0x1234;
    pages[0x9F][7] = 0x1234;
    if (capacity == 192) {
      pages[0xA0][9] = 0x0056;
      pages[0xBF][11] = 0x1234;
      auto partial = *storage;
      partial.map_count = 160;
      EXPECT_FALSE(
          zelda3::PlanOverworldTerrainSave(document, partial, pages).ok());
    }
    auto wrong_pool = *storage;
    wrong_pool.stream_regions[0].start += 4;
    EXPECT_FALSE(
        zelda3::PlanOverworldTerrainSave(document, wrong_pool, pages).ok());
    auto plan = zelda3::PlanOverworldTerrainSave(document, *storage, pages);
    ASSERT_TRUE(plan.ok()) << plan.status();
    const auto applied = zelda3::ApplyOverworldTerrainSave(document, *plan);
    ASSERT_TRUE(applied.ok()) << applied;
    const auto saved_layout = document.InspectLyraLayout();
    ASSERT_EQ(saved_layout.presence, rom::LyraLayoutPresence::kValid);
    for (int map = 0; map < capacity; ++map) {
      const auto decoded = rom::LyraMapTile32(saved_layout, document.data(),
                                              document.size(), map);
      ASSERT_TRUE(decoded.has_value());
      EXPECT_EQ(*decoded, pages[map]) << map;
    }
    for (int id : {200, 201, 202}) {
      const auto& e = fixture.Entry(id);
      EXPECT_TRUE(std::equal(fixture.bytes.begin() + e.pc_address,
                             fixture.bytes.begin() + e.pc_address + e.count,
                             document.vector().begin() + e.pc_address));
    }
    auto noop = zelda3::PlanOverworldTerrainSave(document, *storage, pages);
    ASSERT_TRUE(noop.ok()) << noop.status();
    EXPECT_TRUE(noop->writes.empty());
  }
}

TEST(LyraLayoutDescriptorTest,
     NativeSpriteSavePartitionsMirrorsAndPreservesUnloadedLists) {
  for (uint16_t capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedNativeSpritePrefix();
    const std::vector<uint8_t> untouched = {0xC1, 0x82, 0x52, 2, 3, 0x53, 0xFF};
    std::copy(untouched.begin(), untouched.end(),
              fixture.bytes.begin() + 0x4C882);
    fixture.Word(fixture.Entry(17).pc_address + 10, 0xC882);
    fixture.Word(0x141578 + 10, 0xC882);
    fixture.Seal();
    const auto before = fixture.bytes;
    std::vector<rom::NativeOverworldSpriteEdit> edits = {
        {0, 0, {0x81, 0xC2, 0x54, 0xFF}}, {2, 0x9F, {2, 3, 0x55, 0xFF}}};
    if (capacity == 192) {
      edits.push_back({1, 0xA0, {0x81, 0xC2, 0x54, 0xFF}});
      edits.push_back({2, 0xBF, {3, 4, 0x56, 0xFF}});
    }
    Rom document;
    ASSERT_TRUE(document.LoadFromData(before).ok());
    ASSERT_TRUE(
        document.CommitNativeTerrainImage(before, before, {}, edits).ok());
    const auto layout = document.InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    for (const auto& edit : edits) {
      const auto bytes = zelda3::ReadOverworldSpriteList(
          document, layout, edit.phase, edit.map_id);
      ASSERT_TRUE(bytes.ok()) << bytes.status();
      EXPECT_EQ(*bytes, edit.value);
    }
    EXPECT_EQ(*zelda3::ReadOverworldSpriteList(document, layout, 1, 5),
              untouched);
    for (int phase = 0; phase < 3; ++phase) {
      constexpr std::array<size_t, 3> mirrors = {0x141438, 0x141578, 0x1416B8};
      EXPECT_TRUE(std::equal(
          document.vector().begin() + fixture.Entry(16 + phase).pc_address,
          document.vector().begin() + fixture.Entry(16 + phase).pc_address +
              320,
          document.vector().begin() + mirrors[phase]));
    }
    const auto saved = document.vector();
    document.set_dirty(false);
    ASSERT_TRUE(
        document.CommitNativeTerrainImage(saved, saved, {}, edits).ok());
    EXPECT_EQ(document.vector(), saved);
    EXPECT_FALSE(document.dirty());
    EXPECT_EQ(fixture.bytes, before);
  }
}

TEST(LyraLayoutDescriptorTest,
     NativeSpriteSaveRefusesOverflowAliasesAndReadOnlyWithoutMutation) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  // The byte after table 100 is in use, so the tail lists cannot grow.
  fixture.bytes[fixture.Entry(100).pc_address + fixture.Entry(100).count] =
      0x12;
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto before = document.vector();
  std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0xA0, {1, 2, 3, 4, 5, 6, 0xFF}},
      {1, 0xA1, {1, 2, 4, 4, 5, 7, 0xFF}},
      {2, 0xBF, {1, 2, 5, 4, 5, 8, 0xFF}}};
  EXPECT_EQ(document.CommitNativeTerrainImage(before, before, {}, edits).code(),
            absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(document.vector(), before);
  edits.resize(1);
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(
        document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  }
  {
    rom::WriteFence fence;
    ASSERT_TRUE(fence.Allow(0x147000, 0x147400, "directory only").ok());
    rom::ScopedWriteFence scoped(&document, &fence);
    EXPECT_FALSE(
        document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  }
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.dirty());
  // A resealed actor allocation must not borrow the original bank09 pool.
  fixture.rows.tail_actor_bank = fixture.bytes[0x147014] = 9;
  auto& actor = fixture.Entry(100);
  actor.pc_address = 0x4C881;
  actor.snes_address = NativeDirectoryFixture::Snes(actor.pc_address);
  for (int phase = 0; phase < 3; ++phase)
    for (int map = 160; map < 192; ++map)
      fixture.Word(fixture.Entry(16 + phase).pc_address + map * 2, 0xC881);
  fixture.Seal();
  ASSERT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .presence,
            rom::LyraLayoutPresence::kValid);
  const auto refused = rom::PlanNativeOverworldSpriteSave(fixture.bytes, edits);
  EXPECT_EQ(refused.status().code(), absl::StatusCode::kPermissionDenied);
}

TEST(LyraLayoutDescriptorTest, NativeTailSpriteSaveGrowsTable100IntoFreeBytes) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  const size_t actors = fixture.Entry(100).pc_address;
  ASSERT_EQ(fixture.Entry(100).count, 16);
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto before = document.vector();
  const std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0xA0, {1, 2, 3, 4, 5, 6, 0xFF}},
      {1, 0xA1, {1, 2, 4, 4, 5, 7, 0xFF}},
      {2, 0xBF, {1, 2, 5, 4, 5, 8, 0xFF}}};
  // One shared empty list plus three 7-byte lists = 22 bytes > 16.
  ASSERT_TRUE(
      document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  const auto& after = document.vector();
  const auto layout = rom::InspectLyraLayout(after.data(), after.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  const auto grown = std::find_if(layout.entries.begin(), layout.entries.end(),
                                  [](const auto& e) { return e.id == 100; });
  ASSERT_NE(grown, layout.entries.end());
  EXPECT_EQ(grown->count, 22);
  EXPECT_EQ(grown->pc_address, actors);
  const int bank_base = (layout.tail_actor_bank & 0x7F) * 0x8000 - 0x8000;
  for (const auto& edit : edits) {
    const auto& table = fixture.Entry(16 + edit.phase);
    const size_t pointer = after[table.pc_address + edit.map_id * 2] |
                           (after[table.pc_address + edit.map_id * 2 + 1] << 8);
    const size_t at = bank_base + pointer;
    ASSERT_GE(at, actors);
    ASSERT_LE(at + edit.value.size(), actors + grown->count);
    EXPECT_TRUE(
        std::equal(edit.value.begin(), edit.value.end(), after.begin() + at));
  }
  // Nothing past the grown table changes.
  EXPECT_TRUE(std::equal(after.begin() + actors + 22, after.end(),
                         before.begin() + actors + 22));
  // A cold reopen keeps the grown table, and a second Save is a no-op.
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(after).ok());
  const auto saved = reopened.vector();
  ASSERT_TRUE(reopened.CommitNativeTerrainImage(saved, saved, {}, edits).ok());
  EXPECT_EQ(reopened.vector(), saved);
}

TEST(LyraLayoutDescriptorTest, NativeTailSpriteGrowthStopsAtFirstUsedByte) {
  // 22 bytes are needed. A used byte at +22 leaves exactly enough room; a
  // used byte at +21 is one short. FF bytes count as free like 00 bytes.
  const std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0xA0, {1, 2, 3, 4, 5, 6, 0xFF}},
      {1, 0xA1, {1, 2, 4, 4, 5, 7, 0xFF}},
      {2, 0xBF, {1, 2, 5, 4, 5, 8, 0xFF}}};
  struct Case {
    size_t used_at;
    uint8_t fill;
    bool fits;
  };
  for (const auto& c : {Case{22, 0x00, true}, Case{21, 0x00, false},
                        Case{22, 0xFF, true}, Case{21, 0xFF, false}}) {
    SCOPED_TRACE(
        absl::StrFormat("used byte at +%d, fill %02X", c.used_at, c.fill));
    NativeDirectoryFixture fixture;
    fixture.SeedNativeSpritePrefix();
    const size_t actors = fixture.Entry(100).pc_address;
    std::fill(fixture.bytes.begin() + actors + 16,
              fixture.bytes.begin() + actors + 64, c.fill);
    fixture.bytes[actors + c.used_at] = 0x12;
    fixture.Seal();
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    const auto before = document.vector();
    const auto saved =
        document.CommitNativeTerrainImage(before, before, {}, edits);
    EXPECT_EQ(saved.ok(), c.fits) << saved;
    if (!c.fits) {
      EXPECT_EQ(document.vector(), before);
      continue;
    }
    const auto layout = document.InspectLyraLayout();
    const auto grown =
        std::find_if(layout.entries.begin(), layout.entries.end(),
                     [](const auto& e) { return e.id == 100; });
    ASSERT_NE(grown, layout.entries.end());
    EXPECT_EQ(grown->count, 22);
    EXPECT_EQ(document.vector()[actors + c.used_at], 0x12);
  }
}

TEST(LyraLayoutDescriptorTest, NativeTailSpriteGrowthPublishesLayoutOnCommit) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = false;
  save.kSaveOverworldSprites = true;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = false;
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  // A full model load also reads items and map properties.
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.Seal();
  ASSERT_EQ(fixture.Entry(100).count, 16);
  for (const bool commit : {false, true}) {
    SCOPED_TRACE(commit ? "commit" : "rollback");
    Rom image;
    ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
    auto world = std::make_unique<zelda3::Overworld>(&image);
    const auto loaded = world->Load(&image);
    ASSERT_TRUE(loaded.ok()) << loaded;
    const int owner = world->overworld_map(0xA0)->parent();
    // Five sprites on one tail map: 5 * 3 + 1 bytes plus the shared empty
    // list is 17 bytes, one past the stored 16.
    for (int i = 0; i < 5; ++i) {
      const ImVec2 position((owner % 8) * 512 + 16 + i * 32,
                            ((owner % 64) / 8) * 512 + 16);
      const auto added = editor::InsertSprite(world.get(), position, owner, 0,
                                              static_cast<uint8_t>(0x10 + i));
      ASSERT_TRUE(added.ok()) << added.status();
    }
    const auto saved = world->SaveNativeTerrain();
    ASSERT_TRUE(saved.ok()) << saved;
    const auto stored = image.InspectLyraLayout();
    const auto stored_100 =
        std::find_if(stored.entries.begin(), stored.entries.end(),
                     [](const auto& e) { return e.id == 100; });
    ASSERT_NE(stored_100, stored.entries.end());
    ASSERT_GT(stored_100->count, 16);
    auto model_count = [&] {
      const auto& model = world->descriptor_layout();
      return std::find_if(model.entries.begin(), model.entries.end(),
                          [](const auto& e) { return e.id == 100; })
          ->count;
    };
    // Until the save transaction commits, the model keeps the loaded bound.
    EXPECT_EQ(model_count(), 16);
    if (!commit) {
      world->RollbackSavedMapTiles();
      EXPECT_EQ(model_count(), 16);
      continue;
    }
    world->CommitSavedMapTiles();
    EXPECT_EQ(model_count(), stored_100->count);
    // The tail list now reaches past byte 16; reading it through the model's
    // descriptor must use the grown bound.
    const auto list = zelda3::ReadOverworldSpriteList(
        image, world->descriptor_layout(), 0, owner);
    ASSERT_TRUE(list.ok()) << list.status();
    EXPECT_EQ(list->size(), 16u);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       PageTile16InitializerCommandDryRunWriteAndExport) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native initialization/export";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  const auto root = test::UniqueTempPath("native_init");
  std::filesystem::create_directories(root);
  const auto cleanup =
      absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto target = root / "source.sfc";
  WriteBytes(target, fixture.bytes);
  Rom document;
  ASSERT_TRUE(document.LoadFromFile(target.string()).ok());
  const auto before = document.vector();
  const auto hash = [](std::span<const uint8_t> bytes) {
    return core::ComputeSourceArtifactSha256(
        {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
  };
  std::vector<std::string> args = {
      "--storage-pc=0x2C0000", "--row-capacity=512", "--format=json",
      "--expected-rom-sha256=" + hash(before),
      "--expected-storage-sha256=" +
          hash(std::span<const uint8_t>(before).subspan(0x2C0000, 512 * 12))};
  cli::handlers::OverworldInitPageTile16CommandHandler initialize;
  std::string output;
  EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  args.push_back("--experimental-page-tile16");
  ASSERT_TRUE(initialize.Run(args, &document, &output).ok());
  const auto planned = nlohmann::json::parse(output);
  EXPECT_EQ(planned["mode"], "dry-run");
  EXPECT_FALSE(planned["runtime_supported"].get<bool>());
  EXPECT_EQ(planned["row_capacity"], 512);
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.experimental_page_tile16());
  EXPECT_FALSE(document.dirty());
  EXPECT_EQ(ReadBytes(target), before);
  auto bad = args;
  bad[4] = "--expected-storage-sha256=" + std::string(64, '0');
  EXPECT_FALSE(initialize.Run(bad, &document, &output).ok());
  auto changed_disk = before;
  changed_disk[0] ^= 1;
  WriteBytes(target, changed_disk);
  EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  EXPECT_EQ(ReadBytes(target), changed_disk);
  WriteBytes(target, before);
  args.push_back("--write");
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  }
  {
    rom::WriteFence outer_ownership;
    ASSERT_TRUE(
        outer_ownership.Allow(0x147000, 0x147400, "directory only").ok());
    rom::ScopedWriteFence scoped(&document, &outer_ownership);
    EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
    EXPECT_TRUE(outer_ownership.written_ranges().empty());
  }
  {
    test::ScopedRomStagingFailure failure;
    EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  }
  EXPECT_EQ(document.vector(), before);
  EXPECT_EQ(ReadBytes(target), before);
  EXPECT_FALSE(document.experimental_page_tile16());
  EXPECT_FALSE(document.dirty());
  const auto written = initialize.Run(args, &document, &output);
  ASSERT_TRUE(written.ok()) << written;
  EXPECT_NE(ReadBytes(target), before);
  EXPECT_EQ(ReadBytes(target), document.vector());
  EXPECT_EQ(nlohmann::json::parse(output)["planned_rom_sha256"],
            planned["planned_rom_sha256"]);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
  EXPECT_FALSE(reopened.experimental_page_tile16());
  const auto saved = reopened.vector();
  cli::handlers::OverworldExportNativeSourceCommandHandler export_source;
  EXPECT_FALSE(export_source.Run({"--format=json"}, &reopened, &output).ok());
  const auto exported = export_source.Run(
      {"--format=json", "--experimental-page-tile16"}, &reopened, &output);
  ASSERT_TRUE(exported.ok()) << exported;
  const auto source = nlohmann::json::parse(output)["native_source"];
  EXPECT_EQ(source["directory_revision"], 5);
  EXPECT_EQ(source["materialized_map_count"], 192);
  EXPECT_FALSE(source["runtime_supported"].get<bool>());
  EXPECT_TRUE(source["page_tile16_definitions"]["rows"].empty());
  EXPECT_EQ(source["page_tile16_definitions"]["count"], 512);
  EXPECT_EQ(reopened.vector(), saved);
  EXPECT_FALSE(reopened.dirty());
}

TEST_F(NativeSpecialOverworldEditorTest,
       AuthoringSpriteBindingRequiresExactSavedWitness) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for placement model binding";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  const auto reference_loaded = reference.Load(&legacy);
  ASSERT_TRUE(reference_loaded.ok()) << reference_loaded;
  for (int variant = 0; variant < 6; ++variant) {
    SCOPED_TRACE(variant);
    NativeDirectoryFixture fixture;
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    auto metadata = fixture.SeedCanonicalPlacementRows();
    // Change the LAST binding so a failure must not assign earlier IDs.
    auto& last = std::get<rom::NativeAuthoringSpritePlacement>(
        metadata.placements[4].value);
    if (variant == 1)
      last.packed[2] ^= 1;
    if (variant == 2)
      last.ordinal = 127;
    if (variant == 3)
      last.owner_map = 0xB1;
    if (variant == 4) {
      metadata.placements[4].state = rom::NativePlacementState::kDeleted;
      last.packed[2] ^= 1;  // A tombstone deliberately binds no live row.
    }
    if (variant == 5)
      last.phase = 0;
    const auto encoded = rom::EncodeNativeOverworldAuthoringMetadata(
        metadata, fixture.Entry(1).count);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture.bytes.begin() + fixture.Entry(412).pc_address);
    fixture.Seal();
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    ASSERT_EQ(document.InspectLyraLayout().presence,
              rom::LyraLayoutPresence::kValid);
    zelda3::Overworld world(&document);
    const auto loaded = world.Load(&document);
    if (variant != 0 && variant != 4) {
      // A stale witness (for example a build patch that rewrote sprite IDs)
      // keeps the ROM readable, binds no identity and refuses sprite saves.
      ASSERT_TRUE(loaded.ok()) << loaded;
      const auto& stale = world.native_sprite_witness_status();
      EXPECT_EQ(stale.code(), absl::StatusCode::kFailedPrecondition);
      EXPECT_NE(stale.message().find("Native sprite placement"),
                absl::string_view::npos)
          << stale;
      EXPECT_NE(stale.message().find("id 20484"), absl::string_view::npos)
          << stale;
      for (const auto& sprite : world.sprites(1))
        EXPECT_FALSE(sprite.placement_id().has_value());
      const auto proposal = world.ProposeNativeAuthoringMetadataForSave();
      EXPECT_EQ(proposal.status(), stale);
    } else {
      ASSERT_TRUE(loaded.ok()) << loaded;
      EXPECT_TRUE(world.native_sprite_witness_status().ok());
      std::vector<uint32_t> identities;
      for (const auto& sprite : world.sprites(1)) {
        if (sprite.placement_id())
          identities.push_back(*sprite.placement_id());
        if (sprite.map_id() < 160)
          EXPECT_FALSE(sprite.placement_id().has_value());
      }
      auto expected = std::vector<uint32_t>{0x5001, 0x5002, 0x5005, 0x5003};
      if (variant == 0)
        expected.push_back(0x5004);
      EXPECT_EQ(identities, expected);
      const auto sprites = world.sprites(1);
      const auto found = std::find_if(
          sprites.begin(), sprites.end(),
          [](const auto& sprite) { return sprite.placement_id() == 0x5001; });
      ASSERT_NE(found, sprites.end());
      auto copied = *found;
      copied.set_id(0x53);
      copied.set_deleted(true);
      EXPECT_EQ(copied.placement_id(), 0x5001);
      copied.InitSprite({}, 0xB0, 0x52, 1, 1, 16, 16);
      EXPECT_FALSE(copied.placement_id().has_value());
    }
    EXPECT_EQ(document.vector(), fixture.bytes);
    EXPECT_FALSE(document.dirty());
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       AuthoringMetadataOrdinarySaveKeepsUnchangedSpriteLists) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for authoring metadata Save/reopen";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  for (int capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    if (capacity == 192)
      fixture.SeedCanonicalPlacementRows();
    else
      fixture.AddAuthoringMetadata();
    const auto root = test::UniqueTempPath("om");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    auto& world = editor->overworld();
    ASSERT_TRUE(world.LoadSprites().ok());
    const auto lists = world.PrepareNativeSpriteSave();
    ASSERT_TRUE(lists.ok()) << lists.status();
    ASSERT_FALSE(lists->empty());
    const auto plan = rom::PlanNativeOverworldSpriteSave(fixture.bytes, *lists);
    ASSERT_TRUE(plan.ok()) << plan.status();
    EXPECT_TRUE(plan->empty());
    ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    const auto old_message = world.overworld_map(0x80)->message_id();
    ASSERT_TRUE(editor::NativePropertySaveTestPeer::Apply(
                    *editor, {0x80, editor::OverworldPropertyField::kMessageId,
                              0, old_message ^ 1})
                    .ok());
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
    }
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
    const auto inspected = reopened.InspectLyraLayout();
    ASSERT_EQ(inspected.presence, rom::LyraLayoutPresence::kValid)
        << inspected.error;
    EXPECT_TRUE(inspected.has_authoring_metadata);
    const auto metadata = fixture.Entry(412);
    EXPECT_TRUE(std::equal(fixture.bytes.begin() + metadata.pc_address,
                           fixture.bytes.begin() + metadata.pc_address +
                               metadata.count * metadata.stride,
                           reopened.vector().begin() + metadata.pc_address));
    zelda3::Overworld fresh(&reopened);
    ASSERT_TRUE(fresh.Load(&reopened).ok());
    EXPECT_EQ(fresh.overworld_map(0x80)->message_id(), old_message ^ 1);
    if (capacity == 192) {
      std::vector<uint32_t> identities;
      for (const auto& sprite : fresh.sprites(1))
        if (sprite.placement_id())
          identities.push_back(*sprite.placement_id());
      EXPECT_EQ(identities, (std::vector<uint32_t>{0x5001, 0x5002, 0x5005,
                                                   0x5003, 0x5004}));
    }
  }
}

TEST_F(NativeSpecialOverworldEditorTest, SavedNativeSourceExport) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for saved native source export";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  const auto old_addresses = core::RomSettings::Get().address_overrides();
  auto restore = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(old_addresses); });
  core::RomSettings::Get().ClearOverrides();
  for (int capacity : {160, 192}) {
    for (int revision : {3, 4, 5}) {
      SCOPED_TRACE(
          absl::StrFormat("capacity%d revision%d", capacity, revision));
      NativeDirectoryFixture fixture(capacity);
      fixture.SeedLoadedLegacyForModelTest(legacy, reference);
      for (int map = 128; map < capacity; ++map) {
        fixture.bytes[fixture.Entry(7).pc_address + map] = map;
        fixture.bytes[fixture.Entry(30).pc_address + map] = 0;
      }
      const int selected = capacity == 192 ? 0xB1 : 0x91;
      const int parent = selected - 1;
      for (int member : {parent, selected}) {
        fixture.bytes[fixture.Entry(7).pc_address + member] = parent;
        fixture.bytes[fixture.Entry(30).pc_address + member] = 2;
        fixture.bytes[fixture.Entry(2).pc_address + member] = 2;
        fixture.bytes[fixture.Entry(31).pc_address + member] = 2;
      }
      for (const auto [id, graphics] :
           {std::pair{24, 1}, std::pair{36, 2}, std::pair{39, 3}})
        fixture.bytes[fixture.Entry(id).pc_address + parent] = graphics;
      // Legacy unused special maps can contain code bytes in their sprite
      // palette slots. This synthetic active area supplies a valid selector.
      for (const int id : {25, 37, 38})
        fixture.bytes[fixture.Entry(id).pc_address + parent] = 1;
      if (revision >= 4) {
        fixture.UpgradeToRevision4();
        fixture.bytes[fixture.Entry(410).pc_address + selected] = 3;
        fixture.Word(
            fixture.Entry(411).pc_address + (selected - 128) * 256 + 254,
            0x3210);
      }
      if (revision == 5) {
        fixture.AddPageTile16();
        const std::vector<rom::NativePageTile16Definition> rows = {
            {static_cast<uint16_t>(parent), 0x234, {1, 2, 3, 4}},
            {static_cast<uint16_t>(selected), 0x234, {5, 6, 7, 8}}};
        auto encoded = rom::EncodeNativePageTile16(rows, capacity, 16);
        ASSERT_TRUE(encoded.ok());
        std::copy(encoded->begin(), encoded->end(),
                  fixture.bytes.begin() + fixture.Entry(413).pc_address);
      }
      fixture.Seal();
      Rom document;
      ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
      if (revision == 5)
        document.EnableExperimentalPageTile16();
      const auto before = document.vector();
      cli::handlers::OverworldExportNativeSourceCommandHandler command;
      cli::resources::ArgumentParser args({});
      auto run = [&]() -> absl::StatusOr<nlohmann::json> {
        cli::resources::OutputFormatter out(
            cli::resources::OutputFormatter::Format::kJson);
        out.BeginObject();
        const auto result = command.Execute(&document, args, out);
        if (!result.ok())
          return result;
        out.EndObject();
        return nlohmann::json::parse(out.GetOutput());
      };
      const auto exported = run();
      ASSERT_TRUE(exported.ok()) << exported.status();
      const auto& source = exported->at("native_source");
      EXPECT_EQ(source["schema"],
                revision == 5
                    ? "yaze.special-overworld-native-source.experimental-v2"
                    : "yaze.special-overworld-native-source.v1");
      EXPECT_EQ(source["directory_revision"], revision);
      EXPECT_EQ(source["materialized_map_count"], capacity);
      EXPECT_EQ(source["pages"].size(), capacity - 128);
      EXPECT_EQ(
          source["source_rom_sha256"],
          core::ComputeSourceArtifactSha256(
              {reinterpret_cast<const char*>(before.data()), before.size()}));
      EXPECT_EQ(exported->at("native_source_sha256"),
                core::ComputeSourceArtifactSha256(source.dump()));
      const auto& page = source["pages"][selected - 128];
      EXPECT_EQ(page["parent_map_id"], parent);
      EXPECT_EQ(page["tiles"].size(), 1024);
      EXPECT_EQ(page["resolved_states"].size(), revision >= 4 ? 3 : 0);
      zelda3::GameData data;
      zelda3::LoadOptions options;
      options.expand_rom = false;
      ASSERT_TRUE(zelda3::LoadGameData(document, data, options).ok());
      zelda3::Overworld expected(&document, &data);
      ASSERT_TRUE(expected.Load(&document).ok());
      const auto preserved_model = CaptureNativeModel(expected);
      const auto& dictionary = fixture.Entry(400);
      EXPECT_EQ(source["tile16_dictionary"]["sha256"],
                core::ComputeSourceArtifactSha256(
                    {reinterpret_cast<const char*>(before.data() +
                                                   dictionary.pc_address),
                     size_t{dictionary.count} * dictionary.stride}));
      // Check every exported grid, including pages outside the edited area.
      for (const auto& exported_page : source["pages"]) {
        const auto map = exported_page["map_id"].get<size_t>();
        ASSERT_LT(map, preserved_model.maps.size());
        EXPECT_EQ(exported_page["tiles"].get<std::vector<uint16_t>>(),
                  std::vector<uint16_t>(preserved_model.maps[map].begin(),
                                        preserved_model.maps[map].end()))
            << "map " << map;
      }
      EXPECT_EQ(
          page["tiles"][19 * 32 + 7],
          expected.GetMapTiles(
              2)[(selected % 8) * 32 + 7][((selected % 64) / 8) * 32 + 19]);
      const auto area = std::find_if(source["gameplay_areas"].begin(),
                                     source["gameplay_areas"].end(),
                                     [parent](const auto& item) {
                                       return item["parent_map_id"] == parent;
                                     });
      ASSERT_NE(area, source["gameplay_areas"].end());
      EXPECT_EQ((*area)["size"], "wide");
      EXPECT_EQ((*area)["maps"], nlohmann::json::array({parent, selected}));
      for (int phase = 0; revision >= 4 && phase < 3; ++phase) {
        const auto& state = page["resolved_states"][phase];
        EXPECT_EQ(state["sprite_graphics"], phase + 1);
        std::vector<uint8_t> pixels(0x10000, 0);
        for (int slot = 0; slot < 16; ++slot) {
          const auto& description = state["slots"][slot];
          if (description["empty"].get<bool>())
            continue;
          const size_t sheet = description["sheet_id"].get<size_t>();
          for (int pixel = 0; pixel < 0x1000; ++pixel)
            pixels[slot * 0x1000 + pixel] = static_cast<uint8_t>(
                data.graphics_buffer[sheet * 0x1000 + pixel] +
                ((slot == 0 || slot == 3 || slot == 4 || slot == 5) ? 0x88
                                                                    : 0));
        }
        const size_t animated = state["animation"]["sheet_id"].get<size_t>();
        if (animated != 0)
          std::copy_n(data.graphics_buffer.begin() + animated * 0x1000, 0x800,
                      pixels.begin() + 7 * 0x1000);
        EXPECT_EQ(
            state["graphics_sha256"],
            core::ComputeSourceArtifactSha256(
                {reinterpret_cast<const char*>(pixels.data()), pixels.size()}));
      }
      if (revision >= 4)
        EXPECT_NE(page["resolved_states"][0]["graphics_sha256"],
                  page["resolved_states"][1]["graphics_sha256"]);
      if (revision >= 4) {
        EXPECT_EQ(page["source_profile"]["appearance_flags"], 3);
        EXPECT_EQ(page["source_profile"]["background_palette_words"][127],
                  0x3210);
        // The selected page is a child of a wide area: its own BG row stays in
        // the source profile, but it renders with the area parent's colors.
        for (const auto& state : page["resolved_states"])
          EXPECT_NE(state["palette"]["words"][127], 0x3210);
      } else {
        EXPECT_TRUE(
            page["source_profile"]["background_palette_words"].is_null());
      }
      const auto repeated = run();
      ASSERT_TRUE(repeated.ok()) << repeated.status();
      EXPECT_EQ(*repeated, *exported);
      if (revision == 5) {
        ASSERT_FALSE(source["runtime_supported"].get<bool>());
        EXPECT_EQ(source["page_tile16_definitions"]["rows"].size(), 2);
        const std::array<uint16_t, 1> selected_maps = {
            static_cast<uint16_t>(selected)};
        ASSERT_TRUE(expected.ImportPageTile16(selected_maps, {}).ok());
        ASSERT_EQ(expected.page_tile16().size(), 1);
        ASSERT_TRUE(zelda3::ImportNativePageTile16Source(
                        expected, source.dump(), selected_maps)
                        .ok());
        EXPECT_EQ(expected.page_tile16().size(), 2);
        EXPECT_EQ(expected.page_tile16()[0].words[0], 1);
        EXPECT_EQ(expected.page_tile16()[1].words[0], 5);
        auto malformed = source;
        malformed["page_tile16_definitions"]["rows"][0]["tile_id"] = 4096;
        EXPECT_FALSE(zelda3::ImportNativePageTile16Source(
                         expected, malformed.dump(), selected_maps)
                         .ok());
        EXPECT_EQ(expected.page_tile16().size(), 2);
        EXPECT_EQ(expected.tiles16(), reference.tiles16());
        ExpectNativeModelPreserved(preserved_model, expected);
        document.ClearDirty();
      }
      EXPECT_EQ(document.vector(), before);
      EXPECT_FALSE(document.dirty());
      if (revision == 5) {
        const std::array<rom::NativeOverworldPropertyEdit, 1> clear_appearance =
            {rom::NativeOverworldPropertyEdit{
                410, static_cast<uint16_t>(selected), {0}}};
        ASSERT_TRUE(document
                        .CommitNativeTerrainImage(document.vector(),
                                                  document.vector(),
                                                  clear_appearance)
                        .ok());
        document.ClearDirty();
        const auto page_only = run();
        ASSERT_TRUE(page_only.ok()) << page_only.status();
        EXPECT_EQ(
            page_only
                ->at(
                    "native_source")["pages"][selected - 128]["resolved_states"]
                .size(),
            3);
      }
      document.set_dirty(true);
      const auto refused = run();
      EXPECT_TRUE(absl::IsFailedPrecondition(refused.status()));
      ExpectNativeModelPreserved(preserved_model, expected);
      EXPECT_TRUE(document.dirty());
    }
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       NativeSourceExportReadsHighSheetsOnlyFromTheBoundSource) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for saved native source export";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  const auto old_addresses = core::RomSettings::Get().address_overrides();
  auto restore = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(old_addresses); });
  core::RomSettings::Get().ClearOverrides();
  NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  for (int map = 128; map < 192; ++map) {
    fixture.bytes[fixture.Entry(7).pc_address + map] = map;
    fixture.bytes[fixture.Entry(30).pc_address + map] = 0;
  }
  constexpr int kMap = 0xB1;
  fixture.bytes[fixture.Entry(2).pc_address + kMap] = 2;
  fixture.bytes[fixture.Entry(31).pc_address + kMap] = 2;
  for (const auto [id, graphics] :
       {std::pair{24, 1}, std::pair{36, 2}, std::pair{39, 3}})
    fixture.bytes[fixture.Entry(id).pc_address + kMap] = graphics;
  for (const int id : {25, 37, 38})
    fixture.bytes[fixture.Entry(id).pc_address + kMap] = 1;
  fixture.UpgradeToRevision4();
  fixture.bytes[fixture.Entry(410).pc_address + kMap] = 3;
  fixture.bytes[fixture.Entry(6).pc_address + kMap * 8] = 0xEB;
  fixture.Seal();
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto before = document.vector();

  const auto root = test::UniqueTempPath("native-source-sheets");
  const absl::Cleanup remove = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  };
  std::filesystem::create_directories(root / "Data/graphics");
  std::filesystem::create_directories(root / "Util");
  const auto write = [](const std::filesystem::path& file,
                        const std::string& text) {
    std::ofstream output(file, std::ios::binary);
    output << text;
  };
  std::vector<uint8_t> sky(4096, 0);
  for (size_t i = 0; i < sky.size(); ++i)
    sky[i] = static_cast<uint8_t>(i % 7 + 1);
  write(root / "Data/graphics/eb.txt", core::GfxSheetSource::EncodeText(sky));
  const nlohmann::json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "lz2"},
      {"sheets",
       {{{"global_sheet", "0xEB"},
         {"source", "eb.txt"},
         {"decoded_sha256", core::GfxSheetSource::DecodedSha256(sky)},
         {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
         {"why", "Flag-only high global"}}}}};
  write(root / "Data/graphics/source_sprite_sheets.json", spec.dump(2) + "\n");
  project::YazeProject project;
  project.name = "Bound native graphics source";
  project.filepath = (root / "source.yaze").string();
  project.code_folder = root.string();
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec.dump(2) + "\n");
  ASSERT_TRUE(project.Save().ok());

  cli::handlers::OverworldExportNativeSourceCommandHandler command;
  cli::resources::ArgumentParser args({});
  auto run = [&]() -> absl::StatusOr<nlohmann::json> {
    cli::resources::OutputFormatter out(
        cli::resources::OutputFormatter::Format::kJson);
    out.BeginObject();
    const auto result = command.Execute(&document, args, out);
    if (!result.ok())
      return result;
    out.EndObject();
    return nlohmann::json::parse(out.GetOutput());
  };

  // Without the project, $EB is past the ROM's legacy table: refused.
  const auto unbound = run();
  ASSERT_TRUE(absl::IsOutOfRange(unbound.status())) << unbound.status();
  EXPECT_NE(unbound.status().message().find("sheet $EB"), std::string::npos);

  // The selecting define is off: the bound source does not declare $EB.
  write(root / "Util/macros.asm", "!ENABLE_SKY_OVERWORLD_GRAPHICS = 0\n");
  command.SetProjectContext(&project);
  EXPECT_TRUE(absl::IsOutOfRange(run().status()));

  write(root / "Util/macros.asm", "!ENABLE_SKY_OVERWORLD_GRAPHICS = 1\n");
  const auto exported = run();
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto& source = exported->at("native_source");
  const auto sky_hash = core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(sky.data()), sky.size()});
  const auto& state = source["pages"][kMap - 128]["resolved_states"][0];
  EXPECT_EQ(state["slots"][0]["sheet_id"], 0xEB);
  EXPECT_EQ(state["slots"][0]["decoded_sheet_sha256"], sky_hash);
  const auto& binding = source.at("graphics_source");
  EXPECT_EQ(binding["spec"], "Data/graphics/source_sprite_sheets.json");
  EXPECT_EQ(binding["spec_sha1"], project.graphics_sheets.source_spec_sha1);
  EXPECT_EQ(binding["sheets"],
            nlohmann::json::array({{{"sheet_id", 0xEB},
                                    {"source", "eb.txt"},
                                    {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
                                    {"decoded_sheet_sha256", sky_hash}}}));
  EXPECT_EQ(exported->at("native_source_sha256"),
            core::ComputeSourceArtifactSha256(source.dump()));

  // A stale source binding is refused before any graphics load.
  project.graphics_sheets.source_spec_sha1 = std::string(40, '0');
  EXPECT_TRUE(absl::IsFailedPrecondition(run().status()));
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.dirty());
}

TEST_F(NativeSpecialOverworldEditorTest,
       SpriteSaveEditorUndoFailureRetryAndFreshReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native sprite Save/reopen";
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    const auto flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
    core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
    Rom legacy;
    ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
    zelda3::Overworld reference(&legacy);
    ASSERT_TRUE(reference.Load(&legacy).ok());
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    const auto root = test::UniqueTempPath("ows");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc", target = root / "out.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    auto& world = editor->overworld();
    auto* document = manager->GetCurrentRom();
    editor->SetPreviewStoryState(1);
    const int owner =
        capacity == 192 ? world.overworld_map(capacity - 1)->parent() : 2;
    const ImVec2 position((owner % 8) * 512 + 16,
                          ((owner % 64) / 8) * 512 + 16);
    const auto original_count = world.sprites(1).size();
    {
      ScopedRomReadOnly read_only(*document);
      EXPECT_FALSE(editor::InsertSprite(&world, position, owner, 1, 0x52).ok());
      EXPECT_EQ(world.sprites(1).size(), original_count);
    }
    if (capacity == 160) {
      const auto original = zelda3::ReadOverworldSpriteList(
          *document, document->InspectLyraLayout(), 1, owner);
      ASSERT_TRUE(original.ok()) << original.status();
      auto more = *original;
      more.insert(more.end() - 1, {1, 1, 0x52});
      const std::vector<rom::NativeOverworldSpriteEdit> overflow_edits = {
          {1, static_cast<uint16_t>(owner), more}};
      const auto overflow = rom::PlanNativeOverworldSpriteSave(
          document->vector(), overflow_edits);
      EXPECT_EQ(overflow.status().code(), absl::StatusCode::kResourceExhausted)
          << overflow.status();
      EXPECT_EQ(document->vector(), fixture.bytes);
    }
    auto existing = std::find_if(
        world.mutable_sprites(1)->begin(), world.mutable_sprites(1)->end(),
        [owner](const auto& sprite) { return sprite.map_id() == owner; });
    if (capacity == 160)
      ASSERT_NE(existing, world.mutable_sprites(1)->end());
    // The real bank09 fixture is full (2609/2609 bytes); edit its existing
    // unique map2 stream. Added maps use the separately declared tail pool.
    const auto added =
        capacity == 192 ? editor::InsertSprite(&world, position, owner, 1, 0x52)
                        : absl::StatusOr<zelda3::Sprite*>(&*existing);
    ASSERT_TRUE(added.ok()) << added.status();
    const auto old_id = (*added)->id();
    const size_t row = *added - world.mutable_sprites(1)->data();
    const auto& model_sprites = *world.mutable_sprites(1);
    const size_t owner_row =
        std::count_if(model_sprites.begin(), model_sprites.begin() + row,
                      [owner](const auto& sprite) {
                        return sprite.map_id() == owner && !sprite.deleted();
                      });
    auto draft = **added;
    if (capacity == 192) {
      auto outside = draft;
      outside.set_x((owner % 8) * 512 + 512);
      EXPECT_FALSE(editor->ValidateSpriteEdit(*added, outside).ok());
      const int old_x = (*added)->x();
      (*added)->set_x(outside.x());
      EXPECT_FALSE(world.PrepareNativeSpriteSave().ok());
      (*added)->set_x(old_x);
    }
    draft.set_id(0x53);
    draft.set_x(draft.x() + 16);
    {
      ScopedRomReadOnly read_only(*document);
      EXPECT_FALSE(editor->ApplySpriteEdit(*added, draft).ok());
      EXPECT_EQ((*added)->id(), old_id);
    }
    ASSERT_TRUE(editor->ApplySpriteEdit(*added, draft).ok());
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_EQ((*added)->id(), old_id);
    ASSERT_TRUE(editor->Redo().ok());
    EXPECT_EQ((*added)->id(), 0x53);
    EXPECT_EQ(document->vector(), fixture.bytes);
    const auto planned = world.PrepareNativeSpriteSave();
    ASSERT_TRUE(planned.ok()) << planned.status();
    const auto expected = std::find_if(
        planned->begin(), planned->end(), [owner](const auto& edit) {
          return edit.phase == 1 && edit.map_id == owner;
        });
    ASSERT_NE(expected, planned->end());
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveRomAs(target.string()).ok());
    }
    EXPECT_EQ(document->vector(), fixture.bytes);
    EXPECT_FALSE(std::filesystem::exists(target));
    const auto saved_status = manager->SaveRomAs(target.string());
    ASSERT_TRUE(saved_status.ok()) << saved_status;
    const auto saved = ReadBytes(target);
    ASSERT_NE(saved, fixture.bytes);
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), saved);
    // Disabling a domain leaves its edits pending for a later enabled Save.
    auto later = world.mutable_sprites(1)->at(row);
    later.set_id(0x54);
    ASSERT_TRUE(
        editor->ApplySpriteEdit(&world.mutable_sprites(1)->at(row), later)
            .ok());
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = false;
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), saved);
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
    ASSERT_TRUE(manager->SaveRom().ok());
    const auto final = ReadBytes(target);
    EXPECT_NE(final, saved);
    manager.reset();
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
    const auto layout = reopened.InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid);
    const auto bytes =
        zelda3::ReadOverworldSpriteList(reopened, layout, 1, owner);
    ASSERT_TRUE(bytes.ok()) << bytes.status();
    auto final_expected = expected->value;
    final_expected[owner_row * 3 + 2] = 0x54;
    EXPECT_EQ(*bytes, final_expected);
    zelda3::Overworld fresh(&reopened);
    ASSERT_TRUE(fresh.Load(&reopened).ok());
    EXPECT_EQ(fresh.materialized_map_count(), capacity);
    EXPECT_EQ(reopened.vector(), final);
  }
}

TEST_F(NativeSpecialOverworldEditorTest, SidecarLifecycle) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native editor lifecycle";
  // Keep sibling atomic-save names below the Windows legacy path limit.
  const auto root = test::UniqueTempPath("ow3");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  project::YazeProject project;
  project.name = "Native editor lifecycle fixture";
  project.filepath = (root / "fixture.yaze").string();
  project.rom_filename = path;
  const auto created = project.SaveNew();
  ASSERT_TRUE(created.ok()) << created;
  Rom document;
  ASSERT_TRUE(document.LoadFromData(ReadBytes(path)).ok());
  zelda3::GameData data;
  ASSERT_TRUE(zelda3::LoadGameData(document, data).ok());
  editor::EditorDependencies deps;
  deps.rom = &document;
  deps.project = &project;
  deps.renderer = renderer_.get();
  deps.window_manager = window_manager_.get();
  auto editor = std::make_unique<editor::OverworldEditor>(&document, deps);
  editor->SetGameData(&data);
  editor->Initialize();
  ASSERT_TRUE(editor->Load().ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(document, editor->overworld());
  Rom replacement;
  ASSERT_TRUE(replacement.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(editor->CreateLyraTerrain().ok());
  ASSERT_TRUE(editor->lyra_canvas_.dirty());
  const auto* draft = editor->lyra_canvas_.document();
  const auto before = document.vector();
  EXPECT_FALSE(editor->CheckRomReplacement(replacement).ok());
  EXPECT_FALSE(editor->Load().ok());
  EXPECT_EQ(editor->lyra_canvas_.document(), draft);
  EXPECT_TRUE(editor->lyra_canvas_.dirty());
  EXPECT_EQ(document.vector(), before);

  const auto saved = editor->lyra_canvas_.Save(&project, editor->overworld());
  ASSERT_TRUE(saved.ok()) << saved;
  const auto project_saved = project.Save();
  ASSERT_TRUE(project_saved.ok()) << project_saved;
  editor->ProjectSaveCommitted();
  ASSERT_FALSE(editor->lyra_canvas_.dirty());
  const auto sidecar = project.lyra_terrain_file;
  const auto sidecar_before = ReadBytes(sidecar);
  ASSERT_FALSE(sidecar_before.empty());
  ASSERT_TRUE(editor->CheckRomReplacement(replacement).ok());
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(zelda3::LoadGameData(document, data).ok());
  const auto loaded = editor->Load();
  ASSERT_TRUE(loaded.ok()) << loaded;
  EXPECT_FALSE(editor->is_lyra_preview());
  EXPECT_FALSE(editor->lyra_canvas_.loaded());
  EXPECT_FALSE(editor->IsProjectTerrainMap(0xBF));
  EXPECT_EQ(editor->DisplayedMapCount(), 192);
  editor->SelectMapForEditing(0xBF, false);
  EXPECT_TRUE(editor->map_bitmap(0xBF).is_active());
  editor->SetPreviewStoryState(1);
  EXPECT_EQ(editor->overworld().overworld_map(0xBF)->game_state(), 1);
  editor->SetPreviewStoryState(2);
  EXPECT_EQ(editor->overworld().overworld_map(0xBF)->game_state(), 2);
  EXPECT_FALSE(editor->CreateLyraTerrain().ok());
  EXPECT_FALSE(editor->OpenLyraTerrain(sidecar).ok());
  EXPECT_FALSE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(ReadBytes(sidecar), sidecar_before);
  EXPECT_EQ(project.lyra_terrain_file, sidecar);
  EXPECT_EQ(document.vector(), fixture.bytes);
}

// The game reads every page of a large area through its parent ($8A). A child
// page whose own table 410 row asks for a physical-page BG profile still
// renders with the parent's graphics, palette set, main palette and BG128 row,
// while its own rows stay stored as authored.
TEST_F(NativeSpecialOverworldEditorTest,
       ChildPagesRenderWithAreaParentProfile) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native area parent profiles";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = false;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
    const bool root = member == 0xB0;
    fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
    fixture.bytes[fixture.Entry(30).pc_address + member] = 1;
    fixture.bytes[fixture.Entry(410).pc_address + member] = root ? 3 : 1;
    fixture.bytes[fixture.Entry(2).pc_address + member] = root ? 2 : 1;
    fixture.bytes[fixture.Entry(27).pc_address + member] = root ? 2 : 1;
    fixture.bytes[fixture.Entry(31).pc_address + member] = root ? 2 : 1;
    fixture.Word(fixture.Entry(411).pc_address + (member - 0x80) * 256 + 10,
                 root ? 0x1234 : 0x4321);
  }
  fixture.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  zelda3::GameData data;
  zelda3::LoadOptions options;
  options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(rom, data, options).ok());
  zelda3::Overworld world(&rom, &data);
  ASSERT_TRUE(world.Load(&rom).ok());
  const auto* area_root = world.overworld_map(0xB0);
  ASSERT_TRUE(area_root->uses_native_screen_appearance());
  ASSERT_EQ(area_root->area_graphics(), 2);
  ASSERT_EQ(area_root->area_palette(), 2);
  ASSERT_EQ(area_root->native_appearance_bg_palette()[5], 0x1234);
  ASSERT_TRUE(world.mutable_overworld_map(0xB0)->LoadPalette().ok());
  EXPECT_EQ(area_root->current_palette()[5].snes(), 0x1234);
  const auto snapshot = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  for (int child : {0xB1, 0xB8, 0xB9}) {
    SCOPED_TRACE(child);
    auto* map = world.mutable_overworld_map(child);
    EXPECT_FALSE(map->uses_native_screen_appearance());
    EXPECT_EQ(map->area_graphics(), 2);
    EXPECT_EQ(map->area_palette(), 2);
    EXPECT_EQ(map->render_main_palette(), 2);
    EXPECT_EQ(map->area_render_properties().appearance_flags, 3);
    ASSERT_TRUE(map->LoadPalette().ok());
    EXPECT_EQ(map->current_palette()[5].snes(), 0x1234);
    // Raw child rows stay as authored, so Save writes them back unchanged.
    EXPECT_EQ(map->native_appearance_flags(), 1);
    EXPECT_EQ(map->native_appearance_bg_palette()[5], 0x4321);
    EXPECT_EQ(snapshot->profiles[child].graphics, 1);
    EXPECT_EQ(snapshot->profiles[child].palette, 1);
  }
  // Preview mode draws a child page with its own rows.
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  zelda3::Overworld preview(&rom, &data);
  ASSERT_TRUE(preview.Load(&rom).ok());
  EXPECT_TRUE(preview.overworld_map(0xB1)->uses_native_screen_appearance());
  EXPECT_EQ(preview.overworld_map(0xB1)->area_graphics(), 1);
  EXPECT_EQ(preview.overworld_map(0xB1)->render_main_palette(), 1);
}

TEST_F(NativeSpecialOverworldEditorTest, ScreenAppearanceSaveUndoAndReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native appearance Save/reopen";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  // Child page $B1 authors its own screen appearance (editor preview mode).
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  for (int capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    Rom legacy;
    ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
    zelda3::Overworld reference(&legacy);
    ASSERT_TRUE(reference.Load(&legacy).ok());
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    const int page = capacity == 192 ? 0xB1 : 0x9F;
    if (capacity == 192) {
      for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
        fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
        fixture.bytes[fixture.Entry(30).pc_address + member] = 1;
        fixture.bytes[fixture.Entry(410).pc_address + member] = 1;
        fixture.bytes[fixture.Entry(2).pc_address + member] = member & 1;
        fixture.bytes[fixture.Entry(27).pc_address + member] = member & 1;
        fixture.bytes[fixture.Entry(31).pc_address + member] = member & 1;
      }
    }
    fixture.bytes[fixture.Entry(410).pc_address + page] = 1;
    fixture.bytes[fixture.Entry(2).pc_address + page] = 1;
    fixture.bytes[fixture.Entry(27).pc_address + page] = 1;
    fixture.bytes[fixture.Entry(31).pc_address + page] = 1;
    fixture.Word(fixture.Entry(411).pc_address + (page - 0x80) * 256 + 10,
                 0x1234);
    fixture.Seal();
    const auto root = test::UniqueTempPath("ap");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    // Opening a ROM applies its project flags; re-enable preview mode.
    core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    auto& world = editor->overworld();
    auto* document = manager->GetCurrentRom();
    auto* screen = world.mutable_overworld_map(page);
    ASSERT_EQ(screen->native_appearance_bg_palette()[5], 0x1234);
    const auto before = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(before.ok()) << before.status();
    using Field = editor::OverworldPropertyField;
    auto apply = [&](Field field, int index, int value) {
      return editor::NativePropertySaveTestPeer::Apply(
          *editor, {page, field, index, value});
    };
    {
      ScopedRomReadOnly readonly(*document);
      EXPECT_FALSE(apply(Field::kScreenColor, 5, 0x3210).ok());
    }
    ASSERT_TRUE(apply(Field::kMainPalette, 0, 2).ok());
    EXPECT_EQ(screen->main_palette(), 2);
    ASSERT_TRUE(apply(Field::kAreaPalette, 0, 2).ok());
    ASSERT_TRUE(apply(Field::kAreaGraphics, 0, 2).ok());
    EXPECT_EQ(screen->area_palette(), 2);
    EXPECT_EQ(screen->area_graphics(), 2);
    if (capacity == 192) {
      EXPECT_EQ(world.overworld_map(0xB0)->main_palette(), 0);
      EXPECT_EQ(world.overworld_map(0xB8)->main_palette(), 0);
      EXPECT_EQ(world.overworld_map(0xB9)->main_palette(), 1);
      for (int other : {0xB0, 0xB8, 0xB9}) {
        EXPECT_EQ(world.overworld_map(other)->area_palette(), other & 1);
        EXPECT_EQ(world.overworld_map(other)->area_graphics(), other & 1);
      }
    }
    ASSERT_TRUE(apply(Field::kScreenColor, 5, 0x3210).ok());
    const auto changed = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(changed.ok()) << changed.status();
    EXPECT_EQ(changed->pages[page].appearance_bg_palette[5], 0x3210);
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x1234);
    ASSERT_TRUE(editor->Redo().ok());
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x3210);
    ASSERT_TRUE(screen->LoadPalette().ok());
    const auto source_palette = screen->current_palette();
    ASSERT_TRUE(apply(Field::kScreenAppearance, 0, 3).ok());
    ASSERT_TRUE(screen->LoadPalette().ok());
    EXPECT_EQ(screen->current_palette()[5].snes(), 0x3210);
    for (int color = 128; color < 256; ++color)
      EXPECT_EQ(screen->current_palette()[color].snes(),
                source_palette[color].snes());
    ASSERT_TRUE(apply(Field::kScreenAppearance, 0, 1).ok());
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x3210);
    ASSERT_TRUE(screen->LoadPalette().ok());
    EXPECT_EQ(screen->current_palette()[5].snes(), source_palette[5].snes());
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_EQ(screen->native_appearance_flags(), 3);
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = false;
    EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
    }
    EXPECT_EQ(document->vector(), fixture.bytes);
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x3210);
    const auto saved = manager->SaveCurrentSession(false);
    ASSERT_TRUE(saved.ok()) << saved;
    const auto persisted = ReadBytes(source);
    ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
    EXPECT_EQ(ReadBytes(source), persisted);
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
    zelda3::Overworld fresh(&reopened);
    const auto loaded = fresh.Load(&reopened);
    ASSERT_TRUE(loaded.ok()) << loaded;
    const auto restored = fresh.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(restored.ok()) << restored.status();
    EXPECT_EQ(restored->pages[page].appearance_flags, 3);
    EXPECT_EQ(restored->pages[page].appearance_bg_palette[5], 0x3210);
    EXPECT_EQ(restored->pages[page].main_palette, 2);
    EXPECT_EQ(restored->profiles[page].palette, 2);
    EXPECT_EQ(restored->profiles[page].graphics, 2);
    EXPECT_EQ(restored->geometry, before->geometry);
    for (int other = 0; other < capacity; ++other)
      if (other != page) {
        EXPECT_EQ(restored->pages[other], before->pages[other]);
        EXPECT_EQ(restored->profiles[other], before->profiles[other]);
      }
    ASSERT_TRUE(editor->Redo().ok());
    const auto cleared = manager->SaveCurrentSession(false);
    ASSERT_TRUE(cleared.ok()) << cleared;
    Rom clear_reopen;
    ASSERT_TRUE(clear_reopen.LoadFromFile(source.string()).ok());
    zelda3::Overworld clear_world(&clear_reopen);
    ASSERT_TRUE(clear_world.Load(&clear_reopen).ok());
    EXPECT_EQ(clear_world.overworld_map(page)->native_appearance_flags(), 1);
    EXPECT_EQ(
        clear_world.overworld_map(page)->native_appearance_bg_palette()[5],
        0x3210);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       ScreenColorsSidebarWidgetsRevision4Headless) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native screen color UI harness";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  // Child page $B1 authors its own screen appearance (editor preview mode).
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  const int page = 0xB1;
  for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
    fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
    fixture.bytes[fixture.Entry(30).pc_address + member] = 1;
    fixture.bytes[fixture.Entry(410).pc_address + member] = 1;
    fixture.bytes[fixture.Entry(2).pc_address + member] = member & 1;
    fixture.bytes[fixture.Entry(27).pc_address + member] = member & 1;
    fixture.bytes[fixture.Entry(31).pc_address + member] = member & 1;
  }
  fixture.bytes[fixture.Entry(410).pc_address + page] = 3;
  fixture.bytes[fixture.Entry(2).pc_address + page] = 1;
  fixture.bytes[fixture.Entry(27).pc_address + page] = 1;
  fixture.bytes[fixture.Entry(31).pc_address + page] = 1;
  fixture.Word(fixture.Entry(411).pc_address + (page - 0x80) * 256 + 10,
               0x1234);
  fixture.Seal();
  const auto root = test::UniqueTempPath("ow_sc");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  WriteBytes(source, fixture.bytes);
  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  // Opening a ROM applies its project flags; re-enable preview mode.
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  auto* document = manager->GetCurrentRom();
  auto& world = editor->overworld();
  project::YazeProject project;
  project.name = "Native screen colors";
  project.lyra_terrain_file = "legacy-import-only.lyra-terrain.json";
  editor->SetProjectContextProvider([&] { return &project; });
  editor->SelectMapForEditing(page, true);
  auto* main_screen = world.mutable_overworld_map(page);
  ASSERT_TRUE(main_screen->LoadPalette().ok());
  const uint16_t obj_sample_before = main_screen->current_palette()[200].snes();
  const uint16_t neighbor_color5 =
      world.overworld_map(0xB0)->native_appearance_bg_palette()[5];

  auto frame = [&] {
    ImGui::EndFrame();
    ImGui::GetIO().DisplaySize = ImVec2(1920, 2400);
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1400, 2200), ImGuiCond_Always);
    ImGui::Begin("OwNativeScreenUi", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    editor->DrawMapProperties();
    ImGui::End();
  };

  auto click_widget = [&](const std::string& path) {
    auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(path);
    ASSERT_TRUE(info.has_value()) << path;
    ASSERT_TRUE(info->bounds.valid) << path;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((info->bounds.min_x + info->bounds.max_x) * 0.5f,
                        (info->bounds.min_y + info->bounds.max_y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
  };

  for (int i = 0; i < 3; ++i) {
    frame();
  }

  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch7F", page));
  ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  auto key = [&](ImGuiKey code) {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(code, true);
    frame();
    io.AddKeyEvent(code, false);
    frame();
  };
  auto enter_color = [&](const char* text, bool commit) {
    click_widget(absl::StrFormat(
        "OverworldSidebar/native_screen/m%02X/color_value", page));
    auto& io = ImGui::GetIO();
    const auto modifier =
        io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(modifier, true);
    key(ImGuiKey_A);
    io.AddKeyEvent(modifier, false);
    frame();
    io.AddInputCharactersUTF8(text);
    frame();
    if (commit)
      key(ImGuiKey_Enter);
  };
  enter_color("3210", true);
  EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  const uint16_t after_edit = main_screen->native_appearance_bg_palette()[127];
  EXPECT_EQ(after_edit, 0x3210);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[127], 0x0000);
  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[127], 0x3210);
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  const auto persisted = ReadBytes(source);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
  zelda3::Overworld saved_world(&reopened);
  ASSERT_TRUE(saved_world.Load(&reopened).ok());
  EXPECT_EQ(
      saved_world.overworld_map(page)->native_appearance_bg_palette()[127],
      0x3210);
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(ReadBytes(source), persisted);

  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
  }
  EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);

  using Field = editor::OverworldPropertyField;
  {
    ScopedRomReadOnly read_only(*document);
    EXPECT_FALSE(editor::NativePropertySaveTestPeer::Apply(
                     *editor, {page, Field::kScreenColor, 10, 0x3210})
                     .ok());
  }

  click_widget(absl::StrFormat(
      "OverworldSidebar/native_screen/m%02X/reset_source", page));
  EXPECT_EQ(main_screen->native_appearance_flags() & 3, 1);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(main_screen->native_appearance_flags(), 3);

  // A draft cannot follow a changed physical selection or a ROM reload.
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  enter_color("1111", false);
  editor->SelectMapForEditing(0xB0, true);
  frame();
  key(ImGuiKey_Enter);
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);
  EXPECT_EQ(world.overworld_map(0xB0)->native_appearance_bg_palette()[5],
            neighbor_color5);
  editor->SelectMapForEditing(page, true);
  frame();
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  enter_color("1111", false);
  // Both changed words cancelled the former XOR generation fingerprint.
  auto external = main_screen->native_appearance_bg_palette();
  external[0] ^= 0x0100;
  external[1] ^= 0x0001;
  main_screen->set_native_appearance_bg_palette(external);
  frame();
  key(ImGuiKey_Enter);
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  enter_color("1111", false);
  ASSERT_TRUE(editor->Load().ok());
  frame();
  key(ImGuiKey_Enter);
  EXPECT_EQ(world.overworld_map(page)->native_appearance_bg_palette()[5],
            0x1234);
  main_screen = world.mutable_overworld_map(page);
  {
    ScopedRomReadOnly read_only(*document);
    frame();
    click_widget(
        absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
    EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);
  }
  frame();

  // Enabling screen appearance on an inherited child must keep its parent exact.
  ASSERT_TRUE(editor::NativePropertySaveTestPeer::Apply(
                  *editor, {page, Field::kScreenAppearance, 0, 0})
                  .ok());
  frame();
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/mode", page));
  // ImGui sizes and positions a newly opened combo over its first frames.
  frame();
  frame();
  click_widget(absl::StrFormat(
      "OverworldSidebar/native_screen/m%02X/mode_option1", page));
  EXPECT_EQ(main_screen->native_appearance_flags(), 1);
  EXPECT_EQ(world.overworld_map(0xB0)->native_appearance_flags(), 1);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(main_screen->native_appearance_flags(), 0);
  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(main_screen->native_appearance_flags(), 1);

  ASSERT_TRUE(main_screen->LoadPalette().ok());
  EXPECT_EQ(main_screen->current_palette()[200].snes(), obj_sample_before);
  EXPECT_EQ(world.overworld_map(0xB0)->native_appearance_bg_palette()[5],
            neighbor_color5);
}

}  // namespace
}  // namespace yaze
