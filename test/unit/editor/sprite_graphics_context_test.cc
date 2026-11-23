#include "app/editor/sprite/sprite_graphics_context.h"
#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_drawer.h"

#include "app/editor/sprite/zsprite.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/resource/arena.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

constexpr char kTwoActors[] = R"({
  "schema":"yaze.actor_proposal.v1","id":"keeper","name":"Keeper",
  "domain":"dungeon","target":287,"sprite_id":232,"instance":1,
  "expected":[[5,21,0,0,0],[6,21,0,0,0]],"destination":[7,21],
  "frame":{"asset":"keeper","page":0,"label":"Standing","width":1,"tiles":[0]},
  "pixels":[[2,3,1,2]]
})";

TEST(ActorReviewTest, ReofferKeepsManualMoveAndOriginalInstance) {
  auto actor = core::ParseActorProposal(kTwoActors);
  ASSERT_TRUE(actor.ok()) << actor.status();
  ActorReview review;
  ASSERT_TRUE(review.Offer(*actor).ok());
  ASSERT_TRUE(review.SetDestination({8, 21}).ok());
  actor->destination = {{9, 21}};
  ASSERT_TRUE(review.Offer(*actor).ok());
  EXPECT_EQ(review.Selected()->destination->at(0), 8);
  auto swapped = actor->expected;
  std::swap(swapped[0], swapped[1]);
  EXPECT_FALSE(core::CheckActorPlacement(*actor, swapped).ok());
  actor->instance = 0;
  EXPECT_FALSE(review.Offer(*actor).ok());
  EXPECT_EQ(review.Selected()->offered.instance, 1);
}
TEST(ActorReviewTest, WithdrawingPixelsCannotChangeTheirOriginalBinding) {
  auto actor = core::ParseActorProposal(kTwoActors);
  ASSERT_TRUE(actor.ok());
  ActorReview review;
  ASSERT_TRUE(review.Offer(*actor).ok());
  auto withdrawn = *actor;
  withdrawn.frame.reset();
  withdrawn.pixels.clear();
  ASSERT_TRUE(review.Offer(withdrawn).ok());
  actor->pixels[0].before = 4;
  EXPECT_FALSE(review.Offer(*actor).ok());
  actor->pixels[0].before = 1;
  actor->frame->page = 1;
  EXPECT_FALSE(review.Offer(*actor).ok());
}
TEST(ActorReviewTest, FrameUsesPaletteAndPreservesForegroundOverBackpack) {
  auto actor = core::ParseActorProposal(kTwoActors);
  ASSERT_TRUE(actor.ok());
  auto frame = *actor->frame;
  frame.underlay = {1};
  GraphicsScratchAsset art;
  art.palette[3] = 0x001F;
  art.pixels[0] = 3;
  art.pixels[8] = 2;
  art.pixels[9] = 2;
  auto image = RenderActorFrame(frame, art, {{0, 0, 3, 4}});
  ASSERT_EQ(image.pixels.size(), 64u);
  EXPECT_EQ(image.pixels[0], 4);
  EXPECT_EQ(image.pixels[1], 2);
  EXPECT_EQ(image.colors[3].r, 255);
  EXPECT_EQ(art.pixels[0], 3);
}

TEST(ActorReviewTest, NativeFramesGuardPaletteAndSubtileBounds) {
  auto packet = nlohmann::json::parse(kTwoActors);
  auto& frame = packet["frame"];
  frame.erase("asset");
  frame.erase("page");
  frame["native"] = {{"slot", 4}, {"sheet", 131}, {"palette", 2}};
  ASSERT_TRUE(core::ParseActorProposal(packet.dump()).ok());
  packet["pixels"][0][3] = 8;
  EXPECT_FALSE(core::ParseActorProposal(packet.dump()).ok());
  packet["pixels"][0] = {24, 0, 1, 3};
  EXPECT_FALSE(core::ParseActorProposal(packet.dump()).ok());
}
TEST(ActorReviewTest, InsertAndRemoveKeepDistinctPlacementGuards) {
  auto packet = nlohmann::json::parse(kTwoActors);
  packet.erase("pixels");
  packet.erase("frame");
  packet["instance"] = -1;
  packet["properties"] = {{"subtype", 5}, {"layer", 1}, {"key_drop", 2}};
  auto add = core::ParseActorProposal(packet.dump());
  ASSERT_TRUE(add.ok()) << add.status();
  EXPECT_EQ(add->insertion_properties, (std::array<int, 3>{5, 1, 2}));
  packet["destination"] = nullptr;
  EXPECT_FALSE(core::ParseActorProposal(packet.dump()).ok());
  packet["instance"] = 1;
  packet.erase("properties");
  auto remove = core::ParseActorProposal(packet.dump());
  ASSERT_TRUE(remove.ok()) << remove.status();
  EXPECT_TRUE(core::CheckActorPlacement(*remove, remove->expected).ok());
}
gfx::PaletteGroup TestPalettes() {
  gfx::PaletteGroup group;
  for (int row = 0; row < 8; ++row) {
    gfx::SnesPalette palette;
    for (int color = 0; color < 16; ++color) {
      palette.AddColor(gfx::SnesColor(row * 16 + color, 0, 0));
    }
    group.AddPalette(palette);
  }
  return group;
}

TEST(SpriteGraphicsContextTest, SelectedOamUsesMappedSlotAndExactPalette) {
  zelda3::GameData data;
  data.graphics_buffer.assign(223 * 4096, 0);
  std::array<uint8_t, 8> slots{0x73, 0x74, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86};
  zsprite::Frame frame;
  frame.Tiles.emplace_back(128, 112, false, false, 0x100, 1, false, 3);
  frame.Tiles.emplace_back(128, 112, false, false, 0x13F, 5, true, 3);
  auto result = sprite_graphics_context::Make(frame, 7, 1, slots,
                                              TestPalettes(), &data, "Pose");
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->targets.size(), 4);
  EXPECT_EQ(result->owner, &data);
  EXPECT_EQ(result->targets[0].sheet_id, 0x83);
  EXPECT_EQ(result->targets[0].tile_index, 63);
  EXPECT_EQ(result->targets[1].sheet_id, 0x84);
  EXPECT_EQ(result->targets[1].tile_index, 0);
  EXPECT_EQ(result->targets[2].sheet_id, 0x84);
  EXPECT_EQ(result->targets[2].tile_index, 15);
  EXPECT_EQ(result->targets[0].palette[1].rgb().x, 81);
  EXPECT_NE(result->label.find("frame 7 / OAM 1"), std::string::npos);
}

TEST(SpriteGraphicsContextTest, RejectsOutOfBoundsAndUnmappedSources) {
  zelda3::GameData data;
  data.graphics_buffer.assign(223 * 4096, 0);
  std::array<uint8_t, 8> slots{0x73, 0x74, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86};
  zsprite::Frame frame;
  frame.Tiles.emplace_back(128, 112, false, false, 0x1FF, 0, true, 3);
  EXPECT_FALSE(sprite_graphics_context::Make(frame, 0, 0, slots, TestPalettes(),
                                             &data, "Pose")
                   .ok());
  frame.Tiles[0].id = 0x100;
  slots[4] = 218;  // 2bpp storage cannot be edited in a 3bpp context.
  EXPECT_FALSE(sprite_graphics_context::Make(frame, 0, 0, slots, TestPalettes(),
                                             &data, "Pose")
                   .ok());
  slots[4] = 0x83;
  EXPECT_FALSE(sprite_graphics_context::Make(frame, 0, 1, slots, TestPalettes(),
                                             &data, "Pose")
                   .ok());
}

TEST(SpriteGraphicsContextTest, CapturedFrameRendersLiveOwningSessionPixels) {
  zelda3::GameData first;
  zelda3::GameData other;
  first.graphics_buffer.assign(223 * 4096, 0);
  other.graphics_buffer.assign(223 * 4096, 0);
  std::array<uint8_t, 8> slots{0x73, 0x74, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86};
  zsprite::Frame frame;
  frame.Tiles.emplace_back(128, 112, false, false, 0x100, 2, false, 3);
  const size_t pixel = 128 * 256 + 128;
  first.graphics_buffer[0x83 * 4096] = 3;
  other.graphics_buffer[0x83 * 4096] = 6;
  auto first_image = sprite_graphics_context::RenderCapturedFrame(
      frame, slots, TestPalettes(), &first);
  auto other_image = sprite_graphics_context::RenderCapturedFrame(
      frame, slots, TestPalettes(), &other);
  ASSERT_TRUE(first_image.ok()) << first_image.status();
  ASSERT_TRUE(other_image.ok()) << other_image.status();
  EXPECT_EQ(first_image->pixels[pixel], 35);
  EXPECT_EQ(other_image->pixels[pixel], 38);
  first.graphics_buffer[0x83 * 4096] = 5;
  auto edited = sprite_graphics_context::RenderCapturedFrame(
      frame, slots, TestPalettes(), &first);
  ASSERT_TRUE(edited.ok()) << edited.status();
  EXPECT_EQ(edited->pixels[pixel], 37);
  EXPECT_EQ(other_image->pixels[pixel], 38);
}

TEST(SpriteGraphicsContextTest, UncommittedStrokeAndSelectedFrameStayIsolated) {
  zelda3::GameData data;
  data.graphics_buffer.assign(223 * 4096, 0);
  std::array<uint8_t, 8> slots{0x73, 0x74, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86};
  zsprite::Frame first_frame;
  first_frame.Tiles.emplace_back(128, 112, false, false, 0x100, 1, false, 3);
  zsprite::Frame second_frame;
  second_frame.Tiles.emplace_back(128, 112, false, false, 0x101, 3, false, 3);
  zelda3::GraphicsSheetStore::Edit stroke(data.sheet_store, 0x83);
  ASSERT_TRUE(stroke.ok());
  ASSERT_TRUE(stroke.Set(0, 0, 2));
  ASSERT_TRUE(stroke.Set(8, 0, 6));
  const size_t pixel = 128 * 256 + 128;
  auto first = sprite_graphics_context::RenderCapturedFrame(
      first_frame, slots, TestPalettes(), &data);
  auto second = sprite_graphics_context::RenderCapturedFrame(
      second_frame, slots, TestPalettes(), &data);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(first->pixels[pixel], 18);
  EXPECT_EQ(second->pixels[pixel], 54);
  EXPECT_EQ(data.sheet_store.Revision(0x83), 0);
  auto selected = sprite_graphics_context::Make(second_frame, 1, 0, slots,
                                                TestPalettes(), &data, "Walk");
  ASSERT_TRUE(selected.ok()) << selected.status();
  EXPECT_NE(selected->label.find("frame 1"), std::string::npos);
  EXPECT_EQ(selected->targets[0].tile_index, 1);
  EXPECT_EQ(selected->targets[0].palette[6].rgb().x, 54);
}

TEST(
    SpriteGraphicsContextTest,
    RenderFrameBufferBoundsLargeTileOnExactEightSlotSpanAndRejectsNegativeFrame) {
  std::vector<uint8_t> exact_eight_slots(8 * 4096, 0);
  // Tile 0x1FF is the last 8x8 tile inside the 8-slot (0x8000-byte) span.
  // A 16x16 OAM entry at 0x1FF expands to 0x1FF, 0x200, 0x20F, 0x210;
  // subtiles >= 512 must clip cleanly without reading past the span.
  exact_eight_slots[0x7000 + 3 * 1024 + 15 * 8] = 4;
  zsprite::Frame frame;
  frame.Tiles.emplace_back(128, 112, false, false, 0x1FF, 2, true, 3);
  auto image = sprite_graphics_context::RenderFrameBuffer(
      frame, exact_eight_slots, TestPalettes());
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->pixels[128 * 256 + 128], 2 * 16 + 4);
  EXPECT_EQ(image->pixels[128 * 256 + 136], 0);
  EXPECT_EQ(image->pixels[136 * 256 + 128], 0);

  zelda3::GameData data;
  data.graphics_buffer.assign(223 * 4096, 0);
  std::array<uint8_t, 8> slots{0x73, 0x74, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86};
  EXPECT_FALSE(sprite_graphics_context::Make(frame, -1, 0, slots,
                                             TestPalettes(), &data, "Pose")
                   .ok());
}

TEST(SpriteGraphicsContextTest,
     SpriteDrawerHonorsExplicitBufferSizeAndMasksFourBitPixels) {
  std::vector<uint8_t> scratch(4096, 0);
  scratch[0] =
      0x13;  // Low nibble 3; high bit must not bleed into next palette.
  scratch[1] = 0x10;  // Low nibble 0 is transparent.
  SpriteDrawer drawer(scratch.data(), scratch.size());
  gfx::Bitmap bmp;
  bmp.Create(16, 16, 8, std::vector<uint8_t>(256, 0));
  zsprite::Frame frame;
  frame.Tiles.emplace_back(128, 112, false, false, 0, 1, false, 3);
  frame.Tiles.emplace_back(136, 112, false, false, 64, 1, false, 3);  // >= 64
  drawer.DrawFrame(bmp, frame, 0, 0);
  EXPECT_EQ(bmp.data()[0], 1 * 16 + 3);
  EXPECT_EQ(bmp.data()[1], 0);
  EXPECT_EQ(bmp.data()[8], 0);
  gfx::Arena::Get().RetireBitmap(bmp);
}

TEST(ActorCanvasPreviewTest,
     GuardsOversizedFramesInvalidEditsAndNullDrawInputs) {
  GraphicsScratchAsset art;
  art.pixels[0] = 2;
  art.palette[2] = 0x001F;

  core::ActorFrame wide;
  wide.width = 17;  // Exceeds 16-tile (128px) scratch/OAM width.
  wide.tiles.assign(17, 0);
  EXPECT_TRUE(RenderActorFrame(wide, art, {}).empty());

  core::ActorFrame frame;
  frame.width = 1;
  frame.tiles = {0};
  frame.underlay = {64,
                    0};  // Tile 64 is OOB for 4096-byte sheet; extra ignored.
  auto rendered = RenderActorFrame(
      frame, art, {{-1, 0, 0, 5}, {0, 32, 0, 5}, {0, 0, 2, 16}, {0, 0, 2, 4}});
  ASSERT_EQ(rendered.pixels.size(), 64u);
  EXPECT_EQ(rendered.pixels[0], 4);
  EXPECT_EQ(rendered.pixels[1], 0);

  auto* prev_ctx = ImGui::GetCurrentContext();
  auto* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(400, 400);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  ActorCanvasPreview preview;
  preview.frame = -1;
  ImGui::NewFrame();
  ImGui::Begin("ActorCanvasPreviewHost");
  EXPECT_FALSE(preview.Visible());
  preview.frame = ImGui::GetFrameCount();
  EXPECT_TRUE(preview.Visible());

  ImDrawList* draw = ImGui::GetWindowDrawList();
  // Safe no-ops on null drawlist, bad scale, or short pixel buffer.
  preview.Draw(nullptr, ImVec2(0, 0), 1.0f);
  preview.DrawPixels(nullptr, 0.0f, 0.0f, 1.0f);
  preview.art.width = 8;
  preview.art.height = 8;
  preview.art.pixels = {1, 2};  // Too short for 8x8.
  const int vtx_before = draw->VtxBuffer.Size;
  preview.DrawPixels(draw, 0.0f, 0.0f, 1.0f);
  EXPECT_EQ(draw->VtxBuffer.Size, vtx_before);

  // Valid opaque index-0 pixels draw when index0_transparent is false.
  preview.art.pixels.assign(64, 0);
  preview.art.index0_transparent = false;
  preview.art.colors[0] = {255, 0, 0, 255};
  preview.position = ImVec2(10, 10);
  preview.Draw(draw, ImVec2(0, 0), 1.0f);
  EXPECT_GT(draw->VtxBuffer.Size, vtx_before);

  ImGui::End();
  ImGui::Render();
  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev_ctx);
}

}  // namespace
}  // namespace yaze::editor
