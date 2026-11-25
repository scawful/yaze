#include "app/gfx/util/zspr_loader.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "util/log.h"

namespace yaze {
namespace gfx {
namespace {

void AppendUtf8CodePoint(uint32_t cp, std::string& out) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0x10FFFFu) {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

std::string ReadUtf16LeNullTerminated(const uint8_t* data, size_t max_bytes,
                                      size_t& bytes_read) {
  std::string out;
  bytes_read = 0;
  while (bytes_read + 2 <= max_bytes) {
    const uint16_t unit = static_cast<uint16_t>(data[bytes_read]) |
                          (static_cast<uint16_t>(data[bytes_read + 1]) << 8);
    bytes_read += 2;
    if (unit == 0) {
      break;
    }
    if (unit >= 0xD800u && unit <= 0xDBFFu) {
      if (bytes_read + 2 <= max_bytes) {
        const uint16_t low = static_cast<uint16_t>(data[bytes_read]) |
                             (static_cast<uint16_t>(data[bytes_read + 1]) << 8);
        if (low >= 0xDC00u && low <= 0xDFFFu) {
          bytes_read += 2;
          const uint32_t cp =
              0x10000u + (((static_cast<uint32_t>(unit - 0xD800u)) << 10) |
                          static_cast<uint32_t>(low - 0xDC00u));
          AppendUtf8CodePoint(cp, out);
          continue;
        }
      }
      AppendUtf8CodePoint(0xFFFDu, out);
    } else if (unit >= 0xDC00u && unit <= 0xDFFFu) {
      AppendUtf8CodePoint(0xFFFDu, out);
    } else {
      AppendUtf8CodePoint(unit, out);
    }
  }
  return out;
}

uint32_t NextUtf8CodePoint(std::string_view utf8, size_t& pos) {
  if (pos >= utf8.size()) {
    return 0;
  }
  const uint8_t b0 = static_cast<uint8_t>(utf8[pos]);
  if (b0 < 0x80u) {
    ++pos;
    return b0;
  }
  auto cont = [&](size_t idx, uint8_t& out) -> bool {
    if (idx >= utf8.size()) {
      return false;
    }
    const uint8_t c = static_cast<uint8_t>(utf8[idx]);
    if ((c & 0xC0u) != 0x80u) {
      return false;
    }
    out = c & 0x3Fu;
    return true;
  };
  uint8_t b1 = 0, b2 = 0, b3 = 0;
  if ((b0 & 0xE0u) == 0xC0u && cont(pos + 1, b1)) {
    const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1Fu) << 6) | b1;
    pos += 2;
    return cp >= 0x80u ? cp : 0xFFFDu;
  }
  if ((b0 & 0xF0u) == 0xE0u && cont(pos + 1, b1) && cont(pos + 2, b2)) {
    const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
                        (static_cast<uint32_t>(b1) << 6) | b2;
    pos += 3;
    return (cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu)) ? cp : 0xFFFDu;
  }
  if ((b0 & 0xF8u) == 0xF0u && cont(pos + 1, b1) && cont(pos + 2, b2) &&
      cont(pos + 3, b3)) {
    const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07u) << 18) |
                        (static_cast<uint32_t>(b1) << 12) |
                        (static_cast<uint32_t>(b2) << 6) | b3;
    pos += 4;
    return (cp >= 0x10000u && cp <= 0x10FFFFu) ? cp : 0xFFFDu;
  }
  ++pos;
  return 0xFFFDu;
}

void AppendUtf16LeNullTerminated(std::string_view utf8,
                                 std::vector<uint8_t>& out) {
  auto push_u16 = [&](uint16_t u) {
    out.push_back(static_cast<uint8_t>(u & 0xFFu));
    out.push_back(static_cast<uint8_t>((u >> 8) & 0xFFu));
  };
  size_t pos = 0;
  while (pos < utf8.size()) {
    const uint32_t cp = NextUtf8CodePoint(utf8, pos);
    if (cp == 0) {
      continue;
    }
    if (cp <= 0xFFFFu) {
      push_u16(static_cast<uint16_t>(cp));
    } else {
      const uint32_t adj = cp - 0x10000u;
      push_u16(static_cast<uint16_t>(0xD800u + (adj >> 10)));
      push_u16(static_cast<uint16_t>(0xDC00u + (adj & 0x3FFu)));
    }
  }
  push_u16(0);
}

std::string ReadAsciiNullTerminated(const uint8_t* data, size_t max_bytes,
                                    size_t& bytes_read) {
  std::string out;
  bytes_read = 0;
  while (bytes_read < max_bytes) {
    const uint8_t b = data[bytes_read++];
    if (b == 0) {
      break;
    }
    out.push_back(static_cast<char>(b));
  }
  return out;
}

void AppendAsciiNullTerminated(std::string_view text,
                               std::vector<uint8_t>& out) {
  for (unsigned char ch : text) {
    if (ch == '\0') {
      continue;
    }
    out.push_back(ch < 0x80u ? ch : static_cast<uint8_t>('?'));
  }
  out.push_back(0);
}

}  // namespace

absl::StatusOr<ZsprData> ZsprLoader::LoadFromFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open ZSPR file: %s", path));
  }

  const std::streamsize size = file.tellg();
  if (size < 0) {
    return absl::InternalError(
        absl::StrFormat("Failed to determine ZSPR file size: %s", path));
  }
  file.seekg(0, std::ios::beg);

  std::vector<uint8_t> data(static_cast<size_t>(size));
  if (size > 0 && !file.read(reinterpret_cast<char*>(data.data()), size)) {
    return absl::InternalError(
        absl::StrFormat("Failed to read ZSPR file: %s", path));
  }

  return LoadFromData(data);
}

absl::StatusOr<ZsprData> ZsprLoader::LoadFromData(
    const std::vector<uint8_t>& data) {
  if (data.size() < kHeaderSize) {
    return absl::InvalidArgumentError(
        absl::StrFormat("ZSPR file too small: %zu bytes (minimum %zu)",
                        data.size(), kHeaderSize));
  }

  if (data[0] != 'Z' || data[1] != 'S' || data[2] != 'P' || data[3] != 'R') {
    return absl::InvalidArgumentError(
        "Invalid ZSPR file: missing magic bytes 'ZSPR'");
  }

  ZsprData zspr;
  zspr.metadata.version = data[0x04];
  const uint32_t stored_checksum = ReadU32LE(&data[0x05]);
  const uint32_t pixel_offset = ReadU32LE(&data[0x09]);
  const uint16_t pixel_length = ReadU16LE(&data[0x0D]);
  const uint32_t palette_offset = ReadU32LE(&data[0x0F]);
  const uint16_t palette_length = ReadU16LE(&data[0x13]);
  zspr.metadata.sprite_type = ReadU16LE(&data[0x15]);

  if ((pixel_length > 0 && pixel_offset < kHeaderSize) ||
      (palette_length > 0 && palette_offset < kHeaderSize)) {
    return absl::InvalidArgumentError(
        "Invalid ZSPR header: data offset overlaps header");
  }

  if (static_cast<uint64_t>(pixel_offset) + pixel_length > data.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "ZSPR sprite data extends beyond file: offset=0x%X, size=%u, "
        "file_size=%zu",
        pixel_offset, pixel_length, data.size()));
  }

  if (static_cast<uint64_t>(palette_offset) + palette_length > data.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "ZSPR palette data extends beyond file: offset=0x%X, size=%u, "
        "file_size=%zu",
        palette_offset, palette_length, data.size()));
  }

  if (stored_checksum != 0 && !ValidateChecksum(data)) {
    LOG_WARN("ZsprLoader",
             "ZSPR checksum mismatch (stored 0x%08X, expected 0x%08X)",
             stored_checksum, CalculateChecksum(data));
  }

  size_t string_end = data.size();
  if (pixel_length > 0) {
    string_end = std::min<size_t>(string_end, pixel_offset);
  }
  if (palette_length > 0) {
    string_end = std::min<size_t>(string_end, palette_offset);
  }

  size_t string_offset = kHeaderSize;
  size_t bytes_read = 0;

  if (string_offset < string_end) {
    zspr.metadata.display_name = ReadUtf16LeNullTerminated(
        &data[string_offset], string_end - string_offset, bytes_read);
    string_offset += bytes_read;
  }

  if (string_offset < string_end) {
    zspr.metadata.author = ReadUtf16LeNullTerminated(
        &data[string_offset], string_end - string_offset, bytes_read);
    string_offset += bytes_read;
  }

  if (string_offset < string_end) {
    zspr.metadata.author_rom_name = ReadAsciiNullTerminated(
        &data[string_offset], string_end - string_offset, bytes_read);
    string_offset += bytes_read;
  }

  zspr.sprite_data.assign(data.begin() + pixel_offset,
                          data.begin() + pixel_offset + pixel_length);

  if (zspr.is_link_sprite() && pixel_length != kExpectedSpriteDataSize) {
    LOG_WARN("ZsprLoader",
             "Unexpected sprite data size for Link sprite: %u (expected %zu)",
             pixel_length, kExpectedSpriteDataSize);
  }

  if (palette_length >= kFullPaletteDataSize) {
    zspr.palette_data.assign(
        data.begin() + palette_offset,
        data.begin() + palette_offset + kExpectedPaletteDataSize);
    zspr.glove_colors[0] =
        ReadU16LE(&data[palette_offset + kExpectedPaletteDataSize]);
    zspr.glove_colors[1] =
        ReadU16LE(&data[palette_offset + kExpectedPaletteDataSize + 2]);
  } else if (palette_length == kExpectedPaletteDataSize) {
    zspr.palette_data.assign(
        data.begin() + palette_offset,
        data.begin() + palette_offset + kExpectedPaletteDataSize);
    const size_t glove_offset = palette_offset + kExpectedPaletteDataSize;
    if (glove_offset + kGloveDataSize <= data.size()) {
      zspr.glove_colors[0] = ReadU16LE(&data[glove_offset]);
      zspr.glove_colors[1] = ReadU16LE(&data[glove_offset + 2]);
    }
  } else {
    zspr.palette_data.assign(data.begin() + palette_offset,
                             data.begin() + palette_offset + palette_length);
  }

  return zspr;
}

absl::StatusOr<std::vector<uint8_t>> ZsprLoader::Serialize(
    const ZsprData& zspr) {
  if (zspr.sprite_data.empty() || zspr.sprite_data.size() > 0xFFFFu) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid ZSPR sprite data size: %zu", zspr.sprite_data.size()));
  }
  if (zspr.is_link_sprite() &&
      zspr.sprite_data.size() != kExpectedSpriteDataSize) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Link ZSPR requires %zu sprite bytes (got %zu)",
                        kExpectedSpriteDataSize, zspr.sprite_data.size()));
  }
  if (zspr.palette_data.size() < kExpectedPaletteDataSize) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "ZSPR palette data must be at least %zu bytes (got %zu)",
        kExpectedPaletteDataSize, zspr.palette_data.size()));
  }

  std::vector<uint8_t> strings;
  AppendUtf16LeNullTerminated(zspr.metadata.display_name, strings);
  AppendUtf16LeNullTerminated(zspr.metadata.author, strings);
  AppendAsciiNullTerminated(zspr.metadata.author_rom_name, strings);

  const uint32_t pixel_offset =
      static_cast<uint32_t>(kHeaderSize + strings.size());
  const uint16_t pixel_length = static_cast<uint16_t>(zspr.sprite_data.size());
  const uint32_t palette_offset = pixel_offset + pixel_length;
  const uint16_t palette_length = static_cast<uint16_t>(kFullPaletteDataSize);
  const uint8_t version =
      zspr.metadata.version == 0 ? kCurrentVersion : zspr.metadata.version;

  std::vector<uint8_t> out;
  out.reserve(palette_offset + palette_length);

  // 29-byte header (0x00..0x1C)
  out.push_back('Z');
  out.push_back('S');
  out.push_back('P');
  out.push_back('R');
  out.push_back(version);
  // Checksum seed bytes at [0x05..0x08]: 0x00, 0x00, 0xFF, 0xFF
  out.push_back(0x00);
  out.push_back(0x00);
  out.push_back(0xFF);
  out.push_back(0xFF);
  WriteU32LE(out, pixel_offset);
  WriteU16LE(out, pixel_length);
  WriteU32LE(out, palette_offset);
  WriteU16LE(out, palette_length);
  WriteU16LE(out, zspr.metadata.sprite_type);
  for (int i = 0; i < 6; ++i) {
    out.push_back(0x00);
  }

  out.insert(out.end(), strings.begin(), strings.end());
  out.insert(out.end(), zspr.sprite_data.begin(), zspr.sprite_data.end());
  out.insert(out.end(), zspr.palette_data.begin(),
             zspr.palette_data.begin() + kExpectedPaletteDataSize);
  WriteU16LE(out, zspr.glove_colors[0]);
  WriteU16LE(out, zspr.glove_colors[1]);

  const uint32_t checksum = CalculateChecksum(out);
  out[0x05] = static_cast<uint8_t>(checksum & 0xFFu);
  out[0x06] = static_cast<uint8_t>((checksum >> 8) & 0xFFu);
  out[0x07] = static_cast<uint8_t>((checksum >> 16) & 0xFFu);
  out[0x08] = static_cast<uint8_t>((checksum >> 24) & 0xFFu);

  return out;
}

absl::Status ZsprLoader::SaveToFile(const std::string& path,
                                    const ZsprData& zspr) {
  if (path.empty()) {
    return absl::InvalidArgumentError("Output ZSPR path cannot be empty");
  }
  auto serialized = Serialize(zspr);
  if (!serialized.ok()) {
    return serialized.status();
  }
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Could not open ZSPR path for writing: %s", path));
  }
  file.write(reinterpret_cast<const char*>(serialized->data()),
             static_cast<std::streamsize>(serialized->size()));
  if (!file.good()) {
    return absl::DataLossError(
        absl::StrFormat("Failed writing ZSPR file: %s", path));
  }
  return absl::OkStatus();
}

absl::StatusOr<ZsprData> ZsprLoader::ExtractFromRom(const Rom& rom,
                                                    const ZsprMetadata& meta) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (rom.size() < kLinkGfxBaseUS + kExpectedSpriteDataSize) {
    return absl::OutOfRangeError(
        "ROM too small to read Link sprite graphics at 0x080000");
  }
  if (rom.size() < kLinkPaletteBaseUS + kExpectedPaletteDataSize) {
    return absl::OutOfRangeError(
        "ROM too small to read Link mail palettes at 0x0DD308");
  }
  if (rom.size() < kLinkGloveColorsOffsetUS + kGloveDataSize) {
    return absl::OutOfRangeError(
        "ROM too small to read Link glove colors at 0x0DEDF5");
  }

  ZsprData zspr;
  zspr.metadata = meta;
  if (zspr.metadata.version == 0) {
    zspr.metadata.version = kCurrentVersion;
  }
  if (zspr.metadata.sprite_type == 0) {
    zspr.metadata.sprite_type = kLinkSpriteType;
  }

  auto sprite_bytes =
      rom.ReadByteVector(kLinkGfxBaseUS, kExpectedSpriteDataSize);
  if (!sprite_bytes.ok()) {
    return sprite_bytes.status();
  }
  zspr.sprite_data = std::move(*sprite_bytes);

  auto pal_bytes =
      rom.ReadByteVector(kLinkPaletteBaseUS, kExpectedPaletteDataSize);
  if (!pal_bytes.ok()) {
    return pal_bytes.status();
  }
  zspr.palette_data = std::move(*pal_bytes);

  auto glove_bytes =
      rom.ReadByteVector(kLinkGloveColorsOffsetUS, kGloveDataSize);
  if (!glove_bytes.ok()) {
    return glove_bytes.status();
  }
  zspr.glove_colors[0] = ReadU16LE(&(*glove_bytes)[0]);
  zspr.glove_colors[1] = ReadU16LE(&(*glove_bytes)[2]);

  return zspr;
}

absl::Status ZsprLoader::ApplyToRom(Rom& rom, const ZsprData& zspr) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  if (!zspr.is_link_sprite()) {
    return absl::InvalidArgumentError(
        "ZSPR is not a Link sprite (sprite_type != 1)");
  }

  if (zspr.sprite_data.size() != kExpectedSpriteDataSize) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid sprite data size: %zu (expected %zu)",
                        zspr.sprite_data.size(), kExpectedSpriteDataSize));
  }

  if (rom.size() < kLinkGfxBaseUS + kExpectedSpriteDataSize) {
    return absl::OutOfRangeError("ROM too small for Link graphics at 0x080000");
  }

  constexpr size_t kBytesPerSheet = 2048;  // 64 tiles x 32 bytes

  LOG_INFO("ZsprLoader", "Applying ZSPR '%s' to ROM (%zu bytes of sprite data)",
           zspr.metadata.display_name.c_str(), zspr.sprite_data.size());

  for (size_t sheet = 0; sheet < kLinkSheetCount; ++sheet) {
    const uint32_t rom_offset =
        kLinkGfxBaseUS + static_cast<uint32_t>(sheet * kBytesPerSheet);
    const size_t data_offset = sheet * kBytesPerSheet;

    for (size_t i = 0; i < kBytesPerSheet; ++i) {
      auto status = rom.WriteByte(static_cast<int>(rom_offset + i),
                                  zspr.sprite_data[data_offset + i]);
      if (!status.ok()) {
        return absl::InternalError(
            absl::StrFormat("Failed to write byte at 0x%06X: %s",
                            rom_offset + i, status.message()));
      }
    }
  }

  return absl::OkStatus();
}

absl::Status ZsprLoader::ApplyPaletteToRom(Rom& rom, const ZsprData& zspr) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  if (zspr.palette_data.size() < kExpectedPaletteDataSize) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid palette data size: %zu (expected %zu)",
                        zspr.palette_data.size(), kExpectedPaletteDataSize));
  }

  // US ROM Link mail palette locations (30 bytes = 15 colors x 2 bytes each):
  // Green Mail: 0x0DD308
  // Blue Mail:  0x0DD326
  // Red Mail:   0x0DD344
  // Bunny:      0x0DD362
  // Glove colors (Power Glove, Titan's Mitt): 0x0DEDF5 (4 bytes)
  constexpr size_t kPaletteSize = 30;
  constexpr size_t kNumPalettes = 4;

  if (rom.size() < kLinkPaletteBaseUS + kExpectedPaletteDataSize) {
    return absl::OutOfRangeError(
        "ROM too small for Link mail palettes at 0x0DD308");
  }

  for (size_t pal = 0; pal < kNumPalettes; ++pal) {
    const uint32_t rom_offset =
        kLinkPaletteBaseUS + static_cast<uint32_t>(pal * kPaletteSize);
    const size_t data_offset = pal * kPaletteSize;

    for (size_t i = 0; i < kPaletteSize; ++i) {
      auto status = rom.WriteByte(static_cast<int>(rom_offset + i),
                                  zspr.palette_data[data_offset + i]);
      if (!status.ok()) {
        return absl::InternalError(absl::StrFormat(
            "Failed to write palette byte at 0x%06X", rom_offset + i));
      }
    }
  }

  if (rom.size() >= kLinkGloveColorsOffsetUS + kGloveDataSize) {
    const std::array<uint8_t, kGloveDataSize> glove_bytes = {
        static_cast<uint8_t>(zspr.glove_colors[0] & 0xFFu),
        static_cast<uint8_t>((zspr.glove_colors[0] >> 8) & 0xFFu),
        static_cast<uint8_t>(zspr.glove_colors[1] & 0xFFu),
        static_cast<uint8_t>((zspr.glove_colors[1] >> 8) & 0xFFu),
    };
    for (size_t i = 0; i < kGloveDataSize; ++i) {
      auto status = rom.WriteByte(
          static_cast<int>(kLinkGloveColorsOffsetUS + i), glove_bytes[i]);
      if (!status.ok()) {
        return absl::InternalError(
            absl::StrFormat("Failed to write glove byte at 0x%06X",
                            kLinkGloveColorsOffsetUS + i));
      }
    }
  } else {
    LOG_WARN("ZsprLoader",
             "ROM size 0x%zX too small for glove colors at 0x%06X", rom.size(),
             kLinkGloveColorsOffsetUS);
  }

  return absl::OkStatus();
}

uint32_t ZsprLoader::CalculateChecksum(const std::vector<uint8_t>& data) {
  if (data.size() < kHeaderSize) {
    return 0;
  }
  uint32_t sum = 0;
  for (size_t i = 0; i < data.size(); ++i) {
    if (i == 0x05 || i == 0x06) {
      sum += 0x00u;
    } else if (i == 0x07 || i == 0x08) {
      sum += 0xFFu;
    } else {
      sum += data[i];
    }
  }
  const uint16_t lo = static_cast<uint16_t>(sum & 0xFFFFu);
  const uint16_t hi = static_cast<uint16_t>(lo ^ 0xFFFFu);
  return static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16);
}

bool ZsprLoader::ValidateChecksum(const std::vector<uint8_t>& data) {
  if (data.size() < kHeaderSize) {
    return false;
  }
  return ReadU32LE(&data[0x05]) == CalculateChecksum(data);
}

uint16_t ZsprLoader::ReadU16LE(const uint8_t* data) {
  return static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
}

uint32_t ZsprLoader::ReadU32LE(const uint8_t* data) {
  return static_cast<uint32_t>(data[0]) |
         (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) |
         (static_cast<uint32_t>(data[3]) << 24);
}

void ZsprLoader::WriteU16LE(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
}

void ZsprLoader::WriteU32LE(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
}

}  // namespace gfx
}  // namespace yaze
