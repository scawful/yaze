#include "app/emu/debug/breakpoint_manager.h"

#include <gtest/gtest.h>

#ifdef YAZE_ENABLE_GRPC
#include "app/emu/internal_emulator_adapter.h"
#endif

namespace yaze::emu {
namespace {

using Type = BreakpointManager::Type;
using CpuType = BreakpointManager::CpuType;
using Registers = BreakpointManager::ExecuteRegisters;

constexpr uint32_t kPc = 0x808012;
constexpr auto kCpu = CpuType::CPU_65816;

TEST(BreakpointManagerTest, ChecksRegisterValueBeforeCountingAHit) {
  BreakpointManager manager;
  const auto id =
      manager.AddBreakpoint(kPc, Type::CONDITIONAL, kCpu, "A >= $0100");
  EXPECT_FALSE(manager.ShouldBreakOnExecute(kPc, kCpu, Registers{0xFF, 0, 0}));
  EXPECT_FALSE(manager.ShouldBreakOnExecute(kPc, kCpu));
  EXPECT_FALSE(
      manager.ShouldBreakOnExecute(kPc + 1, kCpu, Registers{0x100, 0, 0}));
  EXPECT_FALSE(manager.ShouldBreakOnExecute(kPc, CpuType::SPC700,
                                            Registers{0x100, 0, 0}));
  EXPECT_EQ(manager.GetLastHit(), nullptr);
  ASSERT_EQ(manager.GetAllBreakpoints().size(), 1u);
  EXPECT_EQ(manager.GetAllBreakpoints().front().hit_count, 0u);

  EXPECT_TRUE(manager.ShouldBreakOnExecute(kPc, kCpu, Registers{0x100, 0, 0}));
  ASSERT_NE(manager.GetLastHit(), nullptr);
  EXPECT_EQ(manager.GetLastHit()->id, id);
  EXPECT_EQ(manager.GetLastHit()->hit_count, 1u);
  manager.SetEnabled(id, false);
  EXPECT_FALSE(manager.ShouldBreakOnExecute(kPc, kCpu, Registers{0x100, 0, 0}));
}

TEST(BreakpointManagerTest, SupportsConditionsOnOrdinaryExecuteBreakpoints) {
  for (const auto* condition : {"x != 0", "Y <= 0X20", "PC == $808012",
                                "address > 8421393", " Y < 33 "}) {
    SCOPED_TRACE(condition);
    BreakpointManager manager;
    ASSERT_TRUE(BreakpointManager::IsValidCondition(Type::EXECUTE, condition));
    manager.AddBreakpoint(kPc, Type::EXECUTE, kCpu, condition);
    EXPECT_TRUE(manager.ShouldBreakOnExecute(kPc, kCpu, Registers{0, 1, 32}));
  }
}

TEST(BreakpointManagerTest, InvalidOrMissingRequiredConditionsDoNotBreak) {
  for (const auto* condition :
       {"", " ", "A = 1", "X == 65536", "Y == -1", "A == 0x", "A == 1 extra",
        "value == 0", "A == 9999999999999999999999"}) {
    SCOPED_TRACE(condition);
    BreakpointManager manager;
    EXPECT_FALSE(
        BreakpointManager::IsValidCondition(Type::CONDITIONAL, condition));
    manager.AddBreakpoint(kPc, Type::CONDITIONAL, kCpu, condition);
    EXPECT_FALSE(manager.ShouldBreakOnExecute(kPc, kCpu, Registers{1, 0, 0}));
  }

  BreakpointManager manager;
  manager.AddBreakpoint(kPc, Type::EXECUTE, kCpu);
  EXPECT_TRUE(manager.ShouldBreakOnExecute(kPc, kCpu));
}

TEST(BreakpointManagerTest, ComparesMemoryValueOnlyForTheSelectedAccessType) {
  BreakpointManager manager;
  constexpr uint32_t kAddress = 0x7E0010;
  manager.AddBreakpoint(kAddress, Type::WRITE, kCpu, "value == 0xFF");

  EXPECT_FALSE(manager.ShouldBreakOnMemoryAccess(kAddress, false, 0xFF, kPc));
  EXPECT_FALSE(manager.ShouldBreakOnMemoryAccess(kAddress, true, 0xFE, kPc));
  EXPECT_TRUE(manager.ShouldBreakOnMemoryAccess(kAddress, true, 0xFF, kPc));
  ASSERT_NE(manager.GetLastHit(), nullptr);
  EXPECT_EQ(manager.GetLastHit()->hit_count, 1u);
}

#ifdef YAZE_ENABLE_GRPC
TEST(BreakpointManagerTest, InternalAdapterRejectsUnsupportedSpc700Conditions) {
  Emulator emulator;
  InternalEmulatorAdapter adapter(&emulator);

  for (const auto kind :
       {BreakpointKind::kConditional, BreakpointKind::kExecute}) {
    EXPECT_EQ(
        adapter.AddBreakpoint(0x1234, kind, CpuKind::kSpc700, "A == 1", "")
            .status()
            .code(),
        absl::StatusCode::kUnimplemented);
  }
  EXPECT_EQ(adapter
                .AddBreakpoint(0x1234, BreakpointKind::kConditional,
                               CpuKind::kSpc700, "", "")
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_TRUE(adapter.ListBreakpoints().empty());
  EXPECT_TRUE(adapter
                  .AddBreakpoint(0x1234, BreakpointKind::kExecute,
                                 CpuKind::kSpc700, " \t", "")
                  .ok());
  EXPECT_TRUE(adapter
                  .AddBreakpoint(kPc, BreakpointKind::kConditional,
                                 CpuKind::k65816, "A == 1", "")
                  .ok());
  EXPECT_EQ(adapter.ListBreakpoints().size(), 2u);
}
#endif

}  // namespace
}  // namespace yaze::emu
