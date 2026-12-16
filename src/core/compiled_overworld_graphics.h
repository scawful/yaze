#ifndef YAZE_CORE_COMPILED_OVERWORLD_GRAPHICS_H_
#define YAZE_CORE_COMPILED_OVERWORLD_GRAPHICS_H_

#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "core/compiled_build_receipt.h"
#include "zelda3/overworld/graphics_preview.h"

namespace yaze::core {

// Addresses in the WLA symbol artifact authenticated by the Build receipt.
// Zero pages means this build has no native resident directory.
struct ResidentGraphicsTables {
  uint32_t pages = 0;
  uint32_t animations = 0;
  uint32_t overlays = 0;
  uint32_t palettes = 0;
  uint32_t transfers = 0;
  std::string symbols_sha256;
};

absl::StatusOr<ResidentGraphicsTables> ReadResidentGraphicsTables(
    const CompiledBuildIdentity& build);

// Run data, independent of any authoring preview. The original Tile16 keys
// and collision tables stay intact. Only the displayed characters change.
struct CompiledOverworldGraphics {
  zelda3::OverworldGraphicsPreview characters;
  zelda3::OverworldGraphicsDisplayOverrides display;
  std::vector<int> pages;
  // Terrain on the requested page, before overlay-only rows are merged.
  std::set<uint16_t> terrain_rows;
  int static_characters = 0;
  int animation_characters = 0;
  int overlay_pages = 0;
};

absl::StatusOr<CompiledOverworldGraphics> DecodeCompiledOverworldGraphics(
    std::span<const uint8_t> rom, const ResidentGraphicsTables& tables,
    int page);

}  // namespace yaze::core

#endif  // YAZE_CORE_COMPILED_OVERWORLD_GRAPHICS_H_
