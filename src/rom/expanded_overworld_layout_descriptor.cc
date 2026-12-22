#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/native_overworld_endpoint_io.h"
#include "rom/native_overworld_item_io.h"
#include "rom/native_overworld_storage.h"
#include "rom/oost_tile16_layout.h"
#include "util/macro.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace yaze::rom {
namespace {

constexpr size_t kDescriptorPc = 0x147000;
constexpr size_t kDescriptorSize = 1024;
constexpr size_t kHeaderSize = 32;
constexpr size_t kEntrySize = 16;
constexpr size_t kRevision1EntryCount = 35;
constexpr size_t kEntryCount = 36;
constexpr size_t kRevision1UsedSize =
    kHeaderSize + kRevision1EntryCount * kEntrySize;
constexpr char kMagic[] = "OOSOW192";

struct EntrySpec {
  uint16_t id;
  uint16_t kind;
  uint16_t count;
  uint16_t stride;
};

// Revision-1's directory order, domains and widths. Addresses are read from
// the descriptor and then checked against the audited allocation windows.
constexpr std::array<EntrySpec, kEntryCount> kSpecs = {{
    {1, 1, 192, 2},     {2, 1, 192, 1},     {3, 1, 192, 1},
    {4, 1, 192, 1},     {5, 1, 192, 2},     {6, 1, 192, 8},
    {7, 1, 192, 1},     {8, 1, 192, 2},     {9, 1, 192, 2},
    {10, 1, 192, 2},    {11, 1, 192, 2},    {12, 1, 192, 2},
    {13, 1, 192, 2},    {14, 1, 192, 2},    {15, 1, 192, 2},
    {16, 1, 192, 2},    {17, 1, 192, 2},    {18, 1, 192, 2},
    {19, 1, 192, 2},    {20, 1, 192, 3},    {21, 1, 192, 3},
    {22, 1, 192, 2},    {23, 1, 192, 2},    {24, 1, 64, 1},
    {25, 1, 64, 1},     {26, 1, 192, 1},    {27, 1, 64, 1},
    {28, 1, 128, 1},    {29, 1, 192, 1},    {30, 1, 192, 1},
    {31, 1, 192, 1},    {100, 2, 16384, 1}, {200, 3, 32368, 1},
    {201, 3, 16671, 1}, {202, 3, 32768, 1}, {203, 4, 2, 512},
}};

constexpr std::array<std::pair<uint32_t, uint32_t>, 3> kStreamWindows = {{
    {0x58000, 0x5FE70},
    {0x60000, 0x6411F},
    {0x130000, 0x138000},
}};

uint16_t U16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t U24(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16);
}

uint32_t U32(const uint8_t* p) {
  return U24(p) | (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t Crc32(const uint8_t* p, size_t length) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < length; ++i) {
    crc ^= p[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320U : 0U);
    }
  }
  return crc ^ 0xFFFFFFFF;
}

bool ToPc(uint32_t snes, uint32_t* pc) {
  const uint32_t bank = snes >> 16;
  if (bank > 0x3F || (snes & 0x8000) == 0) {
    return false;
  }
  *pc = bank * 0x8000 + (snes & 0x7FFF);
  return true;
}

bool NativeToPc(uint32_t snes, uint32_t* pc) {
  const uint32_t bank = snes >> 16;
  if (bank > 0xFF || bank == 0x7E || bank == 0x7F || (snes & 0x8000) == 0) {
    return false;
  }
  *pc = (bank & 0x7F) * 0x8000 + (snes & 0x7FFF);
  return true;
}

const LyraLayoutEntry* FindEntry(const LyraLayoutInspection& layout,
                                 uint16_t id) {
  const auto it = std::find_if(layout.entries.begin(), layout.entries.end(),
                               [id](const auto& e) { return e.id == id; });
  return it == layout.entries.end() ? nullptr : &*it;
}

LyraLayoutInspection Invalid(std::string error, uint16_t revision = 0,
                             uint16_t capacity = 0, uint16_t active = 0) {
  LyraLayoutInspection result;
  result.presence = LyraLayoutPresence::kInvalid;
  result.revision = revision;
  result.capacity = capacity;
  result.active_count = active;
  result.write_supported = false;
  result.error = std::move(error);
  return result;
}

bool InStreamWindow(uint32_t pc) {
  for (const auto& [begin, end] : kStreamWindows) {
    if (pc >= begin && pc < end) {
      return true;
    }
  }
  return false;
}

bool StreamPointerPc(size_t size, uint32_t snes, uint32_t* pc,
                     const LyraLayoutInspection* layout = nullptr) {
  if (layout != nullptr && IsNativeSpecialOverworldLayout(*layout)) {
    if (!NativeToPc(snes, pc) || *pc >= size)
      return false;
    return std::any_of(layout->entries.begin(), layout->entries.end(),
                       [pc](const auto& e) {
                         return e.kind == 3 && *pc >= e.pc_address &&
                                *pc - e.pc_address < e.count * e.stride;
                       });
  }
  // Existing stream tables use $8B/$8C/$A6 cartridge mirrors. Only bit 23
  // is normalized; every result must still land in a declared stream window.
  return ToPc(snes & 0x7FFFFF, pc) && *pc < size && InStreamWindow(*pc);
}

bool DecodeStream(const uint8_t* image, size_t size, uint32_t start,
                  std::array<uint8_t, 256>* decoded,
                  size_t* consumed_end = nullptr,
                  const LyraLayoutInspection* layout = nullptr) {
  size_t limit = std::min<size_t>(size, ((start / 0x8000) + 1) * 0x8000);
  if (layout != nullptr && IsNativeSpecialOverworldLayout(*layout)) {
    bool found = false;
    for (const auto& e : layout->entries) {
      if (e.kind == 3 && start >= e.pc_address &&
          start - e.pc_address < e.count * e.stride) {
        limit = std::min<size_t>(limit, e.pc_address + e.count * e.stride);
        found = true;
        break;
      }
    }
    if (!found)
      return false;
  } else {
    for (const auto& [begin, end] : kStreamWindows) {
      if (start >= begin && start < end) {
        limit = std::min<size_t>(limit, end);
        break;
      }
    }
  }
  size_t p = start;
  size_t used = 0;
  auto take = [&](uint8_t* byte) {
    if (p >= limit)
      return false;
    *byte = image[p++];
    return true;
  };
  while (p < limit) {
    uint8_t command = 0;
    if (!take(&command))
      return false;
    if (command == 0xFF) {
      if (consumed_end != nullptr)
        *consumed_end = p;
      return used == decoded->size();
    }
    unsigned kind = 0;
    unsigned count = 0;
    if (command >= 0xE0) {
      uint8_t low = 0;
      if (!take(&low))
        return false;
      kind = (command >> 2) & 7;
      count = ((command & 3) << 8) + low + 1;
    } else {
      kind = command >> 5;
      count = (command & 31) + 1;
    }
    if (used + count > decoded->size())
      return false;
    uint8_t a = 0;
    uint8_t b = 0;
    if (kind == 0) {
      for (unsigned i = 0; i < count; ++i) {
        if (!take(&(*decoded)[used++]))
          return false;
      }
    } else if (kind == 1) {
      if (!take(&a))
        return false;
      std::fill_n(decoded->begin() + used, count, a);
      used += count;
    } else if (kind == 2) {
      if (!take(&a) || !take(&b))
        return false;
      for (unsigned i = 0; i < count; ++i) {
        (*decoded)[used++] = i % 2 ? b : a;
      }
    } else if (kind == 3) {
      if (!take(&a))
        return false;
      for (unsigned i = 0; i < count; ++i) {
        (*decoded)[used++] = static_cast<uint8_t>(a + i);
      }
    } else {
      if (!take(&a) || !take(&b))
        return false;
      const unsigned offset = (a << 8) | b;
      for (unsigned i = 0; i < count; ++i) {
        if (offset + i >= used)
          return false;
        (*decoded)[used++] = (*decoded)[offset + i];
      }
    }
  }
  return false;
}

bool CheckSpritePointer(const uint8_t* image, size_t size, uint16_t word) {
  if (word < 0xC000) {
    return false;
  }
  size_t pc = 0x1E0000 + (word & 0x7FFF);
  for (int record = 0; record <= 128; ++record) {
    if (pc >= 0x1E8000 || pc >= size) {
      return false;
    }
    if (image[pc] == 0xFF) {
      return true;
    }
    if (record == 128 || pc + 3 > 0x1E8000) {
      return false;
    }
    pc += 3;
  }
  return false;
}

std::optional<EntrySpec> NativeSpec(uint16_t id, uint16_t capacity,
                                    uint16_t revision, bool authoring) {
  constexpr std::array<uint16_t, 39> kStrides = {
      2, 1, 1, 1, 2, 8, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3,
      3, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  if (id >= 1 && id <= kStrides.size())
    return EntrySpec{id, 1, capacity, kStrides[id - 1]};
  if (id == 100)
    return EntrySpec{id, 2, 0, 1};
  if (id >= 200 && id <= 202) {
    const auto [begin, end] = kStreamWindows[id - 200];
    return EntrySpec{id, 3, static_cast<uint16_t>(end - begin), 1};
  }
  if (id >= 210 && id <= 213)
    return EntrySpec{id, 3, 32768, 1};
  if (id == 300)
    return EntrySpec{id, 5, 0, 1};
  if (id == 301)
    return EntrySpec{id, 6, 0, 16};
  if (id == 400)
    return EntrySpec{id, 7, 4096, 8};
  if (id >= 401 && id <= 404)
    return EntrySpec{id, 7, 4432, 6};
  if (revision >= 4 && id == 410)
    return EntrySpec{id, 8, capacity, 1};
  if (revision >= 4 && id == 411)
    return EntrySpec{id, 8, 64, 256};
  if (revision >= 4 && authoring && id == kNativeAuthoringMetadataTableId)
    return EntrySpec{id, 9, 256, kNativeAuthoringMetadataStride};
  if (revision == 5 && id == kNativePageTile16TableId)
    return EntrySpec{id, 10, 0, kNativePageTile16Stride};
  return std::nullopt;
}

// crcs == nullptr is the strict validator. A CRC report run records stored
// and computed CRCs instead of rejecting a mismatch; every other rule holds.
LyraLayoutInspection InspectNativeLayout(const uint8_t* image, size_t size,
                                         const uint8_t* d, uint16_t revision,
                                         LyraCrcReport* crcs) {
  const uint16_t capacity = U16(d + 0x0E);
  const uint16_t materialized = U16(d + 0x10);
  auto bad = [&](std::string error) {
    return Invalid(std::move(error), revision, capacity, materialized);
  };
  const bool authoring =
      revision >= 4 && (d[0x15] & kNativeAuthoringMetadataFlag) != 0;
  const size_t kNativeEntryCount =
      (revision >= 4 ? (authoring ? 57 : 56) : 54) + (revision == 5 ? 1 : 0);
  const size_t kUsedSize = kHeaderSize + kNativeEntryCount * kEntrySize;
  const uint8_t expected_flags =
      (revision >= 4 ? (authoring ? 0x3C : 0x1C) : 0x0C) |
      (revision == 5 ? 0x40 : 0);
  if (U16(d + 8) != revision || U16(d + 0x0A) != kHeaderSize ||
      U16(d + 0x0C) != kUsedSize || U16(d + 0x12) != kNativeEntryCount) {
    return bad("Invalid native special-overworld directory size");
  }
  if ((capacity != 160 && capacity != 192) || materialized != capacity ||
      d[0x15] != expected_flags || U16(d + 0x16) != 2 * capacity) {
    return bad(
        "Invalid native special-overworld capacity, flags or phase stride");
  }
  if (size > 0x400000 || U32(d + 0x18) != size) {
    return bad("Native special-overworld image length mismatch");
  }
  if (image[0x140145] != 3 || image[0x1423FF] == 0xEA) {
    return bad("Conflicting ZS version or older $EA tail identity");
  }
  std::array<uint8_t, kDescriptorSize> checked;
  std::copy_n(d, checked.size(), checked.begin());
  std::fill_n(checked.begin() + 0x1C, 4, 0);
  const uint32_t descriptor_crc = Crc32(checked.data(), checked.size());
  if (std::any_of(d + kUsedSize, d + kDescriptorSize,
                  [](uint8_t byte) { return byte != 0; })) {
    return bad("Native special-overworld descriptor padding invalid");
  }
  if (crcs != nullptr) {
    crcs->revision = revision;
    crcs->descriptor_stored = U32(d + 0x1C);
    crcs->descriptor_computed = descriptor_crc;
  }
  LyraLayoutInspection result;
  result.presence = LyraLayoutPresence::kValid;
  result.revision = revision;
  result.capacity = capacity;
  result.active_count = materialized;
  result.tail_actor_bank = d[0x14];
  result.write_supported = false;
  result.offline_only = revision == 5;
  // Every header field is checked structurally above, so a stale descriptor
  // CRC only means another tool rewrote entry CRC fields or payloads.
  result.descriptor_crc_stale =
      crcs == nullptr && descriptor_crc != U32(d + 0x1C);
  result.entries.reserve(kNativeEntryCount);
  for (size_t i = 0; i < kNativeEntryCount; ++i) {
    const uint8_t* p = d + kHeaderSize + i * kEntrySize;
    LyraLayoutEntry e{U16(p),     U16(p + 2),  U32(p + 4), 0,
                      U16(p + 8), U16(p + 10), U32(p + 12)};
    const auto spec = NativeSpec(e.id, capacity, revision, authoring);
    if (!spec || e.kind != spec->kind || e.stride != spec->stride ||
        e.count == 0 || (spec->count != 0 && e.count != spec->count) ||
        FindEntry(result, e.id) != nullptr) {
      return bad("Invalid or duplicate native special-overworld entry");
    }
    const uint32_t length = static_cast<uint32_t>(e.count) * e.stride;
    if (!NativeToPc(e.snes_address, &e.pc_address) ||
        (e.snes_address & 0xFFFF) + length > 0x10000 || e.pc_address > size ||
        length > size - e.pc_address) {
      return bad("Native special-overworld entry outside bank or image");
    }
    if (e.pc_address < kDescriptorPc + kDescriptorSize &&
        kDescriptorPc < e.pc_address + length) {
      return bad("Native special-overworld entry overlaps descriptor");
    }
    if (e.id >= 200 && e.id <= 202 &&
        e.pc_address != kStreamWindows[e.id - 200].first) {
      return bad("Native special-overworld source stream pool changed");
    }
    if (e.id >= 210 && e.id <= 213 && (e.snes_address & 0xFFFF) != 0x8000) {
      return bad("Native special-overworld writable pool is not bank-aligned");
    }
    if (e.id == 100 && (e.snes_address >> 16) != result.tail_actor_bank) {
      return bad("Native special-overworld actor bank mismatch");
    }
    for (const auto& prior : result.entries) {
      if (e.pc_address < prior.pc_address + prior.count * prior.stride &&
          prior.pc_address < e.pc_address + length) {
        return bad("Native special-overworld directory overlap");
      }
    }
    const uint32_t data_crc = Crc32(image + e.pc_address, length);
    if (crcs != nullptr)
      crcs->entries.push_back(
          {i, e.id, e.pc_address, length, e.crc32, data_crc});
    else if (data_crc != e.crc32) {
      // Code and reader bindings must match what the producer compiled.
      if (e.id == 300 || e.id == 301)
        return bad("Native special-overworld data CRC mismatch");
      result.stale_crc_entry_ids.push_back(e.id);
    }
    result.entries.push_back(e);
  }
  // The exact capability-specific set of unique IDs is required; directory
  // order is not an ABI.
  const auto& parents = *FindEntry(result, 7);
  const auto& roles = *FindEntry(result, 29);
  const auto& sizes = *FindEntry(result, 30);
  const auto& actors = *FindEntry(result, 100);
  const auto& high_table = *FindEntry(result, 20);
  const auto& low_table = *FindEntry(result, 21);
  for (size_t map = 0; map < capacity; ++map) {
    const auto parent = image[parents.pc_address + map];
    const auto area_size = image[sizes.pc_address + map];
    const auto role = image[roles.pc_address + map];
    if (parent >= capacity || area_size > 3 || (role > 3 && role != 0xFF) ||
        image[parents.pc_address + parent] != parent ||
        image[sizes.pc_address + parent] != area_size) {
      return bad("Native special-overworld parent, size or role invalid");
    }
    // ZSCustomOverworld enum: small=0, large=1, wide=2, tall=3.
    const size_t width = (area_size == 1 || area_size == 2) ? 2 : 1;
    const size_t height = (area_size == 1 || area_size == 3) ? 2 : 1;
    if (parent / 64 != map / 64 || parent % 8 + width > 8 ||
        (parent % 64) / 8 + height > 8 || map < parent ||
        map - parent >= 8 * height || (map - parent) % 8 >= width) {
      return bad("Native special-overworld area footprint invalid");
    }
    for (size_t y = 0; y < height; ++y) {
      for (size_t x = 0; x < width; ++x) {
        const size_t child = parent + y * 8 + x;
        if (child >= capacity || image[parents.pc_address + child] != parent ||
            image[sizes.pc_address + child] != area_size) {
          return bad("Native special-overworld area child mismatch");
        }
      }
    }
    std::array<uint8_t, 256> high{}, low{};
    for (const auto* table : {&high_table, &low_table}) {
      uint32_t pc = 0;
      if (!StreamPointerPc(size, U24(image + table->pc_address + map * 3), &pc,
                           &result) ||
          !DecodeStream(image, size, pc, table == &high_table ? &high : &low,
                        nullptr, &result)) {
        return bad("Native special-overworld terrain stream invalid");
      }
    }
    for (size_t tile = 0; tile < high.size(); ++tile) {
      if ((static_cast<uint16_t>(high[tile]) << 8 | low[tile]) >= 17728)
        return bad("Native special-overworld Tile32 reference out of range");
    }
    if (map < 0xA0)
      continue;
    for (uint16_t id : {16, 17, 18}) {
      const auto& pointers = *FindEntry(result, id);
      uint32_t pc = 0;
      if (!NativeToPc((result.tail_actor_bank << 16) |
                          U16(image + pointers.pc_address + map * 2),
                      &pc) ||
          pc < actors.pc_address || pc - actors.pc_address >= actors.count) {
        return bad("Native special-overworld actor pointer outside storage");
      }
      const size_t end = actors.pc_address + actors.count;
      size_t count = 0;
      while (pc < end && image[pc] != 0xFF && count < 128) {
        if (end - pc < 3)
          return bad("Native special-overworld actor record truncated");
        pc += 3;
        ++count;
      }
      if (pc >= end || image[pc] != 0xFF)
        return bad("Native special-overworld actor list unterminated");
    }
  }
  const auto& code = *FindEntry(result, 300);
  const auto& bindings = *FindEntry(result, 301);
  std::array<bool, 4> terrain_bound{};
  bool actor_bound = false;
  std::vector<uint32_t> sites;
  for (size_t i = 0; i < bindings.count; ++i) {
    const uint8_t* p = image + bindings.pc_address + i * bindings.stride;
    uint32_t site = 0, target = 0;
    const auto* table = FindEntry(result, U16(p + 8));
    const uint8_t kind = p[10];
    if (!NativeToPc(U32(p), &site) || !NativeToPc(U32(p + 4), &target) ||
        (U32(p) & 0xFFFF) + 4 > 0x10000 || site > size || 4 > size - site ||
        target < code.pc_address || target - code.pc_address >= code.count ||
        table == nullptr || table->kind != 1 || table->id == 29 || kind < 1 ||
        kind > 5 || p[11] != 0 || (p[12] != 0x22 && p[12] != 0x5C) ||
        U24(p + 13) != U32(p + 4) || U32(image + site) != U32(p + 12)) {
      return bad("Native special-overworld reader binding invalid");
    }
    if ((site < kDescriptorPc + kDescriptorSize && kDescriptorPc < site + 4) ||
        std::any_of(result.entries.begin(), result.entries.end(),
                    [site](const auto& e) {
                      return site < e.pc_address + e.count * e.stride &&
                             e.pc_address < site + 4;
                    }) ||
        std::any_of(sites.begin(), sites.end(), [site](uint32_t prior) {
          return site < prior + 4 && prior < site + 4;
        })) {
      return bad("Native special-overworld reader site overlap");
    }
    sites.push_back(site);
    if (kind == 1 || kind == 2) {
      constexpr std::array<uint32_t, 4> kSites = {0x02F59D, 0x02F5C8, 0x02F7E3,
                                                  0x02F80E};
      const auto it = std::find(kSites.begin(), kSites.end(), U32(p));
      if (it == kSites.end())
        return bad("Native special-overworld terrain reader site changed");
      const size_t index = it - kSites.begin();
      if (kind != (index < 2 ? 1 : 2) || table->id != 20 + index % 2 ||
          p[12] != 0x22)
        return bad("Native special-overworld terrain reader ABI mismatch");
      terrain_bound[index] = true;
    }
    if (kind == 4) {
      if (table->id < 16 || table->id > 18 || p[12] != 0x5C)
        return bad("Native special-overworld actor reader ABI mismatch");
      actor_bound = true;
    }
  }
  if (!actor_bound || std::any_of(terrain_bound.begin(), terrain_bound.end(),
                                  [](bool bound) { return !bound; })) {
    return bad("Native special-overworld required reader binding missing");
  }
  for (uint16_t id : {20, 21}) {
    const auto& e = *FindEntry(result, id);
    const size_t prefix = id == 20 ? 0x1794D : 0x17B2D;
    if (!std::equal(image + e.pc_address, image + e.pc_address + 160 * 3,
                    image + prefix))
      return bad("Native terrain pointer mirrors disagree");
  }
  if (revision >= 4) {
    const auto* appear = FindEntry(result, 410);
    const auto* pal_rows = FindEntry(result, 411);
    if (!appear || !pal_rows)
      return bad("Native revision-4 appearance directory entries missing");
    if (appear->kind != 8 || appear->stride != 1 || appear->count != capacity ||
        pal_rows->kind != 8 || pal_rows->stride != 256 || pal_rows->count != 64)
      return bad("Native revision-4 appearance entry shape invalid");
    for (size_t map = 0; map < capacity; ++map) {
      const uint8_t flags = image[appear->pc_address + map];
      if (flags > 3)
        return bad("Native revision-4 appearance flags invalid");
      if ((flags & 2) != 0 && (flags & 1) == 0)
        return bad("Native revision-4 fullBG requires physical BG profile");
      if (map >= materialized && flags != 0)
        return bad("Native revision-4 inactive screen appearance nonzero");
      if (map < 0x80 && flags != 0)
        return bad("Native revision-4 rough area appearance flags nonzero");
    }
    // Dormant colors remain authored data, including unused physical slots.
    for (size_t word = 0; word < 64 * 128; ++word)
      if (U16(image + pal_rows->pc_address + word * 2) > 0x7FFF)
        return bad("Native revision-4 palette word out of range");
    if (authoring) {
      const auto expanded_tables =
          InspectExpandedTables(std::span<const uint8_t>(image, size));
      if (!expanded_tables.ok())
        return bad(std::string(expanded_tables.status().message()));
      const uint16_t max_return_count =
          (expanded_tables->has_value() && (*expanded_tables)->has_exits_256())
              ? (*expanded_tables)->exit_capacity
              : 0x4F;
      const auto* metadata = FindEntry(result, kNativeAuthoringMetadataTableId);
      if (!metadata)
        return bad("Native authoring metadata record missing");
      const auto decoded = DecodeNativeOverworldAuthoringMetadata(
          {image + metadata->pc_address,
           static_cast<size_t>(metadata->count) * metadata->stride},
          materialized, max_return_count);
      if (!decoded.ok())
        return bad(std::string(decoded.status().message()));
      result.has_authoring_metadata = true;
    }
  }
  if (revision == 5) {
    const auto* definitions = FindEntry(result, kNativePageTile16TableId);
    if (!definitions)
      return bad("Native page Tile16 record missing");
    const auto decoded = DecodeNativePageTile16(
        {image + definitions->pc_address,
         size_t{definitions->count} * kNativePageTile16Stride},
        capacity);
    if (!decoded.ok())
      return bad(std::string(decoded.status().message()));
  }
  return result;
}

}  // namespace

absl::StatusOr<std::vector<uint8_t>> EncodeNativePageTile16(
    std::span<const NativePageTile16Definition> definitions, uint16_t map_count,
    size_t row_capacity) {
  if ((map_count != 160 && map_count != 192) || row_capacity == 0 ||
      row_capacity > 0x10000 / kNativePageTile16Stride ||
      definitions.size() > row_capacity)
    return absl::InvalidArgumentError("Native page Tile16 capacity invalid");
  std::vector<uint8_t> bytes(row_capacity * kNativePageTile16Stride, 0xFF);
  uint32_t previous = 0;
  for (size_t i = 0; i < definitions.size(); ++i) {
    const auto& row = definitions[i];
    const uint32_t key = (uint32_t{row.map_id} << 12) | row.tile_id;
    if (row.map_id < 0x80 || row.map_id >= map_count || row.tile_id >= 4096 ||
        (i != 0 && key <= previous))
      return absl::InvalidArgumentError(
          "Native page Tile16 rows require sorted unique page/local IDs");
    previous = key;
    const std::array<uint16_t, 6> words = {row.map_id,   row.tile_id,
                                           row.words[0], row.words[1],
                                           row.words[2], row.words[3]};
    for (size_t w = 0; w < words.size(); ++w) {
      bytes[i * kNativePageTile16Stride + w * 2] = words[w] & 0xFF;
      bytes[i * kNativePageTile16Stride + w * 2 + 1] = words[w] >> 8;
    }
  }
  return bytes;
}

absl::StatusOr<std::vector<NativePageTile16Definition>> DecodeNativePageTile16(
    std::span<const uint8_t> bytes, uint16_t map_count) {
  if (bytes.empty() || bytes.size() > 0x10000 ||
      bytes.size() % kNativePageTile16Stride != 0)
    return absl::InvalidArgumentError("Native page Tile16 extent invalid");
  std::vector<NativePageTile16Definition> rows;
  bool unused = false;
  for (size_t i = 0; i < bytes.size() / kNativePageTile16Stride; ++i) {
    const auto* row = bytes.data() + i * kNativePageTile16Stride;
    if (U16(row) == 0xFFFF) {
      unused = true;
      if (!std::all_of(row, row + kNativePageTile16Stride,
                       [](uint8_t b) { return b == 0xFF; }))
        return absl::InvalidArgumentError("Native page Tile16 padding invalid");
      continue;
    }
    if (unused)
      return absl::InvalidArgumentError(
          "Native page Tile16 rows follow padding");
    rows.push_back({U16(row),
                    U16(row + 2),
                    {U16(row + 4), U16(row + 6), U16(row + 8), U16(row + 10)}});
  }
  auto validated = EncodeNativePageTile16(
      rows, map_count, bytes.size() / kNativePageTile16Stride);
  if (!validated.ok())
    return validated.status();
  return rows;
}

namespace {
// Inspection accepts stale data CRCs so another tool's edits can load. A
// sealer may keep CRCs that were already stale in its baseline, but every
// CRC it wrote must match.
bool SealerAddedNoStaleCrc(const LyraLayoutInspection& baseline,
                           const LyraLayoutInspection& sealed) {
  for (const uint16_t id : sealed.stale_crc_entry_ids) {
    if (std::find(baseline.stale_crc_entry_ids.begin(),
                  baseline.stale_crc_entry_ids.end(),
                  id) == baseline.stale_crc_entry_ids.end()) {
      return false;
    }
  }
  return !sealed.descriptor_crc_stale;
}
}  // namespace

absl::StatusOr<std::vector<uint8_t>> PlanNativePageTile16Initialization(
    const std::vector<uint8_t>& baseline,
    const NativePageTile16Initialization& initialization,
    bool allow_experimental_page_tile16) {
  if (!allow_experimental_page_tile16)
    return absl::FailedPreconditionError(
        "Native page Tile16 initialization requires explicit admission");
  const auto layout = InspectLyraLayout(baseline.data(), baseline.size());
  if (layout.presence != LyraLayoutPresence::kValid || layout.revision != 4)
    return absl::FailedPreconditionError(
        "Native page Tile16 initialization requires a valid revision-4 image");
  const size_t length =
      size_t{initialization.row_capacity} * kNativePageTile16Stride;
  const size_t pc = initialization.storage_pc;
  if (length == 0 || length > 0x8000 || pc > baseline.size() ||
      length > baseline.size() - pc || (pc & 0x7FFF) + length > 0x8000)
    return absl::OutOfRangeError(
        "Native page Tile16 storage exceeds one LoROM bank or image");
  if (initialization.expected_storage.size() != length)
    return absl::InvalidArgumentError(
        "Native page Tile16 storage requires a complete free preimage");
  const uint8_t fill = initialization.expected_storage.front();
  if ((fill != 0 && fill != 0xFF) ||
      !std::all_of(initialization.expected_storage.begin(),
                   initialization.expected_storage.end(),
                   [fill](uint8_t byte) { return byte == fill; }))
    return absl::InvalidArgumentError(
        "Native page Tile16 storage preimage is not uniformly free 00 or FF");
  if (!std::equal(initialization.expected_storage.begin(),
                  initialization.expected_storage.end(), baseline.begin() + pc))
    return absl::FailedPreconditionError(
        "Native page Tile16 storage preimage changed");
  ASSIGN_OR_RETURN(
      const auto owned,
      NativeOverworldOwnedRanges(layout, baseline.data(), baseline.size()));
  for (const auto& [begin, end] : owned)
    if (pc < end && begin < pc + length)
      return absl::PermissionDeniedError(
          "Native page Tile16 storage overlaps existing native data");
  const size_t slot =
      kDescriptorPc + kHeaderSize + layout.entries.size() * kEntrySize;
  if (slot + kEntrySize > kDescriptorPc + kDescriptorSize ||
      !std::all_of(baseline.begin() + slot,
                   baseline.begin() + slot + kEntrySize,
                   [](uint8_t byte) { return byte == 0; }))
    return absl::ResourceExhaustedError(
        "Native page Tile16 directory has no free entry");
  ASSIGN_OR_RETURN(
      auto rows,
      EncodeNativePageTile16({}, layout.capacity, initialization.row_capacity));
  auto candidate = baseline;
  std::copy(rows.begin(), rows.end(), candidate.begin() + pc);
  const auto put16 = [&](size_t at, uint16_t word) {
    candidate[at] = static_cast<uint8_t>(word);
    candidate[at + 1] = static_cast<uint8_t>(word >> 8);
  };
  const auto put32 = [&](size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i)
      candidate[at + i] = static_cast<uint8_t>(value >> (i * 8));
  };
  uint32_t bank = static_cast<uint32_t>(pc / 0x8000);
  if (bank >= 0x7E)
    bank |= 0x80;
  put16(slot, kNativePageTile16TableId);
  put16(slot + 2, 10);
  put32(slot + 4, (bank << 16) | 0x8000 | static_cast<uint32_t>(pc & 0x7FFF));
  put16(slot + 8, initialization.row_capacity);
  put16(slot + 10, kNativePageTile16Stride);
  put32(slot + 12, Crc32(rows.data(), rows.size()));
  put16(kDescriptorPc + 8, 5);
  put16(kDescriptorPc + 12,
        static_cast<uint16_t>(slot + kEntrySize - kDescriptorPc));
  put16(kDescriptorPc + 18, static_cast<uint16_t>(layout.entries.size() + 1));
  candidate[kDescriptorPc + 21] |= 0x40;
  put32(kDescriptorPc + 28, 0);
  put32(kDescriptorPc + 28,
        Crc32(candidate.data() + kDescriptorPc, kDescriptorSize));
  const auto checked = InspectLyraLayout(candidate.data(), candidate.size());
  if (checked.presence != LyraLayoutPresence::kValid || checked.revision != 5 ||
      !SealerAddedNoStaleCrc(layout, checked))
    return absl::FailedPreconditionError(
        "Native page Tile16 initialized image is invalid: " + checked.error);
  return candidate;
}

// crcs == nullptr is the strict validator behind InspectLyraLayout. A CRC
// report run (CheckLyraLayoutCrcs) records CRCs instead of rejecting them.
static LyraLayoutInspection InspectLyraLayoutImpl(const uint8_t* image,
                                                  size_t size,
                                                  LyraCrcReport* crcs) {
  LyraLayoutInspection absent;
  if (image == nullptr || size <= kDescriptorPc) {
    return absent;
  }
  const uint8_t* d = image + kDescriptorPc;
  const size_t available = std::min(kDescriptorSize, size - kDescriptorPc);
  const bool signature_prefix =
      available >= 5 && std::memcmp(d, "OOSOW", 5) == 0;
  // A damaged magic still belongs to this format when its independent header
  // and directory fingerprint survive. Nonblank bytes alone mean nothing.
  const bool legacy_fingerprint =
      available >= kRevision1UsedSize && U16(d + 0x0A) == kHeaderSize &&
      U16(d + 0x0E) == 192 && (U16(d + 0x10) == 160 || U16(d + 0x10) == 161) &&
      (U16(d + 0x12) == kRevision1EntryCount || U16(d + 0x12) == kEntryCount) &&
      U16(d + kHeaderSize) == 1 && U16(d + kHeaderSize + 2) == 1;
  const bool native_header_rev3 =
      available == kDescriptorSize && U16(d + 8) == 3 &&
      U16(d + 0x0A) == kHeaderSize && U16(d + 0x0C) == 896 &&
      (U16(d + 0x0E) == 160 || U16(d + 0x0E) == 192) &&
      U16(d + 0x10) == U16(d + 0x0E) && U16(d + 0x12) == 54 && d[0x15] == 0x0C;
  const bool native_header_rev4 =
      available == kDescriptorSize && U16(d + 8) == 4 &&
      U16(d + 0x0A) == kHeaderSize &&
      (U16(d + 0x0E) == 160 || U16(d + 0x0E) == 192) &&
      U16(d + 0x10) == U16(d + 0x0E) &&
      ((U16(d + 0x0C) == 928 && U16(d + 0x12) == 56 && d[0x15] == 0x1C) ||
       (U16(d + 0x0C) == 944 && U16(d + 0x12) == 57 && d[0x15] == 0x3C));
  const bool native_header_rev5 =
      available == kDescriptorSize && U16(d + 8) == 5 &&
      U16(d + 0x0A) == kHeaderSize &&
      (U16(d + 0x0E) == 160 || U16(d + 0x0E) == 192) &&
      U16(d + 0x10) == U16(d + 0x0E) &&
      ((U16(d + 0x0C) == 944 && U16(d + 0x12) == 57 && d[0x15] == 0x5C) ||
       (U16(d + 0x0C) == 960 && U16(d + 0x12) == 58 && d[0x15] == 0x7C));
  bool native_fingerprint = false;
  if (native_header_rev3 || native_header_rev4 || native_header_rev5) {
    auto has_record = [&](uint16_t id, uint16_t kind, uint16_t count,
                          uint16_t stride) {
      for (size_t i = 0; i < U16(d + 0x12); ++i) {
        const auto* p = d + kHeaderSize + i * kEntrySize;
        if (U16(p) == id && U16(p + 2) == kind && U16(p + 8) == count &&
            U16(p + 10) == stride)
          return true;
      }
      return false;
    };
    const uint16_t cap = U16(d + 0x0E);
    native_fingerprint = has_record(1, 1, cap, 2) &&
                         has_record(20, 1, cap, 3) &&
                         has_record(400, 7, 4096, 8);
    if (native_header_rev4 || native_header_rev5) {
      native_fingerprint = native_fingerprint && has_record(410, 8, cap, 1) &&
                           has_record(411, 8, 64, 256);
      if ((d[0x15] & kNativeAuthoringMetadataFlag) != 0)
        native_fingerprint = native_fingerprint &&
                             has_record(kNativeAuthoringMetadataTableId, 9, 256,
                                        kNativeAuthoringMetadataStride);
    }
  }
  if (!signature_prefix && !legacy_fingerprint && !native_fingerprint) {
    return absent;
  }
  if (available != kDescriptorSize) {
    return Invalid("Truncated Lyra descriptor region");
  }
  if (std::memcmp(d, kMagic, 8) != 0) {
    return Invalid("Unknown Lyra descriptor magic");
  }

  const uint16_t revision = U16(d + 8);
  const uint16_t capacity = U16(d + 0x0E);
  const uint16_t active = U16(d + 0x10);
  if (revision == 3 || revision == 4 || revision == 5)
    return InspectNativeLayout(image, size, d, revision, crcs);
  auto bad = [&](std::string error) {
    return Invalid(std::move(error), revision, capacity, active);
  };
  if (revision != 1 && revision != 2)
    return bad("Unsupported Lyra ROM-format revision");
  const size_t entry_count = revision == 1 ? kRevision1EntryCount : kEntryCount;
  const size_t used_size = kHeaderSize + entry_count * kEntrySize;
  if (U16(d + 0x0A) != kHeaderSize || U16(d + 0x0C) != used_size ||
      U16(d + 0x12) != entry_count) {
    return bad("Invalid Lyra descriptor length or directory count");
  }
  const bool offline_only = d[0x15] & 1;
  const bool supported_revision2 =
      revision == 2 &&
      ((d[0x15] == 3 && active == 160) || (d[0x15] == 2 && active == 161));
  if (capacity != 192 ||
      (revision == 1 ? active != 160 : !supported_revision2)) {
    return bad("Invalid Lyra capacity or active count");
  }
  if (d[0x14] != 0x3C || (revision == 1 && d[0x15] != 1) ||
      U16(d + 0x16) != 384) {
    return bad("Unsupported Lyra sprite bank, flags or phase stride");
  }
  if (U32(d + 0x18) != size) {
    return bad("Lyra image length mismatch");
  }
  if (image[0x140145] != 3 || image[0x1423FF] == 0xEA) {
    return bad("Conflicting ZS version or older $EA tail identity");
  }
  std::array<uint8_t, kDescriptorSize> checked;
  std::copy_n(d, kDescriptorSize, checked.begin());
  std::fill_n(checked.begin() + 0x1C, 4, 0);
  const uint32_t descriptor_crc = Crc32(checked.data(), checked.size());
  if (crcs != nullptr) {
    crcs->revision = revision;
    crcs->descriptor_stored = U32(d + 0x1C);
    crcs->descriptor_computed = descriptor_crc;
  } else if (descriptor_crc != U32(d + 0x1C)) {
    return bad("Lyra descriptor CRC mismatch");
  }
  if (std::any_of(d + used_size, d + kDescriptorSize,
                  [](uint8_t b) { return b != 0; })) {
    return bad("Nonzero Lyra descriptor padding");
  }

  LyraLayoutInspection result;
  result.presence = LyraLayoutPresence::kValid;
  result.revision = revision;
  result.capacity = capacity;
  result.active_count = active;
  result.tail_actor_bank = d[0x14];
  result.write_supported = false;
  result.a0_terrain_write_supported = supported_revision2 && offline_only;
  result.offline_only = offline_only;
  result.entries.reserve(entry_count);
  for (size_t i = 0; i < entry_count; ++i) {
    const uint8_t* p = d + kHeaderSize + i * kEntrySize;
    const auto& spec = kSpecs[i];
    LyraLayoutEntry e{U16(p),     U16(p + 2),  U32(p + 4), 0,
                      U16(p + 8), U16(p + 10), U32(p + 12)};
    if (e.id != spec.id || e.kind != spec.kind || e.count != spec.count ||
        e.stride != spec.stride) {
      return bad("Invalid Lyra directory entry");
    }
    if (!ToPc(e.snes_address, &e.pc_address)) {
      return bad("Invalid Lyra directory bank or address");
    }
    const uint32_t length = static_cast<uint32_t>(e.count) * e.stride;
    if ((e.snes_address & 0xFFFF) + length > 0x10000) {
      return bad("Lyra table crosses bank");
    }
    if (e.pc_address > size || length > size - e.pc_address) {
      return bad("Lyra directory outside image extent");
    }
    if (i < 31) {
      if (i == 29 && e.snes_address != 0x02F88D) {
        return bad("Invalid Lyra area-size table address");
      }
      if (i == 30 && e.snes_address != 0x09C635) {
        return bad("Invalid Lyra palette-set table address");
      }
      if (i < 29 &&
          (e.pc_address < 0x144000 || e.pc_address + length > 0x146840)) {
        return bad("Lyra table outside owned bank-28 reservation");
      }
      if (i < 19 && (e.snes_address >> 16) != 0x28) {
        return bad("Lyra Pool table bank mismatch");
      }
      if (i > 0 && i < 19 &&
          result.entries.back().pc_address +
                  result.entries.back().count * result.entries.back().stride !=
              e.pc_address) {
        return bad("Lyra Pool table overlap or gap");
      }
    } else if (i == 31) {
      if (e.pc_address != 0x1E4000) {
        return bad("Lyra sprite list region changed");
      }
    } else if (i < 35 && e.pc_address != kStreamWindows[i - 32].first) {
      return bad("Lyra stream region changed");
    } else if (i == 35 && e.pc_address != kLyraA0HighStreamPc) {
      return bad("Lyra A0 stream reservation changed");
    }
    for (const auto& prior : result.entries) {
      const uint32_t prior_end = prior.pc_address + prior.count * prior.stride;
      if (e.pc_address < prior_end &&
          prior.pc_address < e.pc_address + length) {
        // Entry 203 subdivides region 202. No other directory overlap is legal.
        if (e.id == 203 && prior.id == 202 &&
            e.pc_address >= prior.pc_address &&
            e.pc_address + length <= prior_end) {
          continue;
        }
        return bad("Lyra directory overlap");
      }
    }
    result.entries.push_back(e);
  }
  if (result.entries[16].pc_address - result.entries[15].pc_address != 384 ||
      result.entries[17].pc_address - result.entries[16].pc_address != 384) {
    return bad("Lyra sprite phase stride mismatch");
  }
  for (size_t i = 0; i < result.entries.size(); ++i) {
    const auto& e = result.entries[i];
    const size_t length = static_cast<size_t>(e.count) * e.stride;
    const uint32_t data_crc = Crc32(image + e.pc_address, length);
    if (crcs != nullptr) {
      crcs->entries.push_back({i, e.id, e.pc_address,
                               static_cast<uint32_t>(length), e.crc32,
                               data_crc});
    } else if (data_crc != e.crc32) {
      return bad("Lyra data CRC mismatch");
    }
  }
  for (size_t map = 0; map < 192; ++map) {
    std::array<uint8_t, 256> high{};
    std::array<uint8_t, 256> low{};
    for (size_t table : {19U, 20U}) {
      const auto& e = result.entries[table];
      uint32_t stream_pc = 0;
      if (!StreamPointerPc(size, U24(image + e.pc_address + map * 3),
                           &stream_pc)) {
        return bad("Lyra map pointer outside owned stream regions");
      }
      size_t consumed_end = 0;
      if (!DecodeStream(image, size, stream_pc, table == 19 ? &high : &low,
                        &consumed_end)) {
        return bad("Lyra compressed map stream invalid");
      }
      if (supported_revision2) {
        const uint32_t slot_begin =
            table == 19 ? kLyraA0HighStreamPc : kLyraA0LowStreamPc;
        const uint32_t owned_end = kLyraA0LowStreamPc + kLyraA0StreamSlotSize;
        if (map == 0xA0) {
          if (stream_pc != slot_begin ||
              consumed_end > slot_begin + kLyraA0StreamSlotSize) {
            return bad("Lyra A0 stream exceeds its dedicated slot");
          }
        } else if (stream_pc < owned_end &&
                   consumed_end > kLyraA0HighStreamPc) {
          return bad("Lyra A0 stream reservation overlaps another map");
        }
      }
    }
    for (size_t tile = 0; tile < high.size(); ++tile) {
      if ((static_cast<uint16_t>(high[tile]) << 8 | low[tile]) >= 17728) {
        return bad("Lyra Tile32 reference exceeds existing capacity");
      }
    }
    for (size_t table : {15U, 16U, 17U}) {
      const auto& e = result.entries[table];
      if (!CheckSpritePointer(image, size,
                              U16(image + e.pc_address + map * 2))) {
        return bad("Lyra sprite pointer outside list region or unterminated");
      }
    }
    if (map >= active) {
      const auto& parent = result.entries[6];
      const auto& role = result.entries[28];
      const auto& overlay = result.entries[4];
      const auto& area_size = result.entries[29];
      if (image[parent.pc_address + map] != map ||
          image[role.pc_address + map] != 3 ||
          U16(image + overlay.pc_address + map * 2) != 0x00FF ||
          image[area_size.pc_address + map] != 0) {
        return bad("Lyra inactive tail role or parent is invalid");
      }
    }
    if (supported_revision2 && map == 0xA0 &&
        (image[result.entries[6].pc_address + map] != map ||
         image[result.entries[28].pc_address + map] != (offline_only ? 3 : 0) ||
         U16(image + result.entries[4].pc_address + map * 2) != 0x00FF ||
         image[result.entries[29].pc_address + map] != 0)) {
      return bad("Lyra A0 terrain role, parent, overlay or size is invalid");
    }
  }
  return result;
}

LyraLayoutInspection InspectLyraLayout(const uint8_t* image, size_t size) {
  return InspectLyraLayoutImpl(image, size, nullptr);
}

std::optional<std::span<const uint8_t>> LyraLayoutRecord(
    const LyraLayoutInspection& layout, const uint8_t* image, size_t size,
    uint16_t table_id, size_t index) {
  if (layout.presence != LyraLayoutPresence::kValid || image == nullptr) {
    return std::nullopt;
  }
  for (const auto& entry : layout.entries) {
    if (entry.id != table_id) {
      continue;
    }
    if (index >= entry.count) {
      return std::nullopt;
    }
    if (entry.kind != 1 && entry.kind != 8) {
      return std::nullopt;
    }
    const size_t start = entry.pc_address + index * entry.stride;
    if (start > size || entry.stride > size - start) {
      return std::nullopt;
    }
    return std::span<const uint8_t>(image + start, entry.stride);
  }
  return std::nullopt;
}

std::optional<std::array<uint16_t, 256>> LyraMapTile32(
    const LyraLayoutInspection& layout, const uint8_t* image, size_t size,
    size_t map_index) {
  auto high_record = LyraLayoutRecord(layout, image, size, 20, map_index);
  auto low_record = LyraLayoutRecord(layout, image, size, 21, map_index);
  if (!high_record || !low_record || high_record->size() != 3 ||
      low_record->size() != 3) {
    return std::nullopt;
  }
  std::array<uint8_t, 256> high{};
  std::array<uint8_t, 256> low{};
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  if (!StreamPointerPc(size, U24(high_record->data()), &high_pc, &layout) ||
      !StreamPointerPc(size, U24(low_record->data()), &low_pc, &layout) ||
      !DecodeStream(image, size, high_pc, &high, nullptr, &layout) ||
      !DecodeStream(image, size, low_pc, &low, nullptr, &layout)) {
    return std::nullopt;
  }
  std::array<uint16_t, 256> tiles{};
  for (size_t i = 0; i < tiles.size(); ++i) {
    tiles[i] = static_cast<uint16_t>((high[i] << 8) | low[i]);
    if (tiles[i] >= 17728) {
      return std::nullopt;
    }
  }
  return tiles;
}

absl::StatusOr<std::vector<uint8_t>> SealNativeOverworldTerrain(
    const std::vector<uint8_t>& baseline, std::vector<uint8_t> candidate,
    std::span<const NativeOverworldPropertyEdit> properties,
    std::span<const NativeOverworldSpriteEdit> sprites,
    const NativeOverworldAuthoringMetadata* baseline_metadata,
    const NativeOverworldAuthoringMetadata* publish_metadata,
    const NativeOverworldPaletteEdits* palettes,
    const NativeOverworldEndpointEdits* endpoints,
    const NativePageTile16Edits* page_tile16,
    bool allow_experimental_page_tile16,
    const NativeOverworldItemEdits* items) {
  const auto layout = InspectLyraLayout(baseline.data(), baseline.size());
  if (layout.presence != LyraLayoutPresence::kValid ||
      !IsNativeSpecialOverworldLayout(layout) ||
      candidate.size() != baseline.size()) {
    return absl::FailedPreconditionError(
        "Native terrain publication requires a valid unchanged image extent");
  }
  if (layout.revision == 5 && !allow_experimental_page_tile16)
    return absl::FailedPreconditionError(
        "Native page Tile16 requires explicit source-only prototype admission");
  if (page_tile16 && layout.revision != 5)
    return absl::FailedPreconditionError(
        "Native page Tile16 requires revision 5");
  if (publish_metadata && !layout.has_authoring_metadata)
    return absl::InvalidArgumentError(
        "Native placement publication requires authoring metadata in layout");
  if (baseline_metadata && !layout.has_authoring_metadata)
    return absl::InvalidArgumentError(
        "Native baseline metadata witness requires authoring metadata in "
        "layout");
  if ((baseline_metadata == nullptr) != (publish_metadata == nullptr))
    return absl::InvalidArgumentError(
        "Native metadata Save requires both expected and proposed values");
  auto writable_table = [](uint16_t id) {
    return id == 20 || id == 21 || (id >= 210 && id <= 213) ||
           (id >= 400 && id <= 404);
  };
  std::vector<std::pair<size_t, size_t>> ranges = {
      {0x1794D, 0x1794D + 160 * 3}, {0x17B2D, 0x17B2D + 160 * 3}};
  for (const auto& e : layout.entries)
    if (writable_table(e.id))
      ranges.emplace_back(e.pc_address, e.pc_address + e.count * e.stride);

  ASSIGN_OR_RETURN(auto oost,
                   zelda3::InspectOostTile16Layout(baseline, &layout));
  if (oost) {
    const auto world1 = oost->World1PcSpans();
    ranges.insert(ranges.end(), world1.begin(), world1.end());
    const auto world2 = oost->World2PcSpans();
    ranges.insert(ranges.end(), world2.begin(), world2.end());
  }
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    if (baseline[pc] == candidate[pc])
      continue;
    if (std::none_of(ranges.begin(), ranges.end(), [pc](const auto& r) {
          return pc >= r.first && pc < r.second;
        })) {
      return absl::PermissionDeniedError(
          "Native terrain candidate changes an unowned byte");
    }
  }
  if (page_tile16) {
    const auto* entry = FindEntry(layout, kNativePageTile16TableId);
    ASSIGN_OR_RETURN(auto expected,
                     EncodeNativePageTile16(page_tile16->expected,
                                            layout.capacity, entry->count));
    ASSIGN_OR_RETURN(auto proposed,
                     EncodeNativePageTile16(page_tile16->value, layout.capacity,
                                            entry->count));
    if (!std::equal(expected.begin(), expected.end(),
                    baseline.begin() + entry->pc_address))
      return absl::FailedPreconditionError(
          "Native page Tile16 baseline changed");
    std::copy(proposed.begin(), proposed.end(),
              candidate.begin() + entry->pc_address);
  }
  // Palette authority is typed and separate from terrain candidate bytes.
  // Resolve and validate the complete batch before applying any palette edit.
  struct PaletteWrite {
    uint32_t pc;
    std::vector<uint8_t> value;
  };
  std::vector<PaletteWrite> palette_writes;
  std::set<uint32_t> palette_bytes;
  auto stage_palette = [&](uint32_t pc, std::span<const uint8_t> expected,
                           std::span<const uint8_t> value) -> absl::Status {
    if (expected.size() != value.size() || pc > baseline.size() ||
        value.size() > baseline.size() - pc)
      return absl::InvalidArgumentError("Native palette span is invalid");
    auto overlaps = [&](size_t start, size_t end) {
      return pc < end && start < pc + value.size();
    };
    if (overlaps(kDescriptorPc, kDescriptorPc + kDescriptorSize))
      return absl::PermissionDeniedError("Native palette overlaps descriptor");
    for (const auto& entry : layout.entries)
      if (overlaps(entry.pc_address,
                   entry.pc_address + entry.count * entry.stride))
        return absl::PermissionDeniedError(
            "Native palette overlaps a directory payload");
    for (const auto& storage :
         {std::span<const internal::NativeOverworldTableStorage>(
              internal::kProperties),
          std::span<const internal::NativeOverworldTableStorage>(
              internal::kOtherNativeStorage)}) {
      for (const auto& entry : storage) {
        if (entry.native_pc == 0)
          continue;
        const size_t stride =
            entry.id >= 500 ? 1 : FindEntry(layout, entry.id)->stride;
        if (overlaps(entry.native_pc,
                     entry.native_pc + entry.native_count * stride))
          return absl::PermissionDeniedError(
              "Native palette overlaps an original native table");
      }
    }
    if (!std::equal(expected.begin(), expected.end(), baseline.begin() + pc))
      return absl::FailedPreconditionError("Native palette preimage changed");
    if (!std::equal(baseline.begin() + pc, baseline.begin() + pc + value.size(),
                    candidate.begin() + pc))
      return absl::PermissionDeniedError(
          "Native terrain candidate aliases palette storage");
    for (size_t i = 0; i < value.size(); ++i)
      if (!palette_bytes.insert(pc + i).second)
        return absl::InvalidArgumentError(
            "Duplicate or overlapping native palette edits");
    palette_writes.push_back(
        {pc, std::vector<uint8_t>(value.begin(), value.end())});
    return absl::OkStatus();
  };
  if (palettes) {
    using gfx::palette_group_internal::OverworldPaletteKind;
    std::set<uint8_t> dungeon_palette_sets;
    if (!palettes->selectors.empty()) {
      uint32_t table = 0;
      if (!NativeToPc(U24(baseline.data() + 0xB5DD), &table) ||
          table > baseline.size() || 296 * 2 > baseline.size() - table)
        return absl::FailedPreconditionError(
            "Dungeon palette ownership table is unavailable");
      const uint32_t bank = static_cast<uint32_t>(baseline[0xB5E7]) << 16;
      for (int room = 0; room < 296; ++room) {
        uint32_t pc = 0;
        if (!NativeToPc(bank | U16(baseline.data() + table + room * 2), &pc) ||
            pc > baseline.size() || 14 > baseline.size() - pc)
          return absl::FailedPreconditionError(
              "Dungeon palette ownership is unavailable");
        dungeon_palette_sets.insert(baseline[pc + 1]);
      }
    }
    for (const auto& row : palettes->selectors) {
      using gfx::palette_group_internal::OverworldPaletteLayout;
      if (row.group_index >= palettes->layout.PaletteSetCount() ||
          row.value[3] != row.expected[3])
        return absl::InvalidArgumentError(
            "Native palette selector row or reserved fourth byte is invalid");
      // The US native carrier's OW rows overlap UnderworldPaletteSets $29-$47.
      if (row.group_index < OverworldPaletteLayout::kLegacyPaletteSetCount &&
          dungeon_palette_sets.count(0x29 + row.group_index))
        return absl::PermissionDeniedError(
            "Native palette selector row is owned by a dungeon room");
      for (int slot = 0; slot < 2; ++slot)
        if (row.value[slot] != 0xFF)
          RETURN_IF_ERROR(palettes->layout
                              .Resolve(OverworldPaletteKind::kAuxiliary,
                                       row.value[slot], baseline.size())
                              .status());
      if (row.value[2] != 0xFF)
        RETURN_IF_ERROR(palettes->layout
                            .Resolve(OverworldPaletteKind::kAnimated,
                                     row.value[2], baseline.size())
                            .status());
      ASSIGN_OR_RETURN(const uint32_t row_pc,
                       palettes->layout.ResolvePaletteSetAddress(
                           row.group_index, 0x75504, baseline.size()));
      RETURN_IF_ERROR(stage_palette(row_pc, row.expected, row.value));
    }
    for (const auto& color : palettes->colors) {
      const char* group = nullptr;
      switch (color.kind) {
        case NativeOverworldPaletteKind::kMain:
          group = "ow_main";
          break;
        case NativeOverworldPaletteKind::kAuxiliary:
          group = "ow_aux";
          break;
        case NativeOverworldPaletteKind::kAnimated:
          group = "ow_animated";
          break;
        default:
          return absl::InvalidArgumentError(
              "Unsupported native palette family");
      }
      if (color.value > 0x7FFF || color.expected > 0x7FFF)
        return absl::InvalidArgumentError(
            "Native palette color must be BGR555");
      ASSIGN_OR_RETURN(const auto pc,
                       gfx::palette_group_internal::ResolvePaletteColorAddress(
                           palettes->layout, group, color.palette_index,
                           color.color_index, baseline.size()));
      const std::array<uint8_t, 2> before = {
          static_cast<uint8_t>(color.expected),
          static_cast<uint8_t>(color.expected >> 8)};
      const std::array<uint8_t, 2> after = {
          static_cast<uint8_t>(color.value),
          static_cast<uint8_t>(color.value >> 8)};
      RETURN_IF_ERROR(stage_palette(pc, before, after));
    }
  }
  for (uint16_t id : {20, 21}) {
    const auto& e = *FindEntry(layout, id);
    const size_t prefix = id == 20 ? 0x1794D : 0x17B2D;
    if (!std::equal(candidate.begin() + e.pc_address,
                    candidate.begin() + e.pc_address + 160 * 3,
                    candidate.begin() + prefix)) {
      return absl::FailedPreconditionError(
          "Native terrain pointer mirrors disagree");
    }
  }
  using PropertyStorage = internal::NativeOverworldTableStorage;
  const auto& kProperties = internal::kProperties;
  const auto& kOtherNativeStorage = internal::kOtherNativeStorage;
  std::vector<uint16_t> changed_properties;
  auto changed = [&](uint16_t id) {
    if (std::find(changed_properties.begin(), changed_properties.end(), id) ==
        changed_properties.end())
      changed_properties.push_back(id);
  };
  // Geometry is one complete row, including parent, size and all navigation
  // values. A property edit cannot grant an isolated parent or camera write.
  std::array<uint16_t, 192> geometry_fields{};
  for (const auto& edit : properties) {
    const int bit = edit.table_id == 30 ? 9 : edit.table_id - 7;
    if (((edit.table_id >= 7 && edit.table_id <= 15) || edit.table_id == 30) &&
        edit.map_id < geometry_fields.size())
      geometry_fields[edit.map_id] |= 1 << bit;
  }
  for (uint16_t fields : geometry_fields)
    if (fields != 0 && fields != 0x3FF)
      return absl::InvalidArgumentError(
          "Native geometry requires parent, size and all navigation values");
  // Validate the whole batch before publishing anything to the caller.
  std::vector<std::pair<uint16_t, uint16_t>> edited_slots;
  for (const auto& edit : properties) {
    // The original Light World selectors occupy three 64-byte phases.
    // Table 500 is fixed storage, with no directory entry or CRC mirror.
    if (edit.table_id == 500) {
      const auto fixed =
          std::find_if(kOtherNativeStorage.begin(), kOtherNativeStorage.end(),
                       [](const auto& s) { return s.id == 500; });
      const auto key = std::pair{edit.table_id, edit.map_id};
      if (layout.revision != 5 || edit.map_id >= 192 ||
          fixed == kOtherNativeStorage.end() || edit.value.size() != 1 ||
          std::find(edited_slots.begin(), edited_slots.end(), key) !=
              edited_slots.end())
        return absl::InvalidArgumentError("Invalid native LW sprite selector");
      const size_t at = fixed->native_pc + edit.map_id;
      if (at >= baseline.size() || candidate[at] != baseline[at])
        return absl::FailedPreconditionError(
            "LW sprite selector source changed");
      for (const auto& table : layout.entries)
        if (at >= table.pc_address &&
            at - table.pc_address < table.count * table.stride)
          return absl::PermissionDeniedError(
              "LW sprite selector aliases a directory table");
      edited_slots.push_back(key);
      candidate[at] = edit.value[0];
      continue;
    }
    const auto storage =
        std::find_if(kProperties.begin(), kProperties.end(),
                     [&](const auto& p) { return p.id == edit.table_id; });
    const auto* entry = FindEntry(layout, edit.table_id);
    const auto key = std::pair{edit.table_id, edit.map_id};
    if (storage == kProperties.end() || entry == nullptr ||
        edit.map_id >= layout.capacity || edit.map_id < storage->native_first ||
        edit.value.size() != entry->stride ||
        std::find(edited_slots.begin(), edited_slots.end(), key) !=
            edited_slots.end())
      return absl::InvalidArgumentError(
          "Invalid, unsupported or duplicate native property edit");
    if (layout.revision == 3 &&
        (edit.table_id == 410 || edit.table_id == 411)) {
      return absl::FailedPreconditionError(
          "Native revision-3 layout has no appearance tables 410/411");
    }
    if (edit.table_id == 410) {
      const uint8_t f = edit.value[0];
      if (edit.map_id >= layout.active_count)
        return absl::InvalidArgumentError(
            "Native appearance edit beyond materialized map capacity");
      if (f > 3)
        return absl::InvalidArgumentError(
            "Native appearance flags use only bits 0..1");
      if ((f & 2) != 0 && (f & 1) == 0)
        return absl::InvalidArgumentError(
            "Native appearance fullBG requires physical BG profile (bit0)");
      if (edit.map_id < 0x80 && f != 0)
        return absl::InvalidArgumentError(
            "Native appearance flags are reserved for maps 0x80 and above");
    }
    if (edit.table_id == 411) {
      for (size_t c = 0; c < 128; ++c) {
        const uint16_t word = static_cast<uint16_t>(
            edit.value[c * 2] | (edit.value[c * 2 + 1] << 8));
        if (word > 0x7FFF)
          return absl::InvalidArgumentError(
              "Native appearance palette uses BGR555 words 0..32767");
      }
      if (edit.map_id >= layout.active_count || edit.map_id < 0x80)
        return absl::InvalidArgumentError(
            "Native appearance palette row index invalid for materialized map");
    }
    edited_slots.push_back(key);
    const size_t row = edit.table_id == 411 ? edit.map_id - 0x80 : edit.map_id;
    if (row >= entry->count)
      return absl::InvalidArgumentError(
          "Native property row is outside its table");
    const size_t at = entry->pc_address + row * entry->stride;
    // A valid directory may relocate a full-capacity table onto an original
    // shorter table. Its tail must not become permission to change the next
    // native family, even when all directory CRCs would still validate.
    for (const auto& native_ranges :
         {std::span<const PropertyStorage>(kProperties),
          std::span<const PropertyStorage>(kOtherNativeStorage)}) {
      for (const auto& native : native_ranges) {
        if (native.native_pc == 0)
          continue;
        const size_t stride =
            native.id >= 500 ? 1 : FindEntry(layout, native.id)->stride;
        const size_t end = native.native_pc + native.native_count * stride;
        if (at >= end || native.native_pc >= at + entry->stride)
          continue;
        const bool exact_mirror =
            edit.map_id < storage->native_first + storage->native_count &&
            native.native_pc == storage->native_pc &&
            native.native_first == storage->native_first &&
            native.native_count == storage->native_count &&
            stride == entry->stride &&
            at == storage->native_pc +
                      (edit.map_id - storage->native_first) * entry->stride;
        if (!exact_mirror)
          return absl::PermissionDeniedError(
              "Native property allocation aliases another native table");
      }
    }
    if (!std::equal(edit.value.begin(), edit.value.end(),
                    candidate.begin() + at)) {
      std::copy(edit.value.begin(), edit.value.end(), candidate.begin() + at);
      changed(edit.table_id);
    }
  }
  for (const auto& edit : properties) {
    if (edit.table_id == 500)
      continue;
    const auto& entry = *FindEntry(layout, edit.table_id);
    const size_t row = edit.table_id == 411 ? edit.map_id - 0x80 : edit.map_id;
    const size_t at = entry.pc_address + row * entry.stride;
    if (std::equal(candidate.begin() + at,
                   candidate.begin() + at + entry.stride,
                   baseline.begin() + at))
      continue;
    auto storage =
        *std::find_if(kProperties.begin(), kProperties.end(),
                      [&](const auto& p) { return p.id == edit.table_id; });
    // Native dark/special music has one slot, unlike the tail's four phases.
    // Do not silently collapse an authored phase difference into that slot.
    const bool shared_music =
        edit.map_id >= 64 && edit.map_id < 160 &&
        (edit.table_id == 28 || (edit.table_id >= 32 && edit.table_id <= 35));
    std::array<uint16_t, 5> aliases{};
    size_t alias_count = 0;
    if (shared_music) {
      aliases = {28, 32, 33, 34, 35};
      alias_count = 5;
      storage = {28, 0x14403, 64, 96};
    } else if (layout.revision == 5 && edit.map_id >= 128 &&
               edit.table_id >= 36 && edit.table_id <= 39) {
      // Only phase zero owns the original single-phase compatibility mirror.
      continue;
    } else if (edit.map_id < 160 && layout.revision != 5) {
      if (edit.table_id == 24 || edit.table_id == 36 || edit.table_id == 39) {
        aliases = {24, 36, 39, 0};
        alias_count = 3;
      } else if (edit.table_id == 25 || edit.table_id == 37 ||
                 edit.table_id == 38) {
        aliases = {25, 37, 38, 0};
        alias_count = 3;
      }
    }
    for (size_t i = 0; i < alias_count; ++i) {
      const auto& alias = *FindEntry(layout, aliases[i]);
      if (candidate[alias.pc_address + edit.map_id] != candidate[at])
        return absl::FailedPreconditionError(
            "Native property phases share one legacy slot");
    }
    if (storage.native_pc == 0 || storage.native_count == 0 ||
        edit.map_id >= storage.native_first + storage.native_count)
      continue;
    const size_t native =
        storage.native_pc + (edit.map_id - storage.native_first) * entry.stride;
    if (native > candidate.size() || entry.stride > candidate.size() - native)
      return absl::OutOfRangeError("Native property mirror is outside ROM");
    for (const auto& other : layout.entries) {
      const size_t end = other.pc_address + other.count * other.stride;
      if (native < end && other.pc_address < native + entry.stride &&
          (other.id != edit.table_id || native != at))
        return absl::PermissionDeniedError(
            "Native property mirror overlaps another directory allocation");
    }
    std::copy_n(candidate.begin() + at, entry.stride,
                candidate.begin() + native);
  }
  std::optional<NativeOverworldAuthoringMetadata> saved_endpoint_metadata;
  ASSIGN_OR_RETURN(const auto expanded_tables, InspectExpandedTables(baseline));
  const uint16_t max_return_count =
      (expanded_tables.has_value() && expanded_tables->has_exits_256())
          ? expanded_tables->exit_capacity
          : 0x4F;
  if (layout.has_authoring_metadata) {
    const auto* meta_entry = FindEntry(layout, kNativeAuthoringMetadataTableId);
    if (!meta_entry ||
        meta_entry->count * meta_entry->stride != kNativeAuthoringMetadataSize)
      return absl::FailedPreconditionError(
          "Native authoring metadata record size mismatch");
    ASSIGN_OR_RETURN(saved_endpoint_metadata,
                     DecodeNativeOverworldAuthoringMetadata(
                         {baseline.data() + meta_entry->pc_address,
                          kNativeAuthoringMetadataSize},
                         layout.capacity, max_return_count));
    RETURN_IF_ERROR(ValidateNativeEndpointPlacementWitness(
        baseline, *saved_endpoint_metadata));
    if (baseline_metadata) {
      if (*saved_endpoint_metadata != *baseline_metadata)
        return absl::FailedPreconditionError(
            "Native authoring metadata baseline witness disagrees with ROM");
      RETURN_IF_ERROR(ValidateNativeAuthoringEndpointTransition(
          *baseline_metadata, *publish_metadata, layout.capacity,
          endpoints ? *endpoints : NativeOverworldEndpointEdits{},
          max_return_count));
      const auto old_witness =
          PlanNativeOverworldSpriteSave(baseline, {}, baseline_metadata);
      if (!old_witness.ok())
        return old_witness.status();
    }
    if (publish_metadata) {
      ASSIGN_OR_RETURN(auto encoded, EncodeNativeOverworldAuthoringMetadata(
                                         *publish_metadata, layout.capacity,
                                         max_return_count));
      if (!std::equal(encoded.begin(), encoded.end(),
                      baseline.begin() + meta_entry->pc_address))
        changed(kNativeAuthoringMetadataTableId);
      std::copy(encoded.begin(), encoded.end(),
                candidate.begin() + meta_entry->pc_address);
    }
  } else if (baseline_metadata || publish_metadata) {
    return absl::InvalidArgumentError(
        "Native layout has no authoring metadata table");
  }
  const NativeOverworldAuthoringMetadata* sprite_witness = publish_metadata;
  auto sprite_plan =
      PlanNativeOverworldSpriteSave(baseline, sprites, sprite_witness);
  if (!sprite_plan.ok())
    return sprite_plan.status();
  for (const auto& write : *sprite_plan)
    std::copy(write.bytes.begin(), write.bytes.end(),
              candidate.begin() + write.address);
  if (endpoints) {
    ASSIGN_OR_RETURN(auto endpoint_plan, PlanNativeOverworldEndpointSave(
                                             baseline, *endpoints, candidate));
    for (const auto& write : endpoint_plan) {
      if (!std::equal(candidate.begin() + write.address,
                      candidate.begin() + write.address + write.bytes.size(),
                      baseline.begin() + write.address))
        return absl::PermissionDeniedError(
            "Native edit aliases endpoint storage");
      std::copy(write.bytes.begin(), write.bytes.end(),
                candidate.begin() + write.address);
    }
  }
  bool wrote_items = false;
  if (items) {
    ASSIGN_OR_RETURN(auto item_plan,
                     PlanNativeOverworldItemSave(baseline, *items, candidate));
    wrote_items = !item_plan.empty();
    for (const auto& write : item_plan) {
      if (!std::equal(candidate.begin() + write.address,
                      candidate.begin() + write.address + write.bytes.size(),
                      baseline.begin() + write.address))
        return absl::PermissionDeniedError("Native edit aliases item storage");
      std::copy(write.bytes.begin(), write.bytes.end(),
                candidate.begin() + write.address);
    }
  }
  for (const auto& write : palette_writes) {
    // Properties/sprites must not gain a second authority over palette bytes.
    if (!std::equal(candidate.begin() + write.pc,
                    candidate.begin() + write.pc + write.value.size(),
                    baseline.begin() + write.pc))
      return absl::PermissionDeniedError(
          "Native property or sprite edit aliases palette storage");
    std::copy(write.value.begin(), write.value.end(),
              candidate.begin() + write.pc);
  }
  auto put32 = [&](size_t pc, uint32_t value) {
    for (int i = 0; i < 4; ++i)
      candidate[pc + i] = static_cast<uint8_t>(value >> (i * 8));
  };
  for (size_t i = 0; i < layout.entries.size(); ++i) {
    const auto& e = layout.entries[i];
    if (writable_table(e.id) ||
        (page_tile16 && e.id == kNativePageTile16TableId) ||
        (!sprites.empty() && (e.id == 100 || (e.id >= 16 && e.id <= 18))) ||
        (wrote_items && (e.id == 22 || e.id == 23)) ||
        std::find(changed_properties.begin(), changed_properties.end(), e.id) !=
            changed_properties.end() ||
        (publish_metadata && e.id == kNativeAuthoringMetadataTableId)) {
      // A tail sprite Save may grow table 100, so read the candidate count.
      const size_t row = kDescriptorPc + kHeaderSize + i * kEntrySize;
      put32(row + 12,
            Crc32(candidate.data() + e.pc_address,
                  size_t{U16(candidate.data() + row + 8)} * e.stride));
    }
  }
  put32(kDescriptorPc + 28, 0);
  put32(kDescriptorPc + 28,
        Crc32(candidate.data() + kDescriptorPc, kDescriptorSize));
  const auto checked = InspectLyraLayout(candidate.data(), candidate.size());
  if (checked.presence != LyraLayoutPresence::kValid ||
      !IsNativeSpecialOverworldLayout(checked) ||
      !SealerAddedNoStaleCrc(layout, checked))
    return absl::FailedPreconditionError(
        "Native terrain candidate is invalid: " + checked.error);
  if (saved_endpoint_metadata)
    RETURN_IF_ERROR(ValidateNativeEndpointPlacementWitness(
        candidate,
        publish_metadata ? *publish_metadata : *saved_endpoint_metadata));
  if (publish_metadata) {
    for (const auto* metadata : {baseline_metadata, publish_metadata}) {
      const auto& image = metadata == baseline_metadata ? baseline : candidate;
      const auto& descriptor = metadata == baseline_metadata ? layout : checked;
      for (const auto& placement : metadata->placements) {
        const auto* sprite =
            std::get_if<NativeAuthoringSpritePlacement>(&placement.value);
        if (!sprite || placement.state != NativePlacementState::kBound)
          continue;
        const auto owner = LyraLayoutRecord(descriptor, image.data(),
                                            image.size(), 7, sprite->owner_map);
        if (!owner || (*owner)[0] != sprite->owner_map)
          return absl::FailedPreconditionError(
              "Native placement witness must reference an owning area");
      }
    }
    const auto final_witness =
        PlanNativeOverworldSpriteSave(candidate, {}, publish_metadata);
    if (!final_witness.ok())
      return final_witness.status();
  }
  return candidate;
}

absl::StatusOr<TailMapGraphicsSealResult> SealTailMapGraphicsProperties(
    const std::vector<uint8_t>& baseline, uint8_t map_id,
    const std::array<uint8_t, 8>& graphics_sheets, uint8_t palette_set,
    bool allow_experimental_page_tile16) {
  if (map_id < 0xA0 || map_id >= 0xC0) {
    return absl::InvalidArgumentError(
        "Tail map graphics sealing requires a tail map in $A0-$BF");
  }
  const auto layout = InspectLyraLayout(baseline.data(), baseline.size());
  if (layout.presence != LyraLayoutPresence::kValid ||
      !IsNativeSpecialOverworldLayout(layout)) {
    return absl::FailedPreconditionError(
        "Tail map graphics sealing requires a valid native Lyra descriptor");
  }
  if (map_id >= layout.capacity) {
    return absl::OutOfRangeError(
        "Tail map index exceeds native Lyra descriptor capacity");
  }
  if (baseline.size() < 0x8000) {
    return absl::FailedPreconditionError("ROM image is too small for LoROM");
  }

  const auto parent_rec =
      LyraLayoutRecord(layout, baseline.data(), baseline.size(), 7, map_id);
  if (!parent_rec || parent_rec->size() != 1) {
    return absl::FailedPreconditionError(
        "Native parent table record is unavailable");
  }
  const uint8_t parent_map_id = (*parent_rec)[0];
  if (parent_map_id < 0xA0 || parent_map_id >= 0xC0 ||
      parent_map_id >= layout.capacity) {
    return absl::FailedPreconditionError(
        "Tail map parent is outside the $A0-$BF tail range");
  }

  std::vector<uint8_t> group_maps;
  for (uint16_t candidate_map = 0xA0;
       candidate_map < std::min<uint16_t>(0xC0, layout.capacity);
       ++candidate_map) {
    const auto rec = LyraLayoutRecord(layout, baseline.data(), baseline.size(),
                                      7, candidate_map);
    if (!rec || rec->size() != 1) {
      return absl::FailedPreconditionError(
          "Native parent table record is incomplete");
    }
    if ((*rec)[0] == parent_map_id) {
      group_maps.push_back(static_cast<uint8_t>(candidate_map));
    }
  }
  if (std::find(group_maps.begin(), group_maps.end(), parent_map_id) ==
          group_maps.end() ||
      std::find(group_maps.begin(), group_maps.end(), map_id) ==
          group_maps.end()) {
    return absl::FailedPreconditionError(
        "Tail map group membership does not contain parent and target page");
  }

  std::vector<NativeOverworldPropertyEdit> edits;
  std::vector<std::pair<size_t, size_t>> allowed_payload_ranges;
  auto record_span_range =
      [&](uint16_t table_id, size_t row_index,
          size_t expected_stride) -> absl::StatusOr<std::span<const uint8_t>> {
    const auto rec = LyraLayoutRecord(layout, baseline.data(), baseline.size(),
                                      table_id, row_index);
    if (!rec || rec->size() != expected_stride) {
      return absl::FailedPreconditionError(
          "Required Lyra descriptor property record is unavailable");
    }
    const size_t begin = static_cast<size_t>(rec->data() - baseline.data());
    allowed_payload_ranges.emplace_back(begin, begin + rec->size());
    return *rec;
  };

  for (uint8_t member : group_maps) {
    RETURN_IF_ERROR(record_span_range(6, member, 8).status());
    RETURN_IF_ERROR(record_span_range(31, member, 1).status());
    edits.push_back(
        {6, member,
         std::vector<uint8_t>(graphics_sheets.begin(), graphics_sheets.end())});
    edits.push_back({31, member, {palette_set}});
  }

  if (layout.revision >= 4 && group_maps.size() > 1) {
    const auto parent_410 = LyraLayoutRecord(
        layout, baseline.data(), baseline.size(), 410, parent_map_id);
    const auto parent_411 = LyraLayoutRecord(
        layout, baseline.data(), baseline.size(), 411, parent_map_id - 0x80);
    if (!parent_410 || parent_410->size() != 1 || !parent_411 ||
        parent_411->size() != 256) {
      return absl::FailedPreconditionError(
          "Native appearance records 410/411 are unavailable on group parent");
    }
    for (uint8_t member : group_maps) {
      if (member == parent_map_id)
        continue;
      const auto member_410 = LyraLayoutRecord(layout, baseline.data(),
                                               baseline.size(), 410, member);
      const auto member_411 = LyraLayoutRecord(
          layout, baseline.data(), baseline.size(), 411, member - 0x80);
      if (!member_410 || member_410->size() != 1 || !member_411 ||
          member_411->size() != 256) {
        return absl::FailedPreconditionError(
            "Native appearance records 410/411 are unavailable on group child");
      }
      if ((*member_410)[0] != (*parent_410)[0]) {
        RETURN_IF_ERROR(record_span_range(410, member, 1).status());
        edits.push_back({410, member, {(*parent_410)[0]}});
      }
      if (!std::equal(member_411->begin(), member_411->end(),
                      parent_411->begin())) {
        RETURN_IF_ERROR(record_span_range(411, member - 0x80, 256).status());
        edits.push_back(
            {411, member,
             std::vector<uint8_t>(parent_411->begin(), parent_411->end())});
      }
    }
  }

  ASSIGN_OR_RETURN(auto sealed,
                   SealNativeOverworldTerrain(
                       baseline, baseline, edits, {}, nullptr, nullptr, nullptr,
                       nullptr, nullptr, allow_experimental_page_tile16));

  // Reseal LoROM SNES internal header checksum + complement at PC 0x7FDC..0x7FDF.
  uint32_t sum = 0x1FE;
  for (size_t pc = 0; pc < sealed.size(); ++pc) {
    if (pc < 0x7FDC || pc >= 0x7FE0) {
      sum += sealed[pc];
    }
  }
  const uint16_t checksum = static_cast<uint16_t>(sum & 0xFFFF);
  const uint16_t complement = static_cast<uint16_t>(checksum ^ 0xFFFF);
  sealed[0x7FDC] = static_cast<uint8_t>(complement);
  sealed[0x7FDD] = static_cast<uint8_t>(complement >> 8);
  sealed[0x7FDE] = static_cast<uint8_t>(checksum);
  sealed[0x7FDF] = static_cast<uint8_t>(checksum >> 8);

  const auto verified = InspectLyraLayout(sealed.data(), sealed.size());
  if (verified.presence != LyraLayoutPresence::kValid ||
      !IsNativeSpecialOverworldLayout(verified) ||
      !SealerAddedNoStaleCrc(layout, verified)) {
    return absl::FailedPreconditionError(
        "Resealed tail graphics image failed descriptor validation: " +
        verified.error);
  }

  // Verify group consistency across entries 6, 31, 410, and 411.
  const auto ref_6 = LyraLayoutRecord(verified, sealed.data(), sealed.size(), 6,
                                      parent_map_id);
  const auto ref_31 = LyraLayoutRecord(verified, sealed.data(), sealed.size(),
                                       31, parent_map_id);
  if (!ref_6 || !ref_31 ||
      !std::equal(graphics_sheets.begin(), graphics_sheets.end(),
                  ref_6->begin()) ||
      (*ref_31)[0] != palette_set) {
    return absl::InternalError(
        "Resealed tail graphics image failed readback on parent map");
  }
  for (uint8_t member : group_maps) {
    const auto m6 =
        LyraLayoutRecord(verified, sealed.data(), sealed.size(), 6, member);
    const auto m31 =
        LyraLayoutRecord(verified, sealed.data(), sealed.size(), 31, member);
    if (!m6 || !m31 || !std::equal(ref_6->begin(), ref_6->end(), m6->begin()) ||
        (*m31)[0] != (*ref_31)[0]) {
      return absl::InternalError(
          "Resealed tail graphics group entries 6/31 do not match");
    }
    if (verified.revision >= 4) {
      const auto p410 = LyraLayoutRecord(verified, sealed.data(), sealed.size(),
                                         410, parent_map_id);
      const auto m410 =
          LyraLayoutRecord(verified, sealed.data(), sealed.size(), 410, member);
      const auto p411 = LyraLayoutRecord(verified, sealed.data(), sealed.size(),
                                         411, parent_map_id - 0x80);
      const auto m411 = LyraLayoutRecord(verified, sealed.data(), sealed.size(),
                                         411, member - 0x80);
      if (!p410 || !m410 || !p411 || !m411 || (*p410)[0] != (*m410)[0] ||
          !std::equal(p411->begin(), p411->end(), m411->begin())) {
        return absl::InternalError(
            "Resealed tail graphics group entries 410/411 do not match");
      }
    }
  }

  // Protected maps ($4B, $4C, $53, $54, $9C) must stay byte-identical.
  for (uint8_t prot : std::array<uint8_t, 5>{0x4B, 0x4C, 0x53, 0x54, 0x9C}) {
    for (uint16_t tid : std::array<uint16_t, 4>{6, 20, 21, 31}) {
      const auto before_rec =
          LyraLayoutRecord(layout, baseline.data(), baseline.size(), tid, prot);
      const auto after_rec =
          LyraLayoutRecord(verified, sealed.data(), sealed.size(), tid, prot);
      if (!before_rec || !after_rec ||
          !std::equal(before_rec->begin(), before_rec->end(),
                      after_rec->begin())) {
        return absl::PermissionDeniedError(
            "Protected overworld map bytes changed during tail seal");
      }
    }
  }

  // Strict byte-diff guard: only edited group records, descriptor CRCs, and
  // SNES internal checksum 0x7FDC..0x7FE0 may differ from baseline.
  for (size_t pc = 0; pc < sealed.size(); ++pc) {
    if (sealed[pc] == baseline[pc])
      continue;
    const bool in_checksum = (pc >= 0x7FDC && pc < 0x7FE0);
    const bool in_descriptor =
        (pc >= kDescriptorPc && pc < kDescriptorPc + kDescriptorSize);
    const bool in_payload = std::any_of(
        allowed_payload_ranges.begin(), allowed_payload_ranges.end(),
        [pc](const auto& r) { return pc >= r.first && pc < r.second; });
    if (!in_checksum && !in_descriptor && !in_payload) {
      return absl::PermissionDeniedError(
          "Tail graphics seal modified an unowned byte");
    }
  }

  return TailMapGraphicsSealResult{
      .image = std::move(sealed),
      .parent_map_id = parent_map_id,
      .group_maps = std::move(group_maps),
  };
}

absl::StatusOr<std::vector<uint8_t>> SerializeLyraA0Terrain(
    const std::vector<uint8_t>& baseline,
    const std::array<uint16_t, 256>& tiles) {
  const auto layout = InspectLyraLayout(baseline.data(), baseline.size());
  if (layout.presence != LyraLayoutPresence::kValid ||
      !layout.a0_terrain_write_supported) {
    return absl::FailedPreconditionError(
        "Revision-2 A0 terrain capability required for Save As");
  }
  if (std::any_of(tiles.begin(), tiles.end(), [](uint16_t tile) {
        return tile != 0x2103 && tile != 0x20B2;
      })) {
    return absl::InvalidArgumentError(
        "Lyra pilot terrain supports only existing Tile32 2103 and 20B2");
  }
  for (size_t y : {7U, 8U}) {
    for (size_t x : {7U, 8U}) {
      if (tiles[y * 16 + x] != 0x2103) {
        return absl::FailedPreconditionError(
            "Lyra A0 entry and return anchors must remain walkable");
      }
    }
  }
  auto staged = baseline;
  // A literal block has bounded size: two-byte command + 256 bytes + FF.
  // Preserve all unused slot bytes; never repack shared map-stream storage.
  for (int plane = 0; plane < 2; ++plane) {
    const size_t pc = plane == 0 ? kLyraA0HighStreamPc : kLyraA0LowStreamPc;
    staged[pc] = 0xE0;
    staged[pc + 1] = 0xFF;
    for (size_t tile = 0; tile < tiles.size(); ++tile) {
      staged[pc + 2 + tile] =
          static_cast<uint8_t>(plane == 0 ? tiles[tile] >> 8 : tiles[tile]);
    }
    staged[pc + 258] = 0xFF;
  }
  auto put32 = [&](size_t pc, uint32_t value) {
    for (size_t i = 0; i < 4; ++i)
      staged[pc + i] = static_cast<uint8_t>(value >> (8 * i));
  };
  for (size_t index : {34U, 35U}) {
    const auto& e = layout.entries[index];
    put32(kDescriptorPc + kHeaderSize + index * kEntrySize + 12,
          Crc32(staged.data() + e.pc_address, e.count * e.stride));
  }
  put32(kDescriptorPc + 28, 0);
  put32(kDescriptorPc + 28,
        Crc32(staged.data() + kDescriptorPc, kDescriptorSize));
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    const bool allowed =
        (pc >= kLyraA0HighStreamPc && pc < kLyraA0HighStreamPc + 259) ||
        (pc >= kLyraA0LowStreamPc && pc < kLyraA0LowStreamPc + 259) ||
        (pc >= kDescriptorPc + 28 && pc < kDescriptorPc + 32) ||
        (pc >= kDescriptorPc + 32 + 34 * 16 + 12 &&
         pc < kDescriptorPc + 32 + 34 * 16 + 16) ||
        (pc >= kDescriptorPc + 32 + 35 * 16 + 12 &&
         pc < kDescriptorPc + 32 + 35 * 16 + 16);
    if (!allowed && staged[pc] != baseline[pc]) {
      return absl::InternalError(
          "Lyra terrain staging changed an unowned byte");
    }
  }
  const auto checked = InspectLyraLayout(staged.data(), staged.size());
  if (checked.presence != LyraLayoutPresence::kValid ||
      LyraMapTile32(checked, staged.data(), staged.size(), 0xA0) != tiles) {
    return absl::InternalError("Lyra terrain staged image failed readback");
  }
  return staged;
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
NativeOverworldOwnedRanges(const LyraLayoutInspection& layout,
                           const uint8_t* image, size_t size) {
  if (!IsNativeSpecialOverworldLayout(layout))
    return absl::FailedPreconditionError(
        "Native special-overworld layout required");
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  const auto add = [&ranges](size_t begin, size_t length) {
    ranges.emplace_back(static_cast<uint32_t>(begin),
                        static_cast<uint32_t>(begin + length));
  };
  add(kDescriptorPc, kDescriptorSize);
  for (const auto& e : layout.entries)
    add(e.pc_address, static_cast<size_t>(e.count) * e.stride);
  for (const auto& storage :
       {std::span<const internal::NativeOverworldTableStorage>(
            internal::kProperties),
        std::span<const internal::NativeOverworldTableStorage>(
            internal::kOtherNativeStorage)}) {
    for (const auto& native : storage) {
      if (native.native_pc == 0)
        continue;
      size_t stride = 1;
      if (native.id < 500) {
        const auto entry = std::find_if(
            layout.entries.begin(), layout.entries.end(),
            [&native](const auto& e) { return e.id == native.id; });
        if (entry == layout.entries.end())
          return absl::FailedPreconditionError(
              "Native directory lacks an original-engine table");
        stride = entry->stride;
      }
      add(native.native_pc, native.native_count * stride);
    }
  }
  // Native sprite Save repacks this region and stops at the room sprite
  // table when that table was moved inside it.
  constexpr size_t kSpriteBegin = 0x4C881;
  constexpr size_t kRoomSpriteTableWord = 0x4C298;
  size_t sprite_end = 0x4D62E;
  if (size < sprite_end)
    return absl::FailedPreconditionError(
        "Image ends inside original sprite storage");
  const size_t room_table =
      image[kRoomSpriteTableWord] | (image[kRoomSpriteTableWord + 1] << 8);
  if (room_table >= 0x8000 && 0x40000 + room_table >= kSpriteBegin &&
      0x40000 + room_table < sprite_end)
    sprite_end = 0x40000 + room_table;
  add(kSpriteBegin, sprite_end - kSpriteBegin);
  constexpr size_t kItemBegin = 0x0DC2F9;
  constexpr size_t kItemEnd = 0x0DC89C;
  if (size < kItemEnd)
    return absl::FailedPreconditionError(
        "Image ends inside original item storage");
  add(kItemBegin, kItemEnd - kItemBegin);
  std::sort(ranges.begin(), ranges.end());
  return ranges;
}

absl::StatusOr<LyraCrcReport> CheckLyraLayoutCrcs(const uint8_t* image,
                                                  size_t size) {
  LyraCrcReport report;
  const auto layout = InspectLyraLayoutImpl(image, size, &report);
  if (layout.presence == LyraLayoutPresence::kAbsent)
    return absl::NotFoundError("No OOSOW192 Lyra descriptor at PC 0x147000");
  if (layout.presence != LyraLayoutPresence::kValid)
    return absl::FailedPreconditionError(
        "Lyra layout is invalid for a reason other than CRCs: " + layout.error);
  if (report.entries.size() != layout.entries.size())
    return absl::InternalError("Lyra CRC report does not cover every entry");
  return report;
}

namespace {

absl::Status WriteAndVerifyLyraDescriptorCrcs(
    const std::vector<uint8_t>& baseline, std::vector<uint8_t>& staged,
    const LyraCrcReport& report, std::optional<uint16_t> single_entry_id) {
  const auto put32 = [&staged](size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i)
      staged[at + i] = static_cast<uint8_t>(value >> (i * 8));
  };
  bool found_target = !single_entry_id.has_value();
  for (const auto& entry : report.entries) {
    if (single_entry_id.has_value() && entry.id != *single_entry_id) {
      if (entry.stale()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Cannot reseal Lyra entry %u while entry %u CRC is stale",
            *single_entry_id, entry.id));
      }
      continue;
    }
    if (single_entry_id.has_value() && entry.id == *single_entry_id) {
      found_target = true;
    }
    put32(kDescriptorPc + kHeaderSize + entry.index * kEntrySize + 12,
          entry.computed);
  }
  if (!found_target) {
    return absl::NotFoundError(absl::StrFormat(
        "OOSOW192 directory has no entry %u", *single_entry_id));
  }
  put32(kDescriptorPc + 0x1C, 0);
  put32(kDescriptorPc + 0x1C,
        Crc32(staged.data() + kDescriptorPc, kDescriptorSize));
  // Only the CRC fields are owned. No directory table covers the descriptor
  // (native refuses it; legacy windows exclude it), so every other byte must
  // still match the input.
  const size_t rows_end =
      kDescriptorPc + kHeaderSize + report.entries.size() * kEntrySize;
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    const bool crc_field =
        (pc >= kDescriptorPc + 0x1C && pc < kDescriptorPc + 0x20) ||
        (pc >= kDescriptorPc + kHeaderSize && pc < rows_end &&
         (pc - kDescriptorPc - kHeaderSize) % kEntrySize >= 12);
    if (!crc_field && staged[pc] != baseline[pc])
      return absl::InternalError("Lyra CRC refresh changed a non-CRC byte");
  }
  const auto checked = InspectLyraLayout(staged.data(), staged.size());
  if (checked.presence != LyraLayoutPresence::kValid)
    return absl::InternalError("Lyra CRC refresh failed readback: " +
                               checked.error);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<uint8_t>> RefreshLyraLayoutCrcs(
    const std::vector<uint8_t>& image, LyraCrcReport* before) {
  ASSIGN_OR_RETURN(auto report,
                   CheckLyraLayoutCrcs(image.data(), image.size()));
  auto staged = image;
  RETURN_IF_ERROR(
      WriteAndVerifyLyraDescriptorCrcs(image, staged, report, std::nullopt));
  if (before != nullptr)
    *before = std::move(report);
  return staged;
}

absl::StatusOr<bool> ResealLyraDirectoryEntryCrc(std::vector<uint8_t>& image,
                                                 uint16_t entry_id) {
  auto report = CheckLyraLayoutCrcs(image.data(), image.size());
  if (absl::IsNotFound(report.status())) {
    return false;
  }
  RETURN_IF_ERROR(report.status());
  auto staged = image;
  RETURN_IF_ERROR(
      WriteAndVerifyLyraDescriptorCrcs(image, staged, *report, entry_id));
  image.swap(staged);
  return true;
}

}  // namespace yaze::rom
