#ifndef YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_H_
#define YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::zelda3 {

// An attract scene set is the authoring document for the room cards the
// attract module shows (Oracle of Secrets: AttractRoyal_LoadCard /
// AttractRoyal_DrawCard). One document holds the pose list and every card, so
// a card is data: room, camera, length, narration, graphics overrides, cast
// and per-actor tracks.
//
// Times are elapsed frames since the card started. The engine counts a 16-bit
// timer down from `frames`; the compiler converts with timer = frames - time.

inline constexpr int kAttractViewportWidth = 256;
inline constexpr int kAttractViewportHeight = 224;

// Track flag bits, the same values the engine reads from a track row.
inline constexpr uint8_t kAttractTrackPoseOnStart = 0x01;
inline constexpr uint8_t kAttractTrackBlinkOut = 0x02;
inline constexpr uint8_t kAttractTrackBlinkIn = 0x04;
inline constexpr uint8_t kAttractTrackHide = 0x08;
inline constexpr uint8_t kAttractTrackFlipH = 0x10;

struct AttractTrackFlagName {
  const char* name;
  uint8_t bit;
};
inline constexpr std::array<AttractTrackFlagName, 5> kAttractTrackFlagNames = {{
    {"pose_on_start", kAttractTrackPoseOnStart},
    {"blink_out", kAttractTrackBlinkOut},
    {"blink_in", kAttractTrackBlinkIn},
    {"hide", kAttractTrackHide},
    {"flip_h", kAttractTrackFlipH},
}};

// One OAM piece of a pose. `x`/`y` are relative to the pose origin.
struct AttractPosePiece {
  int oam = 0;  // draw order inside the pose; lower is in front
  std::string
      sheet;     // "NPC" or a two-digit hex sprite sheet; "0A" is OBJ page 0
  int tile = 0;  // OAM character, 0x00-0xFF
  int x = 0;
  int y = 0;
  int size = 8;                     // 8 or 16
  int flip = 0;                     // OAM flip bits: 0x00, 0x40, 0x80 or 0xC0
  int palette = 0;                  // OBJ palette 0-7
  std::string kind;                 // optional authoring label
  std::optional<int> palette_half;  // optional authoring metadata
  bool operator==(const AttractPosePiece&) const = default;
};

struct AttractPose {
  std::string name;  // [A-Za-z0-9_], used for generated assembler symbols
  int origin_x = 0;
  int origin_y = 0;
  std::string pixel_sha256;  // optional authoring metadata
  std::vector<AttractPosePiece> pieces;
  bool operator==(const AttractPose&) const = default;
};

// One CGRAM color written after the card's palettes load.
struct AttractPaletteEdit {
  int cgram = 0;  // CGRAM index 0x00-0xFF
  int color = 0;  // 15-bit SNES color
  bool operator==(const AttractPaletteEdit&) const = default;
};

// Graphics a card forces after its entrance room loads. An empty optional
// keeps what the entrance and room header load.
struct AttractSceneGraphics {
  std::optional<int> main_group;                      // $0AA1
  std::optional<int> sub_group;                       // $0AA2
  int spriteset = 0x0C;                               // $0AA3
  int common_sprite_sheet = 0x0A;                     // $0AA4
  std::array<int, 3> sprite_palettes = {0, 0x0E, 3};  // $0AAC, $0AAD, $0AAE
  // Bytes of the actor window uploaded to VRAM. A short upload leaves the
  // last spriteset slot visible (0x1800 keeps slot 3).
  int actor_window_bytes = 0x2000;
  std::vector<AttractPaletteEdit> palette_edits;
  bool operator==(const AttractSceneGraphics&) const = default;
};

struct AttractActor {
  std::string id;    // [A-Za-z0-9_], unique in its scene
  std::string pose;  // pose drawn before any track changes it
  int x = 0;         // room pixels
  int y = 0;
  bool shadow = true;  // also draw the set's shadow pose under the actor
  bool operator==(const AttractActor&) const = default;
};

struct AttractTrack {
  std::string actor;  // actor id
  // An always-on track applies its offset and pose for the whole card (the
  // engine row uses timer $FFFF for both ends). `start`/`end` are ignored.
  bool always = false;
  int start = 0;  // elapsed frames; may be negative (already running at 0)
  int end = 0;    // elapsed frames, >= start
  int dx = 0;     // total offset, -128..127
  int dy = 0;
  std::string pose;   // pose set by the track; empty keeps the current pose
  uint8_t flags = 0;  // kAttractTrack* bits
  // Motion profile: step = elapsed >> shift pixels (0-7), or 255 for a
  // linear move over the whole range. Empty lets the compiler choose.
  std::optional<int> shift;
  // Whether the track also drives the actor's shadow. Empty follows the
  // actor's `shadow` setting.
  std::optional<bool> shadow;
  bool operator==(const AttractTrack&) const = default;
};

struct AttractScene {
  std::string id;       // [A-Za-z0-9_], used for generated assembler symbols
  int scene_index = 0;  // attract module scene number ($23)
  int entrance = 0;     // regular dungeon entrance ID
  int room = 0;         // room the entrance loads
  int camera_x = 0;     // left/top of the 256x224 window, room pixels
  int camera_y = 0;
  int frames = 0;   // card length
  int message = 0;  // narration message ID
  AttractSceneGraphics graphics;
  std::vector<AttractActor> actors;
  std::vector<AttractTrack> tracks;
  bool operator==(const AttractScene&) const = default;
};

struct AttractSceneSet {
  std::string name;  // [A-Za-z0-9_], prefix of generated symbols
  // Cutscene contract host this set plays in ("attract" today).
  std::string host = "attract";
  // 4bpp actor window uploaded to OBJ VRAM, relative to the code folder.
  std::string actor_window_path;
  std::string actor_window_sha256;
  int actor_window_vram = 0x5000;  // VRAM word address
  std::string shadow_pose;         // pose drawn for actors with `shadow`
  std::vector<AttractPose> poses;
  std::vector<AttractScene> scenes;
  bool operator==(const AttractSceneSet&) const = default;
};

// Strict version-1 parse. Rejects unknown versions and keys, missing fields,
// invalid or duplicate names, references to missing poses or actors and
// out-of-range values; the error names the field.
absl::StatusOr<AttractSceneSet> ParseAttractScenes(std::string_view json);

// Stable version-1 text: two-space indentation, fixed key order, hex strings
// for IDs, trailing newline. Fails when the set would not parse back.
absl::StatusOr<std::string> SerializeAttractScenes(const AttractSceneSet& set);

// Index of the named pose/scene/actor, or -1.
int FindAttractPose(const AttractSceneSet& set, std::string_view name);
int FindAttractScene(const AttractSceneSet& set, std::string_view id);
int FindAttractActor(const AttractScene& scene, std::string_view id);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_CUTSCENE_ATTRACT_SCENE_H_
