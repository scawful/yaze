#ifndef YAZE_APP_GFX_ZSPR_LOADER_H
#define YAZE_APP_GFX_ZSPR_LOADER_H

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze {

class Rom;

namespace gfx {

/**
 * @brief Metadata from a ZSPR file header
 */
struct ZsprMetadata {
  std::string display_name;
  std::string author;
  std::string author_rom_name;
  uint8_t version = 1;
  uint16_t sprite_type = 1;  // 1 = Link (canonical ALTTPR ZSPR v1)
};

/**
 * @brief Complete data loaded from a ZSPR file
 *
 * ZSPR files contain Link sprite replacement data used by the ALttP Randomizer
 * community. The format includes:
 * - 896 tiles (28672 bytes) of 4BPP sprite graphics
 * - 120 bytes of palette data (4 mail palettes x 15 colors x 2 bytes BGR555)
 * - 4 bytes of glove color values (Power Glove, Titan's Mitt)
 */
struct ZsprData {
  ZsprMetadata metadata;
  std::vector<uint8_t> sprite_data;   // 28672 bytes (14 sheets x 2048 bytes)
  std::vector<uint8_t> palette_data;  // 120 bytes (4 x 15 x 2 LE BGR555)
  std::array<uint16_t, 2> glove_colors = {0, 0};  // Power Glove, Titan's Mitt

  // Convenience accessors
  bool is_link_sprite() const { return metadata.sprite_type == 1; }
  size_t tile_count() const { return sprite_data.size() / 32; }
};

/**
 * @brief Loader and serializer for canonical ALTTPR ZSPR v1 sprite files
 *
 * Canonical ALTTPR ZSPR v1 Format (29-byte header, 0x00..0x1C):
 * ```
 * Offset  Size  Description
 * ------  ----  -----------
 * 0x00    4     Magic: "ZSPR"
 * 0x04    1     Version (1)
 * 0x05    4     Checksum: uint16 sum | ((sum ^ 0xFFFF) << 16) over all bytes
 *               treating bytes [0x05..0x08] as {0x00, 0x00, 0xFF, 0xFF}
 * 0x09    4     Pixel data offset (little-endian uint32)
 * 0x0D    2     Pixel data length (little-endian uint16, 28672 = 0x7000)
 * 0x0F    4     Palette data offset (little-endian uint32)
 * 0x13    2     Palette data length (little-endian uint16, 124 or 120)
 * 0x15    2     Sprite type (little-endian uint16, 1 = Link)
 * 0x17    6     Reserved bytes (0)
 * 0x1D    var   Display name (null-terminated UTF-16LE)
 * ...     var   Author name (null-terminated UTF-16LE)
 * ...     var   Author ROM name (null-terminated ASCII)
 * ...     28672 Sprite pixel data (896 tiles x 32 bytes/tile, 4BPP SNES)
 * ...     120   Palette data (4 mails x 15 colors x 2 bytes LE BGR555)
 * ...     4     Glove colors (Power Glove, Titan's Mitt, 2 x 2 bytes LE)
 * ```
 */
class ZsprLoader {
 public:
  static constexpr uint32_t kZsprMagic = 0x5250535A;  // "ZSPR" little-endian
  static constexpr uint8_t kCurrentVersion = 1;
  static constexpr uint16_t kLinkSpriteType = 1;
  static constexpr size_t kHeaderSize = 0x1D;               // 29 bytes
  static constexpr size_t kExpectedSpriteDataSize = 28672;  // 896 tiles x 32 B
  static constexpr size_t kExpectedPaletteDataSize = 120;   // 4 x 15 x 2 B
  static constexpr size_t kGloveDataSize = 4;               // 2 x 2 B
  static constexpr size_t kFullPaletteDataSize = 124;       // 120 + 4 B
  static constexpr size_t kTilesPerSheet = 64;              // 8x8 tiles/sheet
  static constexpr size_t kBytesPerTile = 32;               // 4BPP 8x8 tile
  static constexpr size_t kLinkSheetCount = 14;

  // Canonical US ROM offsets for Link graphics, mail palettes, and gloves.
  static constexpr uint32_t kLinkGfxBaseUS = 0x80000;
  static constexpr uint32_t kLinkPaletteBaseUS = 0x0DD308;
  static constexpr uint32_t kLinkGloveColorsOffsetUS = 0x0DEDF5;

  /**
   * @brief Load ZSPR data from a file path
   */
  static absl::StatusOr<ZsprData> LoadFromFile(const std::string& path);

  /**
   * @brief Load ZSPR data from a byte buffer
   */
  static absl::StatusOr<ZsprData> LoadFromData(
      const std::vector<uint8_t>& data);

  /**
   * @brief Serialize ZsprData to canonical ALTTPR ZSPR v1 binary format
   */
  static absl::StatusOr<std::vector<uint8_t>> Serialize(const ZsprData& zspr);

  /**
   * @brief Save ZsprData to a .zspr file
   */
  static absl::Status SaveToFile(const std::string& path, const ZsprData& zspr);

  /**
   * @brief Extract Link sprite graphics, 4 mail palettes, and gloves from ROM
   */
  static absl::StatusOr<ZsprData> ExtractFromRom(const Rom& rom,
                                                 const ZsprMetadata& meta = {});

  /**
   * @brief Apply loaded ZSPR sprite data to ROM's Link graphics (0x80000)
   */
  static absl::Status ApplyToRom(Rom& rom, const ZsprData& zspr);

  /**
   * @brief Apply ZSPR mail palettes (0x0DD308) and glove colors (0x0DEDF5)
   */
  static absl::Status ApplyPaletteToRom(Rom& rom, const ZsprData& zspr);

  /**
   * @brief Calculate canonical ALTTPR ZSPR checksum for a complete file buffer
   */
  static uint32_t CalculateChecksum(const std::vector<uint8_t>& data);

  /**
   * @brief Validate canonical ALTTPR ZSPR checksum stored at [0x05..0x08]
   */
  static bool ValidateChecksum(const std::vector<uint8_t>& data);

 private:
  static uint16_t ReadU16LE(const uint8_t* data);
  static uint32_t ReadU32LE(const uint8_t* data);
  static void WriteU16LE(std::vector<uint8_t>& out, uint16_t value);
  static void WriteU32LE(std::vector<uint8_t>& out, uint32_t value);
};

}  // namespace gfx
}  // namespace yaze

#endif  // YAZE_APP_GFX_ZSPR_LOADER_H
