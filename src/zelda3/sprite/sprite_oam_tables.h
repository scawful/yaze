#ifndef YAZE_ZELDA3_SPRITE_SPRITE_OAM_TABLES_H
#define YAZE_ZELDA3_SPRITE_SPRITE_OAM_TABLES_H

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace yaze {
namespace zelda3 {

class SpriteRequirementsCatalog;
struct GameData;
struct SpriteLocationContext;

/**
 * @brief Single OAM entry for sprite rendering
 *
 * Represents one OAM tile relative to sprite origin.
 * Used for static (hardcoded) sprite rendering.
 */
struct SpriteOamEntry {
  int8_t x_offset;   // X offset relative to sprite origin
  int8_t y_offset;   // Y offset relative to sprite origin
  uint16_t tile_id;  // Tile ID in graphics buffer
  uint8_t palette;   // Palette index (0-7)
  bool size_16x16;   // false = 8x8, true = 16x16
  bool flip_x;       // Horizontal mirror
  bool flip_y;       // Vertical mirror
};

// One run of tiles a game routine copies into OBJ VRAM before the sprite draws.
struct SpriteArtUpload {
  // A 4bpp file, relative to the project's code or assets folder. A ".lz2"
  // or "#lz2" name holds compressed 3bpp tiles. "file.asm#Label" reads the db
  // bytes that follow the label.
  const char* path;
  uint16_t source_tile;  // First tile in the file
  uint16_t tile;         // First OBJ tile written, $000-$1FF
  uint16_t count;
  // The file stores whole 16x16 blocks (top left, top right, bottom left,
  // bottom right), eight to a row, as a Minish Cap sheet does.
  bool blocks = false;
};

/**
 * @brief Complete OAM layout for a vanilla sprite
 *
 * Contains all tile definitions needed to render a sprite,
 * plus the graphics sheets required.
 */
struct SpriteOamLayout {
  uint8_t sprite_id;  // Sprite type ID (0x00-0xF2)
  const char* name;   // Display name
  std::vector<SpriteOamEntry> tiles;
  std::array<uint8_t, 4> required_sheets;  // Graphics sheet IDs needed
  // Optional raw SNES 4bpp OBJ page 1, relative to the project's assets folder.
  // A required resource must be present before rendering this static layout.
  const char* graphics_resource = nullptr;
  // A decoded project sheet instead of the room's OBJ slots. For these
  // layouts tile_id is relative to the sheet, before the game's transfer.
  std::optional<uint16_t> graphics_sheet = std::nullopt;
  // Set when the project replaces this ID with art that no static pose can
  // show. Previews then say why instead of drawing the vanilla sprite.
  const char* unavailable_reason = nullptr;
  // Tiles the project transfers over the room's OBJ graphics. Every file must
  // be present before the pose is drawn.
  std::vector<SpriteArtUpload> uploads = {};

  // Size of the art GetGraphics() returns for `uploads`.
  size_t UploadBytes() const;

  // True when the pose is drawn from art outside the room's own graphics.
  bool NeedsArt() const {
    return graphics_sheet.has_value() || graphics_resource != nullptr ||
           !uploads.empty();
  }
  // Names the first project file the pose needs; empty for a ROM sheet.
  std::string_view ArtName() const {
    if (graphics_resource != nullptr) {
      return graphics_resource;
    }
    return uploads.empty() ? std::string_view{} : uploads.front().path;
  }

  // A dynamic sheet can change independently of the room's graphics.
  uint64_t SheetRevision(const GameData* game_data) const;
};

// Where a sprite is placed. Oracle reuses some IDs differently indoors.
enum class SpritePreviewScope : uint8_t { kAny, kOverworld, kDungeon };

// What a preview knows about a placed sprite. The location is the room for
// kDungeon and the overworld map for kOverworld. Oracle gives some IDs another
// look in one place or in the Eon Abyss, and dresses some crowds by the exact
// spot each one stands on.
struct SpritePreviewPlacement {
  // Tile16 column and row from the top left of the room or parent map.
  using Tile = std::pair<int, int>;

  SpritePreviewPlacement(SpritePreviewScope scope = SpritePreviewScope::kAny,
                         std::optional<uint8_t> subtype = std::nullopt,
                         std::optional<uint16_t> location = std::nullopt,
                         std::optional<Tile> tile = std::nullopt)
      : scope(scope), subtype(subtype), location(location), tile(tile) {}

  SpritePreviewScope scope;
  std::optional<uint8_t> subtype;
  std::optional<uint16_t> location;
  std::optional<Tile> tile;
};

// Viewer-owned, read-only cache. Context changes discard successes and failures;
// unchanged frames never reopen files. No process-global project state.
class SpritePreviewResourceCache {
 public:
  // Returns true when context changes discard cached resources.
  // `code_path` is the project's assembly folder, which holds most of the art
  // named by SpriteOamLayout::uploads.
  bool SetContext(std::string_view project_path, std::string_view assets_path,
                  std::string_view hack_name, std::string_view code_path = {});
  std::span<const uint8_t> GetGraphics(const SpriteOamLayout* layout,
                                       const GameData* game_data = nullptr);

 private:
  std::string project_path_;
  std::string assets_path_;
  std::string hack_name_;
  std::string code_path_;
  // One entry per requested layout. An empty entry is a remembered failure.
  std::unordered_map<const SpriteOamLayout*, std::vector<uint8_t>> graphics_;
};

/**
 * @brief Registry of all known sprite OAM layouts
 *
 * Provides lookup by sprite ID for static rendering.
 */
class SpriteOamRegistry {
 public:
  // SpritePrep_Stalfos ($06:90E0) assigns OBJ palette 3 on odd tile16 columns.
  static constexpr bool UsesAlternateStalfosPalette(uint8_t id, int tile16_x) {
    return id == 0xA7 && (tile16_x & 1) != 0;
  }

  /**
   * @brief Get the OAM layout for a sprite ID
   * @param sprite_id The sprite type ID
   * @return Pointer to layout, or nullptr if not defined
   */
  static const SpriteOamLayout* GetLayout(uint8_t sprite_id);

  // The one lookup every preview uses: the project's own art for this
  // placement, then the vanilla pose, then nullptr (Sprite::Draw()). Without a
  // subtype, an ID whose art varies shows its first listed form. Without a
  // location, art that only applies in some places is not used.
  static const SpriteOamLayout* ResolvePreviewLayout(
      uint8_t sprite_id, std::string_view hack_name,
      const SpritePreviewPlacement& placement);

  // Only the project's replacement art, or nullptr. A loaded project's hack
  // name selects it; empty or unknown profiles never change vanilla rendering.
  static const SpriteOamLayout* GetProjectPreview(
      uint8_t sprite_id, std::string_view hack_name,
      const SpritePreviewPlacement& placement);

  // True when `layout` is replacement art registered for this hack.
  static bool IsProjectPreview(const SpriteOamLayout* layout,
                               std::string_view hack_name);

  // GetProjectPreview() for the overworld and for dungeons.
  static const SpriteOamLayout* GetPreviewOverride(uint8_t sprite_id,
                                                   std::string_view hack_name);

  static const SpriteOamLayout* GetDungeonPreviewOverride(
      uint8_t sprite_id, std::string_view hack_name);

  /**
   * @brief Get required graphics sheets for a sprite
   * @param sprite_id The sprite type ID
   * @return Array of sheet IDs, or empty if not defined
   */
  static std::optional<std::array<uint8_t, 4>> GetRequiredSheets(
      uint8_t sprite_id);

  /**
   * @brief Override-aware required sheets lookup honoring project
   *        Data/qa/sprite_requirements.json without global mutable state.
   */
  static std::optional<std::array<uint8_t, 4>> GetRequiredSheets(
      uint8_t sprite_id, const SpriteRequirementsCatalog* project_overrides,
      const SpriteLocationContext* location = nullptr);

  /**
   * @brief Check if a sprite has a defined layout
   * @param sprite_id The sprite type ID
   * @return true if layout exists
   */
  static bool HasLayout(uint8_t sprite_id);

  /**
   * @brief Get all defined layouts
   * @return Vector of all sprite layouts
   */
  static std::vector<const SpriteOamLayout*> GetAllLayouts();
};

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_OAM_TABLES_H
