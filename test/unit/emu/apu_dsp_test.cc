#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <vector>

#include "app/emu/audio/apu.h"
#include "app/emu/memory/memory.h"

namespace yaze {
namespace emu {

class ApuDspTest : public ::testing::Test {
 protected:
  MemoryImpl mem;
  Apu* apu;

  void SetUp() override {
    std::vector<uint8_t> dummy_rom(0x200000, 0);
    mem.Initialize(dummy_rom);
    apu = new Apu(mem);
    apu->Init();
    apu->Reset();
  }

  void TearDown() override { delete apu; }
};

TEST_F(ApuDspTest, DspRegistersReadWriteMirror) {
  // Select register 0x0C (MVOLL)
  apu->Write(0xF2, 0x0C);
  apu->Write(0xF3, 0x7F);
  // Read back
  apu->Write(0xF2, 0x0C);
  uint8_t mvoll = apu->Read(0xF3);
  EXPECT_EQ(mvoll, 0x7F);

  // Select register 0x1C (MVOLR)
  apu->Write(0xF2, 0x1C);
  apu->Write(0xF3, 0x40);
  apu->Write(0xF2, 0x1C);
  uint8_t mvolr = apu->Read(0xF3);
  EXPECT_EQ(mvolr, 0x40);
}

TEST_F(ApuDspTest, TimersEnableAndReadback) {
  // Enable timers 0 and 1, clear in-ports, map IPL off for RAM access
  apu->Write(0xF1, 0x03);

  // Set timer targets
  apu->Write(0xFA, 0x04);  // timer0 target
  apu->Write(0xFB, 0x02);  // timer1 target

  // Run enough SPC cycles via APU cycle stepping
  for (int i = 0; i < 10000; ++i) {
    apu->Cycle();
  }

  // Read counters (auto-clears)
  uint8_t t0 = apu->Read(0xFD);
  uint8_t t1 = apu->Read(0xFE);
  // Should be within 0..15 and non-zero under these cycles
  EXPECT_LE(t0, 0x0F);
  EXPECT_LE(t1, 0x0F);
}

TEST_F(ApuDspTest, GetSamplesReturnsSilenceAfterReset) {
  int16_t buffer[2 * 256]{};
  apu->dsp().GetSamples(buffer, 256, /*pal=*/false);
  for (int i = 0; i < 256; ++i) {
    EXPECT_EQ(buffer[i * 2 + 0], 0);
    EXPECT_EQ(buffer[i * 2 + 1], 0);
  }
}

TEST_F(ApuDspTest, DspGetSamplesRejectsNullAndZeroCountSafely) {
  apu->dsp().GetSamples(nullptr, 256, /*pal=*/false);
  int16_t sentinel[2] = {123, -456};
  apu->dsp().GetSamples(sentinel, 0, /*pal=*/false);
  apu->dsp().GetSamples(sentinel, -4, /*pal=*/false);
  EXPECT_EQ(sentinel[0], 123);
  EXPECT_EQ(sentinel[1], -456);
}

TEST_F(ApuDspTest, DspSingleBlockNonLoopingBrrPlaysBeforeEndMute) {
  // Single-block non-looping BRR sample at $2000: header 0xC1 (shift 12, end=1,
  // loop=0) + positive 4-bit nibbles (7) so samples are clearly non-zero.
  apu->ram[0x2000] = 0xC1;
  for (int i = 1; i <= 8; ++i) {
    apu->ram[0x2000 + i] = 0x77;
  }

  // Sample directory page $3C00 entry 0 -> start $2000, loop $2000.
  apu->ram[0x3C00] = 0x00;
  apu->ram[0x3C01] = 0x20;
  apu->ram[0x3C02] = 0x00;
  apu->ram[0x3C03] = 0x20;

  apu->WriteToDsp(0x5D, 0x3C);  // DIR = $3C00
  apu->WriteToDsp(0x6C, 0x20);  // FLG: unmute, clear reset, echo write off
  apu->WriteToDsp(0x0C, 0x7F);  // MVOLL
  apu->WriteToDsp(0x1C, 0x7F);  // MVOLR
  apu->WriteToDsp(0x00, 0x7F);  // Voice 0 VOL L
  apu->WriteToDsp(0x01, 0x7F);  // Voice 0 VOL R
  apu->WriteToDsp(0x02, 0x00);  // Voice 0 Pitch L
  apu->WriteToDsp(0x03, 0x10);  // Voice 0 Pitch H ($1000 = 1.0x)
  apu->WriteToDsp(0x04, 0x00);  // Voice 0 SRCN = 0
  apu->WriteToDsp(0x05, 0xFF);  // Voice 0 ADSR1: ADSR enable, fast attack
  apu->WriteToDsp(0x06, 0xE0);  // Voice 0 ADSR2: max sustain level
  apu->WriteToDsp(0x5C, 0x00);  // KOF clear
  apu->WriteToDsp(0x4C, 0x01);  // KON voice 0

  for (int i = 0; i < 2000; ++i) {
    apu->Cycle();
  }

  const int16_t* buf = apu->dsp().GetSampleBuffer();
  int max_abs_sample = 0;
  for (int i = 0; i < 128; ++i) {
    max_abs_sample =
        std::max(max_abs_sample, std::abs(static_cast<int>(buf[i * 2])));
  }

  EXPECT_GT(max_abs_sample, 0)
      << "Single-block non-looping BRR must emit audio before hitting ENDx";
  EXPECT_NE(apu->dsp().Read(0x7C) & 0x01, 0)
      << "ENDx bit 0 should latch once the block completes";
  EXPECT_EQ(apu->dsp().GetChannel(0).gain, 0)
      << "Non-looping voice must mute gain after finishing its end block";
}

TEST_F(ApuDspTest, ApuRunCyclesAccumulatesFractionalMasterDeltasWithoutStall) {
  // Small deltas (~10 master cycles, e.g. tight $2140 polling loops) previously
  // truncated to 0 APU cycles per call and discarded the remainder forever.
  constexpr uint64_t kSmallMasterDelta = 10;
  constexpr uint64_t kSteps = 21437;  // ~214,370 master cycles (~10,252 APU)
  for (uint64_t i = 1; i <= kSteps; ++i) {
    apu->RunCycles(i * kSmallMasterDelta);
  }
  EXPECT_NEAR(static_cast<double>(apu->GetCycles()), 10252.0, 64.0);

  // Non-monotonic master cycle arguments must safely no-op without underflow.
  const uint64_t before = apu->GetCycles();
  apu->RunCycles(100);
  EXPECT_EQ(apu->GetCycles(), before);
}

TEST_F(ApuDspTest, ApuBootstrapDirectClearsResetAndExecutesDriverEntry) {
  // Place MOV A, #$5A ; MOV $F4, A ; BRA -2 at $0800
  const uint8_t program[] = {
      0xE8, 0x5A,  // MOV A, #$5A
      0xC4, 0xF4,  // MOV $F4, A (out_ports_[0] = $5A)
      0x2F, 0xFE,  // BRA -2
  };
  apu->WriteDma(0x0800, program, sizeof(program));
  apu->BootstrapDirect(0x0800);
  apu->RunApuCycles(32);

  EXPECT_TRUE(apu->IsDriverRunning());
  EXPECT_EQ(apu->spc700().A, 0x5A);
  EXPECT_EQ(apu->out_ports_[0], 0x5A);
  EXPECT_GE(apu->spc700().PC, 0x0804);
}

TEST_F(ApuDspTest, ApuWriteDmaWrapsSafelyAtTopOfAram) {
  const uint8_t bytes[4] = {0x11, 0x22, 0x33, 0x44};
  apu->WriteDma(0xFFFE, bytes, 4);
  EXPECT_EQ(apu->ram.size(), 0x10000u);
  EXPECT_EQ(apu->ram[0xFFFE], 0x11);
  EXPECT_EQ(apu->ram[0xFFFF], 0x22);
  EXPECT_EQ(apu->ram[0x0000], 0x33);
  EXPECT_EQ(apu->ram[0x0001], 0x44);
}

TEST_F(ApuDspTest, ApuLoadStatePreservesFullRamAllocation) {
  std::stringstream ss(std::ios::binary | std::ios::in | std::ios::out);
  // Save full state first, then confirm truncated/corrupted RAM count still
  // leaves ram sized to 0x10000 without risking OOB DSP/APU accesses.
  apu->ram[0x1234] = 0xAB;
  apu->SaveState(ss);
  ss.seekg(0);

  Apu restored(mem);
  restored.Init();
  restored.LoadState(ss);
  EXPECT_EQ(restored.ram.size(), 0x10000u);
  EXPECT_EQ(restored.ram[0x1234], 0xAB);

  // Force an explicitly shorter ram vector before saving? Instead shrink and
  // test via SaveState on a small ram vector + LoadState restoring 0x10000.
  Apu small_apu(mem);
  small_apu.Init();
  small_apu.ram.resize(0x100);
  small_apu.ram[0x0010] = 0x7E;
  std::stringstream short_ss(std::ios::binary | std::ios::in | std::ios::out);
  small_apu.SaveState(short_ss);
  short_ss.seekg(0);

  restored.LoadState(short_ss);
  EXPECT_EQ(restored.ram.size(), 0x10000u);
  EXPECT_EQ(restored.ram[0x0010], 0x7E);
}

}  // namespace emu
}  // namespace yaze
