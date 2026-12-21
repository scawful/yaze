#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

#include "gtest/gtest.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor::test_fixture {

// Only the synthetic descriptor is common. Each test owns its room streams.
inline void SetExpandedGuardLayout(std::span<uint8_t> data) {
  ASSERT_GE(data.size(), 0x200000u);
  auto* expanded = data.data();
  const auto put16 = [&](size_t at, uint16_t v) {
    expanded[at] = static_cast<uint8_t>(v & 0xFF);
    expanded[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  };
  const auto put24 = [&](size_t at, uint32_t v) {
    expanded[at] = static_cast<uint8_t>(v & 0xFF);
    expanded[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    expanded[at + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
  };
  const size_t d = zelda3::kExpandedRoomMetadataPc;
  std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
            zelda3::kExpandedRoomMetadataMagic.end(), expanded + d);
  put16(d + 0x04, zelda3::kExpandedRoomMetadataVersionV2);
  put16(d + 0x06, zelda3::kMaxExpandedDungeonRooms);
  put24(d + 0x08, zelda3::kOosrV1SpritePointersSnes);
  put24(d + 0x0C, zelda3::kOosrV1MessageIdsSnes);
  put16(d + 0x10, 0xFF);
  put16(d + 0x12, zelda3::kOosrV2RoomBase);
  put24(d + 0x14, zelda3::kOosrV2HeaderPointersSnes);
  put24(d + 0x18, zelda3::kOosrV2SpritePointersSnes);
  put24(d + 0x1C, zelda3::kOosrV2MessageIdsSnes);
}

}  // namespace yaze::editor::test_fixture
