#include "app/emu/video/ppu.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <vector>

#include "app/emu/memory/memory.h"

namespace yaze {
namespace emu {

// array for layer definitions per mode:
//   0-7: mode 0-7; 8: mode 1 + l3prio; 9: mode 7 + extbg

//   0-3; layers 1-4; 4: sprites; 5: nonexistent
static const int kLayersPerMode[10][12] = {
    {4, 0, 1, 4, 0, 1, 4, 2, 3, 4, 2, 3}, {4, 0, 1, 4, 0, 1, 4, 2, 4, 2, 5, 5},
    {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5}, {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
    {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5}, {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
    {4, 0, 4, 4, 0, 4, 5, 5, 5, 5, 5, 5}, {4, 4, 4, 0, 4, 5, 5, 5, 5, 5, 5, 5},
    {2, 4, 0, 1, 4, 0, 1, 4, 4, 2, 5, 5}, {4, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5, 5}};

static const int kPrioritysPerMode[10][12] = {
    {3, 1, 1, 2, 0, 0, 1, 1, 1, 0, 0, 0}, {3, 1, 1, 2, 0, 0, 1, 1, 0, 0, 5, 5},
    {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5}, {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
    {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5}, {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
    {3, 1, 2, 1, 0, 0, 5, 5, 5, 5, 5, 5}, {3, 2, 1, 0, 0, 5, 5, 5, 5, 5, 5, 5},
    {1, 3, 1, 1, 2, 0, 0, 1, 0, 0, 5, 5}, {3, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5, 5}};

static const int kLayerCountPerMode[10] = {12, 10, 8, 8, 8, 8, 6, 5, 10, 7};

static const int kBitDepthsPerMode[10][4] = {
    {2, 2, 2, 2}, {4, 4, 2, 5}, {4, 4, 5, 5}, {8, 4, 5, 5}, {8, 2, 5, 5},
    {4, 2, 5, 5}, {4, 5, 5, 5}, {8, 5, 5, 5}, {4, 4, 2, 5}, {8, 7, 5, 5}};

static const int kSpriteSizes[8][2] = {{8, 16},  {8, 32},  {8, 64},  {16, 32},
                                       {16, 64}, {32, 64}, {16, 32}, {16, 32}};

void Ppu::Reset() {
  memset(vram, 0, sizeof(vram));
  vram_pointer = 0;
  vram_increment_on_high_ = false;
  vram_increment_ = 1;
  vram_remap_mode_ = 0;
  vram_read_buffer_ = 0;
  memset(cgram, 0, sizeof(cgram));
  cgram_pointer_ = 0;
  cgram_second_write_ = false;
  cgram_buffer_ = 0;
  memset(oam, 0, sizeof(oam));
  memset(high_oam_, 0, sizeof(high_oam_));
  oam_adr_ = 0;
  oam_adr_written_ = 0;
  oam_in_high_ = false;
  oam_in_high_written_ = false;
  oam_second_write_ = false;
  oam_buffer_ = 0;
  obj_priority_ = false;
  obj_tile_adr1_ = 0;
  obj_tile_adr2_ = 0;
  obj_size_ = 0;
  obj_pixel_buffer_.fill(0);
  obj_priority_buffer_.fill(0);
  time_over_ = false;
  range_over_ = false;
  obj_interlace_ = false;
  for (int i = 0; i < 4; i++) {
    bg_layer_[i].hScroll = 0;
    bg_layer_[i].vScroll = 0;
    bg_layer_[i].tilemapWider = false;
    bg_layer_[i].tilemapHigher = false;
    bg_layer_[i].tilemapAdr = 0;
    bg_layer_[i].tileAdr = 0;
    bg_layer_[i].bigTiles = false;
    bg_layer_[i].mosaicEnabled = false;
  }
  scroll_prev_ = 0;
  scroll_prev2_ = 0;
  mosaic_size_ = 1;
  mosaic_startline_ = 1;
  for (int i = 0; i < 5; i++) {
    layer_[i].mainScreenEnabled = false;
    layer_[i].subScreenEnabled = false;
    layer_[i].mainScreenWindowed = false;
    layer_[i].subScreenWindowed = false;
  }
  memset(m7matrix, 0, sizeof(m7matrix));
  m7prev = 0;
  m7largeField = false;
  m7charFill = false;
  m7xFlip = false;
  m7yFlip = false;
  m7extBg = false;
  m7startX = 0;
  m7startY = 0;
  for (int i = 0; i < 6; i++) {
    windowLayer[i].window1enabled = false;
    windowLayer[i].window2enabled = false;
    windowLayer[i].window1inversed = false;
    windowLayer[i].window2inversed = false;
    windowLayer[i].maskLogic = 0;
  }
  window1left = 0;
  window1right = 0;
  window2left = 0;
  window2right = 0;
  clip_mode_ = 0;
  prevent_math_mode_ = 0;
  add_subscreen_ = false;
  subtract_color_ = false;
  half_color_ = false;
  memset(math_enabled_array_, 0, sizeof(math_enabled_array_));
  fixed_color_r_ = 0;
  fixed_color_g_ = 0;
  fixed_color_b_ = 0;
  forced_blank_ = true;
  brightness = 15;  // SNES hardware default is maximum brightness
  mode = 0;
  bg3priority = false;
  even_frame = false;
  pseudo_hires_ = false;
  overscan_ = false;
  frame_overscan_ = false;
  interlace = false;
  frame_interlace = false;
  direct_color_ = false;
  h_count_ = 0;
  v_count_ = 0;
  h_count_second_ = false;
  v_count_second_ = false;
  counters_latched_ = false;
  ppu1_open_bus_ = 0;
  ppu2_open_bus_ = 0;
  memset(pixelBuffer, 0, sizeof(pixelBuffer));
  last_rendered_x_ = 0;
}

void Ppu::HandleFrameStart() {
  // called at (0, 0)
  mosaic_startline_ = 1;
  range_over_ = false;
  time_over_ = false;
  even_frame = !even_frame;
}

void Ppu::StartLine(int line) {
  current_scanline_ = line;
  last_rendered_x_ = 0;
  if (line <= 0 || line > 239) {
    return;
  }

  // evaluate sprites
  obj_pixel_buffer_.fill(0);
  if (!forced_blank_)
    EvaluateSprites(line - 1);
  // actual line
  if (mode == 7)
    CalculateMode7Starts(line);
}

void Ppu::CatchUp(int h_pos) {
  // h_pos is in master cycles. 1 pixel = 4 cycles.
  // Visible pixels are 0-255, corresponding to h_pos 0-1024 roughly.
  int target_x = h_pos / 4;

  // Clamp to screen width
  if (target_x > 256)
    target_x = 256;
  if (target_x <= last_rendered_x_)
    return;

  for (int x = last_rendered_x_; x < target_x; x++) {
    HandlePixel(x, current_scanline_);
  }
  last_rendered_x_ = target_x;
}

void Ppu::RunLine(int line) {
  // Legacy wrapper - renders the whole line at once
  StartLine(line);
  CatchUp(2000);  // Ensure full line (256 pixels * 4 = 1024)
}

void Ppu::HandlePixel(int x, int y) {
  if (y <= 0 || y > 239 || x < 0 || x >= 256) {
    return;
  }
  const int row = (y - 1) + (even_frame ? 0 : 239);
  if (row < 0 || row >= 478) {
    return;
  }
  const size_t base = static_cast<size_t>(row) * 2048 +
                      static_cast<size_t>(x) * 8 +
                      static_cast<size_t>(pixelOutputFormat);
  if (base + 7 >= sizeof(pixelBuffer)) {
    return;
  }
  int r = 0, r2 = 0;
  int g = 0, g2 = 0;
  int b = 0, b2 = 0;
  if (!forced_blank_) {
    int mainLayer = GetPixel(x, y, false, &r, &g, &b);
    bool colorWindowState = GetWindowState(5, x);
    if (clip_mode_ == 3 || (clip_mode_ == 2 && colorWindowState) ||
        (clip_mode_ == 1 && !colorWindowState)) {
      r = 0;
      g = 0;
      b = 0;
    }
    int secondLayer = 5;  // backdrop
    bool mathEnabled = mainLayer < 6 && math_enabled_array_[mainLayer] &&
                       !(prevent_math_mode_ == 3 ||
                         (prevent_math_mode_ == 2 && colorWindowState) ||
                         (prevent_math_mode_ == 1 && !colorWindowState));
    if ((mathEnabled && add_subscreen_) || pseudo_hires_ || mode == 5 ||
        mode == 6) {
      secondLayer = GetPixel(x, y, true, &r2, &g2, &b2);
    }
    // TODO: subscreen pixels can be clipped to black as well
    // TODO: math for subscreen pixels (add/sub sub to main)
    if (mathEnabled) {
      if (subtract_color_) {
        r -= (add_subscreen_ && secondLayer != 5) ? r2 : fixed_color_r_;
        g -= (add_subscreen_ && secondLayer != 5) ? g2 : fixed_color_g_;
        b -= (add_subscreen_ && secondLayer != 5) ? b2 : fixed_color_b_;
      } else {
        r += (add_subscreen_ && secondLayer != 5) ? r2 : fixed_color_r_;
        g += (add_subscreen_ && secondLayer != 5) ? g2 : fixed_color_g_;
        b += (add_subscreen_ && secondLayer != 5) ? b2 : fixed_color_b_;
      }
      if (half_color_ && (secondLayer != 5 || !add_subscreen_)) {
        r >>= 1;
        g >>= 1;
        b >>= 1;
      }
      if (r > 31)
        r = 31;
      if (g > 31)
        g = 31;
      if (b > 31)
        b = 31;
      if (r < 0)
        r = 0;
      if (g < 0)
        g = 0;
      if (b < 0)
        b = 0;
    }
    if (!(pseudo_hires_ || mode == 5 || mode == 6)) {
      r2 = r;
      g2 = g;
      b2 = b;
    }
  }

  // SDL_PIXELFORMAT_ARGB8888 with pixelOutputFormat=0 (BGRX)
  // Memory layout: [B][G][R][A] at offsets 0,1,2,3 respectively
  // Convert 5-bit SNES color (0-31) to 8-bit (0-255) via (val << 3) | (val >>
  // 2) Two pixels per X position for hi-res support:
  //   pixel1 at x*8 + 0..3, pixel2 at x*8 + 4..7

  // Apply brightness
  r = r * brightness / 15;
  g = g * brightness / 15;
  b = b * brightness / 15;
  r2 = r2 * brightness / 15;
  g2 = g2 * brightness / 15;
  b2 = b2 * brightness / 15;

  // First pixel (hi-res/main screen)
  pixelBuffer[base + 0] = ((b2 << 3) | (b2 >> 2));  // Blue channel
  pixelBuffer[base + 1] = ((g2 << 3) | (g2 >> 2));  // Green channel
  pixelBuffer[base + 2] = ((r2 << 3) | (r2 >> 2));  // Red channel
  pixelBuffer[base + 3] = 0xFF;                     // Alpha (opaque)

  // Second pixel (lo-res/subscreen)
  pixelBuffer[base + 4] = ((b << 3) | (b >> 2));  // Blue channel
  pixelBuffer[base + 5] = ((g << 3) | (g >> 2));  // Green channel
  pixelBuffer[base + 6] = ((r << 3) | (r >> 2));  // Red channel
  pixelBuffer[base + 7] = 0xFF;                   // Alpha (opaque)
}

int Ppu::GetPixel(int x, int y, bool subscreen, int* r, int* g, int* b) {
  // figure out which color is on this location on main- or subscreen, sets it
  // in r, g, b
  // returns which layer it is: 0-3 for bg layer, 4 or 6 for sprites (depending
  // on palette), 5 for backdrop
  int actMode = mode == 1 && bg3priority ? 8 : mode;
  actMode = mode == 7 && m7extBg ? 9 : actMode;
  int layer = 5;
  int pixel = 0;
  for (int i = 0; i < kLayerCountPerMode[actMode]; i++) {
    int curLayer = kLayersPerMode[actMode][i];
    int curPriority = kPrioritysPerMode[actMode][i];
    bool layerActive = false;
    if (!subscreen) {
      layerActive = layer_[curLayer].mainScreenEnabled &&
                    (!layer_[curLayer].mainScreenWindowed ||
                     !GetWindowState(curLayer, x));
    } else {
      layerActive =
          layer_[curLayer].subScreenEnabled &&
          (!layer_[curLayer].subScreenWindowed || !GetWindowState(curLayer, x));
    }
    if (layerActive) {
      if (curLayer < 4) {
        // bg layer
        int lx = x;
        int ly = y;
        if (bg_layer_[curLayer].mosaicEnabled && mosaic_size_ > 1) {
          lx -= lx % mosaic_size_;
          ly -= (ly - mosaic_startline_) % mosaic_size_;
        }
        if (mode == 7) {
          pixel = GetPixelForMode7(lx, curLayer, curPriority);
        } else {
          lx += bg_layer_[curLayer].hScroll;
          if (mode == 5 || mode == 6) {
            lx *= 2;
            lx += (subscreen || bg_layer_[curLayer].mosaicEnabled) ? 0 : 1;
            if (interlace) {
              ly *= 2;
              ly += (even_frame || bg_layer_[curLayer].mosaicEnabled) ? 0 : 1;
            }
          }
          ly += bg_layer_[curLayer].vScroll;
          if (mode == 2 || mode == 4 || mode == 6) {
            HandleOPT(curLayer, &lx, &ly);
          }
          pixel =
              GetPixelForBgLayer(lx & 0x3ff, ly & 0x3ff, curLayer, curPriority);
        }
      } else {
        // get a pixel from the sprite buffer
        pixel = 0;
        if (obj_priority_buffer_[x] == curPriority)
          pixel = obj_pixel_buffer_[x];
      }
    }
    if (pixel > 0) {
      layer = curLayer;
      break;
    }
  }
  if (direct_color_ && layer < 4 && kBitDepthsPerMode[actMode][layer] == 8) {
    *r = ((pixel & 0x7) << 2) | ((pixel & 0x100) >> 7);
    *g = ((pixel & 0x38) >> 1) | ((pixel & 0x200) >> 8);
    *b = ((pixel & 0xc0) >> 3) | ((pixel & 0x400) >> 8);
  } else {
    uint16_t color = cgram[pixel & 0xff];
    *r = color & 0x1f;
    *g = (color >> 5) & 0x1f;
    *b = (color >> 10) & 0x1f;
  }
  if (layer == 4 && pixel < 0xc0)
    layer = 6;  // sprites with palette color < 0xc0
  return layer;
}

int Ppu::GetPixelForMode7(int x, int layer, bool priority) {
  uint8_t rx = m7xFlip ? 255 - x : x;
  int xPos = (m7startX + m7matrix[0] * rx) >> 8;
  int yPos = (m7startY + m7matrix[2] * rx) >> 8;
  bool outsideMap = xPos < 0 || xPos >= 1024 || yPos < 0 || yPos >= 1024;
  xPos &= 0x3ff;
  yPos &= 0x3ff;
  if (!m7largeField)
    outsideMap = false;
  uint8_t tile = outsideMap ? 0 : vram[(yPos >> 3) * 128 + (xPos >> 3)] & 0xff;
  uint8_t pixel = outsideMap && !m7charFill
                      ? 0
                      : vram[tile * 64 + (yPos & 7) * 8 + (xPos & 7)] >> 8;
  if (layer == 1) {
    if (((bool)(pixel & 0x80)) != priority)
      return 0;
    return pixel & 0x7f;
  }
  return pixel;
}

bool Ppu::GetWindowState(int layer, int x) {
  if (!windowLayer[layer].window1enabled &&
      !windowLayer[layer].window2enabled) {
    return false;
  }
  if (windowLayer[layer].window1enabled && !windowLayer[layer].window2enabled) {
    bool test = x >= window1left && x <= window1right;
    return windowLayer[layer].window1inversed ? !test : test;
  }
  if (!windowLayer[layer].window1enabled && windowLayer[layer].window2enabled) {
    bool test = x >= window2left && x <= window2right;
    return windowLayer[layer].window2inversed ? !test : test;
  }
  bool test1 = x >= window1left && x <= window1right;
  bool test2 = x >= window2left && x <= window2right;
  if (windowLayer[layer].window1inversed)
    test1 = !test1;
  if (windowLayer[layer].window2inversed)
    test2 = !test2;
  switch (windowLayer[layer].maskLogic) {
    case 0:
      return test1 || test2;
    case 1:
      return test1 && test2;
    case 2:
      return test1 != test2;
    case 3:
      return test1 == test2;
  }
  return false;
}

void Ppu::HandleOPT(int layer, int* lx, int* ly) {
  int x = *lx;
  int y = *ly;
  int column = 0;
  if (mode == 6) {
    column = ((x - (x & 0xf)) - ((bg_layer_[layer].hScroll * 2) & 0xfff0)) >> 4;
  } else {
    column = ((x - (x & 0x7)) - (bg_layer_[layer].hScroll & 0xfff8)) >> 3;
  }
  if (column > 0) {
    // fetch offset values from layer 3 tilemap
    int valid = layer == 0 ? 0x2000 : 0x4000;
    uint16_t hOffset = GetOffsetValue(column - 1, 0);
    uint16_t vOffset = 0;
    if (mode == 4) {
      if (hOffset & 0x8000) {
        vOffset = hOffset;
        hOffset = 0;
      }
    } else {
      vOffset = GetOffsetValue(column - 1, 1);
    }
    if (mode == 6) {
      // TODO: not sure if correct
      if (hOffset & valid)
        *lx = (((hOffset & 0x3f8) + (column * 8)) * 2) | (x & 0xf);
    } else {
      if (hOffset & valid)
        *lx = ((hOffset & 0x3f8) + (column * 8)) | (x & 0x7);
    }
    // TODO: not sure if correct for interlace
    if (vOffset & valid)
      *ly = (vOffset & 0x3ff) + (y - bg_layer_[layer].vScroll);
  }
}

uint16_t Ppu::GetOffsetValue(int col, int row) {
  int x = col * 8 + bg_layer_[2].hScroll;
  int y = row * 8 + bg_layer_[2].vScroll;
  int tileBits = bg_layer_[2].bigTiles ? 4 : 3;
  int tileHighBit = bg_layer_[2].bigTiles ? 0x200 : 0x100;
  uint16_t tilemapAdr =
      bg_layer_[2].tilemapAdr +
      (((y >> tileBits) & 0x1f) << 5 | ((x >> tileBits) & 0x1f));
  if ((x & tileHighBit) && bg_layer_[2].tilemapWider)
    tilemapAdr += 0x400;
  if ((y & tileHighBit) && bg_layer_[2].tilemapHigher)
    tilemapAdr += bg_layer_[2].tilemapWider ? 0x800 : 0x400;
  return vram[tilemapAdr & 0x7fff];
}

int Ppu::GetPixelForBgLayer(int x, int y, int layer, bool priority) {
  // figure out address of tilemap word and read it
  bool wideTiles = bg_layer_[layer].bigTiles || mode == 5 || mode == 6;
  int tileBitsX = wideTiles ? 4 : 3;
  int tileHighBitX = wideTiles ? 0x200 : 0x100;
  int tileBitsY = bg_layer_[layer].bigTiles ? 4 : 3;
  int tileHighBitY = bg_layer_[layer].bigTiles ? 0x200 : 0x100;
  uint16_t tilemapAdr =
      bg_layer_[layer].tilemapAdr +
      (((y >> tileBitsY) & 0x1f) << 5 | ((x >> tileBitsX) & 0x1f));
  if ((x & tileHighBitX) && bg_layer_[layer].tilemapWider)
    tilemapAdr += 0x400;
  if ((y & tileHighBitY) && bg_layer_[layer].tilemapHigher)
    tilemapAdr += bg_layer_[layer].tilemapWider ? 0x800 : 0x400;
  uint16_t tile = vram[tilemapAdr & 0x7fff];
  // check priority, get palette
  if (((bool)(tile & 0x2000)) != priority)
    return 0;  // wrong priority
  int paletteNum = (tile & 0x1c00) >> 10;
  // figure out position within tile
  int row = (tile & 0x8000) ? 7 - (y & 0x7) : (y & 0x7);
  int col = (tile & 0x4000) ? (x & 0x7) : 7 - (x & 0x7);
  int tileNum = tile & 0x3ff;
  if (wideTiles) {
    // if unflipped right half of tile, or flipped left half of tile
    if (((bool)(x & 8)) ^ ((bool)(tile & 0x4000)))
      tileNum += 1;
  }
  if (bg_layer_[layer].bigTiles) {
    // if unflipped bottom half of tile, or flipped upper half of tile
    if (((bool)(y & 8)) ^ ((bool)(tile & 0x8000)))
      tileNum += 0x10;
  }
  // read tiledata, ajust palette for mode 0
  int bitDepth = kBitDepthsPerMode[mode][layer];
  if (mode == 0)
    paletteNum += 8 * layer;
  // plane 1 (always)
  int paletteSize = 4;
  uint16_t plane1 = vram[(bg_layer_[layer].tileAdr +
                          ((tileNum & 0x3ff) * 4 * bitDepth) + row) &
                         0x7fff];
  int pixel = (plane1 >> col) & 1;
  pixel |= ((plane1 >> (8 + col)) & 1) << 1;
  // plane 2 (for 4bpp, 8bpp)
  if (bitDepth > 2) {
    paletteSize = 16;
    uint16_t plane2 = vram[(bg_layer_[layer].tileAdr +
                            ((tileNum & 0x3ff) * 4 * bitDepth) + 8 + row) &
                           0x7fff];
    pixel |= ((plane2 >> col) & 1) << 2;
    pixel |= ((plane2 >> (8 + col)) & 1) << 3;
  }
  // plane 3 & 4 (for 8bpp)
  if (bitDepth > 4) {
    paletteSize = 256;
    uint16_t plane3 = vram[(bg_layer_[layer].tileAdr +
                            ((tileNum & 0x3ff) * 4 * bitDepth) + 16 + row) &
                           0x7fff];
    pixel |= ((plane3 >> col) & 1) << 4;
    pixel |= ((plane3 >> (8 + col)) & 1) << 5;
    uint16_t plane4 = vram[(bg_layer_[layer].tileAdr +
                            ((tileNum & 0x3ff) * 4 * bitDepth) + 24 + row) &
                           0x7fff];
    pixel |= ((plane4 >> col) & 1) << 6;
    pixel |= ((plane4 >> (8 + col)) & 1) << 7;
  }
  // return cgram index, or 0 if transparent, palette number in bits 10-8 for
  // 8-color layers
  return pixel == 0 ? 0 : paletteSize * paletteNum + pixel;
}

void Ppu::EvaluateSprites(int line) {
  // TODO: rectangular sprites, wierdness with sprites at -256
  uint8_t index = obj_priority_ ? (oam_adr_ & 0xfe) : 0;
  int spritesFound = 0;
  int tilesFound = 0;
  uint8_t foundSprites[32] = {};
  // iterate over oam to find sprites in range
  for (int i = 0; i < 128; i++) {
    uint8_t y = oam[index] >> 8;
    // check if the sprite is on this line and get the sprite size
    uint8_t row = line - y;
    int spriteSize =
        kSpriteSizes[obj_size_]
                    [(high_oam_[index >> 3] >> ((index & 7) + 1)) & 1];
    int spriteHeight = obj_interlace_ ? spriteSize / 2 : spriteSize;
    if (row < spriteHeight) {
      // in y-range, get the x location, using the high bit as well
      int x = oam[index] & 0xff;
      x |= ((high_oam_[index >> 3] >> (index & 7)) & 1) << 8;
      if (x > 255)
        x -= 512;
      // if in x-range, record
      if (x > -spriteSize) {
        // break if we found 32 sprites already
        spritesFound++;
        if (spritesFound > 32) {
          range_over_ = true;
          spritesFound = 32;
          break;
        }
        foundSprites[spritesFound - 1] = index;
      }
    }
    index += 2;
  }
  // iterate over found sprites backwards to fetch max 34 tile slivers
  for (int i = spritesFound; i > 0; i--) {
    index = foundSprites[i - 1];
    uint8_t y = oam[index] >> 8;
    uint8_t row = line - y;
    int spriteSize =
        kSpriteSizes[obj_size_]
                    [(high_oam_[index >> 3] >> ((index & 7) + 1)) & 1];
    int x = oam[index] & 0xff;
    x |= ((high_oam_[index >> 3] >> (index & 7)) & 1) << 8;
    if (x > 255)
      x -= 512;
    if (x > -spriteSize) {
      // update row according to obj-interlace
      if (obj_interlace_)
        row = row * 2 + (even_frame ? 0 : 1);
      // get some data for the sprite and y-flip row if needed
      int tile = oam[index + 1] & 0xff;
      int palette = (oam[index + 1] & 0xe00) >> 9;
      bool hFlipped = oam[index + 1] & 0x4000;
      if (oam[index + 1] & 0x8000)
        row = spriteSize - 1 - row;
      // fetch all tiles in x-range
      for (int col = 0; col < spriteSize; col += 8) {
        if (col + x > -8 && col + x < 256) {
          // break if we found > 34 8*1 slivers already
          tilesFound++;
          if (tilesFound > 34) {
            time_over_ = true;
            break;
          }
          // figure out which tile this uses, looping within 16x16 pages, and
          // get it's data
          int usedCol = hFlipped ? spriteSize - 1 - col : col;
          uint8_t usedTile = (((tile >> 4) + (row / 8)) << 4) |
                             (((tile & 0xf) + (usedCol / 8)) & 0xf);
          uint16_t objAdr =
              (oam[index + 1] & 0x100) ? obj_tile_adr2_ : obj_tile_adr1_;
          uint16_t plane1 =
              vram[(objAdr + usedTile * 16 + (row & 0x7)) & 0x7fff];
          uint16_t plane2 =
              vram[(objAdr + usedTile * 16 + 8 + (row & 0x7)) & 0x7fff];
          // go over each pixel
          for (int px = 0; px < 8; px++) {
            int shift = hFlipped ? px : 7 - px;
            int pixel = (plane1 >> shift) & 1;
            pixel |= ((plane1 >> (8 + shift)) & 1) << 1;
            pixel |= ((plane2 >> shift) & 1) << 2;
            pixel |= ((plane2 >> (8 + shift)) & 1) << 3;
            // draw it in the buffer if there is a pixel here
            int screenCol = col + x + px;
            if (pixel > 0 && screenCol >= 0 && screenCol < 256) {
              obj_pixel_buffer_[screenCol] = 0x80 + 16 * palette + pixel;
              obj_priority_buffer_[screenCol] = (oam[index + 1] & 0x3000) >> 12;
            }
          }
        }
      }
      if (tilesFound > 34)
        break;  // break out of sprite-loop if max tiles found
    }
  }
}

void Ppu::CalculateMode7Starts(int y) {
  // expand 13-bit values to signed values
  int hScroll = ((int16_t)(m7matrix[6] << 3)) >> 3;
  int vScroll = ((int16_t)(m7matrix[7] << 3)) >> 3;
  int xCenter = ((int16_t)(m7matrix[4] << 3)) >> 3;
  int yCenter = ((int16_t)(m7matrix[5] << 3)) >> 3;
  // do calculation
  int clippedH = hScroll - xCenter;
  int clippedV = vScroll - yCenter;
  clippedH = (clippedH & 0x2000) ? (clippedH | ~1023) : (clippedH & 1023);
  clippedV = (clippedV & 0x2000) ? (clippedV | ~1023) : (clippedV & 1023);
  if (bg_layer_[0].mosaicEnabled && mosaic_size_ > 1) {
    y -= (y - mosaic_startline_) % mosaic_size_;
  }
  uint8_t ry = m7yFlip ? 255 - y : y;
  m7startX = (((m7matrix[0] * clippedH) & ~63) + ((m7matrix[1] * ry) & ~63) +
              ((m7matrix[1] * clippedV) & ~63) + (xCenter << 8));
  m7startY = (((m7matrix[2] * clippedH) & ~63) + ((m7matrix[3] * ry) & ~63) +
              ((m7matrix[3] * clippedV) & ~63) + (yCenter << 8));
}

void Ppu::HandleVblank() {
  // called either right after CheckOverscan at (0,225), or at (0,240)
  if (!forced_blank_) {
    oam_adr_ = oam_adr_written_;
    oam_in_high_ = oam_in_high_written_;
    oam_second_write_ = false;
  }
  frame_interlace = interlace;  // set if we have a interlaced frame

  // Debug: Dump PPU state every 120 frames (~2 seconds)
  if (enable_debug_dump_) {
    static int vblank_dump_counter = 0;
    if (++vblank_dump_counter >= 120) {
      vblank_dump_counter = 0;
      DumpState();
    }
  }
}

uint8_t Ppu::Read(uint8_t adr, bool latch) {
  switch (adr) {
    case 0x04:
    case 0x14:
    case 0x24:
    case 0x05:
    case 0x15:
    case 0x25:
    case 0x06:
    case 0x16:
    case 0x26:
    case 0x08:
    case 0x18:
    case 0x28:
    case 0x09:
    case 0x19:
    case 0x29:
    case 0x0a:
    case 0x1a:
    case 0x2a: {
      return ppu1_open_bus_;
    }
    case 0x34:
    case 0x35:
    case 0x36: {
      int result = m7matrix[0] * (m7matrix[1] >> 8);
      ppu1_open_bus_ = (result >> (8 * (adr - 0x34))) & 0xff;
      return ppu1_open_bus_;
    }
    case 0x37: {
      // TODO: only when ppulatch is set
      if (latch) {
        LatchHV();
      }
      return memory_.open_bus();
    }
    case 0x38: {
      uint8_t ret = 0;
      if (oam_in_high_) {
        ret = high_oam_[((oam_adr_ & 0xf) << 1) | oam_second_write_];
        if (oam_second_write_) {
          oam_adr_++;
          if (oam_adr_ == 0)
            oam_in_high_ = false;
        }
      } else {
        if (!oam_second_write_) {
          ret = oam[oam_adr_] & 0xff;
        } else {
          ret = oam[oam_adr_++] >> 8;
          if (oam_adr_ == 0)
            oam_in_high_ = true;
        }
      }
      oam_second_write_ = !oam_second_write_;
      ppu1_open_bus_ = ret;
      return ret;
    }
    case 0x39: {
      uint16_t val = vram_read_buffer_;
      if (!vram_increment_on_high_) {
        vram_read_buffer_ = vram[GetVramRemap() & 0x7fff];
        vram_pointer += vram_increment_;
      }
      ppu1_open_bus_ = val & 0xff;
      return val & 0xff;
    }
    case 0x3a: {
      uint16_t val = vram_read_buffer_;
      if (vram_increment_on_high_) {
        vram_read_buffer_ = vram[GetVramRemap() & 0x7fff];
        vram_pointer += vram_increment_;
      }
      ppu1_open_bus_ = val >> 8;
      return val >> 8;
    }
    case 0x3b: {
      uint8_t ret = 0;
      if (!cgram_second_write_) {
        ret = cgram[cgram_pointer_] & 0xff;
      } else {
        ret = ((cgram[cgram_pointer_++] >> 8) & 0x7f) | (ppu2_open_bus_ & 0x80);
      }
      cgram_second_write_ = !cgram_second_write_;
      ppu2_open_bus_ = ret;
      return ret;
    }
    case 0x3c: {
      uint8_t val = 0;
      if (h_count_second_) {
        val = ((h_count_ >> 8) & 1) | (ppu2_open_bus_ & 0xfe);
      } else {
        val = h_count_ & 0xff;
      }
      h_count_second_ = !h_count_second_;
      ppu2_open_bus_ = val;
      return val;
    }
    case 0x3d: {
      uint8_t val = 0;
      if (v_count_second_) {
        val = ((v_count_ >> 8) & 1) | (ppu2_open_bus_ & 0xfe);
      } else {
        val = v_count_ & 0xff;
      }
      v_count_second_ = !v_count_second_;
      ppu2_open_bus_ = val;
      return val;
    }
    case 0x3e: {
      uint8_t val = 0x1;  // ppu1 version (4 bit)
      val |= ppu1_open_bus_ & 0x10;
      val |= range_over_ << 6;
      val |= time_over_ << 7;
      ppu1_open_bus_ = val;
      return val;
    }
    case 0x3f: {
      uint8_t val = 0x3;                 // ppu2 version (4 bit)
      val |= memory_.pal_timing() << 4;  // ntsc/pal
      val |= ppu2_open_bus_ & 0x20;
      val |= counters_latched_ << 6;
      val |= even_frame << 7;
      if (latch) {
        counters_latched_ = false;
        h_count_second_ = false;
        v_count_second_ = false;
      }
      ppu2_open_bus_ = val;
      return val;
    }
    default: {
      return memory_.open_bus();
    }
  }
}

void Ppu::Write(uint8_t adr, uint8_t val) {
  switch (adr) {
    case 0x00: {
      // TODO: oam address reset when written on first line of vblank, (and when
      // forced blank is disabled?)
      brightness = val & 0xf;
      forced_blank_ = val & 0x80;
      break;
    }
    case 0x01: {
      obj_size_ = val >> 5;
      obj_tile_adr1_ = (val & 7) << 13;
      obj_tile_adr2_ = obj_tile_adr1_ + (((val & 0x18) + 8) << 9);
      break;
    }
    case 0x02: {
      oam_adr_ = val;
      oam_adr_written_ = oam_adr_;
      oam_in_high_ = oam_in_high_written_;
      oam_second_write_ = false;
      break;
    }
    case 0x03: {
      obj_priority_ = val & 0x80;
      oam_in_high_ = val & 1;
      oam_in_high_written_ = oam_in_high_;
      oam_adr_ = oam_adr_written_;
      oam_second_write_ = false;
      break;
    }
    case 0x04: {
      if (oam_in_high_) {
        high_oam_[((oam_adr_ & 0xf) << 1) | oam_second_write_] = val;
        if (oam_second_write_) {
          oam_adr_++;
          if (oam_adr_ == 0)
            oam_in_high_ = false;
        }
      } else {
        if (!oam_second_write_) {
          oam_buffer_ = val;
        } else {
          oam[oam_adr_++] = (val << 8) | oam_buffer_;
          if (oam_adr_ == 0)
            oam_in_high_ = true;
        }
      }
      oam_second_write_ = !oam_second_write_;
      break;
    }
    case 0x05: {
      mode = val & 0x7;
      bg3priority = val & 0x8;
      bg_layer_[0].bigTiles = val & 0x10;
      bg_layer_[1].bigTiles = val & 0x20;
      bg_layer_[2].bigTiles = val & 0x40;
      bg_layer_[3].bigTiles = val & 0x80;
      break;
    }
    case 0x06: {
      // TODO: mosaic line reset specifics
      bg_layer_[0].mosaicEnabled = val & 0x1;
      bg_layer_[1].mosaicEnabled = val & 0x2;
      bg_layer_[2].mosaicEnabled = val & 0x4;
      bg_layer_[3].mosaicEnabled = val & 0x8;
      mosaic_size_ = (val >> 4) + 1;
      mosaic_startline_ = memory_.v_pos();
      break;
    }
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0a: {
      bg_layer_[adr - 7].tilemapWider = val & 0x1;
      bg_layer_[adr - 7].tilemapHigher = val & 0x2;
      bg_layer_[adr - 7].tilemapAdr = (val & 0xfc) << 8;
      break;
    }
    case 0x0b: {
      bg_layer_[0].tileAdr = (val & 0xf) << 12;
      bg_layer_[1].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0c: {
      bg_layer_[2].tileAdr = (val & 0xf) << 12;
      bg_layer_[3].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0d: {
      m7matrix[6] = ((val << 8) | m7prev) & 0x1fff;
      m7prev = val;
      // fallthrough to normal layer BG-HOFS
    }
    case 0x0f:
    case 0x11:
    case 0x13: {
      bg_layer_[(adr - 0xd) / 2].hScroll =
          ((val << 8) | (scroll_prev_ & 0xf8) | (scroll_prev2_ & 0x7)) & 0x3ff;
      scroll_prev_ = val;
      scroll_prev2_ = val;
      break;
    }
    case 0x0e: {
      m7matrix[7] = ((val << 8) | m7prev) & 0x1fff;
      m7prev = val;
      // fallthrough to normal layer BG-VOFS
    }
    case 0x10:
    case 0x12:
    case 0x14: {
      bg_layer_[(adr - 0xe) / 2].vScroll = ((val << 8) | scroll_prev_) & 0x3ff;
      scroll_prev_ = val;
      break;
    }
    case 0x15: {
      if ((val & 3) == 0) {
        vram_increment_ = 1;
      } else if ((val & 3) == 1) {
        vram_increment_ = 32;
      } else {
        vram_increment_ = 128;
      }
      vram_remap_mode_ = (val & 0xc) >> 2;
      vram_increment_on_high_ = val & 0x80;
      break;
    }
    case 0x16: {
      vram_pointer = (vram_pointer & 0xff00) | val;
      vram_read_buffer_ = vram[GetVramRemap() & 0x7fff];
      break;
    }
    case 0x17: {
      vram_pointer = (vram_pointer & 0x00ff) | (val << 8);
      vram_read_buffer_ = vram[GetVramRemap() & 0x7fff];
      break;
    }
    case 0x18: {
      // TODO: vram access during rendering (also cgram and oam)
      uint16_t vramAdr = GetVramRemap();
      vram[vramAdr & 0x7fff] = (vram[vramAdr & 0x7fff] & 0xff00) | val;
      if (!vram_increment_on_high_)
        vram_pointer += vram_increment_;
      break;
    }
    case 0x19: {
      uint16_t vramAdr = GetVramRemap();
      vram[vramAdr & 0x7fff] = (vram[vramAdr & 0x7fff] & 0x00ff) | (val << 8);
      if (vram_increment_on_high_)
        vram_pointer += vram_increment_;
      break;
    }
    case 0x1a: {
      m7largeField = val & 0x80;
      m7charFill = val & 0x40;
      m7yFlip = val & 0x2;
      m7xFlip = val & 0x1;
      break;
    }
    case 0x1b:
    case 0x1c:
    case 0x1d:
    case 0x1e: {
      m7matrix[adr - 0x1b] = (val << 8) | m7prev;
      m7prev = val;
      break;
    }
    case 0x1f:
    case 0x20: {
      m7matrix[adr - 0x1b] = ((val << 8) | m7prev) & 0x1fff;
      m7prev = val;
      break;
    }
    case 0x21: {
      cgram_pointer_ = val;
      cgram_second_write_ = false;
      break;
    }
    case 0x22: {
      if (!cgram_second_write_) {
        cgram_buffer_ = val;
      } else {
        cgram[cgram_pointer_++] = (val << 8) | cgram_buffer_;
      }
      cgram_second_write_ = !cgram_second_write_;
      break;
    }
    case 0x23:
    case 0x24:
    case 0x25: {
      windowLayer[(adr - 0x23) * 2].window1inversed = val & 0x1;
      windowLayer[(adr - 0x23) * 2].window1enabled = val & 0x2;
      windowLayer[(adr - 0x23) * 2].window2inversed = val & 0x4;
      windowLayer[(adr - 0x23) * 2].window2enabled = val & 0x8;
      windowLayer[(adr - 0x23) * 2 + 1].window1inversed = val & 0x10;
      windowLayer[(adr - 0x23) * 2 + 1].window1enabled = val & 0x20;
      windowLayer[(adr - 0x23) * 2 + 1].window2inversed = val & 0x40;
      windowLayer[(adr - 0x23) * 2 + 1].window2enabled = val & 0x80;
      break;
    }
    case 0x26: {
      window1left = val;
      break;
    }
    case 0x27: {
      window1right = val;
      break;
    }
    case 0x28: {
      window2left = val;
      break;
    }
    case 0x29: {
      window2right = val;
      break;
    }
    case 0x2a: {
      windowLayer[0].maskLogic = val & 0x3;
      windowLayer[1].maskLogic = (val >> 2) & 0x3;
      windowLayer[2].maskLogic = (val >> 4) & 0x3;
      windowLayer[3].maskLogic = (val >> 6) & 0x3;
      break;
    }
    case 0x2b: {
      windowLayer[4].maskLogic = val & 0x3;
      windowLayer[5].maskLogic = (val >> 2) & 0x3;
      break;
    }
    case 0x2c: {
      layer_[0].mainScreenEnabled = val & 0x1;
      layer_[1].mainScreenEnabled = val & 0x2;
      layer_[2].mainScreenEnabled = val & 0x4;
      layer_[3].mainScreenEnabled = val & 0x8;
      layer_[4].mainScreenEnabled = val & 0x10;
      break;
    }
    case 0x2d: {
      layer_[0].subScreenEnabled = val & 0x1;
      layer_[1].subScreenEnabled = val & 0x2;
      layer_[2].subScreenEnabled = val & 0x4;
      layer_[3].subScreenEnabled = val & 0x8;
      layer_[4].subScreenEnabled = val & 0x10;
      break;
    }
    case 0x2e: {
      layer_[0].mainScreenWindowed = val & 0x1;
      layer_[1].mainScreenWindowed = val & 0x2;
      layer_[2].mainScreenWindowed = val & 0x4;
      layer_[3].mainScreenWindowed = val & 0x8;
      layer_[4].mainScreenWindowed = val & 0x10;
      break;
    }
    case 0x2f: {
      layer_[0].subScreenWindowed = val & 0x1;
      layer_[1].subScreenWindowed = val & 0x2;
      layer_[2].subScreenWindowed = val & 0x4;
      layer_[3].subScreenWindowed = val & 0x8;
      layer_[4].subScreenWindowed = val & 0x10;
      break;
    }
    case 0x30: {
      direct_color_ = val & 0x1;
      add_subscreen_ = val & 0x2;
      prevent_math_mode_ = (val & 0x30) >> 4;
      clip_mode_ = (val & 0xc0) >> 6;
      break;
    }
    case 0x31: {
      subtract_color_ = val & 0x80;
      half_color_ = val & 0x40;
      for (int i = 0; i < 6; i++) {
        math_enabled_array_[i] = val & (1 << i);
      }
      break;
    }
    case 0x32: {
      if (val & 0x80)
        fixed_color_b_ = val & 0x1f;
      if (val & 0x40)
        fixed_color_g_ = val & 0x1f;
      if (val & 0x20)
        fixed_color_r_ = val & 0x1f;
      break;
    }
    case 0x33: {
      interlace = val & 0x1;
      obj_interlace_ = val & 0x2;
      overscan_ = val & 0x4;
      pseudo_hires_ = val & 0x8;
      m7extBg = val & 0x40;
      break;
    }
    default: {
      break;
    }
  }
}

uint16_t Ppu::GetVramRemap() {
  uint16_t adr = vram_pointer;
  switch (vram_remap_mode_) {
    case 0:
      return adr;
    case 1:
      return (adr & 0xff00) | ((adr & 0xe0) >> 5) | ((adr & 0x1f) << 3);
    case 2:
      return (adr & 0xfe00) | ((adr & 0x1c0) >> 6) | ((adr & 0x3f) << 3);
    case 3:
      return (adr & 0xfc00) | ((adr & 0x380) >> 7) | ((adr & 0x7f) << 3);
  }
  return adr;
}

void Ppu::PutPixels(uint8_t* pixels) {
  for (int y = 0; y < (frame_overscan_ ? 239 : 224); y++) {
    int dest = y * 2 + (frame_overscan_ ? 2 : 16);
    int y1 = y, y2 = y + 239;
    if (!frame_interlace) {
      y1 = y + (even_frame ? 0 : 239);
      y2 = y1;
    }
    memcpy(pixels + (dest * 2048), &pixelBuffer[y1 * 2048], 2048);
    memcpy(pixels + ((dest + 1) * 2048), &pixelBuffer[y2 * 2048], 2048);
  }
  // clear top 2 lines, and following 14 and last 16 lines if not overscanning
  memset(pixels, 0, 2048 * 2);
  if (!frame_overscan_) {
    memset(pixels + (2 * 2048), 0, 2048 * 14);
    memset(pixels + (464 * 2048), 0, 2048 * 16);
  }
}

void Ppu::DumpState() const {
  printf("=== PPU State Dump ===\n");
  printf("$2100: forced_blank=%d brightness=%d\n", forced_blank_ ? 1 : 0,
         brightness);
  printf("$2105: mode=%d bg3priority=%d\n", mode, bg3priority ? 1 : 0);
  printf(
      "$212C (Main Screen): BG1=%d BG2=%d BG3=%d BG4=%d OBJ=%d\n",
      layer_[0].mainScreenEnabled ? 1 : 0, layer_[1].mainScreenEnabled ? 1 : 0,
      layer_[2].mainScreenEnabled ? 1 : 0, layer_[3].mainScreenEnabled ? 1 : 0,
      layer_[4].mainScreenEnabled ? 1 : 0);
  printf("$212D (Sub Screen): BG1=%d BG2=%d BG3=%d BG4=%d OBJ=%d\n",
         layer_[0].subScreenEnabled ? 1 : 0, layer_[1].subScreenEnabled ? 1 : 0,
         layer_[2].subScreenEnabled ? 1 : 0, layer_[3].subScreenEnabled ? 1 : 0,
         layer_[4].subScreenEnabled ? 1 : 0);
  for (int i = 0; i < 4; i++) {
    printf(
        "BG%d: tilemapAdr=$%04X tileAdr=$%04X hScroll=%d vScroll=%d "
        "bigTiles=%d\n",
        i + 1, bg_layer_[i].tilemapAdr, bg_layer_[i].tileAdr,
        bg_layer_[i].hScroll, bg_layer_[i].vScroll,
        bg_layer_[i].bigTiles ? 1 : 0);
  }
  // Check VRAM at BG1 tilemap address first to get actual palette number
  uint16_t tm_addr = bg_layer_[0].tilemapAdr;
  uint16_t first_entry = vram[tm_addr];
  int actual_pal = (first_entry >> 10) & 7;
  printf(
      "First tilemap entry: $%04X (tile=$%03X, pal=%d, pri=%d, hflip=%d, "
      "vflip=%d)\n",
      first_entry, first_entry & 0x3FF, actual_pal, (first_entry >> 13) & 1,
      (first_entry >> 14) & 1, (first_entry >> 15) & 1);
  // Check palette entries - dump palette 0 and the actual palette being used
  printf(
      "CGRAM Pal0[0-15]: %04X %04X %04X %04X %04X %04X %04X %04X "
      "%04X %04X %04X %04X %04X %04X %04X %04X\n",
      cgram[0], cgram[1], cgram[2], cgram[3], cgram[4], cgram[5], cgram[6],
      cgram[7], cgram[8], cgram[9], cgram[10], cgram[11], cgram[12], cgram[13],
      cgram[14], cgram[15]);
  // Dump the ACTUAL palette being used by the first tile
  int pal_start = actual_pal * 16;
  printf(
      "CGRAM Pal%d[0-15]: %04X %04X %04X %04X %04X %04X %04X %04X "
      "%04X %04X %04X %04X %04X %04X %04X %04X\n",
      actual_pal, cgram[pal_start], cgram[pal_start + 1], cgram[pal_start + 2],
      cgram[pal_start + 3], cgram[pal_start + 4], cgram[pal_start + 5],
      cgram[pal_start + 6], cgram[pal_start + 7], cgram[pal_start + 8],
      cgram[pal_start + 9], cgram[pal_start + 10], cgram[pal_start + 11],
      cgram[pal_start + 12], cgram[pal_start + 13], cgram[pal_start + 14],
      cgram[pal_start + 15]);
  // Check VRAM at BG1 tilemap address (first 8 words)
  printf("VRAM@$%04X (BG1 tilemap): %04X %04X %04X %04X %04X %04X %04X %04X\n",
         tm_addr, vram[tm_addr], vram[tm_addr + 1], vram[tm_addr + 2],
         vram[tm_addr + 3], vram[tm_addr + 4], vram[tm_addr + 5],
         vram[tm_addr + 6], vram[tm_addr + 7]);
  // Check actual tile data for tile index from tilemap (4bpp = 16 words/tile)
  uint16_t first_tile = vram[tm_addr] & 0x3FF;  // Lower 10 bits = tile index
  uint16_t actual_tile_addr = bg_layer_[0].tileAdr + (first_tile * 16);
  printf("Tile $%03X @ VRAM $%04X: %04X %04X %04X %04X %04X %04X %04X %04X\n",
         first_tile, actual_tile_addr, vram[actual_tile_addr & 0x7FFF],
         vram[(actual_tile_addr + 1) & 0x7FFF],
         vram[(actual_tile_addr + 2) & 0x7FFF],
         vram[(actual_tile_addr + 3) & 0x7FFF],
         vram[(actual_tile_addr + 4) & 0x7FFF],
         vram[(actual_tile_addr + 5) & 0x7FFF],
         vram[(actual_tile_addr + 6) & 0x7FFF],
         vram[(actual_tile_addr + 7) & 0x7FFF]);
  printf("=== End PPU Dump ===\n");
  fflush(stdout);
}

void Ppu::SaveState(std::ostream& stream) {
  // POD members
  stream.write(reinterpret_cast<const char*>(&frame_overscan_),
               sizeof(frame_overscan_));
  stream.write(reinterpret_cast<const char*>(&overscan_), sizeof(overscan_));
  stream.write(reinterpret_cast<const char*>(&forced_blank_),
               sizeof(forced_blank_));
  stream.write(reinterpret_cast<const char*>(&brightness), sizeof(brightness));
  stream.write(reinterpret_cast<const char*>(&mode), sizeof(mode));
  stream.write(reinterpret_cast<const char*>(&bg3priority),
               sizeof(bg3priority));
  stream.write(reinterpret_cast<const char*>(&even_frame), sizeof(even_frame));
  stream.write(reinterpret_cast<const char*>(&pseudo_hires_),
               sizeof(pseudo_hires_));
  stream.write(reinterpret_cast<const char*>(&interlace), sizeof(interlace));
  stream.write(reinterpret_cast<const char*>(&frame_interlace),
               sizeof(frame_interlace));
  stream.write(reinterpret_cast<const char*>(&direct_color_),
               sizeof(direct_color_));

  stream.write(reinterpret_cast<const char*>(&cycle_count_),
               sizeof(cycle_count_));
  stream.write(reinterpret_cast<const char*>(&current_scanline_),
               sizeof(current_scanline_));

  // Arrays
  stream.write(reinterpret_cast<const char*>(vram), sizeof(vram));
  stream.write(reinterpret_cast<const char*>(&vram_pointer),
               sizeof(vram_pointer));
  stream.write(reinterpret_cast<const char*>(&vram_increment_on_high_),
               sizeof(vram_increment_on_high_));
  stream.write(reinterpret_cast<const char*>(&vram_increment_),
               sizeof(vram_increment_));
  stream.write(reinterpret_cast<const char*>(&vram_remap_mode_),
               sizeof(vram_remap_mode_));
  stream.write(reinterpret_cast<const char*>(&vram_read_buffer_),
               sizeof(vram_read_buffer_));

  stream.write(reinterpret_cast<const char*>(cgram), sizeof(cgram));
  stream.write(reinterpret_cast<const char*>(&last_rendered_x_),
               sizeof(last_rendered_x_));
  stream.write(reinterpret_cast<const char*>(&cgram_pointer_),
               sizeof(cgram_pointer_));
  stream.write(reinterpret_cast<const char*>(&cgram_second_write_),
               sizeof(cgram_second_write_));
  stream.write(reinterpret_cast<const char*>(&cgram_buffer_),
               sizeof(cgram_buffer_));

  stream.write(reinterpret_cast<const char*>(oam), sizeof(oam));
  stream.write(reinterpret_cast<const char*>(high_oam_), sizeof(high_oam_));
  stream.write(reinterpret_cast<const char*>(&oam_adr_), sizeof(oam_adr_));
  stream.write(reinterpret_cast<const char*>(&oam_adr_written_),
               sizeof(oam_adr_written_));
  stream.write(reinterpret_cast<const char*>(&oam_in_high_),
               sizeof(oam_in_high_));
  stream.write(reinterpret_cast<const char*>(&oam_in_high_written_),
               sizeof(oam_in_high_written_));
  stream.write(reinterpret_cast<const char*>(&oam_second_write_),
               sizeof(oam_second_write_));
  stream.write(reinterpret_cast<const char*>(&oam_buffer_),
               sizeof(oam_buffer_));

  stream.write(reinterpret_cast<const char*>(&obj_priority_),
               sizeof(obj_priority_));
  stream.write(reinterpret_cast<const char*>(&obj_tile_adr1_),
               sizeof(obj_tile_adr1_));
  stream.write(reinterpret_cast<const char*>(&obj_tile_adr2_),
               sizeof(obj_tile_adr2_));
  stream.write(reinterpret_cast<const char*>(&obj_size_), sizeof(obj_size_));

  // std::array buffers
  stream.write(reinterpret_cast<const char*>(obj_pixel_buffer_.data()),
               sizeof(obj_pixel_buffer_));
  stream.write(reinterpret_cast<const char*>(obj_priority_buffer_.data()),
               sizeof(obj_priority_buffer_));

  stream.write(reinterpret_cast<const char*>(&time_over_), sizeof(time_over_));
  stream.write(reinterpret_cast<const char*>(&range_over_),
               sizeof(range_over_));
  stream.write(reinterpret_cast<const char*>(&obj_interlace_),
               sizeof(obj_interlace_));

  stream.write(reinterpret_cast<const char*>(&clip_mode_), sizeof(clip_mode_));
  stream.write(reinterpret_cast<const char*>(&prevent_math_mode_),
               sizeof(prevent_math_mode_));
  stream.write(reinterpret_cast<const char*>(math_enabled_array_),
               sizeof(math_enabled_array_));
  stream.write(reinterpret_cast<const char*>(&add_subscreen_),
               sizeof(add_subscreen_));
  stream.write(reinterpret_cast<const char*>(&subtract_color_),
               sizeof(subtract_color_));
  stream.write(reinterpret_cast<const char*>(&half_color_),
               sizeof(half_color_));
  stream.write(reinterpret_cast<const char*>(&fixed_color_r_),
               sizeof(fixed_color_r_));
  stream.write(reinterpret_cast<const char*>(&fixed_color_g_),
               sizeof(fixed_color_g_));
  stream.write(reinterpret_cast<const char*>(&fixed_color_b_),
               sizeof(fixed_color_b_));

  for (const auto& layer : layer_) {
    uint8_t flags[4] = {static_cast<uint8_t>(layer.mainScreenEnabled),
                        static_cast<uint8_t>(layer.subScreenEnabled),
                        static_cast<uint8_t>(layer.mainScreenWindowed),
                        static_cast<uint8_t>(layer.subScreenWindowed)};
    stream.write(reinterpret_cast<const char*>(flags), sizeof(flags));
  }

  stream.write(reinterpret_cast<const char*>(m7matrix), sizeof(m7matrix));
  stream.write(reinterpret_cast<const char*>(&m7prev), sizeof(m7prev));
  stream.write(reinterpret_cast<const char*>(&m7largeField),
               sizeof(m7largeField));
  stream.write(reinterpret_cast<const char*>(&m7charFill), sizeof(m7charFill));
  stream.write(reinterpret_cast<const char*>(&m7xFlip), sizeof(m7xFlip));
  stream.write(reinterpret_cast<const char*>(&m7yFlip), sizeof(m7yFlip));
  stream.write(reinterpret_cast<const char*>(&m7extBg), sizeof(m7extBg));
  stream.write(reinterpret_cast<const char*>(&m7startX), sizeof(m7startX));
  stream.write(reinterpret_cast<const char*>(&m7startY), sizeof(m7startY));

  for (const auto& win : windowLayer) {
    uint8_t encoded[5] = {static_cast<uint8_t>(win.window1enabled),
                          static_cast<uint8_t>(win.window2enabled),
                          static_cast<uint8_t>(win.window1inversed),
                          static_cast<uint8_t>(win.window2inversed),
                          win.maskLogic};
    stream.write(reinterpret_cast<const char*>(encoded), sizeof(encoded));
  }
  stream.write(reinterpret_cast<const char*>(&window1left),
               sizeof(window1left));
  stream.write(reinterpret_cast<const char*>(&window1right),
               sizeof(window1right));
  stream.write(reinterpret_cast<const char*>(&window2left),
               sizeof(window2left));
  stream.write(reinterpret_cast<const char*>(&window2right),
               sizeof(window2right));

  // BgLayer array (POD structs)
  for (const auto& bg : bg_layer_) {
    stream.write(reinterpret_cast<const char*>(&bg.hScroll),
                 sizeof(bg.hScroll));
    stream.write(reinterpret_cast<const char*>(&bg.vScroll),
                 sizeof(bg.vScroll));
    uint8_t flags[4] = {static_cast<uint8_t>(bg.tilemapWider),
                        static_cast<uint8_t>(bg.tilemapHigher),
                        static_cast<uint8_t>(bg.bigTiles),
                        static_cast<uint8_t>(bg.mosaicEnabled)};
    stream.write(reinterpret_cast<const char*>(flags), sizeof(flags));
    stream.write(reinterpret_cast<const char*>(&bg.tilemapAdr),
                 sizeof(bg.tilemapAdr));
    stream.write(reinterpret_cast<const char*>(&bg.tileAdr),
                 sizeof(bg.tileAdr));
  }

  stream.write(reinterpret_cast<const char*>(&scroll_prev_),
               sizeof(scroll_prev_));
  stream.write(reinterpret_cast<const char*>(&scroll_prev2_),
               sizeof(scroll_prev2_));
  stream.write(reinterpret_cast<const char*>(&mosaic_size_),
               sizeof(mosaic_size_));
  stream.write(reinterpret_cast<const char*>(&mosaic_startline_),
               sizeof(mosaic_startline_));

  stream.write(reinterpret_cast<const char*>(&pixelOutputFormat),
               sizeof(pixelOutputFormat));

  stream.write(reinterpret_cast<const char*>(&h_count_), sizeof(h_count_));
  stream.write(reinterpret_cast<const char*>(&v_count_), sizeof(v_count_));
  stream.write(reinterpret_cast<const char*>(&h_count_second_),
               sizeof(h_count_second_));
  stream.write(reinterpret_cast<const char*>(&v_count_second_),
               sizeof(v_count_second_));
  stream.write(reinterpret_cast<const char*>(&counters_latched_),
               sizeof(counters_latched_));
  stream.write(reinterpret_cast<const char*>(&ppu1_open_bus_),
               sizeof(ppu1_open_bus_));
  stream.write(reinterpret_cast<const char*>(&ppu2_open_bus_),
               sizeof(ppu2_open_bus_));

  stream.write(reinterpret_cast<const char*>(&tile_data_size_),
               sizeof(tile_data_size_));
  stream.write(reinterpret_cast<const char*>(&vram_base_address_),
               sizeof(vram_base_address_));
  stream.write(reinterpret_cast<const char*>(&tilemap_base_address_),
               sizeof(tilemap_base_address_));
  stream.write(reinterpret_cast<const char*>(&screen_brightness_),
               sizeof(screen_brightness_));

  stream.write(reinterpret_cast<const char*>(&bg_mode_), sizeof(bg_mode_));

  // Registers
  stream.write(reinterpret_cast<const char*>(&oam_size_), sizeof(oam_size_));
  stream.write(reinterpret_cast<const char*>(&oam_address_),
               sizeof(oam_address_));
  stream.write(reinterpret_cast<const char*>(&mosaic_), sizeof(mosaic_));
  stream.write(reinterpret_cast<const char*>(&bgsc_), sizeof(bgsc_));
  stream.write(reinterpret_cast<const char*>(&bgnba_), sizeof(bgnba_));
  stream.write(reinterpret_cast<const char*>(&bghofs_), sizeof(bghofs_));
  stream.write(reinterpret_cast<const char*>(&bgvofs_), sizeof(bgvofs_));
}

void Ppu::LoadState(std::istream& stream) {
  // POD members
  stream.read(reinterpret_cast<char*>(&frame_overscan_),
              sizeof(frame_overscan_));
  stream.read(reinterpret_cast<char*>(&overscan_), sizeof(overscan_));
  stream.read(reinterpret_cast<char*>(&forced_blank_), sizeof(forced_blank_));
  stream.read(reinterpret_cast<char*>(&brightness), sizeof(brightness));
  stream.read(reinterpret_cast<char*>(&mode), sizeof(mode));
  stream.read(reinterpret_cast<char*>(&bg3priority), sizeof(bg3priority));
  stream.read(reinterpret_cast<char*>(&even_frame), sizeof(even_frame));
  stream.read(reinterpret_cast<char*>(&pseudo_hires_), sizeof(pseudo_hires_));
  stream.read(reinterpret_cast<char*>(&interlace), sizeof(interlace));
  stream.read(reinterpret_cast<char*>(&frame_interlace),
              sizeof(frame_interlace));
  stream.read(reinterpret_cast<char*>(&direct_color_), sizeof(direct_color_));

  stream.read(reinterpret_cast<char*>(&cycle_count_), sizeof(cycle_count_));
  stream.read(reinterpret_cast<char*>(&current_scanline_),
              sizeof(current_scanline_));

  // Arrays
  stream.read(reinterpret_cast<char*>(vram), sizeof(vram));
  stream.read(reinterpret_cast<char*>(&vram_pointer), sizeof(vram_pointer));
  stream.read(reinterpret_cast<char*>(&vram_increment_on_high_),
              sizeof(vram_increment_on_high_));
  stream.read(reinterpret_cast<char*>(&vram_increment_),
              sizeof(vram_increment_));
  stream.read(reinterpret_cast<char*>(&vram_remap_mode_),
              sizeof(vram_remap_mode_));
  stream.read(reinterpret_cast<char*>(&vram_read_buffer_),
              sizeof(vram_read_buffer_));

  stream.read(reinterpret_cast<char*>(cgram), sizeof(cgram));
  stream.read(reinterpret_cast<char*>(&last_rendered_x_),
              sizeof(last_rendered_x_));
  stream.read(reinterpret_cast<char*>(&cgram_pointer_), sizeof(cgram_pointer_));
  stream.read(reinterpret_cast<char*>(&cgram_second_write_),
              sizeof(cgram_second_write_));
  stream.read(reinterpret_cast<char*>(&cgram_buffer_), sizeof(cgram_buffer_));

  stream.read(reinterpret_cast<char*>(oam), sizeof(oam));
  stream.read(reinterpret_cast<char*>(high_oam_), sizeof(high_oam_));
  stream.read(reinterpret_cast<char*>(&oam_adr_), sizeof(oam_adr_));
  stream.read(reinterpret_cast<char*>(&oam_adr_written_),
              sizeof(oam_adr_written_));
  stream.read(reinterpret_cast<char*>(&oam_in_high_), sizeof(oam_in_high_));
  stream.read(reinterpret_cast<char*>(&oam_in_high_written_),
              sizeof(oam_in_high_written_));
  stream.read(reinterpret_cast<char*>(&oam_second_write_),
              sizeof(oam_second_write_));
  stream.read(reinterpret_cast<char*>(&oam_buffer_), sizeof(oam_buffer_));

  stream.read(reinterpret_cast<char*>(&obj_priority_), sizeof(obj_priority_));
  stream.read(reinterpret_cast<char*>(&obj_tile_adr1_), sizeof(obj_tile_adr1_));
  stream.read(reinterpret_cast<char*>(&obj_tile_adr2_), sizeof(obj_tile_adr2_));
  stream.read(reinterpret_cast<char*>(&obj_size_), sizeof(obj_size_));

  // std::array buffers
  stream.read(reinterpret_cast<char*>(obj_pixel_buffer_.data()),
              sizeof(obj_pixel_buffer_));
  stream.read(reinterpret_cast<char*>(obj_priority_buffer_.data()),
              sizeof(obj_priority_buffer_));

  stream.read(reinterpret_cast<char*>(&time_over_), sizeof(time_over_));
  stream.read(reinterpret_cast<char*>(&range_over_), sizeof(range_over_));
  stream.read(reinterpret_cast<char*>(&obj_interlace_), sizeof(obj_interlace_));

  stream.read(reinterpret_cast<char*>(&clip_mode_), sizeof(clip_mode_));
  stream.read(reinterpret_cast<char*>(&prevent_math_mode_),
              sizeof(prevent_math_mode_));
  stream.read(reinterpret_cast<char*>(math_enabled_array_),
              sizeof(math_enabled_array_));
  stream.read(reinterpret_cast<char*>(&add_subscreen_), sizeof(add_subscreen_));
  stream.read(reinterpret_cast<char*>(&subtract_color_),
              sizeof(subtract_color_));
  stream.read(reinterpret_cast<char*>(&half_color_), sizeof(half_color_));
  stream.read(reinterpret_cast<char*>(&fixed_color_r_), sizeof(fixed_color_r_));
  stream.read(reinterpret_cast<char*>(&fixed_color_g_), sizeof(fixed_color_g_));
  stream.read(reinterpret_cast<char*>(&fixed_color_b_), sizeof(fixed_color_b_));

  for (auto& layer : layer_) {
    uint8_t flags[4];
    stream.read(reinterpret_cast<char*>(flags), sizeof(flags));
    layer.mainScreenEnabled = flags[0];
    layer.subScreenEnabled = flags[1];
    layer.mainScreenWindowed = flags[2];
    layer.subScreenWindowed = flags[3];
  }

  stream.read(reinterpret_cast<char*>(m7matrix), sizeof(m7matrix));
  stream.read(reinterpret_cast<char*>(&m7prev), sizeof(m7prev));
  stream.read(reinterpret_cast<char*>(&m7largeField), sizeof(m7largeField));
  stream.read(reinterpret_cast<char*>(&m7charFill), sizeof(m7charFill));
  stream.read(reinterpret_cast<char*>(&m7xFlip), sizeof(m7xFlip));
  stream.read(reinterpret_cast<char*>(&m7yFlip), sizeof(m7yFlip));
  stream.read(reinterpret_cast<char*>(&m7extBg), sizeof(m7extBg));
  stream.read(reinterpret_cast<char*>(&m7startX), sizeof(m7startX));
  stream.read(reinterpret_cast<char*>(&m7startY), sizeof(m7startY));

  for (auto& win : windowLayer) {
    uint8_t encoded[5];
    stream.read(reinterpret_cast<char*>(encoded), sizeof(encoded));
    win.window1enabled = encoded[0];
    win.window2enabled = encoded[1];
    win.window1inversed = encoded[2];
    win.window2inversed = encoded[3];
    win.maskLogic = encoded[4];
  }
  stream.read(reinterpret_cast<char*>(&window1left), sizeof(window1left));
  stream.read(reinterpret_cast<char*>(&window1right), sizeof(window1right));
  stream.read(reinterpret_cast<char*>(&window2left), sizeof(window2left));
  stream.read(reinterpret_cast<char*>(&window2right), sizeof(window2right));

  // BgLayer array (POD structs)
  for (auto& bg : bg_layer_) {
    stream.read(reinterpret_cast<char*>(&bg.hScroll), sizeof(bg.hScroll));
    stream.read(reinterpret_cast<char*>(&bg.vScroll), sizeof(bg.vScroll));
    uint8_t flags[4];
    stream.read(reinterpret_cast<char*>(flags), sizeof(flags));
    bg.tilemapWider = flags[0];
    bg.tilemapHigher = flags[1];
    bg.bigTiles = flags[2];
    bg.mosaicEnabled = flags[3];
    stream.read(reinterpret_cast<char*>(&bg.tilemapAdr), sizeof(bg.tilemapAdr));
    stream.read(reinterpret_cast<char*>(&bg.tileAdr), sizeof(bg.tileAdr));
  }

  stream.read(reinterpret_cast<char*>(&scroll_prev_), sizeof(scroll_prev_));
  stream.read(reinterpret_cast<char*>(&scroll_prev2_), sizeof(scroll_prev2_));
  stream.read(reinterpret_cast<char*>(&mosaic_size_), sizeof(mosaic_size_));
  stream.read(reinterpret_cast<char*>(&mosaic_startline_),
              sizeof(mosaic_startline_));

  stream.read(reinterpret_cast<char*>(&pixelOutputFormat),
              sizeof(pixelOutputFormat));

  stream.read(reinterpret_cast<char*>(&h_count_), sizeof(h_count_));
  stream.read(reinterpret_cast<char*>(&v_count_), sizeof(v_count_));
  stream.read(reinterpret_cast<char*>(&h_count_second_),
              sizeof(h_count_second_));
  stream.read(reinterpret_cast<char*>(&v_count_second_),
              sizeof(v_count_second_));
  stream.read(reinterpret_cast<char*>(&counters_latched_),
              sizeof(counters_latched_));
  stream.read(reinterpret_cast<char*>(&ppu1_open_bus_), sizeof(ppu1_open_bus_));
  stream.read(reinterpret_cast<char*>(&ppu2_open_bus_), sizeof(ppu2_open_bus_));

  stream.read(reinterpret_cast<char*>(&tile_data_size_),
              sizeof(tile_data_size_));
  stream.read(reinterpret_cast<char*>(&vram_base_address_),
              sizeof(vram_base_address_));
  stream.read(reinterpret_cast<char*>(&tilemap_base_address_),
              sizeof(tilemap_base_address_));
  stream.read(reinterpret_cast<char*>(&screen_brightness_),
              sizeof(screen_brightness_));

  stream.read(reinterpret_cast<char*>(&bg_mode_), sizeof(bg_mode_));

  // Registers
  stream.read(reinterpret_cast<char*>(&oam_size_), sizeof(oam_size_));
  stream.read(reinterpret_cast<char*>(&oam_address_), sizeof(oam_address_));
  stream.read(reinterpret_cast<char*>(&mosaic_), sizeof(mosaic_));
  stream.read(reinterpret_cast<char*>(&bgsc_), sizeof(bgsc_));
  stream.read(reinterpret_cast<char*>(&bgnba_), sizeof(bgnba_));
  stream.read(reinterpret_cast<char*>(&bghofs_), sizeof(bghofs_));
  stream.read(reinterpret_cast<char*>(&bgvofs_), sizeof(bgvofs_));
}
}  // namespace emu
}  // namespace yaze
