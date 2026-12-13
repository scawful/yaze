#ifndef YAZE_TEST_TEST_UTILS_VANILLA_TRANSITION_LOADERS_H_
#define YAZE_TEST_TEST_UTILS_VANILLA_TRANSITION_LOADERS_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace yaze::test {

// zelda3::ResolveDungeonTransition() reads the game's own code to learn where a
// stair, pit or warp tile leads, and reports "unknown" for code it does not
// recognize. A zero-filled ROM has no such code, so a test that expects a link
// must install the stock loaders first. The bytes are those of the US 1.0 ROM.

// LDA.l $7EC001,X : STA $A0, the stair loader. Grows `bytes` to one 64 KiB
// image if needed. That is still too small to hold room layouts, as these
// minimal ROMs intend.
inline void InstallVanillaStairLoader(std::vector<uint8_t>& bytes) {
  constexpr size_t kStairLoaderPc = 0xC3D0;
  constexpr std::array<uint8_t, 6> kLoad = {0xBF, 0x01, 0xC0, 0x7E, 0x85, 0xA0};
  bytes.resize(std::max<size_t>(bytes.size(), 0x10000), 0x00);
  std::copy(kLoad.begin(), kLoad.end(), bytes.begin() + kStairLoaderPc);
}

// LDA.l $7EC000 : STA $A0, the pit loader and the warp tile loader. Grows
// `bytes` to 256 KiB if needed.
inline void InstallVanillaHolewarpLoaders(std::vector<uint8_t>& bytes) {
  constexpr size_t kPitLoaderPc = 0x394BA;
  constexpr size_t kWarpTileLoaderPc = 0x3D146;
  constexpr std::array<uint8_t, 6> kLoad = {0xAF, 0x00, 0xC0, 0x7E, 0x85, 0xA0};
  bytes.resize(std::max<size_t>(bytes.size(), 0x40000), 0x00);
  std::copy(kLoad.begin(), kLoad.end(), bytes.begin() + kPitLoaderPc);
  std::copy(kLoad.begin(), kLoad.end(), bytes.begin() + kWarpTileLoaderPc);
}

}  // namespace yaze::test

#endif  // YAZE_TEST_TEST_UTILS_VANILLA_TRANSITION_LOADERS_H_
