#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_TILE16_BANK_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_TILE16_BANK_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "rom/oost_tile16_layout.h"
#include "rom/rom.h"

namespace yaze::zelda3 {

// Copy native directory entry 400 to unused OOST half-banks on a new image.
absl::StatusOr<std::vector<uint8_t>> PlanOostBankCopy(const Rom& rom,
                                                      int world);

// Inspects the 32-byte OOST v1 header at PC 0x07FF10 ($0F:FF10).
// Returns std::nullopt when no "OOST" magic is present (vanilla/legacy ROMs).
// Returns InvalidArgumentError when "OOST" magic is present but malformed or
// points outside the ROM bounds (fail-closed, matching OOSG/OOSR).
absl::StatusOr<std::optional<OostTile16BankHeader>> InspectOostHeader(
    const Rom& rom);

// Serializes an OOST v1 header into a 32-byte array matching $0F:FF10 layout.
absl::StatusOr<std::array<uint8_t, kOostHeaderSize>> EncodeOostHeaderBytes(
    const OostTile16BankHeader& header);

// Serializes an OOST v1 header to PC 0x07FF10 ($0F:FF10).
absl::Status WriteOostHeader(Rom* rom, const OostTile16BankHeader& header);

// Writes the full World-1 Tile16 table into a raw ROM byte buffer according to
// `header` (handling both split 2x16 KiB and contiguous 32 KiB banks).
absl::Status WriteOostWorld1TableToBuffer(
    std::vector<uint8_t>* rom_bytes, const OostTile16BankHeader& header,
    const std::vector<gfx::Tile16>& tiles);

// Writes the full World-2 Tile16 table into a raw ROM byte buffer according to
// `header` (handling both split 2x16 KiB and contiguous 32 KiB banks).
absl::Status WriteOostWorld2TableToBuffer(
    std::vector<uint8_t>* rom_bytes, const OostTile16BankHeader& header,
    const std::vector<gfx::Tile16>& tiles);

// Reads `count` 8-byte Tile16 definitions starting at `table_pc`.
absl::StatusOr<std::vector<gfx::Tile16>> ReadMap16TableAtPc(const Rom& rom,
                                                            uint32_t table_pc,
                                                            int count);

// Writes `count` 8-byte Tile16 definitions starting at `table_pc`.
absl::Status WriteMap16TableAtPc(Rom* rom, uint32_t table_pc,
                                 const std::vector<gfx::Tile16>& tiles,
                                 int count);

// Reads the full World-1 Tile16 table described by `header` (handling both
// split 2x16 KiB half-banks and contiguous 32 KiB banks transparently).
absl::StatusOr<std::vector<gfx::Tile16>> ReadOostWorld1Table(
    const Rom& rom, const OostTile16BankHeader& header);

// Writes the full World-1 Tile16 table described by `header` (handling both
// split 2x16 KiB half-banks and contiguous 32 KiB banks transparently).
absl::Status WriteOostWorld1Table(Rom* rom, const OostTile16BankHeader& header,
                                  const std::vector<gfx::Tile16>& tiles);

// Reads the full World-2 Tile16 table described by `header` (handling both
// split 2x16 KiB half-banks and contiguous 32 KiB banks transparently).
absl::StatusOr<std::vector<gfx::Tile16>> ReadOostWorld2Table(
    const Rom& rom, const OostTile16BankHeader& header);

// Writes the full World-2 Tile16 table described by `header` (handling both
// split 2x16 KiB half-banks and contiguous 32 KiB banks transparently).
absl::Status WriteOostWorld2Table(Rom* rom, const OostTile16BankHeader& header,
                                  const std::vector<gfx::Tile16>& tiles);

// Human-readable short bank tag for UI badges and CLI output, e.g.:
// "World 1 OOST ($64:C000/$67:C000)" or "Shared ($3D:8000)".
std::string FormatTile16BankLabel(
    const std::optional<OostTile16BankHeader>& header, int world,
    bool expanded_tile16);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OVERWORLD_TILE16_BANK_H_
