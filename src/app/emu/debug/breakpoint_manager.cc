#include "app/emu/debug/breakpoint_manager.h"

#include <algorithm>
#include <charconv>
#include <system_error>

#include "util/log.h"

namespace yaze {
namespace emu {
namespace {

enum class Operand { kPc, kAddress, kValue, kA, kX, kY };
enum class Comparison { kEq, kNe, kLt, kLe, kGt, kGe };

struct Condition {
  Operand operand;
  Comparison comparison;
  uint32_t literal;
};

std::string_view Trim(std::string_view text) {
  constexpr std::string_view kWhitespace = " \t\n\r\f\v";
  const auto first = text.find_first_not_of(kWhitespace);
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(kWhitespace) - first + 1);
}

bool IsExecution(BreakpointManager::Type type) {
  return type == BreakpointManager::Type::EXECUTE ||
         type == BreakpointManager::Type::CONDITIONAL;
}

std::optional<Condition> ParseCondition(BreakpointManager::Type type,
                                        std::string_view text) {
  const auto operator_start = text.find_first_of("=!<>");
  if (operator_start == std::string_view::npos) {
    return std::nullopt;
  }
  const auto name = Trim(text.substr(0, operator_start));
  const bool execution = IsExecution(type);
  Operand operand;
  uint32_t max_literal = 0xFFFFFF;
  if (name == "pc" || name == "PC") {
    operand = Operand::kPc;
  } else if (name == "address") {
    operand = Operand::kAddress;
  } else if (!execution && name == "value") {
    operand = Operand::kValue;
    max_literal = 0xFF;
  } else if (execution && (name == "A" || name == "a")) {
    operand = Operand::kA;
    max_literal = 0xFFFF;
  } else if (execution && (name == "X" || name == "x")) {
    operand = Operand::kX;
    max_literal = 0xFFFF;
  } else if (execution && (name == "Y" || name == "y")) {
    operand = Operand::kY;
    max_literal = 0xFFFF;
  } else {
    return std::nullopt;
  }

  const auto expr = text.substr(operator_start);
  Comparison comparison;
  size_t operator_length = 2;
  if (expr.starts_with("==")) {
    comparison = Comparison::kEq;
  } else if (expr.starts_with("!=")) {
    comparison = Comparison::kNe;
  } else if (expr.starts_with("<=")) {
    comparison = Comparison::kLe;
  } else if (expr.starts_with(">=")) {
    comparison = Comparison::kGe;
  } else if (expr.front() == '<') {
    comparison = Comparison::kLt;
    operator_length = 1;
  } else if (expr.front() == '>') {
    comparison = Comparison::kGt;
    operator_length = 1;
  } else {
    return std::nullopt;
  }

  auto literal = Trim(expr.substr(operator_length));
  int base = 10;
  if (literal.starts_with("$")) {
    base = 16;
    literal.remove_prefix(1);
  } else if (literal.starts_with("0x") || literal.starts_with("0X")) {
    base = 16;
    literal.remove_prefix(2);
  }
  if (literal.empty()) {
    return std::nullopt;
  }
  uint32_t number = 0;
  const auto end = literal.data() + literal.size();
  const auto [parsed_end, error] =
      std::from_chars(literal.data(), end, number, base);
  if (error != std::errc{} || parsed_end != end || number > max_literal) {
    return std::nullopt;
  }
  return Condition{operand, comparison, number};
}

bool EvaluateCondition(
    BreakpointManager::Type type, std::string_view condition, uint32_t pc,
    uint32_t address, uint8_t value,
    const std::optional<BreakpointManager::ExecuteRegisters>& registers) {
  if (Trim(condition).empty()) {
    return type != BreakpointManager::Type::CONDITIONAL;
  }
  const auto parsed = ParseCondition(type, condition);
  if (!parsed) {
    return false;
  }
  uint32_t actual = 0;
  switch (parsed->operand) {
    case Operand::kPc:
      actual = pc;
      break;
    case Operand::kAddress:
      actual = address;
      break;
    case Operand::kValue:
      actual = value;
      break;
    case Operand::kA:
    case Operand::kX:
    case Operand::kY:
      if (!registers) {
        return false;
      }
      if (parsed->operand == Operand::kA) {
        actual = registers->a;
      } else if (parsed->operand == Operand::kX) {
        actual = registers->x;
      } else {
        actual = registers->y;
      }
      break;
  }

  switch (parsed->comparison) {
    case Comparison::kEq:
      return actual == parsed->literal;
    case Comparison::kNe:
      return actual != parsed->literal;
    case Comparison::kLt:
      return actual < parsed->literal;
    case Comparison::kLe:
      return actual <= parsed->literal;
    case Comparison::kGt:
      return actual > parsed->literal;
    case Comparison::kGe:
      return actual >= parsed->literal;
  }
  return false;
}

}  // namespace

bool BreakpointManager::IsValidCondition(Type type,
                                         std::string_view condition) {
  if (Trim(condition).empty()) {
    return type != Type::CONDITIONAL;
  }
  return ParseCondition(type, condition).has_value();
}

uint32_t BreakpointManager::AddBreakpoint(uint32_t address, Type type,
                                          CpuType cpu,
                                          const std::string& condition,
                                          const std::string& description) {
  Breakpoint bp;
  bp.id = next_id_++;
  bp.address = address;
  bp.type = type;
  bp.cpu = cpu;
  bp.enabled = true;
  bp.condition = condition;
  bp.hit_count = 0;
  bp.description =
      description.empty()
          ? (cpu == CpuType::CPU_65816 ? "CPU Breakpoint" : "SPC700 Breakpoint")
          : description;

  breakpoints_[bp.id] = bp;

  LOG_INFO("Breakpoint", "Added breakpoint #%d: %s at $%06X (type=%d, cpu=%d)",
           bp.id, bp.description.c_str(), address, static_cast<int>(type),
           static_cast<int>(cpu));

  return bp.id;
}

void BreakpointManager::RemoveBreakpoint(uint32_t id) {
  auto it = breakpoints_.find(id);
  if (it != breakpoints_.end()) {
    LOG_INFO("Breakpoint", "Removed breakpoint #%d", id);
    breakpoints_.erase(it);
  }
}

void BreakpointManager::SetEnabled(uint32_t id, bool enabled) {
  auto it = breakpoints_.find(id);
  if (it != breakpoints_.end()) {
    it->second.enabled = enabled;
    LOG_INFO("Breakpoint", "Breakpoint #%d %s", id,
             enabled ? "enabled" : "disabled");
  }
}

bool BreakpointManager::ShouldBreakOnExecute(
    uint32_t pc, CpuType cpu, std::optional<ExecuteRegisters> registers) {
  for (auto& [id, bp] : breakpoints_) {
    if (!bp.enabled || bp.cpu != cpu || !IsExecution(bp.type) ||
        bp.address != pc ||
        !EvaluateCondition(bp.type, bp.condition, pc, pc, 0, registers)) {
      continue;
    }

    bp.hit_count++;
    last_hit_ = &bp;
    LOG_INFO("Breakpoint", "Hit breakpoint #%d at PC=$%06X (hits=%d)", id, pc,
             bp.hit_count);
    return true;
  }
  return false;
}

bool BreakpointManager::ShouldBreakOnMemoryAccess(uint32_t address,
                                                  bool is_write, uint8_t value,
                                                  uint32_t pc) {
  for (auto& [id, bp] : breakpoints_) {
    if (!bp.enabled || bp.address != address) {
      continue;
    }

    // Check if this breakpoint applies to this access type
    bool applies = false;
    switch (bp.type) {
      case Type::READ:
        applies = !is_write;
        break;
      case Type::WRITE:
        applies = is_write;
        break;
      case Type::ACCESS:
        applies = true;
        break;
      default:
        continue;  // Not a memory breakpoint
    }

    if (applies && EvaluateCondition(bp.type, bp.condition, pc, address, value,
                                     std::nullopt)) {
      bp.hit_count++;
      last_hit_ = &bp;

      LOG_INFO(
          "Breakpoint",
          "Hit %s breakpoint #%d at $%06X (value=$%02X, PC=$%06X, hits=%d)",
          is_write ? "WRITE" : "READ", id, address, value, pc, bp.hit_count);
      return true;
    }
  }
  return false;
}

std::vector<BreakpointManager::Breakpoint>
BreakpointManager::GetAllBreakpoints() const {
  std::vector<Breakpoint> result;
  result.reserve(breakpoints_.size());
  for (const auto& [id, bp] : breakpoints_) {
    result.push_back(bp);
  }
  // Sort by ID for consistent ordering
  std::sort(
      result.begin(), result.end(),
      [](const Breakpoint& a, const Breakpoint& b) { return a.id < b.id; });
  return result;
}

std::vector<BreakpointManager::Breakpoint> BreakpointManager::GetBreakpoints(
    CpuType cpu) const {
  std::vector<Breakpoint> result;
  for (const auto& [id, bp] : breakpoints_) {
    if (bp.cpu == cpu) {
      result.push_back(bp);
    }
  }
  std::sort(
      result.begin(), result.end(),
      [](const Breakpoint& a, const Breakpoint& b) { return a.id < b.id; });
  return result;
}

void BreakpointManager::ClearAll() {
  LOG_INFO("Breakpoint", "Cleared all breakpoints (%zu total)",
           breakpoints_.size());
  breakpoints_.clear();
  last_hit_ = nullptr;
}

void BreakpointManager::ClearAll(CpuType cpu) {
  auto it = breakpoints_.begin();
  int cleared = 0;
  while (it != breakpoints_.end()) {
    if (it->second.cpu == cpu) {
      it = breakpoints_.erase(it);
      cleared++;
    } else {
      ++it;
    }
  }
  LOG_INFO("Breakpoint", "Cleared %d breakpoints for %s", cleared,
           cpu == CpuType::CPU_65816 ? "CPU" : "SPC700");
}

void BreakpointManager::ResetHitCounts() {
  for (auto& [id, bp] : breakpoints_) {
    bp.hit_count = 0;
  }
}

}  // namespace emu
}  // namespace yaze
