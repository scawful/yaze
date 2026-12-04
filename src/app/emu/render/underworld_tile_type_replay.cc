#include "app/emu/render/underworld_tile_type_replay.h"

#include <cstdint>
#include <vector>

#include "app/emu/cpu/cpu.h"
#include "app/emu/memory/memory.h"
#include "rom/rom.h"
#include "rom/snes.h"

namespace yaze {
namespace emu {
namespace {

constexpr uint32_t kHeaderBlocksetLoad = 0x01B641;  // JSL WallSel_HeaderGfx
constexpr uint32_t kLoadCustomTileTypes = 0x0E942A;
constexpr uint32_t kTileAttr = 0x7EFE00;
constexpr uint32_t kHeaderBuffer = 0x7F8000;  // scratch for [$0D],Y
constexpr uint16_t kReturnTrap = 0xFF00;      // $00:FF00, never executed
constexpr int kOpcodeBudget = 200000;

// Flat bus: WRAM at $7E/$7F (mirrored at $0000-$1FFF of the system banks),
// LoROM ROM everywhere else at $8000-$FFFF and in banks $40-$7D/$C0-$FF.
// Writes outside WRAM are dropped; registers read 0.
class ReplayBus {
 public:
  explicit ReplayBus(const Rom& rom) : rom_(rom), wram_(0x20000, 0) {}

  uint8_t Read(uint32_t address) const {
    address &= 0xFFFFFF;
    if (const int w = WramOffset(address); w >= 0) {
      return wram_[static_cast<size_t>(w)];
    }
    const uint8_t bank = static_cast<uint8_t>(address >> 16);
    const uint16_t offset = static_cast<uint16_t>(address);
    const bool system_bank = (bank & 0x7F) < 0x40;
    if (system_bank && offset < 0x8000) {
      return 0;  // PPU/CPU registers, expansion
    }
    const uint32_t pc = SnesToPc(address);
    return pc < rom_.size() ? rom_.data()[pc] : 0;
  }

  void Write(uint32_t address, uint8_t value) {
    if (const int w = WramOffset(address & 0xFFFFFF); w >= 0) {
      wram_[static_cast<size_t>(w)] = value;
    }
  }

  uint8_t& Wram(uint32_t address) {
    return wram_[static_cast<size_t>(WramOffset(address))];
  }

 private:
  static int WramOffset(uint32_t address) {
    const uint8_t bank = static_cast<uint8_t>(address >> 16);
    const uint16_t offset = static_cast<uint16_t>(address);
    if (bank == 0x7E || bank == 0x7F) {
      return static_cast<int>(address - 0x7E0000);
    }
    if ((bank & 0x7F) < 0x40 && offset < 0x2000) {
      return offset;
    }
    return -1;
  }

  const Rom& rom_;
  std::vector<uint8_t> wram_;
};

// JSLs to `target` with a return address that lands on $00:FF00 and runs
// until it gets there. M/X widths and Y come from the caller.
bool CallLong(Cpu& cpu, ReplayBus& bus, uint32_t target, uint8_t status,
              uint16_t y) {
  cpu.ClearPendingReset();
  cpu.E = 0;
  cpu.status = status;
  cpu.D = 0x0000;
  cpu.DB = 0x00;
  cpu.Y = y;
  cpu.SetSP(0x01FF);
  uint16_t sp = cpu.SP();
  bus.Write(sp--, 0x00);
  bus.Write(sp--, static_cast<uint8_t>((kReturnTrap - 1) >> 8));
  bus.Write(sp--, static_cast<uint8_t>((kReturnTrap - 1) & 0xFF));
  cpu.SetSP(sp);
  cpu.PB = static_cast<uint8_t>(target >> 16);
  cpu.PC = static_cast<uint16_t>(target);

  for (int i = 0; i < kOpcodeBudget; ++i) {
    if (cpu.PB == 0x00 && cpu.PC == kReturnTrap) {
      return true;
    }
    const uint8_t opcode = bus.Read((uint32_t{cpu.PB} << 16) | cpu.PC);
    if (opcode == 0x00 || opcode == 0x02 || opcode == 0xCB || opcode == 0xDB) {
      return false;  // BRK / COP / WAI / STP: not room-load code
    }
    cpu.RunOpcode();
  }
  return false;
}

uint32_t ReadLong(const ReplayBus& bus, uint32_t address) {
  return uint32_t{bus.Read(address)} | uint32_t{bus.Read(address + 1)} << 8 |
         uint32_t{bus.Read(address + 2)} << 16;
}

}  // namespace

std::optional<std::array<uint8_t, zelda3::kTileAttributeTableSize>>
ReplayUnderworldTileTypes(
    const Rom& rom, const zelda3::UnderworldTileTypeReplayRequest& request) {
  if (!rom.is_loaded() || rom.size() < 0x80000) {
    return std::nullopt;
  }
  ReplayBus bus(rom);
  MemoryImpl memory;
  Cpu cpu(memory);
  cpu.callbacks().read_byte = [&bus](uint32_t a) {
    return bus.Read(a);
  };
  cpu.callbacks().write_byte = [&bus](uint32_t a, uint8_t v) {
    bus.Write(a, v);
  };
  cpu.callbacks().idle = [](bool) {
  };

  bus.Wram(0x7E00A0) = static_cast<uint8_t>(request.room_id & 0xFF);
  bus.Wram(0x7E00A1) = static_cast<uint8_t>((request.room_id >> 8) & 0xFF);
  bus.Wram(0x7E0AA2) = request.blockset;
  for (size_t i = 0; i < request.defaults.size(); ++i) {
    bus.Wram(kTileAttr + static_cast<uint32_t>(i)) = request.defaults[i];
  }

  // 1. Header byte 2 load: INY : LDA [$0D],Y : STA $0AA2 (M=8, X=16), which
  //    a hook may replace with a JSL that also moves $0AA2.
  if (bus.Read(kHeaderBlocksetLoad) == 0x22) {
    const uint32_t target = ReadLong(bus, kHeaderBlocksetLoad + 1);
    bus.Wram(0x7E000D) = static_cast<uint8_t>(kHeaderBuffer & 0xFF);
    bus.Wram(0x7E000E) = static_cast<uint8_t>((kHeaderBuffer >> 8) & 0xFF);
    bus.Wram(0x7E000F) = static_cast<uint8_t>(kHeaderBuffer >> 16);
    bus.Wram(kHeaderBuffer + 1) = request.blockset;
    if (!CallLong(cpu, bus, target, /*status=*/0x20, /*y=*/0x0000)) {
      return std::nullopt;
    }
  }

  // 2. Underworld_LoadCustomTileTypes (or its hook).
  if (!CallLong(cpu, bus, kLoadCustomTileTypes, /*status=*/0x30,
                /*y=*/0x0000)) {
    return std::nullopt;
  }

  std::array<uint8_t, zelda3::kTileAttributeTableSize> table{};
  for (size_t i = 0; i < table.size(); ++i) {
    table[i] = bus.Wram(kTileAttr + static_cast<uint32_t>(i));
  }
  return table;
}

void RegisterUnderworldTileTypeReplayer() {
  zelda3::SetUnderworldTileTypeReplayer(&ReplayUnderworldTileTypes);
}

}  // namespace emu
}  // namespace yaze
