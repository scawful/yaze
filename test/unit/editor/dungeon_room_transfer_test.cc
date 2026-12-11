#include "app/editor/dungeon/dungeon_room_transfer.h"

#include <limits>
#include <string>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {
namespace {

using Json = nlohmann::json;

zelda3::RoomObject Object(int id, int x = 8, int y = 8, int layer = 0) {
  return zelda3::RoomObject(id, x, y, zelda3::CanonicalRoomObjectSize(id, 0),
                            layer);
}

DungeonRoomDocument Document() {
  DungeonRoomDocument document;
  document.source_room_id = 5;
  document.contents.objects = {Object(0xF99), Object(0x21)};
  document.contents.chests = {{0xF1, false}};
  zelda3::RoomObject torch(0x150, 10, 12, 0, 1);
  torch.set_options(zelda3::ObjectOption::Torch);
  torch.lit_ = true;
  torch.set_torch_reserved_bit(1);
  document.contents.objects.push_back(torch);
  zelda3::RoomObject block(0xE00, 4, 6, 0, 0);
  block.set_options(zelda3::ObjectOption::Block);
  block.set_block_behavior_layer(1);
  block.set_block_load_order(17);
  document.contents.objects.push_back(block);
  document.contents.doors = {zelda3::Room::Door::FromRomBytes(0x63, 2)};
  document.contents.sprites = {{8, 3, 4, 2, 1, 2, true}};
  document.contents.items = {{0x0408, 0xFE}};
  document.metadata.palette = 0x47;
  document.metadata.floor1 = 3;
  document.metadata.holewarp = 9;
  document.metadata.pit_target_layer = 2;
  document.metadata.staircase_rooms = {11, 12, 13, 14};
  document.metadata.staircase_planes = {0, 1, 2, 3};
  document.collision.has_data = true;
  document.collision.tiles[72] = 0xFE;
  document.water.has_data = true;
  document.water.tiles[73] = 1;
  document.water.sram_bit_mask = 4;
  return document;
}

Json DocumentJson() {
  const auto serialized = SerializeDungeonRoomDocument(Document());
  EXPECT_TRUE(serialized.ok()) << serialized.status();
  return serialized.ok() ? Json::parse(*serialized) : Json();
}

TEST(DungeonRoomTransferTest, JsonRoundTripPreservesSpecialFieldsAndRawValues) {
  auto document = Document();
  document.metadata.palette = 0xFF;
  document.metadata.spriteset = 0xFD;
  document.metadata.message = 0xFFFF;
  document.metadata.effect = static_cast<zelda3::EffectKey>(0xFE);
  document.metadata.tag2 = static_cast<zelda3::TagKey>(0xFC);
  const auto serialized = SerializeDungeonRoomDocument(document);
  ASSERT_TRUE(serialized.ok()) << serialized.status();
  const auto parsed = ParseDungeonRoomDocument(*serialized);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  auto portable = document;
  portable.contents.objects[3].set_block_load_order(-1);
  EXPECT_TRUE(SameDungeonRoomDocument(portable, *parsed));
  EXPECT_EQ(parsed->source_room_id, 5);
  EXPECT_EQ(parsed->contents.objects[3].block_load_order(), -1);
  EXPECT_EQ(parsed->contents.objects[2].torch_reserved_bit(), 1);
  EXPECT_TRUE(parsed->contents.sprites[0].deleted);
  EXPECT_EQ(parsed->metadata.pit_target_layer, 2);
  EXPECT_EQ(parsed->contents.objects[0].rom(), nullptr);
}

TEST(DungeonRoomTransferTest, RoomIdRoundTripIncludesExpandedRoomBoundaries) {
  for (const int room_id : {0x6A, 0x127, 0x128, 0x13F, 0x140, 0x14D, 0x14F}) {
    SCOPED_TRACE(room_id);
    auto document = Document();
    document.source_room_id = room_id;
    const auto serialized = SerializeDungeonRoomDocument(document);
    ASSERT_TRUE(serialized.ok()) << serialized.status();
    const auto parsed = ParseDungeonRoomDocument(*serialized);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_EQ(parsed->source_room_id, room_id);
  }
}

TEST(DungeonRoomTransferTest, ImportedProvenanceDoesNotSetDestinationCapacity) {
  auto source = Document();
  source.source_room_id = 0x14D;
  Rom legacy_rom;
  ASSERT_TRUE(legacy_rom.LoadFromData(std::vector<uint8_t>(0x100000)).ok());

  const zelda3::Room target(0x6A, &legacy_rom);
  const auto plan = PlanDungeonRoomTransfer(target, source, {kTransferItems});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->after.source_room_id, target.id());
  ASSERT_EQ(plan->after.contents.items.size(), 1u);
  EXPECT_EQ(plan->after.contents.items[0].position,
            source.contents.items[0].position);
  EXPECT_EQ(plan->after.contents.items[0].item, source.contents.items[0].item);

  const zelda3::Room missing(0x128, &legacy_rom);
  EXPECT_EQ(PlanDungeonRoomTransfer(missing, source, {kTransferItems})
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(DungeonRoomTransferTest, RejectsSourceRoomIdsOutsideInterchangeRange) {
  for (const int room_id : {-1, zelda3::kMaxExpandedDungeonRooms}) {
    SCOPED_TRACE(room_id);
    auto document = Document();
    document.source_room_id = room_id;
    EXPECT_EQ(SerializeDungeonRoomDocument(document).status().code(),
              absl::StatusCode::kInvalidArgument);
    auto json = DocumentJson();
    json["source_room_id"] = room_id;
    EXPECT_EQ(ParseDungeonRoomDocument(json.dump()).status().code(),
              absl::StatusCode::kInvalidArgument);
  }
}

TEST(DungeonRoomTransferTest,
     JsonRoundTripKeepsFloorPresenceAndAcceptsLegacyDocuments) {
  auto document = Document();
  document.collision.SetOverride(73, 0);
  const auto serialized = SerializeDungeonRoomDocument(document);
  ASSERT_TRUE(serialized.ok()) << serialized.status();
  auto json = Json::parse(*serialized);
  EXPECT_EQ(json.at("collision").at("overrides"), Json::array({73}));
  const auto parsed = ParseDungeonRoomDocument(*serialized);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->collision, document.collision);
  EXPECT_TRUE(parsed->collision.HasOverride(73));
  EXPECT_FALSE(parsed->collision.HasOverride(74));

  json["collision"].erase("overrides");
  const auto legacy = ParseDungeonRoomDocument(json.dump());
  ASSERT_TRUE(legacy.ok()) << legacy.status();
  EXPECT_TRUE(legacy->collision.HasOverride(72));
  EXPECT_FALSE(legacy->collision.HasOverride(73));
  EXPECT_EQ(legacy->collision.tiles, document.collision.tiles);
}

TEST(DungeonRoomTransferTest,
     ExpandedCartStopPreservesWireBytesAndLegacyObjects) {
  auto document = Document();
  document.contents.objects.push_back(
      zelda3::RoomObject::MakeExpanded(0x001, 52, 8, 5, 3, 2));
  const auto text = SerializeDungeonRoomDocument(document);
  ASSERT_TRUE(text.ok()) << text.status();
  const Json json = Json::parse(*text);
  EXPECT_FALSE(json["objects"][0].contains("expanded_id"));
  EXPECT_FALSE(json["objects"][0].contains("expanded_flags"));
  const auto parsed = ParseDungeonRoomDocument(*text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& cart = parsed->contents.objects.back();
  ASSERT_TRUE(cart.is_expanded_);
  EXPECT_EQ(cart.expanded_id_, 1);
  EXPECT_EQ(cart.expanded_flags_, 3);
  EXPECT_EQ(cart.GetLayerValue(), 2);
  const auto bytes = cart.EncodeExpandedObjectToBytes();
  EXPECT_EQ(bytes.b1, 0xD1);
  EXPECT_EQ(bytes.b2, 0x21);
  EXPECT_EQ(bytes.b3, 0xF7);
  EXPECT_EQ(bytes.b4, 0x01);
  EXPECT_EQ(bytes.b5, 0x30);
}

TEST(DungeonRoomTransferTest, AppliesAndRestoresExpandedIdentityOnlyEdits) {
  for (bool change_flags : {false, true}) {
    zelda3::Room target(7, nullptr);
    target.SetTileObjects(
        {zelda3::RoomObject::MakeExpanded(1, 52, 8, 5, 0, 0)});
    auto document = CaptureDungeonRoomDocument(target);
    auto& object = document.contents.objects.front();
    if (change_flags) {
      object.expanded_flags_ = 3;
    } else {
      object.expanded_id_ = 0xA12;
    }
    const auto plan =
        PlanDungeonRoomTransfer(target, document, {kTransferObjects});
    ASSERT_TRUE(plan.ok()) << plan.status();
    EXPECT_TRUE(plan->changed());
    ApplyDungeonRoomDocument(target, plan->after);
    EXPECT_EQ(target.GetTileObjects().front().expanded_id_,
              object.expanded_id_);
    EXPECT_EQ(target.GetTileObjects().front().expanded_flags_,
              object.expanded_flags_);
    const auto repeat =
        PlanDungeonRoomTransfer(target, document, {kTransferObjects});
    ASSERT_TRUE(repeat.ok()) << repeat.status();
    EXPECT_FALSE(repeat->changed());
    ApplyDungeonRoomDocument(target, plan->before);
    EXPECT_EQ(target.GetTileObjects().front().expanded_id_, 1);
    EXPECT_EQ(target.GetTileObjects().front().expanded_flags_, 0);
  }
}

TEST(DungeonRoomTransferTest, RequiresCompleteRepresentableExpandedFields) {
  auto json = DocumentJson();
  auto& object = json["objects"][1];
  object["id"] = 0xF7;
  EXPECT_TRUE(ParseDungeonRoomDocument(json.dump()).ok());  // legacy v1
  object["expanded_id"] = 0xFFF;
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());
  object["expanded_flags"] = 15;
  EXPECT_TRUE(ParseDungeonRoomDocument(json.dump()).ok());
  object["expanded_id"] = 0;
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());
  object["expanded_id"] = 0x1000;
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());
  object["expanded_id"] = 1;
  object["expanded_flags"] = 16;
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());
  object["expanded_flags"] = 3;
  object["id"] = 0x21;
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());
  object["id"] = 0xF7;
  object.erase("expanded_id");
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());
}

TEST(DungeonRoomTransferTest, PresenceOnlyTransferChangesAndRestoresFloor) {
  zelda3::Room target(7, nullptr);
  target.SetCollisionTile(8, 1, 0xFE);
  target.ClearCustomCollisionDirty();
  const auto before = CaptureDungeonRoomDocument(target);
  auto document = before;
  document.collision.SetOverride(73, 0);
  ASSERT_EQ(document.collision.tiles, before.collision.tiles);
  const auto plan =
      PlanDungeonRoomTransfer(target, document, {kTransferCollision});
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(plan->changed());
  ApplyDungeonRoomDocument(target, plan->after);
  EXPECT_TRUE(target.custom_collision_dirty());
  EXPECT_TRUE(target.HasCollisionOverride(9, 1));
  EXPECT_EQ(target.GetCollisionTile(9, 1), 0);
  const auto repeated =
      PlanDungeonRoomTransfer(target, document, {kTransferCollision});
  ASSERT_TRUE(repeated.ok()) << repeated.status();
  EXPECT_FALSE(repeated->changed());
  ApplyDungeonRoomDocument(target, plan->before);
  EXPECT_FALSE(target.HasCollisionOverride(9, 1));
  EXPECT_EQ(target.custom_collision(), before.collision);
}

TEST(DungeonRoomTransferTest, RejectsMalformedCollisionPresenceOffsets) {
  for (const Json& overrides :
       {Json::array({-1}), Json::array({4096}), Json::array({1.0}),
        Json::array({true}), Json::array({"1"}), Json::array({73, 73}),
        Json::object()}) {
    auto json = DocumentJson();
    json["collision"]["overrides"] = overrides;
    EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok())
        << overrides.dump();
  }
}

TEST(DungeonRoomTransferTest, PortableJsonIgnoresCommittedBlockSlotNumbers) {
  auto first = Document();
  auto second = first;
  second.contents.objects[3].set_block_load_order(99);
  const auto a = SerializeDungeonRoomDocument(first);
  const auto b = SerializeDungeonRoomDocument(second);
  ASSERT_TRUE(a.ok()) << a.status();
  ASSERT_TRUE(b.ok()) << b.status();
  EXPECT_EQ(*a, *b);
  EXPECT_EQ(first.contents.objects[3].block_load_order(), 17);
  auto legacy = Json::parse(*a);
  legacy["objects"][3]["block_load_order"] = 99;
  const auto parsed = ParseDungeonRoomDocument(legacy.dump());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->contents.objects[3].block_load_order(), -1);
}

TEST(DungeonRoomTransferTest, CaptureDetachesObjectCachesAndBorrowedRom) {
  Rom rom;
  zelda3::Room room(2, &rom);
  auto object = Object(0x21);
  object.SetRom(&rom);
  object.tiles_loaded_ = true;
  object.preview_object_data_ = {1, 2, 3};
  room.SetTileObjects({object});
  const auto snapshot = CaptureDungeonRoomDocument(room);
  ASSERT_EQ(snapshot.contents.objects.size(), 1);
  EXPECT_EQ(snapshot.contents.objects[0].rom(), nullptr);
  EXPECT_FALSE(snapshot.contents.objects[0].tiles_loaded_);
  EXPECT_TRUE(snapshot.contents.objects[0].preview_object_data_.empty());
  EXPECT_EQ(room.GetTileObjects()[0].rom(), &rom);
}

TEST(DungeonRoomTransferTest,
     FlaggedPotPositionsSurviveJsonAndSelectedTransfer) {
  auto document = Document();
  document.contents.items = {{0x13CC, 0x0A}, {0x2660, 0x0B}, {0xA660, 0x88}};
  const auto json = SerializeDungeonRoomDocument(document);
  ASSERT_TRUE(json.ok()) << json.status();
  const auto parsed = ParseDungeonRoomDocument(*json);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  zelda3::Room target(7, nullptr);
  const auto plan = PlanDungeonRoomTransfer(target, *parsed, {kTransferItems});
  ASSERT_TRUE(plan.ok()) << plan.status();
  ApplyDungeonRoomDocument(target, plan->after);
  ASSERT_EQ(target.GetPotItems().size(), 3);
  for (size_t i = 0; i < document.contents.items.size(); ++i) {
    EXPECT_EQ(target.GetPotItems()[i].position,
              document.contents.items[i].position);
    EXPECT_EQ(target.GetPotItems()[i].item, document.contents.items[i].item);
  }
}

TEST(DungeonRoomTransferTest,
     RejectsNewMissingSpritesetButPreservesLegacyBytes) {
  zelda3::Room target(7, nullptr);
  auto document = Document();
  document.metadata.spriteset = 0x4F;
  ASSERT_TRUE(
      PlanDungeonRoomTransfer(target, document, {kTransferMetadata}).ok());
  for (uint8_t spriteset : {0x50, 0x8F, 0xFD}) {
    document.metadata.spriteset = spriteset;
    const auto json = SerializeDungeonRoomDocument(document);
    ASSERT_TRUE(json.ok()) << json.status();
    const auto parsed = ParseDungeonRoomDocument(*json);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_FALSE(
        PlanDungeonRoomTransfer(target, *parsed, {kTransferMetadata}).ok());
    EXPECT_TRUE(
        PlanDungeonRoomTransfer(target, *parsed, {kTransferItems}).ok());
  }
  target.SetSpriteset(0xFD);
  const auto original = CaptureDungeonRoomDocument(target);
  EXPECT_TRUE(
      PlanDungeonRoomTransfer(target, document, {kTransferMetadata}).ok());
  ApplyDungeonRoomDocument(target, Document());
  ApplyDungeonRoomDocument(target, original);
  EXPECT_EQ(target.spriteset(), 0xFD);
}

TEST(DungeonRoomTransferTest, DefaultPlanPreservesDestinationsAndOverlays) {
  zelda3::Room target(7, nullptr);
  target.SetHolewarp(42);
  target.SetPitsTargetLayer(3);
  target.SetStaircaseRoom(1, 55);
  target.SetStaircasePlane(1, 2);
  target.custom_collision().has_data = true;
  target.custom_collision().tiles[7] = 8;
  target.SetWaterFillTile(9, 10, true);
  const auto before = CaptureDungeonRoomDocument(target);
  const auto source = Document();
  const auto plan = PlanDungeonRoomTransfer(target, source);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_TRUE(plan->changed());
  EXPECT_EQ(plan->after.metadata.holewarp, 42);
  EXPECT_EQ(plan->after.metadata.pit_target_layer, 3);
  EXPECT_EQ(plan->after.metadata.staircase_rooms[1], 55);
  EXPECT_EQ(plan->after.metadata.staircase_planes[1], 2);
  EXPECT_EQ(plan->after.collision.tiles, before.collision.tiles);
  EXPECT_EQ(plan->after.water.tiles, before.water.tiles);
  EXPECT_EQ(plan->after.metadata.palette, 0x47);
  EXPECT_EQ(plan->after.contents.objects[3].block_load_order(), -1);
  EXPECT_EQ(source.contents.objects[3].block_load_order(), 17);
  EXPECT_TRUE(
      SameDungeonRoomDocument(before, CaptureDungeonRoomDocument(target)));
}

TEST(DungeonRoomTransferTest,
     ExplicitAllDomainPlanPublishesAndRestoresExactly) {
  Rom rom;
  zelda3::Room target(7, &rom);
  target.SetTileObjects({Object(0x30)});
  target.SetPitsTargetLayer(3);
  target.ClearSaveDirtyState();
  const auto plan =
      PlanDungeonRoomTransfer(target, Document(), {kTransferAll, true});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_FALSE(target.HasUnsavedChanges());
  ApplyDungeonRoomDocument(target, plan->after);
  EXPECT_TRUE(
      SameDungeonRoomDocument(plan->after, CaptureDungeonRoomDocument(target)));
  EXPECT_EQ(target.GetTileObjects()[0].rom(), &rom);
  EXPECT_EQ(target.WaterFillTileCount(), 1);
  EXPECT_EQ(target.water_fill_sram_bit_mask(), 4);
  EXPECT_TRUE(target.torches_dirty());
  EXPECT_TRUE(target.blocks_dirty());
  EXPECT_TRUE(target.chests_dirty());
  EXPECT_TRUE(target.sprites_dirty());
  EXPECT_TRUE(target.pot_items_dirty());
  EXPECT_TRUE(target.custom_collision_dirty());
  EXPECT_TRUE(target.water_fill_dirty());
  ApplyDungeonRoomDocument(target, plan->before);
  EXPECT_TRUE(SameDungeonRoomDocument(plan->before,
                                      CaptureDungeonRoomDocument(target)));
  EXPECT_EQ(target.WaterFillTileCount(), 0);
}

TEST(DungeonRoomTransferTest, PartialPlanPreservesExcludedLegacyData) {
  zelda3::Room target(7, nullptr);
  target.GetDoors().push_back(zelda3::Room::Door::FromRomBytes(0xFC, 0xFE));
  target.GetChests().push_back(
      {0xDE, false});  // Existing unmatched legacy data.
  const auto before = CaptureDungeonRoomDocument(target);
  const auto plan =
      PlanDungeonRoomTransfer(target, Document(), {kTransferSprites});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->after.contents.doors[0].byte1, 0xFC);
  EXPECT_EQ(plan->after.contents.chests[0].id, 0xDE);
  ApplyDungeonRoomDocument(target, plan->after);
  EXPECT_FALSE(target.object_stream_dirty());
  EXPECT_FALSE(target.chests_dirty());
  EXPECT_TRUE(target.sprites_dirty());
  EXPECT_EQ(target.GetDoors()[0].byte1, before.contents.doors[0].byte1);
}

TEST(DungeonRoomTransferTest, UnchangedDocumentDoesNotDirtyRoom) {
  zelda3::Room target(7, nullptr);
  target.SetTileObjects({Object(0x21)});
  target.ClearSaveDirtyState();
  const auto source = CaptureDungeonRoomDocument(target);
  const auto plan =
      PlanDungeonRoomTransfer(target, source, {kTransferAll, true});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_FALSE(plan->changed());
  ApplyDungeonRoomDocument(target, plan->after);
  EXPECT_FALSE(target.HasUnsavedChanges());
}

TEST(DungeonRoomTransferTest, HistoryPreservesLegacyOverlayBytes) {
  zelda3::Room room(7, nullptr);
  room.SetWaterFillTile(1, 1, true);
  room.water_fill_zone().tiles[65] = 2;
  const auto original = CaptureDungeonRoomDocument(room);
  ApplyDungeonRoomDocument(room, Document());
  ApplyDungeonRoomDocument(room, original);
  EXPECT_EQ(room.water_fill_zone().tiles[65], 2);
  EXPECT_EQ(room.WaterFillTileCount(), 1);
  EXPECT_TRUE(
      SameDungeonRoomDocument(original, CaptureDungeonRoomDocument(room)));
}

TEST(DungeonRoomTransferTest, MetadataSnapshotRestoresPitPlaneIndependently) {
  zelda3::Room room(7, nullptr);
  room.SetPitsTargetLayer(3);
  const auto before = room.CaptureMetadataSnapshot();
  room.SetPitsTargetLayer(0);
  room.ClearSaveDirtyState();
  room.RestoreMetadataSnapshot(before);
  EXPECT_EQ(room.CaptureMetadataSnapshot().pit_target_layer, 3);
  EXPECT_TRUE(room.header_dirty());
  EXPECT_FALSE(room.object_stream_dirty());
}

TEST(DungeonRoomTransferTest, SelectionAndProvenanceAreNotInterchangeState) {
  auto a = Document();
  auto b = a;
  b.source_room_id = 33;
  b.contents.selected_objects = {0, 2};
  b.contents.selected_entities = {{EntityType::Door, 0}};
  EXPECT_TRUE(SameDungeonRoomDocument(a, b));
  const auto encoded = SerializeDungeonRoomDocument(b);
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  const auto decoded = ParseDungeonRoomDocument(*encoded);
  ASSERT_TRUE(decoded.ok()) << decoded.status();
  EXPECT_TRUE(decoded->contents.selected_objects.empty());
  EXPECT_TRUE(decoded->contents.selected_entities.empty());
}

TEST(DungeonRoomTransferTest, RejectsInconsistentDerivedLayerMetadata) {
  auto j = DocumentJson();
  j["metadata"]["layer_merging"]["id"] = 6;
  EXPECT_FALSE(ParseDungeonRoomDocument(j.dump()).ok());
  j = DocumentJson();
  j["metadata"]["is_dark"] = true;
  EXPECT_FALSE(ParseDungeonRoomDocument(j.dump()).ok());
  j = DocumentJson();
  j["metadata"]["layer2_mode"] = 6;
  EXPECT_FALSE(ParseDungeonRoomDocument(j.dump()).ok());
  j = DocumentJson();
  j["metadata"]["layer_merging"]["visible"] = false;
  EXPECT_FALSE(ParseDungeonRoomDocument(j.dump()).ok());
}

TEST(DungeonRoomTransferTest, DarkRoomHiddenModeAndLegacyUndoRemainExact) {
  zelda3::Room room(7, nullptr);
  room.SetLayer2Mode(5);
  room.SetBg2(background2::DarkRoom);
  const auto original = CaptureDungeonRoomDocument(room);
  const auto encoded = SerializeDungeonRoomDocument(original);
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  const auto decoded = ParseDungeonRoomDocument(*encoded);
  ASSERT_TRUE(decoded.ok()) << decoded.status();
  EXPECT_EQ(decoded->metadata.layer2_mode, 5);
  EXPECT_EQ(decoded->metadata.layer_merging, zelda3::LayerMerge08);
  EXPECT_TRUE(SameDungeonRoomDocument(original, *decoded));

  auto legacy = original;
  legacy.metadata.layer_merging = zelda3::LayerMerge06;
  ApplyDungeonRoomDocument(room, legacy);
  EXPECT_TRUE(
      SameDungeonRoomDocument(legacy, CaptureDungeonRoomDocument(room)));
  EXPECT_FALSE(ValidateDungeonRoomDocument(legacy).ok());
  const auto partial =
      PlanDungeonRoomTransfer(room, Document(), {kTransferSprites});
  ASSERT_TRUE(partial.ok()) << partial.status();
  EXPECT_EQ(partial->after.metadata, legacy.metadata);
}

TEST(DungeonRoomTransferTest, RejectsChestMappingAndSharedSlotOrder) {
  auto source = Document();
  source.contents.chests.clear();
  EXPECT_FALSE(ValidateDungeonRoomDocument(source).ok());
  source = Document();
  source.contents.objects.insert(source.contents.objects.begin(),
                                 Object(0xF98));
  EXPECT_FALSE(ValidateDungeonRoomDocument(source).ok());
}

TEST(DungeonRoomTransferTest,
     PreservesResidualChestsWithoutAuthoringAmbiguity) {
  for (const bool has_chest_object : {false, true}) {
    auto source = Document();
    source.contents.objects =
        has_chest_object ? std::vector<zelda3::RoomObject>{Object(0xF99)}
                         : std::vector<zelda3::RoomObject>{};
    source.contents.chests = {{0x24, false}, {0x24, false}};
    const auto encoded = SerializeDungeonRoomDocument(source);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    const auto decoded = ParseDungeonRoomDocument(*encoded);
    ASSERT_TRUE(decoded.ok()) << decoded.status();
    EXPECT_TRUE(SameDungeonRoomDocument(source, *decoded));
    zelda3::Room target(7, nullptr);
    const auto before = CaptureDungeonRoomDocument(target);
    EXPECT_FALSE(
        PlanDungeonRoomTransfer(target, *decoded, {kTransferObjects}).ok());
    const auto unrelated =
        PlanDungeonRoomTransfer(target, *decoded, {kTransferSprites});
    ASSERT_TRUE(unrelated.ok()) << unrelated.status();
    EXPECT_TRUE(
        SameDungeonRoomDocument(before, CaptureDungeonRoomDocument(target)));
  }
}

TEST(DungeonRoomTransferTest, InterchangePreservesOracleSizedObjectLists) {
  for (const size_t count : {463u, 425u}) {
    SCOPED_TRACE(count);
    zelda3::Room room(count == 463 ? 0x33 : 0x75, nullptr);
    room.SetTileObjects(std::vector<zelda3::RoomObject>(count, Object(0x21)));
    room.ClearSaveDirtyState();
    const auto captured = CaptureDungeonRoomDocument(room);
    EXPECT_FALSE(ValidateDungeonRoomDocument(captured).ok());
    const auto json = SerializeDungeonRoomDocument(captured);
    ASSERT_TRUE(json.ok()) << json.status();
    EXPECT_LE(json->size(), kMaxDungeonRoomDocumentBytes);
    const auto parsed = ParseDungeonRoomDocument(*json);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_EQ(parsed->contents.objects.size(), count);
    EXPECT_TRUE(SameDungeonRoomDocument(captured, *parsed));
    EXPECT_FALSE(room.HasUnsavedChanges());
  }
}

TEST(DungeonRoomTransferTest, InterchangePreservesOracleSizedChestRecords) {
  for (const size_t count : {21u, 23u}) {
    SCOPED_TRACE(count);
    zelda3::Room room(count == 21 ? 0x123 : 0x124, nullptr);
    for (size_t i = 0; i < count; ++i) {
      room.GetChests().push_back({static_cast<uint8_t>(i + 0x80), i % 2 != 0});
    }
    const auto captured = CaptureDungeonRoomDocument(room);
    EXPECT_FALSE(ValidateDungeonRoomDocument(captured).ok());
    const auto json = SerializeDungeonRoomDocument(captured);
    ASSERT_TRUE(json.ok()) << json.status();
    const auto parsed = ParseDungeonRoomDocument(*json);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_EQ(parsed->contents.chests.size(), count);
    EXPECT_TRUE(SameDungeonRoomDocument(captured, *parsed));
  }
}

TEST(DungeonRoomTransferTest, OversizedObjectReplacementAllowsOnlyNoGrowth) {
  zelda3::Room target(7, nullptr);
  target.SetTileObjects(std::vector<zelda3::RoomObject>(463, Object(0x21)));
  target.ClearSaveDirtyState();
  const auto before = CaptureDungeonRoomDocument(target);
  auto source = before;

  const auto unchanged =
      PlanDungeonRoomTransfer(target, source, {kTransferObjects});
  ASSERT_TRUE(unchanged.ok()) << unchanged.status();
  EXPECT_FALSE(unchanged->changed());
  source.contents.objects[0].x_ = 12;
  const auto same_count =
      PlanDungeonRoomTransfer(target, source, {kTransferObjects});
  ASSERT_TRUE(same_count.ok()) << same_count.status();
  EXPECT_TRUE(same_count->changed());
  EXPECT_EQ(same_count->after.contents.objects.size(), 463u);
  source.contents.objects.resize(425, Object(0x21));
  const auto smaller =
      PlanDungeonRoomTransfer(target, source, {kTransferObjects});
  ASSERT_TRUE(smaller.ok()) << smaller.status();
  EXPECT_EQ(smaller->after.contents.objects.size(), 425u);

  source.contents.objects.resize(464, Object(0x21));
  EXPECT_EQ(PlanDungeonRoomTransfer(target, source, {kTransferObjects})
                .status()
                .code(),
            absl::StatusCode::kResourceExhausted);
  zelda3::Room ordinary_target(8, nullptr);
  source.contents.objects.resize(425, Object(0x21));
  EXPECT_EQ(PlanDungeonRoomTransfer(ordinary_target, source, {kTransferObjects})
                .status()
                .code(),
            absl::StatusCode::kResourceExhausted);
  EXPECT_TRUE(
      SameDungeonRoomDocument(before, CaptureDungeonRoomDocument(target)));
  EXPECT_FALSE(target.HasUnsavedChanges());
}

TEST(DungeonRoomTransferTest, OversizedLegacyDataDoesNotBlockUnrelatedDomains) {
  zelda3::Room target(7, nullptr);
  auto legacy = Document();
  legacy.contents.objects.assign(463, Object(0x21));
  legacy.contents.chests.assign(23, {0x24, false});
  ApplyDungeonRoomDocument(target, legacy);
  target.ClearSaveDirtyState();
  target.ClearCustomCollisionDirty();
  target.ClearWaterFillDirty();
  const auto before = CaptureDungeonRoomDocument(target);
  auto source = legacy;
  source.contents.objects.resize(425, Object(0x21));
  source.contents.chests.resize(21);
  source.contents.items = {{0x2660, 0x88}};
  const auto plan = PlanDungeonRoomTransfer(target, source, {kTransferItems});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->after.contents.objects.size(), 463u);
  EXPECT_EQ(plan->after.contents.chests.size(), 23u);
  ApplyDungeonRoomDocument(target, plan->after);
  EXPECT_EQ(target.GetPotItems().front().item, 0x88);
  EXPECT_FALSE(target.object_stream_dirty());
  EXPECT_FALSE(target.chests_dirty());
  ApplyDungeonRoomDocument(target, before);
  EXPECT_TRUE(
      SameDungeonRoomDocument(before, CaptureDungeonRoomDocument(target)));
}

TEST(DungeonRoomTransferTest,
     ExactLegacyObjectDomainNoOpPreservesNormalizedBlockIdentity) {
  for (const size_t count : {21u, 23u}) {
    SCOPED_TRACE(count);
    zelda3::Room target(7, nullptr);
    auto legacy = Document();
    legacy.contents.chests.assign(count, {0x24, false});
    ApplyDungeonRoomDocument(target, legacy);
    target.ClearSaveDirtyState();
    target.ClearCustomCollisionDirty();
    target.ClearWaterFillDirty();
    const auto before = CaptureDungeonRoomDocument(target);
    const auto json = SerializeDungeonRoomDocument(before);
    ASSERT_TRUE(json.ok()) << json.status();
    const auto parsed = ParseDungeonRoomDocument(*json);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    ASSERT_EQ(parsed->contents.objects[3].block_load_order(), -1);
    const auto plan =
        PlanDungeonRoomTransfer(target, *parsed, {kTransferObjects});
    ASSERT_TRUE(plan.ok()) << plan.status();
    EXPECT_FALSE(plan->changed());
    EXPECT_EQ(plan->after.contents.objects[3].block_load_order(), 17);
    ApplyDungeonRoomDocument(target, plan->after);
    EXPECT_FALSE(target.HasUnsavedChanges());
    EXPECT_TRUE(
        SameDungeonRoomDocument(before, CaptureDungeonRoomDocument(target)));

    auto changed = *parsed;
    changed.contents.objects[1].x_ = 12;
    EXPECT_FALSE(
        PlanDungeonRoomTransfer(target, changed, {kTransferObjects}).ok());
    changed = *parsed;
    changed.contents.chests[0].id = 0x25;
    EXPECT_FALSE(
        PlanDungeonRoomTransfer(target, changed, {kTransferObjects}).ok());
    changed.contents.chests.resize(count - 1);
    EXPECT_FALSE(
        PlanDungeonRoomTransfer(target, changed, {kTransferObjects}).ok());
  }
}

TEST(DungeonRoomTransferTest,
     LegacyInterchangeCannotAuthorizeNewOverCapacityChestMappings) {
  zelda3::Room target(7, nullptr);
  for (const size_t count : {7u, 21u, 23u}) {
    SCOPED_TRACE(count);
    auto source = Document();
    source.contents.objects.assign(count, Object(0xF99));
    source.contents.chests.assign(count, {0x24, false});
    const auto json = SerializeDungeonRoomDocument(source);
    ASSERT_TRUE(json.ok()) << json.status();
    const auto parsed = ParseDungeonRoomDocument(*json);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_FALSE(
        PlanDungeonRoomTransfer(target, *parsed, {kTransferObjects}).ok());
  }
  auto source = Document();
  source.contents.objects.assign(6, Object(0xF99));
  source.contents.chests.assign(6, {0x24, false});
  ASSERT_TRUE(PlanDungeonRoomTransfer(target, source, {kTransferObjects}).ok());
  source.contents.objects.push_back(Object(0xF98));
  EXPECT_FALSE(
      PlanDungeonRoomTransfer(target, source, {kTransferObjects}).ok());
  EXPECT_FALSE(target.HasUnsavedChanges());
}

TEST(DungeonRoomTransferTest, InterchangeRetainsIndependentResourceBounds) {
  auto document = Document();
  document.contents.chests.assign(kMaxDungeonRoomDocumentChestRecords,
                                  {0x24, false});
  ASSERT_TRUE(SerializeDungeonRoomDocument(document).ok());
  document.contents.chests.push_back({0x24, false});
  EXPECT_FALSE(SerializeDungeonRoomDocument(document).ok());
  auto json = DocumentJson();
  const auto chest = json["chests"][0];
  json["chests"] = Json::array();
  for (size_t i = 0; i <= kMaxDungeonRoomDocumentChestRecords; ++i)
    json["chests"].push_back(chest);
  EXPECT_FALSE(ParseDungeonRoomDocument(json.dump()).ok());

  document = Document();
  document.contents.objects.assign(kMaxDungeonRoomDocumentObjects,
                                   Object(0x21));
  EXPECT_TRUE(ValidateDungeonRoomDocumentForInterchange(document).ok());
  document.contents.objects.push_back(Object(0x21));
  EXPECT_FALSE(ValidateDungeonRoomDocumentForInterchange(document).ok());
  EXPECT_FALSE(SerializeDungeonRoomDocument(document).ok());
  json = DocumentJson();
  const auto object = json["objects"][0];
  json["objects"] = Json::array();
  for (size_t i = 0; i <= kMaxDungeonRoomDocumentObjects; ++i)
    json["objects"].push_back(object);
  const auto compact = json.dump();
  ASSERT_LT(compact.size(), kMaxDungeonRoomDocumentBytes);
  EXPECT_FALSE(ParseDungeonRoomDocument(compact).ok());
  EXPECT_EQ(ParseDungeonRoomDocument(
                std::string(kMaxDungeonRoomDocumentBytes + 1, ' '))
                .status()
                .code(),
            absl::StatusCode::kResourceExhausted);
}

TEST(DungeonRoomTransferTest, RejectsCapacityWithoutChangingTarget) {
  zelda3::Room target(7, nullptr);
  const auto before = CaptureDungeonRoomDocument(target);
  auto source = Document();
  source.contents.doors.resize(zelda3::kMaxDoors + 1,
                               source.contents.doors.front());
  const auto plan = PlanDungeonRoomTransfer(target, source);
  EXPECT_FALSE(plan.ok());
  EXPECT_TRUE(
      SameDungeonRoomDocument(before, CaptureDungeonRoomDocument(target)));
  EXPECT_FALSE(target.HasUnsavedChanges());
}

TEST(DungeonRoomTransferTest, RejectsUnknownDomains) {
  zelda3::Room target(7, nullptr);
  EXPECT_FALSE(PlanDungeonRoomTransfer(target, Document(), {0x8000}).ok());
}

TEST(DungeonRoomTransferTest, RejectsNoncanonicalSpecialObjectIdentity) {
  auto source = Document();
  source.contents.objects[2].id_ = 0x21;
  EXPECT_FALSE(ValidateDungeonRoomDocument(source).ok());
  source = Document();
  source.contents.objects[2].x_ = 63;
  EXPECT_FALSE(ValidateDungeonRoomDocument(source).ok());
}

class DungeonRoomDocumentInvalidTest : public ::testing::TestWithParam<int> {};

TEST_P(DungeonRoomDocumentInvalidTest, RejectsMalformedFieldWithoutNarrowing) {
  auto j = DocumentJson();
  switch (GetParam()) {
    case 0:
      j["version"] = 2;
      break;
    case 1:
      j["format"] = "other.room";
      break;
    case 2:
      j["objects"][0]["x"] = -1;
      break;
    case 3:
      j["objects"][0]["x"] = 256;
      break;
    case 4:
      j["objects"][0]["x"] = 2.0;
      break;
    case 5:
      j["objects"][0]["x"] = true;
      break;
    case 6:
      j["objects"][0]["x"] = "8";
      break;
    case 7:
      j["objects"][0]["x"] = std::numeric_limits<uint64_t>::max();
      break;
    case 8:
      j["objects"][0]["id"] = 0xF8;
      break;
    case 9:
      j["objects"][0]["size"] = 255;
      break;
    case 10:
      j["objects"][0]["unknown"] = 0;
      break;
    case 11:
      j.erase("water");
      break;
    case 12:
      j["unknown"] = 0;
      break;
    case 13:
      j["chests"][0]["big"] = 0;
      break;
    case 14:
      j["doors"][0]["position"] = 16;
      break;
    case 15:
      j["doors"][0]["byte1"] = 0xFF;
      break;
    case 16:
      j["sprites"][0]["key_drop"] = 3;
      break;
    case 17:
      j["sprites"][0]["y"] = 31;
      j["sprites"][0]["subtype"] = 24;
      break;
    case 18:
      j["pot_items"][0]["position"] = 0xFFFF;
      break;
    case 19:
      j["metadata"]["pit_target_layer"] = 4;
      break;
    case 20:
      j["metadata"]["staircase_planes"] = Json::array({0, 1, 2});
      break;
    case 21:
      j["metadata"]["floor1"] = 16;
      break;
    case 22:
      j["collision"]["tiles"].push_back(0);
      break;
    case 23:
      j["water"]["tiles"][0] = 2;
      break;
    case 24:
      j["water"]["sram_bit_mask"] = 3;
      break;
    case 25:
      j["collision"]["has_data"] = false;
      break;
    case 26:
      j["water"]["has_data"] = false;
      break;
    case 27:
      j["chests"][0]["id"] = 256;
      break;
    case 28:
      j["source_room_id"] = zelda3::kMaxExpandedDungeonRooms;
      break;
    case 29:
      j["objects"][2]["options"] = 12;
      break;
    case 30:
      j["objects"][2]["torch_reserved_bit"] = 2;
      break;
    case 31:
      j["sprites"] = Json::object();
      break;
  }
  EXPECT_FALSE(ParseDungeonRoomDocument(j.dump()).ok());
}

INSTANTIATE_TEST_SUITE_P(StrictSchema, DungeonRoomDocumentInvalidTest,
                         ::testing::Range(0, 32));

TEST(DungeonRoomTransferTest, RejectsDuplicateKeysAndLegacyTemplate) {
  auto encoded = SerializeDungeonRoomDocument(Document());
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  encoded->insert(1, "\"version\":1,");
  EXPECT_FALSE(ParseDungeonRoomDocument(*encoded).ok());
  EXPECT_FALSE(ParseDungeonRoomDocument(R"({"version":1,"objects":[]})").ok());
  EXPECT_FALSE(ParseDungeonRoomDocument("{").ok());
}

TEST(DungeonRoomTransferTest, RejectsOversizedAndDeeplyNestedDocuments) {
  EXPECT_FALSE(ParseDungeonRoomDocument(
                   std::string(kMaxDungeonRoomDocumentBytes + 1, ' '))
                   .ok());
  EXPECT_FALSE(ParseDungeonRoomDocument(std::string(40, '[') + "0" +
                                        std::string(40, ']'))
                   .ok());
}

}  // namespace
}  // namespace yaze::editor
