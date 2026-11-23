#ifndef YAZE_TEST_UNIT_ZELDA3_ATTRACT_SCENE_TEST_DATA_H_
#define YAZE_TEST_UNIT_ZELDA3_ATTRACT_SCENE_TEST_DATA_H_

// Fixtures for attract_scene_test.cc.
//
// kAttractTestCastJson is a reduced Oracle of Secrets attract cast (seven of
// the thirteen poses, three short scenes). kAttractTestRoyalAsm and
// kAttractTestScenesAsm are the card loader, the actor window upload and the
// scene constants as the Oracle sources had them on 2026-11-22.
// kAttractTestExpectedPoses is what Oracle's
// Scripts/Generate/generate_attract_cast.py generate() returned for that
// reduced cast; the C++ generator must reproduce it byte for byte.
//
// Each literal stays below the 16 KB string limit of MSVC.

namespace yaze::zelda3::attract_test {

inline constexpr char kAttractTestCastJson[] = R"fixture({
 "schema": 1,
 "scope": "Accepted attract cast, exact native indexed pixels; no new dialogue",
 "sourceROM": "668ace0e2804ee65542a4def93e96c3f8af650c542cc59dda1d0bcacc97fe9f9",
 "actorWindowSha256": "83686acbf50b05e0eab14d10186b506bb19285d739fea19abbacc4185c73c9e6",
 "poses": {
  "farore": {
   "origin": [
    12,
    7
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "55",
     "char": 40,
     "x": 4,
     "y": 0,
     "size": 16,
     "flip": 0,
     "palette": 6
    },
    {
     "oam": 1,
     "sheet": "55",
     "char": 42,
     "x": 4,
     "y": 12,
     "size": 16,
     "flip": 0,
     "palette": 6
    }
   ],
   "indexedPixelSha256": "fb3880390a9944cb1b63a5899cd6879c2a62eeb66c1f0a6c3e25ba71147cc74b"
  },
  "ground_shadow": {
   "origin": [
    16,
    26
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "0A",
     "char": 108,
     "x": 0,
     "y": 0,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "paletteHalf": 8,
     "kind": "native_common_shadow"
    }
   ],
   "indexedPixelSha256": "7d30d8cbe97da5715f96cebda8445f84c0bc472dfb72b6895946811f1bd7064f"
  },
  "guard_north_0": {
   "origin": [
    16,
    16
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "49",
     "char": 68,
     "x": 0,
     "y": -7,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "head"
    },
    {
     "oam": 4,
     "sheet": "49",
     "char": 109,
     "x": -3,
     "y": -5,
     "size": 8,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 3,
     "sheet": "49",
     "char": 125,
     "x": -3,
     "y": 3,
     "size": 8,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 2,
     "sheet": "49",
     "char": 100,
     "x": -4,
     "y": 0,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 1,
     "sheet": "49",
     "char": 100,
     "x": 4,
     "y": 0,
     "size": 16,
     "flip": 64,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 6,
     "sheet": "49",
     "char": 110,
     "x": 12,
     "y": -10,
     "size": 8,
     "flip": 0,
     "palette": 4,
     "kind": "weapon"
    },
    {
     "oam": 5,
     "sheet": "49",
     "char": 126,
     "x": 12,
     "y": -2,
     "size": 8,
     "flip": 0,
     "palette": 4,
     "kind": "weapon"
    }
   ],
   "indexedPixelSha256": "8fc499630fea7b79e4513710e30259fa89d6390d77ca414cb422ad6d3fda5efc"
  },
  "guard_south_0": {
   "origin": [
    16,
    16
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "49",
     "char": 64,
     "x": 0,
     "y": -7,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "head"
    },
    {
     "oam": 6,
     "sheet": "49",
     "char": 72,
     "x": -4,
     "y": 0,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 5,
     "sheet": "49",
     "char": 73,
     "x": 4,
     "y": 0,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 4,
     "sheet": "49",
     "char": 109,
     "x": 10,
     "y": 2,
     "size": 8,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 3,
     "sheet": "49",
     "char": 125,
     "x": 10,
     "y": 10,
     "size": 8,
     "flip": 0,
     "palette": 4,
     "kind": "body"
    },
    {
     "oam": 2,
     "sheet": "49",
     "char": 126,
     "x": -3,
     "y": 11,
     "size": 8,
     "flip": 128,
     "palette": 4,
     "kind": "weapon"
    },
    {
     "oam": 1,
     "sheet": "49",
     "char": 110,
     "x": -3,
     "y": 19,
     "size": 8,
     "flip": 128,
     "palette": 4,
     "kind": "weapon"
    }
   ],
   "indexedPixelSha256": "c88ca1f1d23dc3575292f36986fb818b339a51d34e0b8a8cd17872a3c32be432"
  },
  "king": {
   "origin": [
    16,
    16
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "NPC",
     "char": 136,
     "x": -8,
     "y": -16,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "living_king"
    },
    {
     "oam": 1,
     "sheet": "NPC",
     "char": 136,
     "x": 8,
     "y": -16,
     "size": 16,
     "flip": 64,
     "palette": 4,
     "kind": "living_king"
    },
    {
     "oam": 2,
     "sheet": "NPC",
     "char": 138,
     "x": -8,
     "y": 0,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "living_king"
    },
    {
     "oam": 3,
     "sheet": "NPC",
     "char": 138,
     "x": 8,
     "y": 0,
     "size": 16,
     "flip": 64,
     "palette": 4,
     "kind": "living_king"
    }
   ],
   "indexedPixelSha256": "662a3ce39da9fa224be4706d8a7be0695de2e6361cd4e51ea1eae9cd012b0e8f"
  },
  "kydrog_silhouette": {
   "origin": [
    16,
    16
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "42",
     "char": 234,
     "x": 16,
     "y": 6,
     "size": 16,
     "flip": 0,
     "palette": 6,
     "kind": "kydrog"
    },
    {
     "oam": 1,
     "sheet": "42",
     "char": 232,
     "x": 0,
     "y": 6,
     "size": 16,
     "flip": 0,
     "palette": 6,
     "kind": "kydrog"
    },
    {
     "oam": 2,
     "sheet": "42",
     "char": 236,
     "x": 0,
     "y": -10,
     "size": 16,
     "flip": 0,
     "palette": 6,
     "kind": "kydrog"
    },
    {
     "oam": 3,
     "sheet": "42",
     "char": 238,
     "x": 16,
     "y": -10,
     "size": 16,
     "flip": 0,
     "palette": 6,
     "kind": "kydrog"
    },
    {
     "oam": 4,
     "sheet": "42",
     "char": 206,
     "x": 16,
     "y": -26,
     "size": 16,
     "flip": 0,
     "palette": 6,
     "kind": "kydrog"
    },
    {
     "oam": 5,
     "sheet": "42",
     "char": 204,
     "x": 0,
     "y": -26,
     "size": 16,
     "flip": 0,
     "palette": 6,
     "kind": "kydrog"
    }
   ]
  },
  "kydrog_idle": {
   "origin": [
    16,
    16
   ],
   "pieces": [
    {
     "oam": 0,
     "sheet": "42",
     "char": 234,
     "x": 16,
     "y": 6,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "kydrog"
    },
    {
     "oam": 1,
     "sheet": "42",
     "char": 232,
     "x": 0,
     "y": 6,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "kydrog"
    },
    {
     "oam": 2,
     "sheet": "42",
     "char": 236,
     "x": 0,
     "y": -10,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "kydrog"
    },
    {
     "oam": 3,
     "sheet": "42",
     "char": 238,
     "x": 16,
     "y": -10,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "kydrog"
    },
    {
     "oam": 4,
     "sheet": "42",
     "char": 206,
     "x": 16,
     "y": -26,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "kydrog"
    },
    {
     "oam": 5,
     "sheet": "42",
     "char": 204,
     "x": 0,
     "y": -26,
     "size": 16,
     "flip": 0,
     "palette": 4,
     "kind": "kydrog"
    }
   ]
  }
 },
 "scenes": [
  {
   "id": "audience",
   "room": "0x51",
   "camera": [
    128,
    64,
    256,
    224
   ],
   "actors": [
    [
     "king",
     224,
     128
    ],
    [
     "farore",
     244,
     164
    ],
    [
     "guard_north_0",
     240,
     232,
     "soldier_left"
    ]
   ],
   "tracks": [
    {
     "actor": "soldier_left",
     "t_start": "0xFFFF",
     "t_end": "0xFFFF",
     "dy": -24
    },
    {
     "actor": "soldier_left",
     "t_start": "0x01A0",
     "t_end": "0x00C0",
     "dy": 56,
     "shift": 2,
     "pose_end": "guard_south_0",
     "flags": [
      "pose_on_start"
     ]
    },
    {
     "actor": "farore",
     "t_start": "0xFFFF",
     "t_end": "0xFFFF",
     "dy": 8
    },
    {
     "actor": "farore",
     "t_start": "0x0287",
     "t_end": "0x0247",
     "dy": -8,
     "shift": 3
    }
   ]
  },
  {
   "id": "visit",
   "room": "0x61",
   "camera": [
    128,
    80,
    256,
    224
   ],
   "actors": [
    [
     "guard_north_0",
     224,
     240,
     "guard_left"
    ],
    [
     "farore",
     300,
     200
    ]
   ],
   "tracks": [
    {
     "actor": "guard_left",
     "t_start": "0xFFFF",
     "t_end": "0xFFFF",
     "dy": -12
    },
    {
     "actor": "guard_left",
     "t_start": "0x02D0",
     "t_end": "0x0260",
     "dx": 14,
     "dy": -14,
     "shift": 3
    },
    {
     "actor": "guard_left",
     "t_start": "0x0170",
     "t_end": "0x0110",
     "dy": 24,
     "shift": 2,
     "pose_end": "guard_south_0",
     "flags": [
      "pose_on_start"
     ]
    },
    {
     "actor": "farore",
     "t_start": "0x0200",
     "t_end": "0x01D0",
     "dx": 20,
     "dy": -7
    },
    {
     "actor": "farore",
     "t_start": "0x0100",
     "t_end": "0x00C0",
     "dx": -64
    },
    {
     "actor": "farore",
     "t_start": "0x0080",
     "t_end": "0x0080",
     "flags": [
      "flip_h"
     ],
     "shadow": false
    }
   ]
  },
  {
   "id": "empty",
   "room": "0x51",
   "camera": [
    128,
    64,
    256,
    224
   ],
   "actors": [
    [
     "guard_south_0",
     256,
     194,
     "knight"
    ],
    [
     "kydrog_silhouette",
     256,
     156,
     "kydrog"
    ]
   ],
   "tracks": [
    {
     "actor": "knight",
     "t_start": "0x02DE",
     "t_end": "0x02BE",
     "dy": 4,
     "shift": 3
    },
    {
     "actor": "knight",
     "t_start": "0x0330",
     "t_end": "0x0300",
     "flags": [
      "blink_out"
     ]
    },
    {
     "actor": "kydrog",
     "t_start": "0x01AE",
     "t_end": "0x018F",
     "flags": [
      "blink_in"
     ]
    },
    {
     "actor": "kydrog",
     "t_start": "0x0110",
     "t_end": "0x0110",
     "pose_end": "kydrog_idle"
    }
   ]
  }
 ]
})fixture";

inline constexpr char kAttractTestRoyalAsm[] = R"fixture(org $0CF1AE
AttractRoyal_LoadCard:
{
  ; Entry is the bank $0C attract vector, M/X=8. The room loader borrows
  ; $20/$22, so preserve both 16-bit words as the original cards did.
  ; The nested $0090E3 tilemap uploader reads bank-$00 tables through DBR.
  ; Keep the original attract caller's DBR=$00; use long local-table reads.
  PHB
  LDA.b #$00 : PHA : PLB
  LDA.b #$80 : STA.b $13 : STA.w $2100
  STZ.w $420C : STZ.b $9B
  STZ.b $99
  LDA.b #$20 : STA.b $9A
  LDA.b #$0A : STA.w $0AA4
  JSL LoadCommonSprites_long
  REP #$20
  LDA.b $20 : PHA
  LDA.b $22 : PHA
  SEP #$20
  LDA.b $23 : SEC : SBC.b #$02 : TAX
  LDA.l .entrance, X
  JSL Underworld_LoadAndDrawEntranceRoom
  REP #$20
  PLA : STA.b $22
  PLA : STA.b $20
  SEP #$20

  ; Keep each room's sub-blockset and palette. Only card 4 ($23=$03, room $61,
  ; entrance $04) loads cave main group $04 and needs the castle main group $02
  ; override; both great-hall cards ($23=$02 and $23=$04, room $51, entrance $74)
  ; already load castle main group $02.
  LDA.b $23 : CMP.b #$03 : BNE .main_gfx_ready
    LDA.b #$02 : STA.w $0AA1
  .main_gfx_ready
  STZ.w $0AAC
  LDA.b #$0E : STA.w $0AAD
  LDA.b #$03 : STA.w $0AAE
  LDA.b #$0C : STA.w $0AA3 ; spriteset $0C = $51,$43,$55,$42: slot 3 = sheet $42 (Kydrog NPC)
  JSL $00E19B ; InitializeTilesets with the loaded room's BG groups
  LDA.b #$02 : STA.w $0AA9
  INC.b $15
  JSL Underworld_LoadAllPalettes
  LDA.b $23 : CMP.b #$04 : BNE .palettes_ready
    ; Card 4 ($1C3): OBJ palette 6 ($7EC6C2-$7EC6CE) is Kydrog's Abyss
    ; silhouette (shadow black with glowing crimson eye at index 2).
    REP #$20
    LDA.w #$0000
    STA.l $7EC6C2 : STA.l $7EC6C6 : STA.l $7EC6C8
    STA.l $7EC6CA : STA.l $7EC6CC : STA.l $7EC6CE
    LDA.w #$0016 : STA.l $7EC6C4
    SEP #$20
  .palettes_ready
  JSL AttractRoyal_UploadGfx

  ; Normal intro/dungeon BG bases, after the preceding Mode7 map card.
  LDA.b #$09 : STA.b $94 : STA.w $2105
  LDA.b #$13 : STA.w $2107
  LDA.b #$03 : STA.w $2108
  LDA.b #$63 : STA.w $2109
  LDA.b #$22 : STA.w $210B
  LDA.b #$07 : STA.w $210C

  ; Scroll values are room-local modulo $200, matching the renderer's
  ; accepted 256x224 crops.
  LDA.b $23 : SEC : SBC.b #$02 : ASL A : TAX
  REP #$20
  LDA.w #$0080 : STA.b $E0 : STA.b $E2 : STA.w $011E : STA.w $0120
  LDA.l .camera_y, X : STA.b $E6 : STA.b $E8 : STA.w $0122 : STA.w $0124
  LDA.l .frames, X : STA.b $64
  SEP #$20
  LDA.b $23 : SEC : SBC.b #$02 : TAX
  LDA.l .message, X : STA.w $1CF0
  LDA.b #$01 : STA.w $1CF1
  STZ.w $1CD8
  STZ.b $50 : STZ.b $51 : STZ.b $52
  STZ.b $5E : STZ.b $5F
  LDA.b #$FF : STA.b $25
  PLB
  JMP AttractScene_AdvanceFromDungeon

  .entrance
    db $74, $04, $74 ; room $51, room $61, room $51
  .message
    db !AttractMsg_Throne, !AttractMsg_Prison, !AttractMsg_Altar
  .camera_y
    dw $0040, $0050, $0040
  .frames
    dw !AttractFrames_Throne, !AttractFrames_Prison, !AttractFrames_Altar
}

AttractRoyal_UploadGfx:
{
  ; Called only after the room/palette loader, under forced blank.
  ; M=8, X=8; DBR is preserved. DMA channel 0 matches InitializeTilesets.
  ; Card 4 ($23 == $04) uploads $1800 bytes (slots 0-2, VRAM $5000-$5BFF)
  ; so slot 3 (VRAM $5C00-$5FFF) keeps Kydrog's sheet $42 from $0AA3=$0C.
  PHB
  LDA.b #$00 : PHA : PLB
  LDA.b #$80 : STA.b $13 : STA.w $2100
  LDA.b #$80 : STA.w $2115
  LDX.b #$20
  LDA.b $23 : CMP.b #$04 : BNE .full_window
    LDX.b #$18
  .full_window
  STZ.w $4305
  STX.w $4306
  REP #$20
  LDA.w #$5000 : STA.w $2116
  LDA.w #$1801 : STA.w $4300
  LDA.w #AttractRoyal_Gfx : STA.w $4302
  SEP #$20
  LDA.b #AttractRoyal_Gfx>>16 : STA.w $4304
  LDA.b #$01 : STA.w $420B
  PLB
  RTL
}
)fixture";

inline constexpr char kAttractTestScenesAsm[] = R"fixture(; Apart of Bank 0x0C
; Module14_Attract


; Attract_LoadNewScene
;   #_0CEEEC: dw AttractScene_PolkaDots    ; 0x00
;   #_0CEEEE: dw AttractScene_WorldMap     ; 0x01
;   #_0CEEF0: dw AttractScene_ThroneRoom   ; 0x02
;   #_0CEEF2: dw AttractScene_Prison       ; 0x03
;   #_0CEEF4: dw AttractScene_AgahnimAltar ; 0x04
;   #_0CEEF6: dw AttractScene_EndOfStory   ; 0x05

; ==========================================================

LoadCommonSprites_long = $00E384
Underworld_LoadAndDrawEntranceRoom = $02C533
Underworld_SaveAndLoadLoadAllPalettes = $02C546
AttractScene_AdvanceFromDungeon = $0CEFC0
Underworld_LoadAllPalettes = $02C55E
PuppetSoldier = $1DEB84
Attract_DrawPreloadedSprite = $0CF9B5
Attract_SetUpConclusionHDMA = $0ABC33
Attract_DoTextInDungeonScene = $0CF766
Attract_FadeInStep = $0CEEA6
Attract_DrawZelda = $0CF9E8
Attract_DrawKidnappedMaiden = $0CFA30
HandleScreenFlash = $1DE9B6
FadeMusicAndResetSRAMMirror = $0CC2F0

; Island-history narration and royal attract cards.
; The storybook and the three room scenes show the history narration in
; expanded messages $1C0-$1C3 instead of $112-$115. Text approved by scawful
; 2026-09-26 (Docs/Planning/Reviews/approved_dialogue_rewrites_2026-09-26.md).
!AttractMsg_Throne    = $C1 ; message $01C1
!AttractMsg_Prison    = $C2 ; message $01C2
!AttractMsg_Altar     = $C3 ; message $01C3
; Scene lengths hold each last page about 3 seconds after its final line
; appears. The message then waits at its end; the scene timer ends the
; scene. (Measured in headless Mesen2 / yaze with the ORA flag fix.)
!AttractFrames_Throne = $0260
!AttractFrames_Prison = $02AC
!AttractFrames_Altar  = $0478

pushpc
; Attract_Initialize (vanilla code, not reassembled here).
org $0CEE58 : dw $01C0 ; @hook module=Dungeons name=AttractStorybookMessage kind=data
org $0CEE62 : dw $08C4 ; @hook module=Dungeons name=AttractStorybookFrames kind=data (tight 2-level/f swaps + ~2.5s Page 4 hold)
; AttractScene_WorldMap ($0CEF23-$0CEF38): whole-island establishing view
; panning to Kalyxo Castle (area $0B) via AttractMap_Pan ($0CFFB1 hook).
org $0CEF24 : dw $00F6 ; @hook module=Dungeons name=AttractMapZoomM7Y kind=data
org $0CEF2A : dw $0100 ; @hook module=Dungeons name=AttractMapZoomM7X kind=data
org $0CEF30 : dw $0080 ; @hook module=Dungeons name=AttractMapZoomHOFS kind=data
org $0CEF36 : dw $00C9 ; @hook module=Dungeons name=AttractMapZoomVOFS kind=data
pullpc

incsrc "Dungeons/attract_royal_scenes.asm"
)fixture";

inline constexpr char kAttractTestExpectedPoses[] =
    R"fixture(; Generated by Scripts/Generate/generate_attract_cast.py.
; Bank $58; AttractRoyal_DrawPoseLong consumes arrays with Y descending.

AttractRoyal_farore_x: db $F8,$F8
AttractRoyal_farore_y: db $F3,$E7
AttractRoyal_farore_char: db $2A,$28
AttractRoyal_farore_prop: db $3D,$3D
AttractRoyal_farore_size: db $02,$02

AttractRoyal_ground_shadow_x: db $F8
AttractRoyal_ground_shadow_y: db $FA
AttractRoyal_ground_shadow_char: db $6C
AttractRoyal_ground_shadow_prop: db $38
AttractRoyal_ground_shadow_size: db $02

AttractRoyal_guard_north_0_x: db $04,$04,$F5,$F5,$F4,$FC,$F8
AttractRoyal_guard_north_0_y: db $E6,$EE,$EB,$F3,$F0,$F0,$E9
AttractRoyal_guard_north_0_char: db $6E,$7E,$6D,$7D,$64,$64,$44
AttractRoyal_guard_north_0_prop: db $39,$39,$39,$39,$39,$79,$39
AttractRoyal_guard_north_0_size: db $00,$00,$00,$00,$02,$02,$02

AttractRoyal_guard_south_0_x: db $F4,$FC,$02,$02,$F5,$F5,$F8
AttractRoyal_guard_south_0_y: db $F0,$F0,$F2,$FA,$FB,$03,$E9
AttractRoyal_guard_south_0_char: db $48,$49,$6D,$7D,$7E,$6E,$40
AttractRoyal_guard_south_0_prop: db $39,$39,$39,$39,$B9,$B9,$39
AttractRoyal_guard_south_0_size: db $02,$02,$00,$00,$00,$00,$02

AttractRoyal_king_x: db $00,$F0,$00,$F0
AttractRoyal_king_y: db $F0,$F0,$E0,$E0
AttractRoyal_king_char: db $8A,$8A,$88,$88
AttractRoyal_king_prop: db $79,$39,$79,$39
AttractRoyal_king_size: db $02,$02,$02,$02

AttractRoyal_kydrog_silhouette_x: db $F8,$08,$08,$F8,$F8,$08
AttractRoyal_kydrog_silhouette_y: db $D6,$D6,$E6,$E6,$F6,$F6
AttractRoyal_kydrog_silhouette_char: db $CC,$CE,$EE,$EC,$E8,$EA
AttractRoyal_kydrog_silhouette_prop: db $3D,$3D,$3D,$3D,$3D,$3D
AttractRoyal_kydrog_silhouette_size: db $02,$02,$02,$02,$02,$02

AttractRoyal_kydrog_idle_x: db $F8,$08,$08,$F8,$F8,$08
AttractRoyal_kydrog_idle_y: db $D6,$D6,$E6,$E6,$F6,$F6
AttractRoyal_kydrog_idle_char: db $CC,$CE,$EE,$EC,$E8,$EA
AttractRoyal_kydrog_idle_prop: db $39,$39,$39,$39,$39,$39
AttractRoyal_kydrog_idle_size: db $02,$02,$02,$02,$02,$02

AttractRoyal_Pose_x:
  dl AttractRoyal_farore_x,AttractRoyal_ground_shadow_x,AttractRoyal_guard_north_0_x,AttractRoyal_guard_south_0_x,AttractRoyal_king_x,AttractRoyal_kydrog_silhouette_x,AttractRoyal_kydrog_idle_x

AttractRoyal_Pose_y:
  dl AttractRoyal_farore_y,AttractRoyal_ground_shadow_y,AttractRoyal_guard_north_0_y,AttractRoyal_guard_south_0_y,AttractRoyal_king_y,AttractRoyal_kydrog_silhouette_y,AttractRoyal_kydrog_idle_y

AttractRoyal_Pose_char:
  dl AttractRoyal_farore_char,AttractRoyal_ground_shadow_char,AttractRoyal_guard_north_0_char,AttractRoyal_guard_south_0_char,AttractRoyal_king_char,AttractRoyal_kydrog_silhouette_char,AttractRoyal_kydrog_idle_char

AttractRoyal_Pose_prop:
  dl AttractRoyal_farore_prop,AttractRoyal_ground_shadow_prop,AttractRoyal_guard_north_0_prop,AttractRoyal_guard_south_0_prop,AttractRoyal_king_prop,AttractRoyal_kydrog_silhouette_prop,AttractRoyal_kydrog_idle_prop

AttractRoyal_Pose_size:
  dl AttractRoyal_farore_size,AttractRoyal_ground_shadow_size,AttractRoyal_guard_north_0_size,AttractRoyal_guard_south_0_size,AttractRoyal_king_size,AttractRoyal_kydrog_silhouette_size,AttractRoyal_kydrog_idle_size

AttractRoyal_PoseCounts:
  db $02,$01,$07,$07,$04,$06,$06

AttractRoyal_Cast_audience:
  db $05,$02,$70,$A8,$00,$74,$64,$04,$60,$40,$01,$70,$A8,$01,$74,$64

AttractRoyal_Tracks_audience:
  db $00,$FF,$FF,$FF,$FF,$00,$E8,$FF,$00,$00
  db $03,$FF,$FF,$FF,$FF,$00,$E8,$FF,$00,$00
  db $00,$A0,$01,$C0,$00,$00,$38,$03,$01,$02
  db $03,$A0,$01,$C0,$00,$00,$38,$FF,$01,$02
  db $01,$FF,$FF,$FF,$FF,$00,$08,$FF,$00,$00
  db $04,$FF,$FF,$FF,$FF,$00,$08,$FF,$00,$00
  db $01,$87,$02,$47,$02,$00,$F8,$FF,$00,$03
  db $04,$87,$02,$47,$02,$00,$F8,$FF,$00,$03
  db $FF

AttractRoyal_Cast_visit:
  db $04,$02,$60,$A0,$00,$AC,$78,$01,$60,$A0,$01,$AC,$78

AttractRoyal_Tracks_visit:
  db $00,$FF,$FF,$FF,$FF,$00,$F4,$FF,$00,$00
  db $02,$FF,$FF,$FF,$FF,$00,$F4,$FF,$00,$00
  db $00,$D0,$02,$60,$02,$0E,$F2,$FF,$00,$03
  db $02,$D0,$02,$60,$02,$0E,$F2,$FF,$00,$03
  db $00,$70,$01,$10,$01,$00,$18,$03,$01,$02
  db $02,$70,$01,$10,$01,$00,$18,$FF,$01,$02
  db $01,$00,$02,$D0,$01,$14,$F9,$FF,$00,$FF
  db $03,$00,$02,$D0,$01,$14,$F9,$FF,$00,$FF
  db $01,$00,$01,$C0,$00,$C0,$00,$FF,$00,$00
  db $03,$00,$01,$C0,$00,$C0,$00,$FF,$00,$00
  db $01,$80,$00,$80,$00,$00,$00,$FF,$10,$00
  db $FF

AttractRoyal_Cast_empty:
  db $04,$03,$80,$82,$05,$80,$5C,$01,$80,$82,$01,$80,$5C

AttractRoyal_Tracks_empty:
  db $00,$DE,$02,$BE,$02,$00,$04,$FF,$00,$03
  db $02,$DE,$02,$BE,$02,$00,$04,$FF,$00,$03
  db $00,$30,$03,$00,$03,$00,$00,$FF,$02,$00
  db $02,$30,$03,$00,$03,$00,$00,$FF,$02,$00
  db $01,$AE,$01,$8F,$01,$00,$00,$FF,$04,$00
  db $03,$AE,$01,$8F,$01,$00,$00,$FF,$04,$00
  db $01,$10,$01,$10,$01,$00,$00,$06,$00,$00
  db $FF

AttractRoyal_CastPointers:
  dw AttractRoyal_Cast_audience,AttractRoyal_Cast_visit,AttractRoyal_Cast_empty

AttractRoyal_TrackPointers:
  dw AttractRoyal_Tracks_audience,AttractRoyal_Tracks_visit,AttractRoyal_Tracks_empty
)fixture";

}  // namespace yaze::zelda3::attract_test

#endif  // YAZE_TEST_UNIT_ZELDA3_ATTRACT_SCENE_TEST_DATA_H_
