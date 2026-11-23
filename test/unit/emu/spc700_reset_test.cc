#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <new>

#include "app/emu/audio/apu.h"
#include "app/emu/memory/memory.h"

namespace yaze {
namespace emu {

TEST(Spc700ResetTest, NonzeroStorageDoesNotPreventOpcodeFetchAfterReset) {
  std::array<uint8_t, 0x10000> ram{};
  ram[0xFFFE] = 0x00;
  ram[0xFFFF] = 0x02;
  ram[0x0200] = 0xE8;  // MOV A, #$42
  ram[0x0201] = 0x42;
  ApuCallbacks callbacks{
      [&](uint16_t address, uint8_t value) { ram[address] = value; },
      [&](uint16_t address) { return ram[address]; }, [](bool) {}};

  for (bool hard : {false, true}) {
    SCOPED_TRACE(hard ? "hard reset" : "soft reset");
    // Fresh allocations need not be zeroed. Poison every byte before the
    // constructor to reproduce the Windows allocator-dependent fetch failure.
    alignas(Spc700) std::array<unsigned char, sizeof(Spc700)> storage;
    storage.fill(0xA5);
    const auto destroy = [](Spc700* spc) {
      spc->~Spc700();
    };
    std::unique_ptr<Spc700, decltype(destroy)> spc(
        new (storage.data()) Spc700(callbacks), destroy);

    spc->Reset(hard);
    spc->RunOpcode();  // Reset sequence.
    ASSERT_EQ(spc->PC, 0x0200);
    EXPECT_EQ(spc->GetLastOpcodeCycles(), 8);
    spc->RunOpcode();  // Fetch MOV.
    ASSERT_EQ(spc->PC, 0x0201);
    EXPECT_EQ(spc->GetLastOpcodeCycles(), 2);
    spc->RunOpcode();  // Execute MOV.
    EXPECT_EQ(spc->A, 0x42);
    EXPECT_EQ(spc->PC, 0x0202);

    spc->RunOpcode();  // Fetch NOP, then reset before executing it.
    spc->Reset(hard);
    EXPECT_EQ(spc->GetLastOpcodeCycles(), 0);
    EXPECT_EQ(spc->A, hard ? 0x00 : 0x42);
    spc->RunOpcode();  // Reset sequence.
    spc->RunOpcode();  // Fresh MOV fetch, not the abandoned NOP.
    EXPECT_EQ(spc->PC, 0x0201);
    EXPECT_EQ(spc->GetLastOpcodeCycles(), 2);
  }
}

TEST(Spc700ResetTest, ResetVectorExecutesIplSequence) {
  MemoryImpl mem;
  std::vector<uint8_t> dummy_rom(0x200000, 0);
  mem.Initialize(dummy_rom);

  Apu apu(mem);
  apu.Init();
  apu.Reset();

  // Reset vector must point into the IPL ROM. Consuming the pending reset
  // sequence loads that vector into PC so execution starts at the IPL entry.
  const uint16_t reset_vector =
      apu.spc700().read(0xFFFE) | (apu.spc700().read(0xFFFF) << 8);
  EXPECT_EQ(reset_vector, 0xFFC0);

  apu.spc700().RunOpcode();
  EXPECT_EQ(apu.spc700().PC, 0xFFC0);
  EXPECT_EQ(apu.spc700().GetLastOpcodeCycles(), 8);
}

TEST(Spc700ResetTest, CmpwYaDpFetchesOperandAndSetsFlags) {
  std::array<uint8_t, 0x10000> ram{};
  ram[0xFFFE] = 0x00;
  ram[0xFFFF] = 0x02;

  // Test CMPW YA, $FE with P=1 ($01FE/$01FF wrapping to $01FF/$0100 inside DP)
  ram[0x0200] = 0x40;  // SETP (PSW.P = 1)
  ram[0x0201] = 0x5A;  // CMPW YA, $FE
  ram[0x0202] = 0xFE;  // direct page operand
  ram[0x01FE] = 0x34;
  ram[0x01FF] = 0x12;  // word $1234

  ApuCallbacks callbacks{
      [&](uint16_t address, uint8_t value) { ram[address] = value; },
      [&](uint16_t address) { return ram[address]; }, [](bool) {}};

  Spc700 spc(callbacks);
  spc.Reset(true);
  spc.Step();  // consume reset -> PC = $0200
  ASSERT_EQ(spc.PC, 0x0200);

  spc.A = 0x34;
  spc.Y = 0x12;
  spc.Step();  // SETP -> PSW.P = 1
  EXPECT_TRUE(spc.PSW.P);
  spc.Step();  // CMPW YA, $FE -> must advance PC to $0203 and set Z=1, C=1
  EXPECT_EQ(spc.PC, 0x0203);
  EXPECT_TRUE(spc.PSW.Z);
  EXPECT_TRUE(spc.PSW.C);
  EXPECT_FALSE(spc.PSW.N);
}

TEST(Spc700ResetTest, DirectPageFlagAppliesToDpMovIndAndIndirectX) {
  std::array<uint8_t, 0x10000> ram{};
  ram[0xFFFE] = 0x00;
  ram[0xFFFF] = 0x02;

  // Put distinct target bytes in Page 0 ($00xx) vs Page 1 ($01xx).
  ram[0x0010] = 0x99;
  ram[0x0110] = 0x42;  // $10 via dp() when P=1
  ram[0x0005] = 0x88;
  ram[0x0105] = 0x77;  // (X) when X=$05, P=1
  // Pointer for MOV A, [dp+X] at ($FE + $03) & 0xFF = $01 in Page 1 -> $0101
  ram[0x0001] = 0x00;
  ram[0x0002] = 0x40;
  ram[0x0101] = 0x00;
  ram[0x0102] = 0x50;  // $5000
  ram[0x5000] = 0xAB;

  // Code at $0200:
  // SETP; MOV A, $10; MOV $20, A; MOV A, (X); MOV $21, A; MOV A, [$FE+X]
  ram[0x0200] = 0x40;  // SETP
  ram[0x0201] = 0xE4;  // MOV A, dp
  ram[0x0202] = 0x10;
  ram[0x0203] = 0xC4;  // MOV dp, A
  ram[0x0204] = 0x20;
  ram[0x0205] = 0xE6;  // MOV A, (X)
  ram[0x0206] = 0xC4;  // MOV dp, A
  ram[0x0207] = 0x21;
  ram[0x0208] = 0xE7;  // MOV A, [dp+X]
  ram[0x0209] = 0xFE;

  ApuCallbacks callbacks{
      [&](uint16_t address, uint8_t value) { ram[address] = value; },
      [&](uint16_t address) { return ram[address]; }, [](bool) {}};

  Spc700 spc(callbacks);
  spc.Reset(true);
  spc.Step();  // consume reset -> PC = $0200
  spc.X = 0x05;

  spc.Step();  // SETP
  spc.Step();  // MOV A, $10 (Page 1)
  EXPECT_EQ(spc.A, 0x42);
  spc.Step();  // MOV $20, A
  EXPECT_EQ(ram[0x0120], 0x42);
  spc.Step();  // MOV A, (X) -> $0105
  EXPECT_EQ(spc.A, 0x77);
  spc.Step();  // MOV $21, A
  EXPECT_EQ(ram[0x0121], 0x77);
  spc.X = 0x03;
  spc.Step();  // MOV A, [$FE + $03] -> pointer at $0101 -> $5000
  EXPECT_EQ(spc.A, 0xAB);
}

}  // namespace emu
}  // namespace yaze
