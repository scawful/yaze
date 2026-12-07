#include "app/emu/debug/disassembly_viewer.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>

#include "absl/strings/str_format.h"

namespace yaze {
namespace emu {
namespace debug {

void DisassemblyViewer::RecordInstruction(uint32_t address, uint8_t opcode,
                                          const std::vector<uint8_t>& operands,
                                          const std::string& mnemonic,
                                          const std::string& operand_str) {
  // Skip if recording disabled (for performance)
  if (!recording_enabled_) {
    return;
  }

  auto it = instructions_.find(address);
  if (it != instructions_.end()) {
    // Instruction already recorded, just increment execution count
    it->second.execution_count++;
  } else {
    // Check if we're at the limit
    if (instructions_.size() >= max_instructions_) {
      // Trim to 80% of max to avoid constant trimming
      TrimToSize(max_instructions_ * 0.8);
    }

    // New instruction, add to map
    DisassemblyEntry entry;
    entry.address = address;
    entry.opcode = opcode;
    entry.operands = operands;
    entry.mnemonic = mnemonic;
    entry.operand_str = operand_str;
    entry.size = 1 + operands.size();
    entry.execution_count = 1;
    entry.is_breakpoint = false;
    entry.is_current_pc = false;

    instructions_[address] = entry;
  }
}

void DisassemblyViewer::TrimToSize(size_t target_size) {
  if (instructions_.size() <= target_size) {
    return;
  }

  // Keep most-executed instructions
  // Remove least-executed ones
  std::vector<std::pair<uint32_t, uint64_t>> addr_counts;
  for (const auto& [addr, entry] : instructions_) {
    addr_counts.push_back({addr, entry.execution_count});
  }

  // Sort by execution count (ascending)
  std::sort(addr_counts.begin(), addr_counts.end(),
            [](const auto& a, const auto& b) { return a.second < b.second; });

  // Remove least-executed instructions
  size_t to_remove = instructions_.size() - target_size;
  for (size_t i = 0; i < to_remove && i < addr_counts.size(); i++) {
    instructions_.erase(addr_counts[i].first);
  }
}

std::string DisassemblyViewer::FormatHexDump(
    const DisassemblyEntry& entry) const {
  std::stringstream ss;
  ss << std::hex << std::uppercase << std::setfill('0');

  // Opcode
  ss << std::setw(2) << static_cast<int>(entry.opcode);

  // Operands
  for (const auto& operand_byte : entry.operands) {
    ss << " " << std::setw(2) << static_cast<int>(operand_byte);
  }

  // Pad to consistent width (3 bytes max)
  for (size_t i = entry.operands.size(); i < 2; i++) {
    ss << "   ";
  }

  return ss.str();
}

bool DisassemblyViewer::PassesFilter(const DisassemblyEntry& entry) const {
  if (search_filter_[0] == '\0') {
    return true;  // No filter active
  }

  std::string filter_lower(search_filter_);
  std::transform(filter_lower.begin(), filter_lower.end(), filter_lower.begin(),
                 ::tolower);

  // Check address
  std::string addr_str = absl::StrFormat("%06x", entry.address);
  if (addr_str.find(filter_lower) != std::string::npos) {
    return true;
  }

  // Check mnemonic
  std::string mnemonic_lower = entry.mnemonic;
  std::transform(mnemonic_lower.begin(), mnemonic_lower.end(),
                 mnemonic_lower.begin(), ::tolower);
  if (mnemonic_lower.find(filter_lower) != std::string::npos) {
    return true;
  }

  // Check operand
  std::string operand_lower = entry.operand_str;
  std::transform(operand_lower.begin(), operand_lower.end(),
                 operand_lower.begin(), ::tolower);
  if (operand_lower.find(filter_lower) != std::string::npos) {
    return true;
  }

  return false;
}

void DisassemblyViewer::Clear() {
  instructions_.clear();
  selected_address_ = 0;
  scroll_to_address_ = 0;
}

bool DisassemblyViewer::ExportToFile(const std::string& filepath) const {
  std::ofstream out(filepath);
  if (!out.is_open()) {
    return false;
  }

  out << "; YAZE Disassembly Export\n";
  out << "; Total instructions: " << instructions_.size() << "\n";
  out << "; Generated: " << __DATE__ << " " << __TIME__ << "\n\n";

  auto sorted_addrs = GetSortedAddresses();
  for (uint32_t addr : sorted_addrs) {
    const auto& entry = instructions_.at(addr);

    out << absl::StrFormat("$%02X:%04X:  %-8s %-6s %-20s ; exec=%llu\n",
                           (addr >> 16) & 0xFF, addr & 0xFFFF,
                           FormatHexDump(entry).c_str(), entry.mnemonic.c_str(),
                           entry.operand_str.c_str(), entry.execution_count);
  }

  out.close();
  return true;
}

void DisassemblyViewer::JumpToAddress(uint32_t address) {
  selected_address_ = address;
  scroll_to_address_ = 0;  // Force scroll update
  auto_scroll_ = false;    // Disable auto-scroll temporarily
}

std::vector<uint32_t> DisassemblyViewer::GetSortedAddresses() const {
  std::vector<uint32_t> addrs;
  addrs.reserve(instructions_.size());

  for (const auto& [addr, _] : instructions_) {
    addrs.push_back(addr);
  }

  std::sort(addrs.begin(), addrs.end());
  return addrs;
}

}  // namespace debug
}  // namespace emu
}  // namespace yaze
