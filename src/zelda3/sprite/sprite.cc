#include "sprite.h"
#include "sprite_names.h"

#include <algorithm>
#include <cstdint>
#include <iostream>

#include "app/gfx/types/snes_tile.h"
#include "zelda3/graphics_sheet_store.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze {
namespace zelda3 {

// Define sprite names in a single translation unit to avoid SIOF
const std::string kSpriteDefaultNames[256] = {
    "00 Raven",
    "01 Vulture",
    "02 Flying Stalfos Head",
    "03 No Pointer (Empty",
    "04 Pull Switch (good",
    "05 Pull Switch (unused",
    "06 Pull Switch (bad",
    "07 Pull Switch (unused",
    "08 Octorock (one way",
    "09 Moldorm (Boss",
    "0A Octorock (four way",
    "0B Chicken",
    "0C Octorock (?",
    "0D Buzzblock",
    "0E Snapdragon",
    "0F Octoballoon",
    "10 Octoballon Hatchlings",
    "11 Hinox",
    "12 Moblin",
    "13 Mini Helmasaure",
    "14 Gargoyle's Domain Gate",
    "15 Antifairy",
    "16 Sahasrahla / Aginah",
    "17 Bush Hoarder",
    "18 Mini Moldorm",
    "19 Poe",
    "1A Dwarves",
    "1B Arrow in wall",
    "1C Statue",
    "1D Weathervane",
    "1E Crystal Switch",
    "1F Bug-Catching Kid",
    "20 Sluggula",
    "21 Push Switch",
    "22 Ropa",
    "23 Red Bari",
    "24 Blue Bari",
    "25 Talking Tree",
    "26 Hardhat Beetle",
    "27 Deadrock",
    "28 Storytellers",
    "29 Blind Hideout attendant",
    "2A Sweeping Lady",
    "2B Storytellers",
    "2C Lumberjacks",
    "2D Telepathic Stones",
    "2E Multipurpose Sprite",
    "2F Race Npc",
    "30 Person?",
    "31 Fortune Teller",
    "32 Angry Brothers",
    "33 Pull for items",
    "34 Scared Girl",
    "35 Innkeeper",
    "36 Witch",
    "37 Waterfall",
    "38 Arrow Target",
    "39 Average Middle",
    "3A Half Magic Bat",
    "3B Dash Item",
    "3C Village Kid",
    "3D Signs? Chicken lady also showed up / Scared ladies outside houses.",
    "3E Rock Hoarder",
    "3F Tutorial Soldier",
    "40 Lightning Lock",
    "41 Blue Sword Soldier / Used by guards to detect player",
    "42 Green Sword Soldier",
    "43 Red Spear Soldier",
    "44 Assault Sword Soldier",
    "45 Green Spear Soldier",
    "46 Blue Archer",
    "47 Green Archer",
    "48 Red Javelin Soldier",
    "49 Red Javelin Soldier 2",
    "4A Red Bomb Soldiers",
    "4B Green Soldier Recruits",
    "4C Geldman",
    "4D Rabbit",
    "4E Popo",
    "4F Popo 2",
    "50 Cannon Balls",
    "51 Armos",
    "52 Giant Zora",
    "53 Armos Knights (Boss",
    "54 Lanmolas (Boss",
    "55 Fireball Zora",
    "56 Walking Zora",
    "57 Desert Palace Barriers",
    "58 Crab",
    "59 Bird",
    "5A Squirrel",
    "5B Spark (Left to Right",
    "5C Spark (Right to Left",
    "5D Roller (vertical moving",
    "5E Roller (vertical moving",
    "5F Roller",
    "60 Roller (horizontal moving",
    "61 Beamos",
    "62 Master Sword",
    "63 Devalant (Non",
    "64 Devalant (Shooter",
    "65 Shooting Gallery Proprietor",
    "66 Moving Cannon Ball Shooters (Right",
    "67 Moving Cannon Ball Shooters (Left",
    "68 Moving Cannon Ball Shooters (Down",
    "69 Moving Cannon Ball Shooters (Up",
    "6A Ball N' Chain Trooper",
    "6B Cannon Soldier",
    "6C Mirror Portal",
    "6D Rat",
    "6E Rope",
    "6F Keese",
    "70 Helmasaur King Fireball",
    "71 Leever",
    "72 Activator for the ponds (where you throw in items",
    "73 Uncle / Priest",
    "74 Running Man",
    "75 Bottle Salesman",
    "76 Princess Zelda",
    "77 Antifairy (Alternate",
    "78 Village Elder",
    "79 Bee",
    "7A Agahnim",
    "7B Agahnim Energy Ball",
    "7C Hyu",
    "7D Big Spike Trap",
    "7E Guruguru Bar (Clockwise",
    "7F Guruguru Bar (Counter Clockwise",
    "80 Winder",
    "81 Water Tektite",
    "82 Antifairy Circle",
    "83 Green Eyegore",
    "84 Red Eyegore",
    "85 Yellow Stalfos",
    "86 Kodongos",
    "87 Flames",
    "88 Mothula (Boss",
    "89 Mothula's Beam",
    "8A Spike Trap",
    "8B Gibdo",
    "8C Arrghus (Boss",
    "8D Arrghus spawn",
    "8E Terrorpin",
    "8F Slime",
    "90 Wallmaster",
    "91 Stalfos Knight",
    "92 Helmasaur King",
    "93 Bumper",
    "94 Swimmers",
    "95 Eye Laser (Right",
    "96 Eye Laser (Left",
    "97 Eye Laser (Down",
    "98 Eye Laser (Up",
    "99 Pengator",
    "9A Kyameron",
    "9B Wizzrobe",
    "9C Tadpoles",
    "9D Tadpoles",
    "9E Ostrich (Haunted Grove",
    "9F Flute",
    "A0 Birds (Haunted Grove",
    "A1 Freezor",
    "A2 Kholdstare (Boss",
    "A3 Kholdstare's Shell",
    "A4 Falling Ice",
    "A5 Zazak Fireball",
    "A6 Red Zazak",
    "A7 Stalfos",
    "A8 Bomber Flying Creatures from Darkworld",
    "A9 Bomber Flying Creatures from Darkworld",
    "AA Pikit",
    "AB Maiden",
    "AC Apple",
    "AD Lost Old Man",
    "AE Down Pipe",
    "AF Up Pipe",
    "B0 Right Pip",
    "B1 Left Pipe",
    "B2 Good bee again?",
    "B3 Hylian Inscription",
    "B4 Thief?s chest (not the one that follows you",
    "B5 Bomb Salesman",
    "B6 Kiki",
    "B7 Maiden following you in Blind Dungeon",
    "B8 Monologue Testing Sprite",
    "B9 Feuding Friends on Death Mountain",
    "BA Whirlpool",
    "BB Salesman / chestgame guy / 300 rupee giver guy / Chest game thief",
    "BC Drunk in the inn",
    "BD Vitreous (Large Eyeball",
    "BE Vitreous (Small Eyeball",
    "BF Vitreous' Lightning",
    "C0 Monster in Lake of Ill Omen / Quake Medallion",
    "C1 Agahnim teleporting Zelda to dark world",
    "C2 Boulders",
    "C3 Gibo",
    "C4 Thief",
    "C5 Medusa",
    "C6 Four Way Fireball Spitters (spit when you use your sword",
    "C7 Hokku",
    "C8 Big Fairy who heals you",
    "C9 Tektite",
    "CA Chain Chomp",
    "CB Trinexx",
    "CC Another part of trinexx",
    "CD Yet another part of trinexx",
    "CE Blind The Thief (Boss)",
    "CF Swamola",
    "D0 Lynel",
    "D1 Bunny Beam",
    "D2 Flopping fish",
    "D3 Stal",
    "D4 Landmine",
    "D5 Digging Game Proprietor",
    "D6 Ganon",
    "D7 Copy of Ganon",
    "D8 Heart",
    "D9 Green Rupee",
    "DA Blue Rupee",
    "DB Red Rupee",
    "DC Bomb Refill (1)",
    "DD Bomb Refill (4)",
    "DE Bomb Refill (8)",
    "DF Small Magic Refill",
    "E0 Full Magic Refill",
    "E1 Arrow Refill (5)",
    "E2 Arrow Refill (10)",
    "E3 Fairy",
    "E4 Key",
    "E5 Big Key",
    "E6 Shield",
    "E7 Mushroom",
    "E8 Fake Master Sword",
    "E9 Magic Shop dude / His items",
    "EA Heart Container",
    "EB Heart Piece",
    "EC Bushes",
    "ED Cane Of Somaria Platform",
    "EE Mantle",
    "EF Cane of Somaria Platform (Unused)",
    "F0 Cane of Somaria Platform (Unused)",
    "F1 Cane of Somaria Platform (Unused)",
    "F2 Medallion Tablet",
    "F3",
    "F4 Falling Rocks",
    "F5",
    "F6",
    "F7",
    "F8",
    "F9",
    "FA",
    "FB",
    "FC",
    "FD",
    "FE",
    "FF",
};

// Legacy global state - now delegates to ResourceLabelProvider
void SetPreferHmagicSpriteNames(bool prefer) {
  GetResourceLabels().SetPreferHMagicNames(prefer);
}

bool PreferHmagicSpriteNames() {
  return GetResourceLabels().PreferHMagicNames();
}

// Thread-local storage for the resolved name (for C-string return compatibility)
static thread_local std::string g_resolved_sprite_name;

const char* ResolveSpriteName(uint16_t id) {
  // Use the unified ResourceLabelProvider for resolution
  g_resolved_sprite_name =
      GetResourceLabels().GetLabel(ResourceType::kSprite, id);
  return g_resolved_sprite_name.c_str();
}

// hmagic-derived expanded names (0x11c entries), see tools/decode_sprname.py.
extern const char* const kSpriteNames[];
extern const size_t kSpriteNameCount;

// Define overlord names in a single translation unit to avoid SIOF
const std::string kOverlordNames[26] = {
    "Overlord_SpritePositionTarget",
    "Overlord_AllDirectionMetalBallFactory",
    "Overlord_CascadeMetalBallFactory",
    "Overlord_StalfosFactory",
    "Overlord_StalfosTrap",
    "Overlord_SnakeTrap",
    "Overlord_MovingFloor",
    "Overlord_ZolFactory",
    "Overlord_WallMasterFactory",
    "Overlord_CrumbleTilePath 1",
    "Overlord_CrumbleTilePath 2",
    "Overlord_CrumbleTilePath 3",
    "Overlord_CrumbleTilePath 4",
    "Overlord_CrumbleTilePath 5",
    "Overlord_CrumbleTilePath 6",
    "Overlord_PirogusuFactory 1",
    "Overlord_PirogusuFactory 2",
    "Overlord_PirogusuFactory 3",
    "Overlord_PirogusuFactory 4",
    "Overlord_FlyingTileFactory",
    "Overlord_WizzrobeFactory",
    "Overlord_ZoroFactory",
    "Overlord_StalfosTrapTriggerWindow",
    "Overlord_RedStalfosTrap",
    "Overlord_ArmosCoordinator",
    "Overlord_BombTrap",
};

void Sprite::UpdateMapProperties(uint16_t map_id, const void* context) {
  (void)context;  // Not used by sprites currently
  map_x_ = x_;
  map_y_ = y_;
  name_ = ResolveSpriteName(id_);
}

void Sprite::UpdateCoordinates(int map_x, int map_y) {
  map_x_ = map_x;
  map_y_ = map_y;
}

void Sprite::Draw() {
  uint8_t x = nx_;
  uint8_t y = ny_;
  preview_placeholder_ = false;

  if (overlord_ == 0x07) {
    if (id_ == 0x1A) {
      DrawSpriteTile((x * 16), (y * 16), 14, 6, 11);  // bomb
    } else if (id_ == 0x05) {
      DrawSpriteTile((x * 16), (y * 16) - 12, 12, 16, 12, false, true);
      DrawSpriteTile((x * 16), (y * 16), 0, 16, 12, false, true);
    } else if (id_ == 0x06) {
      DrawSpriteTile((x * 16), (y * 16), 10, 26, 14, true, true, 2,
                     2);  // snek
    } else if (id_ == 0x09) {
      DrawSpriteTile((x * 16), (y * 16), 6, 26, 14);
      DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 8, 26, 14);
      DrawSpriteTile((x * 16), (y * 16) + 16, 10, 27, 14, false, false, 1, 1);
    } else if (id_ == 0x14) {
      DrawSpriteTile((x * 16), (y * 16) + 8, 12, 06, 12, false, false, 2,
                     1);  // shadow tile
      DrawSpriteTile((x * 16), (y * 16) - 8, 3, 29, 8, false, false, 1,
                     1);  // tile
      DrawSpriteTile((x * 16) + 8, (y * 16) - 8, 3, 29, 8, true, false, 1,
                     1);  // tile
      DrawSpriteTile((x * 16), (y * 16), 3, 29, 8, false, true, 1,
                     1);  // tile
      DrawSpriteTile((x * 16) + 8, (y * 16), 3, 29, 8, true, true, 1,
                     1);  // tile
    } else {
      preview_placeholder_ = true;
      DrawSpriteTile((x * 16), (y * 16), 4, 4, 5);
    }

    if (nx_ != x || ny_ != y) {
      bounding_box_.x = (lower_x_ + (nx_ * 16));
      bounding_box_.y = (lower_y_ + (ny_ * 16));
      bounding_box_.w = width_;
      bounding_box_.h = height_;
    } else {
      bounding_box_.x = (lower_x_ + (x * 16));
      bounding_box_.y = (lower_y_ + (y * 16));
      bounding_box_.w = width_;
      bounding_box_.h = height_;
    }

    return;
  }

  if (id_ == 0x00) {
    DrawSpriteTile((x * 16), (y * 16), 4, 28, 10);
  } else if (id_ == 0x01) {
    DrawSpriteTile((x * 16) - 8, (y * 16), 6, 24, 12, false, false, 2, 2);
    DrawSpriteTile((x * 16) + 8, (y * 16), 6, 24, 12, true, false, 2, 2);
  } else if (id_ == 0x02) {
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 10);
  } else if (id_ == 0x04) {
    uint8_t p = 3;

    DrawSpriteTile((x * 16), (y * 16), 14, 28, p);
    DrawSpriteTile((x * 16), (y * 16), 14, 30, p);
  } else if (id_ == 0x05) {
    uint8_t p = 3;

    DrawSpriteTile((x * 16), (y * 16), 14, 28, p);
    DrawSpriteTile((x * 16), (y * 16), 14, 30, p);
  } else if (id_ == 0x06) {
    uint8_t p = 3;

    DrawSpriteTile((x * 16), (y * 16), 14, 28, p);
    DrawSpriteTile((x * 16), (y * 16), 14, 30, p);
  } else if (id_ == 0x07) {
    uint8_t p = 3;

    DrawSpriteTile((x * 16), (y * 16), 14, 28, p);
    DrawSpriteTile((x * 16), (y * 16), 14, 30, p);
  } else if (id_ == 0x08) {
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 6);
    DrawSpriteTile((x * 16) + 4, (y * 16) + 6, 0, 24, 6, false, false, 1, 1);
  } else if (id_ == 0x09) {
    DrawSpriteTile((x * 16) - 22, (y * 16) - 24, 12, 24, 12, false, false, 2,
                   2);  // Moldorm tail
    DrawSpriteTile((x * 16) - 16, (y * 16) - 20, 8, 24, 12, false, false, 2,
                   2);  // Moldorm b2
    DrawSpriteTile((x * 16) - 12, (y * 16) - 16, 4, 24, 12, false, false, 4,
                   4);  // Moldorm b
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 12, false, false, 4,
                   4);  // Moldorm head

    DrawSpriteTile((x * 16) + 20, (y * 16) + 12, 8, 26, 14, false, false, 2,
                   2);  // Moldorm eye
    DrawSpriteTile((x * 16) + 12, (y * 16) + 20, 8, 26, 14, false, false, 2,
                   2);  // Moldorm eye
  } else if (id_ == 0x0A) {
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 8);
    DrawSpriteTile((x * 16) + 4, (y * 16) + 6, 0, 24, 8, false, false, 1, 1);
  } else if (id_ == 0x0B) {
    DrawSpriteTile((x * 16), (y * 16), 10, 30, 10);
  } else if (id_ == 0x0C) {
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 8);
    DrawSpriteTile((x * 16) + 4, (y * 16) + 6, 0, 24, 8, false, false, 1, 1);
  } else if (id_ == 0x0D) {
    DrawSpriteTile((x * 16), (y * 16), 14, 28, 12);
  } else if (id_ == 0x0E) {
    DrawSpriteTile((x * 16), (y * 16), 8, 18, 10, false, false, 3, 2);
  } else if (id_ == 0x0F) {
    DrawSpriteTile((x * 16), (y * 16), 14, 24, 8, false, false, 2, 3);
    DrawSpriteTile((x * 16) + 16, (y * 16), 30, 8, 8, true, false, 1, 3);
  } else if (id_ == 0x10) {
    DrawSpriteTile((x * 16), (y * 16), 12, 31, 8, false, false, 1, 1);
  } else if (id_ == 0x11) {
    DrawSpriteTile((x * 16), (y * 16) + 16, 6, 16, 8, false, false, 2,
                   2);  // Feet
    DrawSpriteTile((x * 16) - 8, (y * 16) + 8, 4, 18, 8, false, false, 2,
                   2);  // Body1
    DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 4, 18, 8, true, false, 2,
                   2);  // Body2
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 8, false, false, 2,
                   2);  // Head
  } else if (id_ == 0x12) {
    DrawSpriteTile((x * 16), (y * 16) + 8, 8, 26, 8);
    DrawSpriteTile((x * 16), (y * 16), 6, 24, 8);
  } else if (id_ == 0x13) {
    DrawSpriteTile((x * 16), (y * 16), 4, 22, 2);
  } else if (id_ == 0x15) {
    // Antifairy
    DrawSpriteTile((x * 16) + 2, (y * 16) + 8, 3, 30, 5, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 2, 3, 30, 5, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 14, (y * 16) + 8, 3, 30, 5, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 14, 3, 30, 5, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 1, 30, 5, false, false, 1,
                   1);  // Middle
  } else if (id_ == 0x16) {
    DrawSpriteTile((x * 16), (y * 16) + 8, 2, 26, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 26, 2);
  } else if (id_ == 0x17)  // Bush hoarder
  {
    DrawSpriteTile((x * 16), (y * 16), 8, 30, 10);
  } else if (id_ == 0x18)  // Mini moldorm
  {
    DrawSpriteTile((x * 16) + 13, (y * 16) + 17, 13, 21, 8, false, false, 1,
                   1);                                     // Tail
    DrawSpriteTile((x * 16) + 5, (y * 16) + 8, 2, 22, 8);  // Body
    DrawSpriteTile((x * 16), (y * 16), 0, 22, 8);          // Head
    DrawSpriteTile((x * 16), (y * 16) - 4, 13, 20, 8, false, false, 1,
                   1);  // Eyes
    DrawSpriteTile((x * 16) - 4, (y * 16), 13, 20, 8, false, false, 1,
                   1);     // Eyes
  } else if (id_ == 0x19)  // Poe - ghost
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 31, 2);  //
  } else if (id_ == 0x1A)                          // Smith
  {
    // DrawSpriteTile((x*16), (y *16), 2, 4, 10,true); // Smitty
    // DrawSpriteTile((x*16)+12, (y *16) - 7, 0, 6, 10); // Hammer
    DrawSpriteTile((x * 16), (y * 16), 4, 22, 10);
  } else if (id_ == 0x1C)  // Statue
  {
    DrawSpriteTile((x * 16), (y * 16) + 8, 0, 28, 15);
    DrawSpriteTile((x * 16), (y * 16), 2, 28, 15, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16), 2, 28, 15, true, false, 1, 1);
  } else if (id_ == 0x1E)  // Crystal switch
  {
    DrawSpriteTile((x * 16), (y * 16), 4, 30, 5);
  } else if (id_ == 0x1F)  // Sick kid
  {
    DrawSpriteTile((x * 16) - 8, (y * 16) + 8, 10, 16, 14);
    DrawSpriteTile((x * 16) + 16 - 8, (y * 16) + 8, 10, 16, 14, true);
    DrawSpriteTile((x * 16) - 8, (y * 16) + 16, 10, 16, 14, false, true, 2, 2);
    DrawSpriteTile((x * 16) + 16 - 8, (y * 16) + 16, 10, 16, 14, true, true, 2,
                   2);
    DrawSpriteTile((x * 16), (y * 16) - 4, 14, 16, 10);
  } else if (id_ == 0x20) {
    DrawSpriteTile((x * 16), (y * 16), 2, 24, 7);
  } else if (id_ == 0x21)  // Push switch
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 20, 13, 29, 3, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 4, (y * 16) + 28, 12, 29, 3, false, false, 1, 1);
    DrawSpriteTile((x * 16), (y * 16) + 8, 10, 28, 3);
  } else if (id_ == 0x22)  // Rope
  {
    DrawSpriteTile((x * 16), (y * 16), 8, 26, 5);
  } else if (id_ == 0x23)  // Red bari
  {
    DrawSpriteTile((x * 16), (y * 16), 2, 18, 4, false, false, 1, 2);
    DrawSpriteTile((x * 16) + 8, (y * 16), 2, 18, 4, true, false, 1, 2);
  } else if (id_ == 0x24)  // Blue bari
  {
    DrawSpriteTile((x * 16), (y * 16), 2, 18, 6, false, false, 1, 2);
    DrawSpriteTile((x * 16) + 8, (y * 16), 2, 18, 6, true, false, 1, 2);
  } else if (id_ == 0x25)  // Talking tree?
  {
    // TODO: Add something here?
  } else if (id_ == 0x26)  // Hardhat beetle
  {
    if ((x & 0x01) == 0x00) {
      DrawSpriteTile((x * 16), (y * 16), 4, 20, 8);
      DrawSpriteTile((x * 16), (y * 16) - 6, 0, 20, 8);
    } else {
      DrawSpriteTile((x * 16), (y * 16), 4, 20, 10);
      DrawSpriteTile((x * 16), (y * 16) - 6, 0, 20, 10);
    }
  } else if (id_ == 0x27)  // Deadrock
  {
    DrawSpriteTile((x * 16), (y * 16), 2, 30, 10);
  } else if (id_ == 0x28)  // Npcs
  {
    // Ids 0x28-0x3F without a routine of their own share this stub tile.
    // It is not the sprite's art, so previews report it as a placeholder.
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x29)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x2A)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x2B)  // ???
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x2C)  // Lumberjack
  {
    DrawSpriteTile((x * 16) - 24, (y * 16) + 12, 6, 26, 12, true);  // Body
    DrawSpriteTile((x * 16) - 24, (y * 16), 8, 26, 12, true);       // Head

    DrawSpriteTile((x * 16) - 14, (y * 16) + 12, 14, 27, 10, false, false, 1,
                   1);  // Saw left edge
    DrawSpriteTile((x * 16) - 6, (y * 16) + 12, 15, 27, 10, false, false, 1,
                   1);  // Saw left edge
    DrawSpriteTile((x * 16) + 2, (y * 16) + 12, 15, 27, 10, false, false, 1,
                   1);  // Saw left edge
    DrawSpriteTile((x * 16) + 10, (y * 16) + 12, 15, 27, 10, false, false, 1,
                   1);  // Saw left edge
    DrawSpriteTile((x * 16) + 18, (y * 16) + 12, 15, 27, 10, false, false, 1,
                   1);  // Saw left edge
    DrawSpriteTile((x * 16) + 26, (y * 16) + 12, 15, 27, 10, false, false, 1,
                   1);  // Saw left edge
    DrawSpriteTile((x * 16) + 34, (y * 16) + 12, 14, 27, 10, true, false, 1,
                   1);  // Saw left edge

    DrawSpriteTile((x * 16) + 40, (y * 16) + 12, 4, 26, 12);  // Body
    DrawSpriteTile((x * 16) + 40, (y * 16), 8, 26, 12);       // Head
  } else if (id_ == 0x2D)                                     // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x2E)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x2F)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x30)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x31)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x32)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  }
  /*
  else if (id_== 0x33) // Pull for rupees
  {

  }
  */
  else if (id_ == 0x34)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x35)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x36)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  }
  /*
  else if (id_== 0x37) // Waterfall
  {
  DrawSpriteTile((x*16), (y *16), 14, 6, 10);
  }
  */
  else if (id_ == 0x38)  // Arrowtarget
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x39)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x3A)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x3B)  // Dash item
  {
  } else if (id_ == 0x3C)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x3D)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x3E)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x3F)  // Npcs
  {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 14, 22, 10);
  } else if (id_ == 0x40)  // Lightning lock (agah tower)
  {
    DrawSpriteTile((x * 16) - 24, (y * 16), 10, 28, 2, false, false, 1, 2);
    DrawSpriteTile((x * 16) - 16, (y * 16), 6, 30, 2);
    DrawSpriteTile((x * 16), (y * 16), 8, 30, 2);
    DrawSpriteTile((x * 16) + 16, (y * 16), 6, 30, 2);
    DrawSpriteTile((x * 16) + 24, (y * 16), 10, 28, 2, false, false, 1, 2);
  } else if (id_ == 0x41)  // Blue soldier
  {
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 10);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 6, 20, 10, true, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 10);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 13, 22, 10, false, false, 1,
                   2);  // Shield
    DrawSpriteTile((x * 16) - 4, (y * 16) + 16, 14, 22, 10, false, true, 1,
                   2);     // Sword
  } else if (id_ == 0x42)  // Green soldier
  {
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 12);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 6, 20, 12, true, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 12);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 13, 22, 12, false, false, 1,
                   2);  // Shield
    DrawSpriteTile((x * 16) - 4, (y * 16) + 16, 14, 22, 12, false, true, 1,
                   2);     // Sword
  } else if (id_ == 0x43)  // Red spear soldier
  {
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 8);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 6, 20, 8, true, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 8);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 13, 22, 8, false, false, 1,
                   2);  // Shield
    DrawSpriteTile((x * 16) - 4, (y * 16) + 16, 11, 22, 8, false, true, 1,
                   2);     // Spear
  } else if (id_ == 0x44)  // Sword blue holding up
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 6, 16, 10);
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 10, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 10);  // Head
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 14, 22, 10, false, true, 1,
                   2);     // Sword
  } else if (id_ == 0x45)  // Green spear soldier
  {
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 12);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 6, 20, 12, true, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 12);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 13, 22, 12, false, false, 1,
                   2);  // Shield
    DrawSpriteTile((x * 16) - 4, (y * 16) + 16, 11, 22, 12, false, true, 1,
                   2);     // Spear
  } else if (id_ == 0x46)  // Blue archer
  {
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 10);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 6, 20, 10, true, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 10);  // Head
    DrawSpriteTile((x * 16), (y * 16) + 16, 10, 16, 10, false, false, 1,
                   1);  // Bow1
    DrawSpriteTile((x * 16) + 8, (y * 16) + 16, 10, 16, 10, true, false, 1,
                   1);     // Bow2
  } else if (id_ == 0x47)  // Green archer
  {
    DrawSpriteTile((x * 16), (y * 16) + 8, 14, 16, 12);
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 12);
    DrawSpriteTile((x * 16), (y * 16) + 16, 10, 16, 12, false, false, 1,
                   1);  // Bow1
    DrawSpriteTile((x * 16) + 8, (y * 16) + 16, 10, 16, 12, true, false, 1,
                   1);     // Bow2
  } else if (id_ == 0x48)  // Javelin soldier red
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 6, 16, 8);
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 8, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 8);  // Head
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 11, 22, 8, false, true, 1,
                   2);     // Sword
  } else if (id_ == 0x49)  // Javelin soldier red from bush
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 6, 16, 8);
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 8, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 18, 8);  // Head
    DrawSpriteTile((x * 16), (y * 16) + 24, 0, 20, 2);
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 11, 22, 8, false, true, 1,
                   2);     // Sword
  } else if (id_ == 0x4A)  // Red bomb soldier
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 6, 16, 8);
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 8, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 8);            // Head
    DrawSpriteTile((x * 16) + 8, (y * 16) - 8, 14, 22, 11);  // Bomb
  } else if (id_ == 0x4B)  // Green soldier recruit
  {
    // 0,4
    DrawSpriteTile((x * 16), (y * 16), 6, 24, 12);
    DrawSpriteTile((x * 16), (y * 16) - 10, 0, 20, 12);
  } else if (id_ == 0x4C)  // Jazzhand
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 26, 14, false, false, 6, 2);
  } else if (id_ == 0x4D)  // Rabit??
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 26, 12, false, false, 6, 2);
  } else if (id_ == 0x4E)  // Popo1
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 10);
  } else if (id_ == 0x4F)  // Popo2
  {
    DrawSpriteTile((x * 16), (y * 16), 2, 20, 10);
  } else if (id_ == 0x50)  // Canon ball
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 10);
  } else if (id_ == 0x51)  // Armos
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 28, 11, false, false, 2, 4);
  } else if (id_ == 0x53)  // Armos Knight
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 28, 10, false, false, 4, 4);
  } else if (id_ == 0x54) {
    DrawSpriteTile((x * 16), (y * 16), 2, 28, 12);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 10, 6, 28, 12);
    DrawSpriteTile((x * 16) + 16, (y * 16) + 18, 10, 28, 12);
  } else if (id_ == 0x55)  // Fireball Zora
  {
    DrawSpriteTile((x * 16), (y * 16), 4, 26, 11);
  } else if (id_ == 0x56)  // Zora
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 20, 2);
    DrawSpriteTile((x * 16), (y * 16) + 8, 8, 30, 2);
  } else if (id_ == 0x57)  // Desert Rocks
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 24, 2, false, false, 2, 4);
    DrawSpriteTile((x * 16) + 16, (y * 16), 14, 24, 2, true, false, 2, 4);
  } else if (id_ == 0x58)  // Crab
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 24, 12);
    DrawSpriteTile((x * 16) + 16, (y * 16), 14, 24, 12, true);
  } else if (id_ == 0x5B)  // Spark
  {
    DrawSpriteTile((x * 16), (y * 16), 8, 18, 4);
  } else if (id_ == 0x5C)  // Spark
  {
    DrawSpriteTile((x * 16), (y * 16), 8, 18, 4, true);
  } else if (id_ == 0x5D)  // Roller vertical1
  {
    // Subset3
    if (((y * 16) & 0x10) == 0x10) {
      DrawSpriteTile((x * 16), (y * 16), 8, 24, 11);

      for (int i = 0; i < 7; i++) {
        DrawSpriteTile((x * 16) + 8 + (i * 16), (y * 16), 9, 24, 11);
      }

      DrawSpriteTile((x * 16) + (16 * 7), (y * 16), 8, 24, 11, true);
    } else {
      DrawSpriteTile((x * 16), (y * 16), 8, 24, 11);
      DrawSpriteTile((x * 16) + 16, (y * 16), 9, 24, 11);
      DrawSpriteTile((x * 16) + 32, (y * 16), 9, 24, 11);
      DrawSpriteTile((x * 16) + 48, (y * 16), 8, 24, 11, true);
    }

  } else if (id_ == 0x5E)  // Roller vertical2
  {
    // Subset3
    if (((y * 16) & 0x10) == 0x10) {
      DrawSpriteTile((x * 16), (y * 16), 8, 24, 11);

      for (int i = 0; i < 7; i++) {
        DrawSpriteTile((x * 16) + 8 + (i * 16), (y * 16), 9, 24, 11);
      }

      DrawSpriteTile((x * 16) + (16 * 7), (y * 16), 8, 24, 11, true);
    } else {
      DrawSpriteTile((x * 16), (y * 16), 8, 24, 11);
      DrawSpriteTile((x * 16) + 16, (y * 16), 9, 24, 11);
      DrawSpriteTile((x * 16) + 32, (y * 16), 9, 24, 11);
      DrawSpriteTile((x * 16) + 48, (y * 16), 8, 24, 11, true);
    }
  } else if (id_ == 0x5F)  // Roller horizontal
  {
    if (((x * 16) & 0x10) == 0x10) {
      DrawSpriteTile((x * 16), (y * 16), 14, 24, 11);
      DrawSpriteTile((x * 16), (y * 16) + 16, 14, 25, 11);
      DrawSpriteTile((x * 16), (y * 16) + 32, 14, 25, 11);
      DrawSpriteTile((x * 16), (y * 16) + 48, 14, 24, 11, false, true);
    } else {
      for (int i = 0; i < 7; i++) {
        DrawSpriteTile((x * 16), (y * 16) + i * 16, 14, 25, 11);
      }

      DrawSpriteTile((x * 16), (y * 16), 14, 24, 11);
      DrawSpriteTile((x * 16), (y * 16) + (7 * 16), 14, 24, 11, false, true);
    }
  } else if (id_ == 0x60)  // Roller horizontal2 (right to left)
  {
    // Subset3
    if (((x * 16) & 0x10) == 0x10) {
      DrawSpriteTile((x * 16), (y * 16), 14, 24, 11);
      DrawSpriteTile((x * 16), (y * 16) + 16, 14, 25, 11);
      DrawSpriteTile((x * 16), (y * 16) + 32, 14, 25, 11);
      DrawSpriteTile((x * 16), (y * 16) + 48, 14, 24, 11, false, true);
    } else {
      for (int i = 0; i < 7; i++) {
        DrawSpriteTile((x * 16), (y * 16) + i * 16, 14, 25, 11);
      }

      DrawSpriteTile((x * 16), (y * 16), 14, 24, 11);
      DrawSpriteTile((x * 16), (y * 16) + (7 * 16), 14, 24, 11, false, true);
    }

  } else if (id_ == 0x61)  // Beamos
  {
    DrawSpriteTile((x * 16), (y * 16) - 16, 8, 20, 14, false, false, 2, 4);
    DrawSpriteTile((x * 16) + 4, (y * 16) - 8, 10, 20, 14, false, false, 1, 1);
  } else if (id_ == 0x63)  // Devalant non-shooter
  {
    DrawSpriteTile((x * 16) - 8, (y * 16) - 8, 2, 16, 2);
    DrawSpriteTile((x * 16) + 8, (y * 16) - 8, 2, 16, 2, true);
    DrawSpriteTile((x * 16) - 8, (y * 16) + 8, 2, 16, 2, false, true);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 2, 16, 2, true, true);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 10);
  } else if (id_ == 0x64)  // Devalant non-shooter
  {
    DrawSpriteTile((x * 16) - 8, (y * 16) - 8, 2, 16, 2);
    DrawSpriteTile((x * 16) + 8, (y * 16) - 8, 2, 16, 2, true);
    DrawSpriteTile((x * 16) - 8, (y * 16) + 8, 2, 16, 2, false, true);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 2, 16, 2, true, true);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 8);
  } else if (id_ == 0x66)  // Moving wall canon right
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 16, 14, true);
  } else if (id_ == 0x67)  // Moving wall canon right
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 16, 14);
  } else if (id_ == 0x68)  // Moving wall canon right
  {
    DrawSpriteTile((x * 16), (y * 16), 12, 16, 14);
  } else if (id_ == 0x69)  // Moving wall canon right
  {
    DrawSpriteTile((x * 16), (y * 16), 12, 16, 14, false, true);
  } else if (id_ == 0x6A)  // Chainball soldier
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 6, 16, 14);
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 14, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 14);             // Head
    DrawSpriteTile((x * 16) + 12, (y * 16) - 16, 10, 18, 14);  // Ball
  } else if (id_ == 0x6B)                                      // Cannon soldier
  {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 6, 16, 14);
    DrawSpriteTile((x * 16) - 4, (y * 16) + 8, 6, 20, 14, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 14);           // Head
    DrawSpriteTile((x * 16) + 12, (y * 16) + 8, 4, 18, 14);  // Cannon
  } else if (id_ == 0x6C)                                    // Mirror portal
  {
    // Useless
  } else if (id_ == 0x6D)  // Rat
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 24, 5);
  } else if (id_ == 0x6E)  // Rope
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 26, 5);
  } else if (id_ == 0x6F) {
    DrawSpriteTile((x * 16), (y * 16), 4, 24, 10);
  } else if (id_ == 0x70)  // Helma fireball
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 28, 4);
  } else if (id_ == 0x71)  // Leever
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 16, 4);
  } else if (id_ == 0x73)  // Uncle priest
  {
  } else if (id_ == 0x79)  // Bee
  {
    DrawSpriteTile((x * 16), (y * 16), 4, 14, 11, false, false, 1, 1);
  } else if (id_ == 0x7C)  // Skull head
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 16, 10);
  } else if (id_ == 0x7D)  // Big spike
  {
    DrawSpriteTile((x * 16), (y * 16), 4, 28, 11);
    DrawSpriteTile((x * 16) + 16, (y * 16), 4, 28, 11, true);
    DrawSpriteTile((x * 16), (y * 16) + 16, 4, 28, 11, false, true);
    DrawSpriteTile((x * 16) + 16, (y * 16) + 16, 4, 28, 11, true, true);
  } else if (id_ == 0x7E)  // Guruguru clockwise
  {
    DrawSpriteTile((x * 16), (y * 16) - 14, 8, 18, 4);
    DrawSpriteTile((x * 16), (y * 16) - 28, 8, 18, 4);
    DrawSpriteTile((x * 16), (y * 16) - 42, 8, 18, 4);
    DrawSpriteTile((x * 16), (y * 16) - 56, 8, 18, 4);
  } else if (id_ == 0x7F)  // Guruguru Counterclockwise
  {
    DrawSpriteTile((x * 16), (y * 16) - 14, 8, 18, 4);
    DrawSpriteTile((x * 16), (y * 16) - 28, 8, 18, 4);
    DrawSpriteTile((x * 16), (y * 16) - 42, 8, 18, 4);
    DrawSpriteTile((x * 16), (y * 16) - 56, 8, 18, 4);
  } else if (id_ == 0x80)  // Winder (moving firebar)
  {
    DrawSpriteTile((x * 16), (y * 16), 8, 18, 4);
    DrawSpriteTile((x * 16) - 14, (y * 16), 8, 18, 4);
    DrawSpriteTile((x * 16) - 28, (y * 16), 8, 18, 4);
    DrawSpriteTile((x * 16) - 42, (y * 16), 8, 18, 4);
    DrawSpriteTile((x * 16) - 56, (y * 16), 8, 18, 4);
  } else if (id_ == 0x81)  // Water tektite
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 11);
  } else if (id_ == 0x82)  // circle antifairy
  {
    // Antifairy top
    DrawSpriteTile((x * 16 + 2) - 4, (y * 16 + 8) - 16, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 4, (y * 16 + 2) - 16, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 14) - 4, (y * 16 + 8) - 16, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 4, (y * 16 + 14) - 16, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 4, (y * 16 + 8) - 16, 1, 30, 5, false, false,
                   1, 1);  // Middle
                           // Left
    DrawSpriteTile((x * 16 + 2) - 16, (y * 16 + 8) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 16, (y * 16 + 2) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 14) - 16, (y * 16 + 8) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 16, (y * 16 + 14) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 16, (y * 16 + 8) - 4, 1, 30, 5, false, false,
                   1, 1);  // Middle

    DrawSpriteTile((x * 16 + 2) - 4, (y * 16 + 8) + 8, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 4, (y * 16 + 2) + 8, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 14) - 4, (y * 16 + 8) + 8, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 4, (y * 16 + 14) + 8, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) - 4, (y * 16 + 8) + 8, 1, 30, 5, false, false,
                   1, 1);  // Middle
                           // Left
    DrawSpriteTile((x * 16 + 2) + 8, (y * 16 + 8) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) + 8, (y * 16 + 2) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 14) + 8, (y * 16 + 8) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) + 8, (y * 16 + 14) - 4, 3, 30, 5, false, false,
                   1, 1);
    DrawSpriteTile((x * 16 + 8) + 8, (y * 16 + 8) - 4, 1, 30, 5, false, false,
                   1, 1);  // Middle
  } else if (id_ == 0x83)  // Green eyegore
  {
    DrawSpriteTile((x * 16), (y * 16), 12, 24, 14, false, false, 2, 3);
    DrawSpriteTile((x * 16) + 16, (y * 16), 12, 24, 14, true, false, 1, 3);
  } else if (id_ == 0x84)  // Red eyegore
  {
    DrawSpriteTile((x * 16), (y * 16), 12, 24, 8, false, false, 2, 3);
    DrawSpriteTile((x * 16) + 16, (y * 16), 12, 24, 8, true, false, 1, 3);
  } else if (id_ == 0x85)  // Yellow stalfos
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 16, 11);
    DrawSpriteTile((x * 16), (y * 16) - 12, 0, 16, 11);  // Head
  } else if (id_ == 0x86)                                // Kodongo
  {
    DrawSpriteTile((x * 16), (y * 16), 4, 26, 14);
  } else if (id_ == 0x88)  // Mothula
  {
    DrawSpriteTile((x * 16), (y * 16), 8, 24, 14, false, false, 2, 4);
    DrawSpriteTile((x * 16) + 16, (y * 16), 8, 24, 14, true, false, 2, 4);
  } else if (id_ == 0x8A)  // Spike
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 30, 15);
  } else if (id_ == 0x8B)  // Gibdo
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 24, 14);
    DrawSpriteTile((x * 16), (y * 16) - 8, 0, 24, 14);
  } else if (id_ == 0x8C)  // Arrghus
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 24, 14, false, false, 2, 4);
    DrawSpriteTile((x * 16) + 16, (y * 16), 0, 24, 14, true, false, 2, 4);
  } else if (id_ == 0x8D)  // Arrghus spawn
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 24, 14);
  } else if (id_ == 0x8E)  // Terrorpin
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 24, 12);
  } else if (id_ == 0x8F)  // Slime
  {
    DrawSpriteTile((x * 16), (y * 16), 0, 20, 12);
  } else if (id_ == 0x90)  // Wall master
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 26, 12);
    DrawSpriteTile((x * 16) + 16, (y * 16), 15, 26, 12, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 16, (y * 16) + 8, 9, 26, 12, false, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16) + 16, 10, 27, 12, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 16, 8, 27, 12, false, false, 1, 1);
  } else if (id_ == 0x91)  // Stalfos knight
  {
    // USDASM $1EACEC frame 0, head direction 2 and SprMiscB=0: a chosen
    // visible static pose, not the initial hidden state. Paint reverse OAM
    // order so earlier entries win overlaps. OBJ palette 5 is unchanged.
    DrawSpriteTile((x * 16) + 11, (y * 16) + 16, 4, 23, 12, true, false, 1, 1);
    DrawSpriteTile((x * 16) - 3, (y * 16) + 16, 4, 23, 12, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 4, (y * 16), 2, 22, 12);
    DrawSpriteTile((x * 16) - 4, (y * 16), 1, 22, 12);
    DrawSpriteTile((x * 16) - 4, (y * 16) - 8, 4, 22, 12, false, false, 1, 1);
    DrawSpriteTile((x * 16), (y * 16) - 12, 6, 20, 12);
  } else if (id_ == 0x92)  // Helmaking
  {
    DrawSpriteTile((x * 16), (y * 16) + 32, 14, 26, 14);
    DrawSpriteTile((x * 16) + 16, (y * 16) + 32, 0, 28, 14);
    DrawSpriteTile((x * 16) + 32, (y * 16) + 32, 14, 26, 14, true);

    DrawSpriteTile((x * 16), (y * 16) + 16 + 32, 2, 28, 14);
    DrawSpriteTile((x * 16) + 16, (y * 16) + 16 + 32, 4, 28, 14);
    DrawSpriteTile((x * 16) + 32, (y * 16) + 16 + 32, 2, 28, 14, true);

    DrawSpriteTile((x * 16) + 8, (y * 16) + 32 + 32, 6, 28, 14);
    DrawSpriteTile((x * 16) + 24, (y * 16) + 32 + 32, 6, 28, 14, true);
  } else if (id_ == 0x93)  // Bumper
  {
    DrawSpriteTile((x * 16), (y * 16), 12, 30, 7);
    DrawSpriteTile((x * 16) + 16, (y * 16), 12, 30, 7, true);
    DrawSpriteTile((x * 16) + 16, (y * 16) + 16, 12, 30, 7, true, true);
    DrawSpriteTile((x * 16), (y * 16) + 16, 12, 30, 7, false, true);
  } else if (id_ == 0x95)  // Right laser eye
  {
    DrawSpriteTile((x * 16), (y * 16), 9, 28, 3, true, false, 1, 2);
    DrawSpriteTile((x * 16), (y * 16) + 16, 9, 28, 3, true, true, 1, 1);
  } else if (id_ == 0x96)  // Left laser eye
  {
    DrawSpriteTile((x * 16) + 8, (y * 16) - 4, 9, 28, 3, false, false, 1, 2);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 12, 9, 28, 3, false, true, 1, 1);
  } else if (id_ == 0x97)  // Right laser eye
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 28, 3, false, false, 2, 1);
    DrawSpriteTile((x * 16) + 16, (y * 16), 6, 28, 3, true, false, 1, 1);
  } else if (id_ == 0x98)  // Right laser eye
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 28, 3, false, true, 2, 1);
    DrawSpriteTile((x * 16) + 16, (y * 16), 6, 28, 3, true, true, 1, 1);
  } else if (id_ == 0x99) {
    DrawSpriteTile((x * 16), (y * 16), 6, 24, 12);
    DrawSpriteTile((x * 16), (y * 16) - 8, 0, 24, 12);
  } else if (id_ == 0x9A)  // Water bubble kyameron
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 24, 6);
  } else if (id_ == 0x9B)  // Water bubble kyameron
  {
    DrawSpriteTile((x * 16), (y * 16), 6, 24, 11);
    DrawSpriteTile((x * 16), (y * 16) - 8, 2, 27, 11, false, false, 2, 1);
  } else if (id_ == 0x9C)  // Water bubble kyameron
  {
    DrawSpriteTile((x * 16), (y * 16), 12, 22, 11);
    DrawSpriteTile((x * 16) + 16, (y * 16), 13, 22, 11, false, false, 1, 2);
  } else if (id_ == 0x9D)  // Babasu, visible upward frame
  {
    // USDASM $0DBCA0: two overlapping 16x16 tiles, properties $0A XOR $01
    // (OBJ page 1, palette 5). Draw the earlier OAM entry last.
    DrawSpriteTile((x * 16), (y * 16), 14, 21, 12);
    DrawSpriteTile((x * 16), (y * 16) - 8, 14, 20, 12);
  } else if (id_ == 0xA1) {
    DrawSpriteTile((x * 16) - 8, (y * 16) + 8, 6, 26, 14);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 6, 26, 14, true);
  } else if (id_ == 0xA2) {
    DrawSpriteTile((x * 16), (y * 16) + 8, 0, 24, 14, false, false, 4, 4);
  } else if (id_ == 0xA5) {
    DrawSpriteTile((x * 16), (y * 16), 0, 26, 10, false, false, 3, 2);
    DrawSpriteTile((x * 16) + 4, (y * 16) - 8, 0, 24, 10);
  } else if (id_ == 0xA6) {
    DrawSpriteTile((x * 16), (y * 16), 0, 26, 8, false, false, 3, 2);
    DrawSpriteTile((x * 16) + 4, (y * 16) - 8, 0, 24, 8);
  } else if (id_ == 0xA7) {  // Stalfos, grounded front-facing static pose
    // USDASM $0DC0F3 frame 0, head direction 2. The body entry is duplicated
    // in OAM; draw it once, then the higher-priority head.
    const int palette =
        SpriteOamRegistry::UsesAlternateStalfosPalette(id_, x) ? 8 : 10;
    DrawSpriteTile((x * 16), (y * 16), 6, 16, palette);
    DrawSpriteTile((x * 16), (y * 16) - 10, 0, 16, palette);
  } else if (id_ == 0xAC) {
    DrawSpriteTile((x * 16), (y * 16), 5, 14, 4);
  } else if (id_ == 0xAD) {
    DrawSpriteTile((x * 16), (y * 16) + 8, 14, 10, 10);
    DrawSpriteTile((x * 16), (y * 16), 12, 10, 10);
  } else if (id_ == 0xBA) {
    DrawSpriteTile((x * 16), (y * 16), 14, 14, 6);
  } else if (id_ == 0xBD) {  // Vitreous, initial eye pose
    // Prep ($06894D) shifts the origin by (+8,-8) and selects frame 4.
    // Its four large OBJs ($1DE6D6) use CHR C4/E4, page 1, palette 5.
    // The right column mirrors the left, which spans four adjacent tile rows.
    DrawSpriteTile(x * 16, y * 16 - 16, 4, 28, 12, false, false, 2, 4);
    DrawSpriteTile(x * 16 + 16, y * 16 - 16, 4, 28, 12, true, false, 2, 4);
  } else if (id_ == 0xC1 || id_ == 0x7A) {
    DrawSpriteTile((x * 16), (y * 16) - 16, 2, 24, 12, false, false, 2, 4);
    DrawSpriteTile((x * 16) + 16, (y * 16) - 16, 2, 24, 12, true, false, 2, 4);
  } else if (id_ == 0xC3) {
    DrawSpriteTile((x * 16), (y * 16), 10, 14, 12);
  } else if (id_ == 0xC4) {
    DrawSpriteTile((x * 16), (y * 16), 0, 18, 14);
    DrawSpriteTile((x * 16), (y * 16) - 8, 0, 16, 14);
  } else if (id_ == 0xC5) {
  } else if (id_ == 0xC6) {
    DrawSpriteTile((x * 16) + 4, (y * 16) + 14, 3, 30, 14, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 14, (y * 16) + 4, 3, 30, 14, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 4, (y * 16) + 2, 1, 31, 14, false, false, 1, 1);
    DrawSpriteTile((x * 16) - 6, (y * 16) + 4, 3, 30, 14, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 4, (y * 16) - 6, 3, 30, 14, false, false, 1, 1);
  } else if (id_ == 0xC7) {
    DrawSpriteTile((x * 16), (y * 16), 0, 26, 4);
    DrawSpriteTile((x * 16), (y * 16) - 10, 0, 26, 4);
    DrawSpriteTile((x * 16), (y * 16) - 20, 0, 26, 4);
    DrawSpriteTile((x * 16), (y * 16) - 30, 2, 26, 4);
  } else if (id_ == 0xC8) {
    DrawSpriteTile((x * 16), (y * 16), 12, 24, 12, false, false, 2, 3);
    DrawSpriteTile((x * 16) + 16, (y * 16), 12, 24, 12, true, false, 1, 3);
  } else if (id_ == 0xC9) {
    DrawSpriteTile((x * 16), (y * 16), 8, 28, 8, false);
    DrawSpriteTile((x * 16) + 16, (y * 16), 8, 28, 8, true);
  } else if (id_ == 0xCA) {
    DrawSpriteTile((x * 16), (y * 16), 8, 10, 10);
  } else if (id_ == 0xD0) {
    DrawSpriteTile((x * 16), (y * 16), 7, 14, 11, false, false, 3, 2);
    DrawSpriteTile((x * 16), (y * 16) - 10, 8, 12, 11);
  } else if (id_ == 0xD1) {
    DrawSpriteTile((x * 16) + 2, (y * 16) + 8, 7, 13, 11, true, true, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 2, 7, 13, 11, true, false, 1, 1);
    DrawSpriteTile((x * 16) + 14, (y * 16) + 8, 7, 13, 11, true, true, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 14, 7, 13, 11, false, true, 1, 1);
    DrawSpriteTile((x * 16) + 8, (y * 16) + 8, 7, 13, 11, false, false, 1,
                   1);  // Middle
                        // 6,7 / 13
  } else if (id_ == 0xD4) {
    DrawSpriteTile((x * 16) - 4, (y * 16), 0, 7, 7, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 4, (y * 16), 0, 7, 7, true, false, 1, 1);
  } else if (id_ == 0xE3)  // Fairy
  {
    DrawSpriteTile((x * 16), (y * 16), 10, 14, 10);
  } else if (id_ == 0xE4)  // Key
  {
    DrawSpriteTile((x * 16), (y * 16), 11, 06, 11, false, false, 1, 2);
  } else if (id_ == 0xE7)  // Mushroom
  {
    DrawSpriteTile((x * 16), (y * 16), 14, 30, 16);
  } else if (id_ == 0xE8)  // Fake ms
  {
    DrawSpriteTile((x * 16) + 4, (y * 16), 4, 31, 10, false, false, 1, 1);
    DrawSpriteTile((x * 16) + 4, (y * 16) + 8, 5, 31, 10, false, false, 1, 1);
  } else if (id_ == 0xEB) {
    DrawSpriteTile((x * 16), (y * 16), 0, 14, 5);
  } else if (id_ == 0xF2) {
    DrawSpriteTile((x * 16), (y * 16) - 16, 12, 24, 2, false, false, 2, 4);
    DrawSpriteTile((x * 16) + 16, (y * 16) - 16, 12, 24, 2, true, false, 2, 4);
  } else if (id_ == 0xF4) {
    DrawSpriteTile((x * 16), (y * 16), 12, 28, 5, false, false, 4, 4);
  } else {
    preview_placeholder_ = true;
    DrawSpriteTile((x * 16), (y * 16), 4, 4, 5);
  }

  bounding_box_.x = (lower_x_ + (x * 16));
  bounding_box_.y = (lower_y_ + (y * 16));
  bounding_box_.w = width_;
  bounding_box_.h = height_;
}

namespace {
constexpr size_t kObjTiles = 0x200;
constexpr size_t kObjTileBytes = kObjTiles * 64;
// Room and map graphics hold 512 background tiles before the OBJ tiles.
constexpr size_t kObjTileOffset = 0x200 * 64;
}  // namespace

bool ApplyPreviewArt(const SpriteOamLayout& layout,
                     std::span<const uint8_t> art,
                     std::span<uint8_t> obj_tiles) {
  if (obj_tiles.size() < kObjTileBytes) {
    return false;
  }
  const auto copy_tile = [&](size_t source, size_t tile_id) {
    if (tile_id >= kObjTiles) {
      return;
    }
    const auto tile = gfx::UnpackBppTile(art, source, 4);
    const size_t offset = (tile_id / 16) * 1024 + (tile_id % 16) * 8;
    for (size_t row = 0; row < 8; ++row) {
      std::copy_n(tile.data + row * 8, 8,
                  obj_tiles.begin() + offset + row * 128);
    }
  };
  if (layout.graphics_sheet) {
    if (art.size() != GraphicsSheetStore::kSheetBytes) {
      return false;
    }
    std::copy(art.begin(), art.end(), obj_tiles.begin());
  } else if (layout.graphics_resource != nullptr) {
    constexpr size_t kPageTiles = 0x100;
    if (art.size() != kPageTiles * 32) {
      return false;
    }
    for (size_t i = 0; i < kPageTiles; ++i) {
      copy_tile(i * 32, kPageTiles + i);
    }
  } else if (!layout.uploads.empty()) {
    if (art.size() != layout.UploadBytes()) {
      return false;
    }
    size_t source = 0;
    for (const auto& upload : layout.uploads) {
      for (size_t i = 0; i < upload.count; ++i, source += 32) {
        copy_tile(source, upload.tile + i);
      }
    }
  }
  return true;
}

void Sprite::RenderPreviewGraphics(std::span<const uint8_t> graphics,
                                   const SpriteOamLayout* layout_override,
                                   std::span<const uint8_t> graphics_resource) {
  ClearPreviewGraphics();
  if (graphics.empty()) {
    return;
  }

  std::vector<uint8_t> own_graphics;
  if (layout_override != nullptr && layout_override->sprite_id == id_ &&
      layout_override->NeedsArt()) {
    if (layout_override->graphics_sheet) {
      // Give this preview its own OBJ page. No other room sprite sees the
      // follower transfer, and no stale room tiles can bleed through.
      own_graphics.resize(kObjTileOffset + kObjTileBytes);
    } else if (graphics.size() >= kObjTileOffset + kObjTileBytes) {
      own_graphics.assign(graphics.begin(), graphics.end());
    } else {
      return;
    }
    if (!ApplyPreviewArt(
            *layout_override, graphics_resource,
            std::span(own_graphics).subspan(kObjTileOffset, kObjTileBytes))) {
      return;
    }
    graphics = own_graphics;
  }

  external_gfx_ = graphics.data();
  external_gfx_size_ = graphics.size();

  const uint8_t old_nx = nx_;
  const uint8_t old_ny = ny_;
  const int old_x = x_;
  const int old_y = y_;
  const SDL_Rect old_bounding_box = bounding_box_;

  // Sprite::Draw() was written around room/map coordinates. Normalize to the
  // preview origin instead of baking absolute room coordinates into the buffer.
  nx_ = 0;
  ny_ = 0;
  x_ = 0;
  y_ = 0;
  const bool placed_stalfos =
      id_ == 0xA7 && (layout_override == nullptr ||
                      layout_override == SpriteOamRegistry::GetLayout(id_));
  if (placed_stalfos) {
    layout_override = SpriteOamRegistry::GetLayout(id_);
  }
  const bool alternate_palette =
      placed_stalfos &&
      SpriteOamRegistry::UsesAlternateStalfosPalette(id_, old_nx);
  const auto draw_preview = [&]() {
    if (layout_override != nullptr && layout_override->sprite_id == id_) {
      // Layout entries are in OAM order: the first entry has highest priority.
      for (auto tile = layout_override->tiles.rbegin();
           tile != layout_override->tiles.rend(); ++tile) {
        if (tile->tile_id > 0x1FF || tile->palette > 7) {
          continue;
        }
        const int size = tile->size_16x16 ? 2 : 1;
        // Convert the OBJ palette to its CGRAM row using DrawSpriteTile's
        // half-palette selectors with base 112.
        DrawSpriteTile(tile->x_offset, tile->y_offset, tile->tile_id % 16,
                       tile->tile_id / 16,
                       2 + (alternate_palette ? 3 : tile->palette) * 2,
                       tile->flip_x, tile->flip_y, size, size);
      }
    } else {
      Draw();
    }
  };

  // Measure the same tile stream we render, without decoding pixels or keeping
  // a second sprite-size table. Union with the legacy extent so ordinary
  // previews retain their 64x64 layout and (16,16) anchor.
  measuring_preview_bounds_ = true;
  draw_preview();
  measuring_preview_bounds_ = false;
  // Index 0 is transparent; 0xFF remains a visible armor-palette color.
  preview_gfx_.assign(preview_bounds_.w * preview_bounds_.h, 0);
  draw_preview();

  nx_ = old_nx;
  ny_ = old_ny;
  x_ = old_x;
  y_ = old_y;
  bounding_box_ = old_bounding_box;

  external_gfx_ = nullptr;
  external_gfx_size_ = 0;
}

void Sprite::ClearPreviewGraphics() {
  preview_gfx_.clear();
  preview_placeholder_ = false;
  preview_bounds_ = kDefaultPreviewBounds;
}

void Sprite::DrawSpriteTile(int x, int y, int srcx, int srcy, int pal,
                            bool mirror_x, bool mirror_y, int sizex,
                            int sizey) {
  const bool use_external_8bpp = external_gfx_ != nullptr;
  const uint8_t* gfx_data =
      use_external_8bpp ? external_gfx_ : current_gfx_.data();
  const size_t gfx_size =
      use_external_8bpp ? external_gfx_size_ : current_gfx_.size();

  if (gfx_data == nullptr || gfx_size == 0) {
    return;
  }

  // Validate input parameters
  if (sizex <= 0 || sizey <= 0) {
    return;
  }

  if (srcx < 0 || srcy < 0 || pal < 0) {
    return;
  }

  // The OBJ sheet is 16 tiles wide and 32 rows tall. A routine that reads
  // past it is drawing some other tile, so its picture cannot be trusted.
  if (srcx + sizex > 16 || srcy + sizey > 32) {
    preview_placeholder_ = true;
  }
  int drawid_ = (srcx + (srcy * 16)) + 512;

  // Validate drawid_ is within reasonable bounds
  if (drawid_ < 0 || drawid_ > 4096) {
    return;
  }

  if (measuring_preview_bounds_) {
    const int left = std::min(preview_bounds_.x, x);
    const int top = std::min(preview_bounds_.y, y);
    const int right =
        std::max(preview_bounds_.x + preview_bounds_.w, x + sizex * 8);
    const int bottom =
        std::max(preview_bounds_.y + preview_bounds_.h, y + sizey * 8);
    preview_bounds_ = {left, top, right - left, bottom - top};
    return;
  }

  if (use_external_8bpp) {
    x -= preview_bounds_.x;
    y -= preview_bounds_.y;
  } else {
    // Packed overworld drawing keeps its fixed buffer and sentinel. Restore
    // that storage if an external preview previously enlarged this Sprite.
    preview_bounds_ = kDefaultPreviewBounds;
    if (preview_gfx_.size() != 64 * 64) {
      preview_gfx_.assign(64 * 64, 0xFF);
    }
    x += 16;
    y += 16;
  }

  if (use_external_8bpp) {
    const int width = sizex * 8;
    const int height = sizey * 8;
    constexpr int kTilesPerRow = 16;
    constexpr int kTileSize = 8;
    constexpr int kTileRowStride = 1024;
    constexpr int kPixelRowStride = 128;

    for (int dest_y = 0; dest_y < height; ++dest_y) {
      const int src_y = mirror_y ? (height - 1 - dest_y) : dest_y;
      const int src_tile_y = src_y / kTileSize;
      const int src_py = src_y % kTileSize;

      for (int dest_x = 0; dest_x < width; ++dest_x) {
        const int src_x = mirror_x ? (width - 1 - dest_x) : dest_x;
        const int src_tile_x = src_x / kTileSize;
        const int src_px = src_x % kTileSize;
        const int tile_id = drawid_ + (src_tile_y * kTilesPerRow) + src_tile_x;
        if (tile_id < 0) {
          continue;
        }

        const int tile_col = tile_id % kTilesPerRow;
        const int tile_row = tile_id / kTilesPerRow;
        const int gfx_index = (tile_row * kTileRowStride) +
                              (src_py * kPixelRowStride) +
                              (tile_col * kTileSize) + src_px;
        if (gfx_index < 0 || gfx_index >= static_cast<int>(gfx_size)) {
          continue;
        }

        const uint8_t pixel = gfx_data[gfx_index] & 0x0F;
        if (pixel == 0) {
          continue;
        }

        const int preview_x = x + dest_x;
        const int preview_y = y + dest_y;
        if (preview_x < 0 || preview_x >= preview_bounds_.w || preview_y < 0 ||
            preview_y >= preview_bounds_.h) {
          continue;
        }
        const int index = preview_x + (preview_y * preview_bounds_.w);
        if (index >= 0 && index < static_cast<int>(preview_gfx_.size())) {
          preview_gfx_[index] =
              static_cast<uint8_t>((pixel & 0x0F) + 112 + (pal * 8));
        }
      }
    }
    return;
  }

  for (auto yl = 0; yl < sizey * 8; yl++) {
    for (auto xl = 0; xl < (sizex * 8) / 2; xl++) {
      int mx = xl;
      int my = yl;

      if (mirror_x) {
        mx = (((sizex * 8) / 2) - 1) - xl;
      }
      if (mirror_y) {
        my = ((sizey * 8) - 1) - yl;
      }

      // Formula information to get tile index position in the array
      //((ID / nbrofXtiles) * (imgwidth/2) + (ID - ((ID/16)*16) ))

      int tx = ((drawid_ / 0x10) * 0x400) +
               ((drawid_ - ((drawid_ / 0x10) * 0x10)) * 8);

      // Validate graphics buffer access
      int gfx_index = tx + (yl * 0x80) + xl;
      if (gfx_index < 0 || gfx_index >= static_cast<int>(gfx_size)) {
        continue;  // Skip this pixel if out of bounds
      }

      auto pixel = gfx_data[gfx_index];
      // nx,ny = object position, xx,yy = tile position, xl,yl = pixel
      // position
      int index = (x) + (y * 64) + (mx + (my * 0x80));

      // Validate preview buffer access
      if (index >= 0 && index < static_cast<int>(preview_gfx_.size()) &&
          index <= 4096) {
        preview_gfx_[index] = (uint8_t)((pixel & 0x0F) + 112 + (pal * 8));
      }
    }
  }
}

}  // namespace zelda3
}  // namespace yaze
