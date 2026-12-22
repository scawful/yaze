#include "app/gfx/resource/arena.h"

#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "framework/mock_renderer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace yaze::gfx {
namespace {

using ::testing::NiceMock;

size_t ActiveSurfaceCount(const Arena& arena) {
  return arena.GetSurfaceCount() - arena.GetPooledSurfaceCount();
}

TEST(ArenaRetirementTest,
     DetachesSurfaceCancelsCommandsAndDefersOpaqueHandleDestruction) {
  Arena& arena = Arena::Get();
  arena.ClearTextureQueue();
  const size_t active_surfaces_before = ActiveSurfaceCount(arena);

  Bitmap retiring_bitmap(8, 8, 8, std::vector<uint8_t>(64, 1));
  Bitmap surviving_bitmap(8, 8, 8, std::vector<uint8_t>(64, 2));
  ASSERT_EQ(ActiveSurfaceCount(arena), active_surfaces_before + 2);
  int texture_storage = 0;
  const TextureHandle texture = &texture_storage;
  retiring_bitmap.set_texture(texture);

  arena.QueueTextureCommand(Arena::TextureCommandType::CREATE,
                            &retiring_bitmap);
  arena.QueueTextureCommand(Arena::TextureCommandType::UPDATE,
                            &retiring_bitmap);
  arena.QueueTextureCommand(Arena::TextureCommandType::DESTROY,
                            &retiring_bitmap);
  arena.QueueTextureCommand(Arena::TextureCommandType::UPDATE,
                            &surviving_bitmap);
  ASSERT_EQ(arena.texture_command_queue_size(), 4u);

  arena.RetireBitmap(retiring_bitmap);

  EXPECT_EQ(retiring_bitmap.surface(), nullptr);
  EXPECT_EQ(retiring_bitmap.texture(), nullptr);
  EXPECT_FALSE(retiring_bitmap.is_active());
  EXPECT_EQ(ActiveSurfaceCount(arena), active_surfaces_before + 1);
  EXPECT_EQ(arena.texture_command_queue_size(), 1u)
      << "Only commands for the retired Bitmap address should be removed";
  EXPECT_EQ(arena.retired_texture_handle_count(), 1u);

  arena.RetireBitmap(retiring_bitmap);
  EXPECT_EQ(ActiveSurfaceCount(arena), active_surfaces_before + 1);
  EXPECT_EQ(arena.texture_command_queue_size(), 1u);
  EXPECT_EQ(arena.retired_texture_handle_count(), 1u)
      << "Retiring the same detached Bitmap twice must be a no-op";

  NiceMock<test::MockRenderer> renderer;
  EXPECT_CALL(renderer, DestroyTexture(texture)).Times(1);
  EXPECT_EQ(arena.DrainRetiredBitmaps(&renderer), 1u);
  EXPECT_EQ(arena.retired_texture_handle_count(), 0u);

  arena.RetireBitmap(surviving_bitmap);
  EXPECT_EQ(arena.texture_command_queue_size(), 0u);
  EXPECT_EQ(ActiveSurfaceCount(arena), active_surfaces_before);
}

TEST(ArenaRetirementTest, ADestroyedBitmapLeavesTheTextureQueue) {
  Arena& arena = Arena::Get();
  arena.ClearTextureQueue();
  Bitmap kept(8, 8, 8, std::vector<uint8_t>(64, 2));
  {
    Bitmap closed(8, 8, 8, std::vector<uint8_t>(64, 1));
    arena.QueueTextureCommand(Arena::TextureCommandType::CREATE, &closed);
    arena.QueueTextureCommand(Arena::TextureCommandType::UPDATE, &kept);
    const Bitmap copy = closed;
    ASSERT_EQ(arena.texture_command_queue_size(), 2u);
  }
  EXPECT_EQ(arena.texture_command_queue_size(), 1u);
  EXPECT_TRUE(
      arena.HasPendingTextureCommand(Arena::TextureCommandType::UPDATE, &kept));
  arena.ClearTextureQueue();
}

TEST(ArenaRetirementTest, FailedHandleDestroyRemainsQueuedForRetry) {
  Arena& arena = Arena::Get();
  arena.ClearTextureQueue();

  Bitmap bitmap(8, 8, 8, std::vector<uint8_t>(64, 1));
  int texture_storage = 0;
  const TextureHandle texture = &texture_storage;
  bitmap.set_texture(texture);
  arena.RetireBitmap(bitmap);

  NiceMock<test::MockRenderer> renderer;
  EXPECT_CALL(renderer, DestroyTexture(texture))
      .WillOnce(::testing::Throw(std::runtime_error("destroy failed")))
      .WillOnce(::testing::Return());

  EXPECT_EQ(arena.DrainRetiredBitmaps(&renderer), 0u);
  EXPECT_EQ(arena.retired_texture_handle_count(), 1u);
  EXPECT_EQ(arena.DrainRetiredBitmaps(&renderer), 1u);
  EXPECT_EQ(arena.retired_texture_handle_count(), 0u);
}

// A closed editor destroys bitmaps whose commands were never processed. The
// next queue pass used to read those freed addresses.
TEST(ArenaRetirementTest, DestroyedBitmapWithdrawsItsQueuedCommands) {
  Arena& arena = Arena::Get();
  arena.ClearTextureQueue();

  Bitmap surviving_bitmap(8, 8, 8, std::vector<uint8_t>(64, 2));
  arena.QueueTextureCommand(Arena::TextureCommandType::CREATE,
                            &surviving_bitmap);
  {
    Bitmap closed_bitmap(8, 8, 8, std::vector<uint8_t>(64, 1));
    arena.QueueTextureCommand(Arena::TextureCommandType::CREATE,
                              &closed_bitmap);
    arena.QueueTextureCommand(Arena::TextureCommandType::UPDATE,
                              &closed_bitmap);
    ASSERT_EQ(arena.texture_command_queue_size(), 3u);
  }
  EXPECT_EQ(arena.texture_command_queue_size(), 1u);
  EXPECT_TRUE(arena.HasPendingTextureCommand(Arena::TextureCommandType::CREATE,
                                             &surviving_bitmap));

  arena.RetireBitmap(surviving_bitmap);
}

TEST(ArenaRetirementTest, MovedBitmapsWithdrawCommandsForBothAddresses) {
  Arena& arena = Arena::Get();
  arena.ClearTextureQueue();
  {
    auto source =
        std::make_unique<Bitmap>(8, 8, 8, std::vector<uint8_t>(64, 1));
    auto target =
        std::make_unique<Bitmap>(8, 8, 8, std::vector<uint8_t>(64, 2));
    arena.QueueTextureCommand(Arena::TextureCommandType::CREATE, source.get());
    arena.QueueTextureCommand(Arena::TextureCommandType::CREATE, target.get());
    *target = std::move(*source);

    source.reset();
    EXPECT_EQ(arena.texture_command_queue_size(), 1u);
    target.reset();
    EXPECT_EQ(arena.texture_command_queue_size(), 0u);
  }
}

TEST(ArenaRetirementTest, DestroyedBitmapKeepsItsPendingTextureDestroy) {
  Arena& arena = Arena::Get();
  arena.ClearTextureQueue();
  ASSERT_EQ(arena.retired_texture_handle_count(), 0u);

  int texture_storage = 0;
  const TextureHandle texture = &texture_storage;
  {
    Bitmap bitmap(8, 8, 8, std::vector<uint8_t>(64, 1));
    bitmap.set_texture(texture);
    arena.QueueTextureCommand(Arena::TextureCommandType::DESTROY, &bitmap);
    arena.QueueTextureCommand(Arena::TextureCommandType::DESTROY, &bitmap);
  }
  EXPECT_EQ(arena.texture_command_queue_size(), 0u);

  NiceMock<test::MockRenderer> renderer;
  EXPECT_CALL(renderer, DestroyTexture(texture)).Times(1);
  EXPECT_EQ(arena.DrainRetiredBitmaps(&renderer), 1u);
}

TEST(ArenaRetirementTest, StaleDestroyDoesNotRetireTheNewTexture) {
  auto& arena = Arena::Get();
  arena.ClearTextureQueue();
  ASSERT_EQ(arena.retired_texture_handle_count(), 0u);
  int new_texture = 0;
  {
    Bitmap bitmap(8, 8, 8, std::vector<uint8_t>(64, 1));
    const auto generation = bitmap.generation();
    arena.QueueTextureCommand(Arena::TextureCommandType::DESTROY, &bitmap);
    std::vector<uint8_t> data(64, 2);
    bitmap.Create(8, 8, 8, data);
    ASSERT_NE(bitmap.generation(), generation);
    bitmap.set_texture(&new_texture);
    arena.QueueTextureCommand(Arena::TextureCommandType::UPDATE, &bitmap);
  }
  EXPECT_EQ(arena.texture_command_queue_size(), 0u);
  EXPECT_EQ(arena.retired_texture_handle_count(), 0u);
}

}  // namespace
}  // namespace yaze::gfx
