#include "app/editor/message/message_source_sync.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/message/message_data.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/snes.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

struct ExpandedSourceMessage {
  std::string text;
  std::vector<uint8_t> bytes;
};

using ExpandedSourceBank = std::map<int, ExpandedSourceMessage>;

const core::SourceArtifactPublisherLabels kMessageSourcePublisherLabels{
    .subject = "message source",
    .published_file = "published message file",
};

absl::StatusOr<std::string> ReadTextFile(const fs::path& path,
                                         absl::string_view label) {
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open %s: %s", label, path.string()));
  }
  std::string content{std::istreambuf_iterator<char>(input),
                      std::istreambuf_iterator<char>()};
  if (!input.good() && !input.eof()) {
    return absl::DataLossError(
        absl::StrFormat("Failed while reading %s: %s", label, path.string()));
  }
  return content;
}

bool ReadBoundedNonnegativeInteger(const Json& value, uint64_t maximum,
                                   uint64_t* parsed) {
  if (value.is_number_unsigned()) {
    const uint64_t candidate = value.get<uint64_t>();
    if (candidate > maximum) {
      return false;
    }
    *parsed = candidate;
    return true;
  }
  if (!value.is_number_integer()) {
    return false;
  }
  const int64_t candidate = value.get<int64_t>();
  if (candidate < 0 || static_cast<uint64_t>(candidate) > maximum) {
    return false;
  }
  *parsed = static_cast<uint64_t>(candidate);
  return true;
}

absl::StatusOr<Json> ParseBundleDocument(std::string_view content,
                                         absl::string_view label) {
  Json document;
  try {
    document = Json::parse(content);
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s is not valid JSON: %s", label, error.what()));
  }
  if (!document.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a JSON object", label));
  }
  if (!document.contains("format") || !document["format"].is_string() ||
      document["format"].get<std::string>() != "yaze-message-bundle") {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s format must be 'yaze-message-bundle'", label));
  }
  uint64_t version = 0;
  if (!document.contains("version") ||
      !ReadBoundedNonnegativeInteger(
          document["version"],
          static_cast<uint64_t>(std::numeric_limits<int>::max()), &version) ||
      version != static_cast<uint64_t>(kMessageBundleVersion)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s version must be integer %d", label, kMessageBundleVersion));
  }
  if (!document.contains("messages") || !document["messages"].is_array()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must contain a messages array", label));
  }
  if (document.contains("counts")) {
    uint64_t expanded_count = 0;
    uint64_t vanilla_count = 0;
    if (!document["counts"].is_object() ||
        !document["counts"].contains("expanded") ||
        !ReadBoundedNonnegativeInteger(
            document["counts"]["expanded"],
            static_cast<uint64_t>(std::numeric_limits<int>::max()),
            &expanded_count) ||
        !document["counts"].contains("vanilla") ||
        !ReadBoundedNonnegativeInteger(
            document["counts"]["vanilla"],
            static_cast<uint64_t>(std::numeric_limits<int>::max()),
            &vanilla_count)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s counts must use bounded non-negative integers", label));
    }
  }
  return document;
}

absl::StatusOr<std::string> SelectEntryText(const Json& entry, int id,
                                            absl::string_view label) {
  // `text` is the editable canonical field. Rich exports may retain stale
  // raw/parsed diagnostics beside a deliberately changed text value.
  for (absl::string_view key : {"text", "raw", "parsed"}) {
    const std::string key_string(key);
    if (!entry.contains(key_string)) {
      continue;
    }
    if (!entry[key_string].is_string()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s expanded message %d field '%s' must be a string",
                          label, id, key));
    }
    return entry[key_string].get<std::string>();
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "%s expanded message %d has no raw, text, or parsed string", label, id));
}

std::string NormalizeLegacyDictionaryTokens(std::string text) {
  size_t search_from = 0;
  while (true) {
    const size_t token_start = text.find("[D:", search_from);
    if (token_start == std::string::npos) {
      break;
    }
    size_t value_start = token_start + 3;
    if (value_start < text.size() && text[value_start] == '$') {
      ++value_start;
    }
    const size_t token_end = text.find(']', value_start);
    if (token_end == std::string::npos) {
      break;
    }
    const size_t digit_count = token_end - value_start;
    const bool valid_digits =
        digit_count >= 1 && digit_count <= 2 &&
        std::all_of(text.begin() + static_cast<std::ptrdiff_t>(value_start),
                    text.begin() + static_cast<std::ptrdiff_t>(token_end),
                    [](unsigned char c) { return std::isxdigit(c) != 0; });
    if (!valid_digits) {
      search_from = token_end + 1;
      continue;
    }
    const int dictionary_id =
        std::stoi(text.substr(value_start, digit_count), nullptr, 16);
    const std::string normalized = absl::StrFormat("[D:%02X]", dictionary_id);
    text.replace(token_start, token_end - token_start + 1, normalized);
    search_from = token_start + normalized.size();
  }
  return text;
}

// Bank-local IDs must keep display IDs (first_expanded_id + local) inside the
// 16-bit message ID space.
int ExpandedIdLimit(const core::MessageLayout& layout) {
  return std::max(0, 0x10000 - layout.first_expanded_id);
}

// The bank is [0, N) with no holes. N may exceed the manifest count: a
// contiguous tail append is how new messages enter the source. The hack's
// build regenerates the manifest range from the published labels.
absl::Status ValidateContiguousBank(const ExpandedSourceBank& bank,
                                    int minimum_count,
                                    absl::string_view label) {
  if (bank.size() < static_cast<size_t>(minimum_count)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "%s must contain the complete expanded bank: expected at least %d "
        "entries, found %zu",
        label, minimum_count, bank.size()));
  }
  const int count = static_cast<int>(bank.size());
  for (int id = 0; id < count; ++id) {
    if (!bank.contains(id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s is missing bank-local expanded message ID %d; new messages must "
          "be appended directly after the last one",
          label, id));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<ExpandedSourceBank> ParseExpandedBank(const Json& document,
                                                     int minimum_count,
                                                     int id_limit,
                                                     bool require_complete,
                                                     absl::string_view label) {
  ExpandedSourceBank bank;
  for (const Json& entry : document["messages"]) {
    if (!entry.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s message entry must be an object", label));
    }
    uint64_t id_value = 0;
    if (!entry.contains("id") ||
        !ReadBoundedNonnegativeInteger(
            entry["id"], static_cast<uint64_t>(id_limit - 1), &id_value)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s message entry ID must be an integer in [0, %d)",
                          label, id_limit));
    }
    const int id = static_cast<int>(id_value);
    if (!entry.contains("bank") || !entry["bank"].is_string() ||
        entry["bank"].get<std::string>() != "expanded") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s message %d must declare bank 'expanded'", label, id));
    }
    if (bank.contains(id)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s contains duplicate expanded message ID %d", label, id));
    }

    std::string text;
    ASSIGN_OR_RETURN(text, SelectEntryText(entry, id, label));
    text = NormalizeLegacyDictionaryTokens(std::move(text));
    if (absl::StrContains(text, "[BANK]")) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s expanded message %d contains [BANK], which is only valid in "
          "the vanilla message stream",
          label, id));
    }
    MessageParseResult parsed;
    try {
      parsed = ParseMessageToDataWithDiagnostics(text);
    } catch (const std::exception& error) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s expanded message %d cannot be parsed safely: %s",
                          label, id, error.what()));
    } catch (...) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s expanded message %d cannot be parsed safely", label, id));
    }
    if (!parsed.ok()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s expanded message %d is invalid: %s", label, id,
                          parsed.errors.front()));
    }
    if (!parsed.warnings.empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s expanded message %d is not source-stable: %s",
                          label, id, parsed.warnings.front()));
    }
    bank.emplace(id, ExpandedSourceMessage{
                         .text = std::move(text),
                         .bytes = std::move(parsed.bytes),
                     });
  }

  if (bank.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s has no expanded messages", label));
  }
  if (require_complete) {
    RETURN_IF_ERROR(ValidateContiguousBank(bank, minimum_count, label));
    uint64_t expanded_count = 0;
    uint64_t vanilla_count = 0;
    if (!document.contains("counts") || !document["counts"].is_object() ||
        !document["counts"].contains("expanded") ||
        !ReadBoundedNonnegativeInteger(
            document["counts"]["expanded"],
            static_cast<uint64_t>(std::numeric_limits<int>::max()),
            &expanded_count) ||
        expanded_count != static_cast<uint64_t>(bank.size()) ||
        !document["counts"].contains("vanilla") ||
        !ReadBoundedNonnegativeInteger(
            document["counts"]["vanilla"],
            static_cast<uint64_t>(std::numeric_limits<int>::max()),
            &vanilla_count) ||
        vanilla_count != 0) {
      return absl::FailedPreconditionError(
          absl::StrFormat("%s counts must declare vanilla=0 and expanded=%zu",
                          label, bank.size()));
    }
  }
  return bank;
}

std::string SerializeCanonicalBundle(
    const ExpandedSourceBank& bank,
    const std::optional<MessageOverflowConfig>& overflow);

std::string SerializeCanonicalBundleImpl(const ExpandedSourceBank& bank,
                                         const Json* overflow) {
  Json document;
  document["format"] = "yaze-message-bundle";
  document["version"] = kMessageBundleVersion;
  document["counts"] = {{"vanilla", 0}, {"expanded", bank.size()}};
  document["messages"] = Json::array();
  for (const auto& [id, message] : bank) {
    document["messages"].push_back(
        {{"id", id}, {"bank", "expanded"}, {"text", message.text}});
  }
  if (overflow != nullptr) {
    document["overflow"] = *overflow;
  }
  return document.dump(2) + "\n";
}

bool IsCanonicalMappedLoRomAddress(uint32_t address) {
  const uint8_t bank = static_cast<uint8_t>((address >> 16) & 0xFFu);
  return bank != 0x7E && bank != 0x7F && (address & 0xFFFFu) >= 0x8000u &&
         PcToSnes(SnesToPc(address)) == address;
}

absl::StatusOr<size_t> ValidateLayoutAndGetCapacity(
    const core::MessageLayout& layout) {
  if (layout.expanded_count <= 0 ||
      layout.last_expanded_id < layout.first_expanded_id) {
    return absl::FailedPreconditionError(
        "Hack manifest must define a non-empty expanded message range");
  }
  const int range_count =
      static_cast<int>(layout.last_expanded_id - layout.first_expanded_id) + 1;
  if (layout.expanded_count != range_count) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Hack manifest expanded range is not contiguous: first=0x%03X, "
        "last=0x%03X implies %d messages, but count=%d",
        layout.first_expanded_id, layout.last_expanded_id, range_count,
        layout.expanded_count));
  }
  if (!IsCanonicalMappedLoRomAddress(layout.data_start) ||
      !IsCanonicalMappedLoRomAddress(layout.data_end)) {
    return absl::FailedPreconditionError(
        "Hack manifest expanded data range must use canonical mapped LoROM "
        "addresses");
  }
  const uint32_t start_pc = SnesToPc(layout.data_start);
  const uint32_t end_pc = SnesToPc(layout.data_end);
  if (end_pc < start_pc) {
    return absl::FailedPreconditionError(
        "Hack manifest expanded data range ends before it starts");
  }
  return static_cast<size_t>(end_pc - start_pc) + 1;
}

// ---------------------------------------------------------------------------
// Overflow slots
// ---------------------------------------------------------------------------

// Vanilla CreateMessagePointers builds one 24-bit pointer per message here.
constexpr uint32_t kMessagePointerTableAddress = 0x7F71C0;
constexpr size_t kMaxOverflowSlots = 16;
constexpr size_t kMaxOverflowOwnerLength = 240;
constexpr size_t kMaxOverflowNameLength = 48;
// Byte sizes of the generated install routine (see AppendInstallRoutine):
// a fixed prologue/epilogue plus one copy loop per run of consecutive spilled
// IDs, then 3 pointer bytes per spilled message. Nothing spilled: one RTL.
constexpr size_t kInstallRoutineFixedSize = 13;
constexpr size_t kInstallRoutinePerRunSize = 17;
constexpr size_t kInstallRoutineEmptySize = 1;

bool IsOverflowSlotName(std::string_view name) {
  if (name.empty() || name.size() > kMaxOverflowNameLength) {
    return false;
  }
  return std::all_of(name.begin(), name.end(), [](unsigned char c) {
    return std::islower(c) != 0 || std::isdigit(c) != 0 || c == '_';
  });
}

bool IsAsmLabel(std::string_view label) {
  if (label.empty() || label.size() > 128) {
    return false;
  }
  const unsigned char first = static_cast<unsigned char>(label.front());
  if (std::isalpha(first) == 0 && first != '_') {
    return false;
  }
  return std::all_of(label.begin(), label.end(), [](unsigned char c) {
    return std::isalnum(c) != 0 || c == '_';
  });
}

bool IsPrintableAsciiLine(std::string_view text) {
  return std::all_of(text.begin(), text.end(),
                     [](unsigned char c) { return c >= 0x20 && c <= 0x7E; });
}

absl::StatusOr<uint32_t> ParseSlotAddress(const Json& value,
                                          absl::string_view field,
                                          absl::string_view slot,
                                          absl::string_view label) {
  if (!value.is_string()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s overflow slot '%s' %s must be a \"0xBBAAAA\" string", label, slot,
        field));
  }
  const std::string text = value.get<std::string>();
  if (text.size() != 8 || text[0] != '0' ||
      (text[1] != 'x' && text[1] != 'X') ||
      !std::all_of(text.begin() + 2, text.end(),
                   [](unsigned char c) { return std::isxdigit(c) != 0; })) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s overflow slot '%s' %s must be a \"0xBBAAAA\" string, got '%s'",
        label, slot, field, text));
  }
  const uint32_t address =
      static_cast<uint32_t>(std::stoul(text.substr(2), nullptr, 16));
  if (!IsCanonicalMappedLoRomAddress(address)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s overflow slot '%s' %s 0x%06X is not a canonical mapped LoROM "
        "address",
        label, slot, field, address));
  }
  return address;
}

absl::StatusOr<std::string> ReadOptionalSlotLabel(const Json& entry,
                                                  absl::string_view key,
                                                  absl::string_view slot,
                                                  absl::string_view label) {
  const std::string key_string(key);
  if (!entry.contains(key_string)) {
    return std::string();
  }
  if (!entry[key_string].is_string() ||
      !IsAsmLabel(entry[key_string].get<std::string>())) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s overflow slot '%s' %s must be an Asar label (letters, digits, "
        "underscore)",
        label, slot, key));
  }
  return entry[key_string].get<std::string>();
}

bool RangesOverlap(uint32_t a_start, uint32_t a_end, uint32_t b_start,
                   uint32_t b_end) {
  return a_start <= b_end && b_start <= a_end;
}

// Parse and validate the optional "overflow" object. Returns nullopt when the
// document declares none.
absl::StatusOr<std::optional<MessageOverflowConfig>> ParseOverflow(
    const Json& document, const core::MessageLayout& layout,
    absl::string_view label) {
  if (!document.contains("overflow")) {
    return std::optional<MessageOverflowConfig>();
  }
  const Json& overflow = document["overflow"];
  if (!overflow.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s overflow must be an object", label));
  }
  for (const auto& [key, unused] : overflow.items()) {
    if (key != "slots" && key != "primary_tail_reserve") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow has unknown key '%s' (expected 'slots' and optional "
          "'primary_tail_reserve')",
          label, key));
    }
  }
  MessageOverflowConfig config;
  if (overflow.contains("primary_tail_reserve")) {
    const size_t primary_capacity =
        static_cast<size_t>(SnesToPc(layout.data_end) -
                            SnesToPc(layout.data_start)) +
        1;
    uint64_t reserve = 0;
    if (!ReadBoundedNonnegativeInteger(overflow["primary_tail_reserve"],
                                       primary_capacity - 1, &reserve)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow.primary_tail_reserve must be an integer in [0, %zu)",
          label, primary_capacity));
    }
    config.primary_tail_reserve = static_cast<size_t>(reserve);
  }
  if (!overflow.contains("slots") || !overflow["slots"].is_array() ||
      overflow["slots"].empty()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s overflow.slots must be a non-empty array; omit overflow to "
        "declare no slots",
        label));
  }
  if (overflow["slots"].size() > kMaxOverflowSlots) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s overflow.slots may declare at most %zu slots",
                        label, kMaxOverflowSlots));
  }

  std::vector<MessageOverflowSlot>& slots = config.slots;
  for (const Json& entry : overflow["slots"]) {
    if (!entry.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s overflow slot must be an object", label));
    }
    for (const auto& [key, unused] : entry.items()) {
      if (key != "name" && key != "start" && key != "end" && key != "owner" &&
          key != "after_label" && key != "before_label") {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s overflow slot has unknown key '%s'", label, key));
      }
    }
    MessageOverflowSlot slot;
    if (!entry.contains("name") || !entry["name"].is_string() ||
        !IsOverflowSlotName(entry["name"].get<std::string>())) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow slot name must be 1-%zu lowercase letters, digits or "
          "underscores",
          label, kMaxOverflowNameLength));
    }
    slot.name = entry["name"].get<std::string>();
    for (const auto& existing : slots) {
      if (existing.name == slot.name) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s overflow slot name '%s' is declared twice", label, slot.name));
      }
    }
    if (!entry.contains("start") || !entry.contains("end")) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow slot '%s' needs start and end", label, slot.name));
    }
    ASSIGN_OR_RETURN(slot.start, ParseSlotAddress(entry["start"], "start",
                                                  slot.name, label));
    ASSIGN_OR_RETURN(slot.end,
                     ParseSlotAddress(entry["end"], "end", slot.name, label));
    if ((slot.start >> 16) != (slot.end >> 16) || slot.end < slot.start) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow slot '%s' must be an ascending range in one bank "
          "(0x%06X-0x%06X)",
          label, slot.name, slot.start, slot.end));
    }
    if (!entry.contains("owner") || !entry["owner"].is_string() ||
        entry["owner"].get<std::string>().empty() ||
        entry["owner"].get<std::string>().size() > kMaxOverflowOwnerLength ||
        !IsPrintableAsciiLine(entry["owner"].get<std::string>())) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow slot '%s' owner must be 1-%zu printable ASCII "
          "characters naming who owns the neighbouring bytes",
          label, slot.name, kMaxOverflowOwnerLength));
    }
    slot.owner = entry["owner"].get<std::string>();
    ASSIGN_OR_RETURN(
        slot.after_label,
        ReadOptionalSlotLabel(entry, "after_label", slot.name, label));
    ASSIGN_OR_RETURN(
        slot.before_label,
        ReadOptionalSlotLabel(entry, "before_label", slot.name, label));
    if (RangesOverlap(slot.start, slot.end, layout.data_start,
                      layout.data_end)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s overflow slot '%s' overlaps the primary message range "
          "0x%06X-0x%06X",
          label, slot.name, layout.data_start, layout.data_end));
    }
    for (const auto& existing : slots) {
      if (RangesOverlap(slot.start, slot.end, existing.start, existing.end)) {
        return absl::InvalidArgumentError(
            absl::StrFormat("%s overflow slot '%s' overlaps slot '%s'", label,
                            slot.name, existing.name));
      }
    }
    slots.push_back(std::move(slot));
  }
  return std::optional<MessageOverflowConfig>(std::move(config));
}

Json SerializeOverflow(const MessageOverflowConfig& config) {
  Json overflow;
  if (config.primary_tail_reserve > 0) {
    overflow["primary_tail_reserve"] = config.primary_tail_reserve;
  }
  overflow["slots"] = Json::array();
  for (const auto& slot : config.slots) {
    Json entry;
    entry["name"] = slot.name;
    entry["start"] = absl::StrFormat("0x%06X", slot.start);
    entry["end"] = absl::StrFormat("0x%06X", slot.end);
    entry["owner"] = slot.owner;
    if (!slot.after_label.empty()) {
      entry["after_label"] = slot.after_label;
    }
    if (!slot.before_label.empty()) {
      entry["before_label"] = slot.before_label;
    }
    overflow["slots"].push_back(std::move(entry));
  }
  return overflow;
}

// Where every message and the install routine land.
struct MessagePlacementPlan {
  // Indexed by bank-local ID (the bank is contiguous from 0).
  std::vector<MessagePlacement> placements;
  size_t primary_used = 0;
  size_t primary_capacity = 0;
  // SNES address the generated stream must stay below (only asserted when a
  // primary_tail_reserve is declared).
  uint32_t primary_limit = 0;
  // First bank-local ID that spilled; equals the bank size when none did.
  int first_spilled_local = 0;
  int spilled_count = 0;
  // Runs of consecutive spilled bank-local IDs: [first, last].
  std::vector<std::pair<int, int>> spilled_runs;
  std::vector<MessageOverflowSlotUsage> slot_usage;
  int install_slot = -1;
  uint32_t install_address = 0;
};

size_t InstallRoutineSize(int spilled_count, size_t runs) {
  return spilled_count == 0
             ? kInstallRoutineEmptySize
             : kInstallRoutineFixedSize + kInstallRoutinePerRunSize * runs +
                   3 * static_cast<size_t>(spilled_count);
}

// Messages keep ID order. The primary range keeps non-empty messages until
// the first one that no longer fits next to one $7F stub per later message and
// the final $FF; that message and every later non-empty one spill. Empty
// messages always stay: a $7F is all they are. Spilled messages fill the
// declared slots in order, each whole in one slot.
absl::StatusOr<MessagePlacementPlan> PlanMessagePlacement(
    const ExpandedSourceBank& bank, const core::MessageLayout& layout,
    size_t capacity, const std::optional<MessageOverflowConfig>& overflow) {
  MessagePlacementPlan plan;
  const int count = static_cast<int>(bank.size());
  std::vector<size_t> sizes;
  sizes.reserve(bank.size());
  for (const auto& [id, message] : bank) {
    sizes.push_back(message.bytes.size() + 1);  // Per-message $7F.
  }
  plan.placements.resize(bank.size());
  plan.primary_capacity = capacity;

  if (!overflow.has_value()) {
    size_t encoded_size = 1;  // Final $FF.
    for (size_t size : sizes) {
      encoded_size += size;
    }
    if (encoded_size > capacity) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Expanded message source needs %zu bytes including terminators, but "
          "manifest capacity is %zu bytes [0x%06X, 0x%06X] and the bundle "
          "declares no overflow slots",
          encoded_size, capacity, layout.data_start, layout.data_end));
    }
    uint32_t address = layout.data_start;
    for (int id = 0; id < count; ++id) {
      plan.placements[id] = {
          .local_id = id, .slot_index = -1, .address = address};
      address = PcToSnes(SnesToPc(address) + static_cast<uint32_t>(sizes[id]));
    }
    plan.primary_used = encoded_size;
    plan.first_spilled_local = count;
    return plan;
  }

  // Hand-written text assembled right after the generated $FF keeps its
  // reserve at the end of the primary range.
  capacity -= overflow->primary_tail_reserve;
  plan.primary_capacity = capacity;
  plan.primary_limit =
      PcToSnes(SnesToPc(layout.data_start) + static_cast<uint32_t>(capacity));
  // Start with every message stubbed, then pull messages back in ID order.
  size_t used = 1 + static_cast<size_t>(count);
  if (used > capacity) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Expanded message primary range [0x%06X, 0x%06X] less its %zu-byte "
        "primary_tail_reserve holds %zu bytes, too few for %d one-byte stubs "
        "and the final $FF",
        layout.data_start, layout.data_end, overflow->primary_tail_reserve,
        capacity, count));
  }
  std::vector<bool> spilled(bank.size(), false);
  plan.first_spilled_local = count;
  for (int id = 0; id < count; ++id) {
    if (sizes[id] == 1) {
      continue;  // Empty: its stub is the whole message.
    }
    if (plan.first_spilled_local == count && used + sizes[id] - 1 <= capacity) {
      used += sizes[id] - 1;
      continue;
    }
    if (plan.first_spilled_local == count) {
      plan.first_spilled_local = id;
    }
    spilled[id] = true;
    ++plan.spilled_count;
    if (!plan.spilled_runs.empty() &&
        plan.spilled_runs.back().second == id - 1) {
      plan.spilled_runs.back().second = id;
    } else {
      plan.spilled_runs.emplace_back(id, id);
    }
  }
  plan.primary_used = used;

  uint32_t address = layout.data_start;
  for (int id = 0; id < count; ++id) {
    const size_t primary_size = spilled[id] ? 1 : sizes[id];
    plan.placements[id] = {
        .local_id = id, .slot_index = -1, .address = address};
    address = PcToSnes(SnesToPc(address) + static_cast<uint32_t>(primary_size));
  }

  const auto& slots = overflow->slots;
  for (const auto& slot : slots) {
    plan.slot_usage.push_back({.name = slot.name,
                               .start = slot.start,
                               .end = slot.end,
                               .capacity = slot.capacity()});
  }
  size_t slot_index = 0;
  for (int id = plan.first_spilled_local; id < count; ++id) {
    if (!spilled[id]) {
      continue;
    }
    while (slot_index < slots.size() &&
           plan.slot_usage[slot_index].used + sizes[id] >
               plan.slot_usage[slot_index].capacity) {
      ++slot_index;
    }
    if (slot_index == slots.size()) {
      size_t remaining = 0;
      for (int rest = id; rest < count; ++rest) {
        remaining += spilled[rest] ? sizes[rest] : 0;
      }
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Expanded message Message_%03X (%zu bytes) and the spilled messages "
          "after it (%zu bytes in all) do not fit the primary range or any "
          "declared overflow slot; declare another slot in overflow.slots",
          layout.first_expanded_id + id, sizes[id], remaining));
    }
    auto& usage = plan.slot_usage[slot_index];
    plan.placements[id] = {
        .local_id = id,
        .slot_index = static_cast<int>(slot_index),
        .address = slots[slot_index].start + static_cast<uint32_t>(usage.used)};
    usage.used += sizes[id];
    ++usage.message_count;
  }

  const size_t install_size =
      InstallRoutineSize(plan.spilled_count, plan.spilled_runs.size());
  for (size_t index = 0; index < slots.size(); ++index) {
    auto& usage = plan.slot_usage[index];
    if (usage.used + install_size <= usage.capacity) {
      plan.install_slot = static_cast<int>(index);
      plan.install_address =
          slots[index].start + static_cast<uint32_t>(usage.used);
      usage.used += install_size;
      usage.hosts_install_routine = true;
      break;
    }
  }
  if (plan.install_slot < 0) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "No overflow slot has %zu free bytes for %s and its pointer table; "
        "declare another slot in overflow.slots",
        install_size, kMessageOverflowInstallLabel));
  }
  return plan;
}

void AppendDbLines(std::string* output, const std::vector<uint8_t>& bytes) {
  for (size_t offset = 0; offset < bytes.size(); offset += 16) {
    absl::StrAppend(output, "  db ");
    const size_t line_end = std::min(bytes.size(), offset + 16);
    for (size_t index = offset; index < line_end; ++index) {
      if (index != offset) {
        absl::StrAppend(output, ", ");
      }
      absl::StrAppend(output, absl::StrFormat("$%02X", bytes[index]));
    }
    absl::StrAppend(output, "\n");
  }
}

void AppendMessage(std::string* output, int display_id,
                   const ExpandedSourceMessage& message) {
  absl::StrAppend(output, absl::StrFormat("Message_%03X:\n", display_id));
  std::vector<uint8_t> terminated = message.bytes;
  terminated.push_back(kMessageTerminator);
  AppendDbLines(output, terminated);
  absl::StrAppend(output, "\n");
}

// Copies the spilled messages' pointers, in ID order, over the walker's
// stub pointers at $7F71C0 + id*3: one 8-bit copy loop per run of
// consecutive spilled IDs, X walking the destination offsets. Any M/X width
// and DBR on entry; preserves A, X and P. Sizes: kInstallRoutine*Size.
void AppendInstallRoutine(std::string* output, int first_expanded_id,
                          const MessagePlacementPlan& plan) {
  absl::StrAppend(output,
                  absl::StrFormat("%s:\n", kMessageOverflowInstallLabel));
  if (plan.spilled_count == 0) {
    absl::StrAppend(output, "  RTL\n\n");
    return;
  }
  absl::StrAppend(output,
                  "  PHP\n"
                  "  REP #$30\n"
                  "  PHA\n"
                  "  PHX\n"
                  "  SEP #$20\n");
  int table_offset = 0;
  for (size_t run = 0; run < plan.spilled_runs.size(); ++run) {
    const int first = first_expanded_id + plan.spilled_runs[run].first;
    const int last = first_expanded_id + plan.spilled_runs[run].second;
    absl::StrAppend(
        output,
        absl::StrFormat("  LDX.w #$%04X\n"
                        ".run%d\n"
                        "  LDA.l MessageOverflow_PointerTable+$%04X-$%04X,X\n"
                        "  STA.l $%06X,X\n"
                        "  INX\n"
                        "  CPX.w #$%04X\n"
                        "  BCC .run%d\n",
                        first * 3, run, table_offset, first * 3,
                        kMessagePointerTableAddress, (last + 1) * 3, run));
    table_offset += (last - first + 1) * 3;
  }
  absl::StrAppend(output,
                  "  REP #$30\n"
                  "  PLX\n"
                  "  PLA\n"
                  "  PLP\n"
                  "  RTL\n"
                  "\n"
                  "MessageOverflow_PointerTable:\n");
  std::vector<int> spilled_ids;
  for (const auto& [first, last] : plan.spilled_runs) {
    for (int local = first; local <= last; ++local) {
      spilled_ids.push_back(first_expanded_id + local);
    }
  }
  for (size_t offset = 0; offset < spilled_ids.size(); offset += 8) {
    absl::StrAppend(output, "  dl ");
    const size_t line_end = std::min(spilled_ids.size(), offset + 8);
    for (size_t index = offset; index < line_end; ++index) {
      if (index != offset) {
        absl::StrAppend(output, ", ");
      }
      absl::StrAppend(output,
                      absl::StrFormat("Message_%03X", spilled_ids[index]));
    }
    absl::StrAppend(output, "\n");
  }
  absl::StrAppend(
      output,
      absl::StrFormat("assert MessageOverflow_PointerTable+%d == pc(), "
                      "\"Message overflow pointer table size drifted\"\n\n",
                      plan.spilled_count * 3));
}

std::string RenderAsmBody(
    const ExpandedSourceBank& bank, int first_expanded_id,
    const MessagePlacementPlan& plan,
    const std::optional<MessageOverflowConfig>& overflow) {
  std::string output;
  for (const auto& [local_id, message] : bank) {
    const int display_id = first_expanded_id + local_id;
    if (plan.placements[local_id].slot_index < 0) {
      AppendMessage(&output, display_id, message);
      continue;
    }
    const auto& slot = overflow->slots[plan.placements[local_id].slot_index];
    absl::StrAppend(
        &output,
        absl::StrFormat("MessageStub_%03X: ; text in overflow slot %s\n"
                        "  db $%02X\n\n",
                        display_id, slot.name, kMessageTerminator));
  }
  absl::StrAppend(&output, "db $FF\n");
  if (!overflow.has_value()) {
    return output;
  }

  absl::StrAppend(
      &output,
      "\n; Overflow slots, filled in order. Each spilled message keeps a $7F\n"
      "; stub above so the sequential pointer walk still counts it;\n",
      absl::StrFormat("; %s replaces the stub pointers.\n",
                      kMessageOverflowInstallLabel));
  if (plan.spilled_count == 0) {
    absl::StrAppend(&output, "; Nothing spills at present.\n");
  } else {
    std::string runs;
    for (const auto& [first, last] : plan.spilled_runs) {
      if (!runs.empty()) {
        absl::StrAppend(&runs, ", ");
      }
      absl::StrAppend(
          &runs, absl::StrFormat("Message_%03X", first_expanded_id + first));
      if (last != first) {
        absl::StrAppend(
            &runs, absl::StrFormat("-Message_%03X", first_expanded_id + last));
      }
    }
    absl::StrAppend(&output, absl::StrFormat("; Spilled: %s (%d messages).\n",
                                             runs, plan.spilled_count));
  }
  if (overflow->primary_tail_reserve > 0) {
    absl::StrAppend(
        &output,
        absl::StrFormat("assert pc() <= $%06X, \"Expanded messages ran into "
                        "the %zu-byte primary_tail_reserve\"\n",
                        plan.primary_limit, overflow->primary_tail_reserve));
  }
  absl::StrAppend(&output, "pushpc\n");
  const auto& slots = overflow->slots;
  for (size_t index = 0; index < slots.size(); ++index) {
    const auto& slot = slots[index];
    const auto& usage = plan.slot_usage[index];
    absl::StrAppend(
        &output,
        absl::StrFormat("\n; Slot %s $%06X-$%06X: %zu of %zu bytes, %d "
                        "messages\n"
                        "; Owner: %s\n"
                        "org $%06X ; @manifest-org-bank=$%02X\n"
                        "MessageOverflow_%s_Start:\n",
                        slot.name, slot.start, slot.end, usage.used,
                        usage.capacity, usage.message_count, slot.owner,
                        slot.start, slot.start >> 16, slot.name));
    for (const auto& [local_id, message] : bank) {
      if (plan.placements[local_id].slot_index == static_cast<int>(index)) {
        AppendMessage(&output, first_expanded_id + local_id, message);
      }
    }
    if (plan.install_slot == static_cast<int>(index)) {
      AppendInstallRoutine(&output, first_expanded_id, plan);
    }
    absl::StrAppend(
        &output,
        absl::StrFormat("MessageOverflow_%s_End:\n"
                        "assert pc() <= $%06X, \"Message overflow slot %s "
                        "overran $%06X\"\n",
                        slot.name, slot.end + 1, slot.name, slot.end));
    if (!slot.after_label.empty()) {
      absl::StrAppend(
          &output, absl::StrFormat("assert %s <= $%06X, \"%s grew into message "
                                   "overflow slot %s\"\n",
                                   slot.after_label, slot.start,
                                   slot.after_label, slot.name));
    }
    if (!slot.before_label.empty()) {
      absl::StrAppend(
          &output, absl::StrFormat("assert %s > $%06X, \"%s moved into message "
                                   "overflow slot %s\"\n",
                                   slot.before_label, slot.end,
                                   slot.before_label, slot.name));
    }
  }
  absl::StrAppend(&output, "pullpc\n");
  return output;
}

std::string RenderAsmInclude(
    const ExpandedSourceBank& bank, int first_expanded_id,
    const MessagePlacementPlan& plan,
    const std::optional<MessageOverflowConfig>& overflow,
    std::string_view source_sha256) {
  const std::string body =
      RenderAsmBody(bank, first_expanded_id, plan, overflow);
  return absl::StrFormat(
             "; Source bundle SHA-256: %s\n"
             "; Generated ASM body SHA-256: %s\n"
             "; Generated by yaze message-source-sync. Do not edit.\n\n",
             std::string(source_sha256),
             core::ComputeSourceArtifactSha256(body)) +
         body;
}

std::string SerializeCanonicalBundle(
    const ExpandedSourceBank& bank,
    const std::optional<MessageOverflowConfig>& overflow) {
  if (!overflow.has_value()) {
    return SerializeCanonicalBundleImpl(bank, nullptr);
  }
  const Json serialized = SerializeOverflow(*overflow);
  return SerializeCanonicalBundleImpl(bank, &serialized);
}

bool IsWithinRoot(const fs::path& root, const fs::path& candidate) {
  const fs::path relative = candidate.lexically_relative(root);
  if (relative.empty() || relative.is_absolute()) {
    return false;
  }
  const auto first = relative.begin();
  return first != relative.end() && *first != "..";
}

absl::StatusOr<fs::path> ResolveProjectTarget(
    const fs::path& project_root, const std::string& configured_path,
    bool must_exist, absl::string_view label) {
  const fs::path relative(configured_path);
  if (relative.empty() || relative.is_absolute() || relative.has_root_name()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a non-empty project-relative path", label));
  }

  const fs::path joined = (project_root / relative).lexically_normal();
  std::error_code status_ec;
  const auto link_status = fs::symlink_status(joined, status_ec);
  if (status_ec != std::errc::no_such_file_or_directory && status_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot inspect %s path %s: %s", label, joined.string(),
                        status_ec.message()));
  }
  if (!status_ec && fs::is_symlink(link_status)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "%s may not be a symbolic link: %s", label, joined.string()));
  }

  std::error_code canonical_ec;
  fs::path resolved = must_exist ? fs::canonical(joined, canonical_ec)
                                 : fs::weakly_canonical(joined, canonical_ec);
  if (canonical_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot resolve %s path %s: %s", label, joined.string(),
                        canonical_ec.message()));
  }
  resolved = resolved.lexically_normal();
  if (!IsWithinRoot(project_root, resolved)) {
    return absl::PermissionDeniedError(
        absl::StrFormat("%s escapes project root %s: %s", label,
                        project_root.string(), resolved.string()));
  }

  std::error_code parent_ec;
  const auto parent_status = fs::status(resolved.parent_path(), parent_ec);
  if (parent_ec || !fs::is_directory(parent_status)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("%s parent directory must already exist: %s", label,
                        resolved.parent_path().string()));
  }
  if (must_exist) {
    std::error_code file_ec;
    if (!fs::is_regular_file(resolved, file_ec) || file_ec) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s must be an existing regular file: %s", label, resolved.string()));
    }
  } else if (!status_ec && fs::exists(link_status) &&
             !fs::is_regular_file(link_status)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("%s must be a regular file or a new path: %s", label,
                        resolved.string()));
  }
  return resolved;
}

absl::StatusOr<fs::path> CanonicalProjectRoot(
    const project::YazeProject& project) {
  if (project.filepath.empty()) {
    return absl::FailedPreconditionError(
        "Project has no descriptor path; open the project before source sync");
  }
  std::error_code ec;
  fs::path descriptor = fs::absolute(project.filepath, ec);
  if (ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot resolve project descriptor %s: %s",
                        project.filepath, ec.message()));
  }
  const fs::path root_candidate = (fs::is_directory(descriptor, ec) && !ec)
                                      ? descriptor
                                      : descriptor.parent_path();
  ec.clear();
  fs::path root = fs::canonical(root_candidate, ec);
  if (ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot resolve project root for %s: %s",
                        project.filepath, ec.message()));
  }
  return root.lexically_normal();
}

std::string LowercasePath(const fs::path& path) {
  return absl::AsciiStrToLower(path.generic_string());
}

absl::Status ValidateDistinctTargets(const fs::path& bundle_path,
                                     const fs::path& include_path) {
  if (bundle_path == include_path ||
      LowercasePath(bundle_path) == LowercasePath(include_path)) {
    return absl::InvalidArgumentError(
        "Canonical bundle and generated ASM include paths must be distinct");
  }
  std::error_code exists_ec;
  const bool include_exists = fs::exists(include_path, exists_ec);
  if (exists_ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot inspect generated ASM include path: %s", exists_ec.message()));
  }
  if (include_exists) {
    std::error_code equivalent_ec;
    if (fs::equivalent(bundle_path, include_path, equivalent_ec)) {
      return absl::InvalidArgumentError(
          "Canonical bundle and generated ASM include paths alias each other");
    }
    if (equivalent_ec) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Cannot compare source publication paths: %s",
                          equivalent_ec.message()));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> NormalizeExpectedSha256(std::string hash) {
  if (hash.size() != 64 ||
      !std::all_of(hash.begin(), hash.end(),
                   [](unsigned char c) { return std::isxdigit(c) != 0; })) {
    return absl::InvalidArgumentError(
        "--expected-source-sha256 must be exactly 64 hexadecimal characters");
  }
  return absl::AsciiStrToLower(std::move(hash));
}

}  // namespace

size_t MessageOverflowSlot::capacity() const {
  return static_cast<size_t>(end - start) + 1;
}

std::string ComputeMessageSourceSha256(std::string_view content) {
  return core::ComputeSourceArtifactSha256(content);
}

absl::StatusOr<MessageSourceSnapshot> LoadMessageSource(
    const project::YazeProject& project) {
  if (!project.hack_manifest.loaded() ||
      !project.hack_manifest.message_layout().source.has_value()) {
    return absl::FailedPreconditionError(
        "The project hack manifest does not define messages.source");
  }
  const auto& layout = project.hack_manifest.message_layout();
  size_t capacity = 0;
  ASSIGN_OR_RETURN(capacity, ValidateLayoutAndGetCapacity(layout));
  fs::path root;
  ASSIGN_OR_RETURN(root, CanonicalProjectRoot(project));
  fs::path path;
  ASSIGN_OR_RETURN(path, ResolveProjectTarget(
                             root, layout.source->canonical_bundle_path,
                             /*must_exist=*/true, "Canonical message bundle"));
  std::string content;
  ASSIGN_OR_RETURN(content, ReadTextFile(path, "canonical message bundle"));
  Json document;
  ASSIGN_OR_RETURN(document,
                   ParseBundleDocument(content, "Canonical message bundle"));
  ExpandedSourceBank bank;
  ASSIGN_OR_RETURN(bank, ParseExpandedBank(document, layout.expanded_count,
                                           ExpandedIdLimit(layout),
                                           /*require_complete=*/true,
                                           "Canonical message bundle"));
  std::optional<MessageOverflowConfig> overflow;
  ASSIGN_OR_RETURN(overflow,
                   ParseOverflow(document, layout, "Canonical message bundle"));
  MessagePlacementPlan plan;
  ASSIGN_OR_RETURN(plan,
                   PlanMessagePlacement(bank, layout, capacity, overflow));

  MessageSourceSnapshot snapshot;
  snapshot.canonical_bundle_path = std::move(path);
  snapshot.source_sha256 = ComputeMessageSourceSha256(content);
  snapshot.first_expanded_id = layout.first_expanded_id;
  if (overflow.has_value()) {
    snapshot.overflow_slots = overflow->slots;
    snapshot.primary_tail_reserve = overflow->primary_tail_reserve;
  }
  for (auto& [id, source] : bank) {
    MessageData message;
    message.ID = id;
    message.Address = static_cast<int>(SnesToPc(plan.placements[id].address));
    message.RawString = source.text;
    message.ContentsParsed = source.text;
    message.Data = std::move(source.bytes);
    message.DataParsed = message.Data;
    snapshot.messages.push_back(std::move(message));
  }
  return snapshot;
}

absl::StatusOr<MessageSourceSyncResult> SyncMessageSource(
    const project::YazeProject& project, const fs::path& incoming_bundle_path,
    const MessageSourceSyncOptions& options) {
  if (!project.hack_manifest.loaded()) {
    return absl::FailedPreconditionError(
        "Project must load a hack manifest before message source sync");
  }
#if defined(__EMSCRIPTEN__)
  if (options.write) {
    return absl::FailedPreconditionError(
        "message-source-sync --write is unavailable in browser builds because "
        "durable atomic filesystem publication cannot be guaranteed");
  }
#endif
  const core::MessageLayout& layout = project.hack_manifest.message_layout();
  if (!layout.source.has_value()) {
    return absl::FailedPreconditionError(
        "Hack manifest does not define messages.source");
  }

  size_t capacity = 0;
  ASSIGN_OR_RETURN(capacity, ValidateLayoutAndGetCapacity(layout));
  fs::path project_root;
  ASSIGN_OR_RETURN(project_root, CanonicalProjectRoot(project));

  fs::path canonical_bundle_path;
  ASSIGN_OR_RETURN(
      canonical_bundle_path,
      ResolveProjectTarget(project_root, layout.source->canonical_bundle_path,
                           /*must_exist=*/true, "Canonical message bundle"));
  fs::path asm_include_path;
  ASSIGN_OR_RETURN(asm_include_path,
                   ResolveProjectTarget(
                       project_root, layout.source->generated_asm_include_path,
                       /*must_exist=*/false, "Generated message ASM include"));
  RETURN_IF_ERROR(
      ValidateDistinctTargets(canonical_bundle_path, asm_include_path));
  const std::vector<fs::path> publication_targets = {canonical_bundle_path,
                                                     asm_include_path};
  RETURN_IF_ERROR(core::ValidateSourceArtifactPublicationTargets(
      publication_targets, kMessageSourcePublisherLabels));

  std::error_code incoming_ec;
  const fs::path resolved_incoming =
      fs::canonical(incoming_bundle_path, incoming_ec);
  if (incoming_ec || !fs::is_regular_file(resolved_incoming, incoming_ec) ||
      incoming_ec) {
    return absl::NotFoundError(absl::StrFormat(
        "Incoming message bundle must be an existing regular file: %s",
        incoming_bundle_path.string()));
  }

  std::string expected_sha;
  std::unique_ptr<core::SourceArtifactPublicationLock> write_locks;
  if (options.write) {
    if (options.expected_source_sha256.empty()) {
      return absl::InvalidArgumentError(
          "--write requires --expected-source-sha256");
    }
    ASSIGN_OR_RETURN(expected_sha,
                     NormalizeExpectedSha256(options.expected_source_sha256));
    ASSIGN_OR_RETURN(write_locks,
                     core::AcquireSourceArtifactPublicationLock(
                         publication_targets, kMessageSourcePublisherLabels));
  }

  std::string canonical_before;
  ASSIGN_OR_RETURN(canonical_before, ReadTextFile(canonical_bundle_path,
                                                  "canonical message bundle"));
  const std::string source_sha_before =
      core::ComputeSourceArtifactSha256(canonical_before);
  Json canonical_document;
  ASSIGN_OR_RETURN(
      canonical_document,
      ParseBundleDocument(canonical_before, "Canonical message bundle"));
  ExpandedSourceBank merged_bank;
  ASSIGN_OR_RETURN(
      merged_bank,
      ParseExpandedBank(canonical_document, layout.expanded_count,
                        ExpandedIdLimit(layout),
                        /*require_complete=*/true, "Canonical message bundle"));
  std::optional<MessageOverflowConfig> overflow;
  ASSIGN_OR_RETURN(overflow, ParseOverflow(canonical_document, layout,
                                           "Canonical message bundle"));
  MessagePlacementPlan canonical_plan;
  ASSIGN_OR_RETURN(canonical_plan, PlanMessagePlacement(merged_bank, layout,
                                                        capacity, overflow));
  const std::string expected_current_asm =
      RenderAsmInclude(merged_bank, layout.first_expanded_id, canonical_plan,
                       overflow, source_sha_before);

  std::string incoming_content;
  ASSIGN_OR_RETURN(incoming_content,
                   ReadTextFile(resolved_incoming, "incoming message bundle"));
  Json incoming_document;
  ASSIGN_OR_RETURN(
      incoming_document,
      ParseBundleDocument(incoming_content, "Incoming message bundle"));
  ExpandedSourceBank incoming_bank;
  ASSIGN_OR_RETURN(
      incoming_bank,
      ParseExpandedBank(incoming_document, layout.expanded_count,
                        ExpandedIdLimit(layout),
                        /*require_complete=*/false, "Incoming message bundle"));
  // An incoming overflow declaration replaces the canonical one; without one
  // the canonical slots stay.
  std::optional<MessageOverflowConfig> incoming_overflow;
  ASSIGN_OR_RETURN(incoming_overflow, ParseOverflow(incoming_document, layout,
                                                    "Incoming message bundle"));
  if (incoming_overflow.has_value()) {
    overflow = std::move(incoming_overflow);
  }
  const size_t canonical_count = merged_bank.size();
  for (auto& [id, message] : incoming_bank) {
    merged_bank[id] = std::move(message);
  }
  // Incoming IDs past the canonical end are appended messages; they must
  // continue the bank without a gap.
  RETURN_IF_ERROR(ValidateContiguousBank(merged_bank, layout.expanded_count,
                                         "Merged message bundle"));
  const int merged_count = static_cast<int>(merged_bank.size());
  const int appended_count = merged_count - static_cast<int>(canonical_count);

  size_t encoded_size = 1;  // Final $FF.
  for (const auto& entry : merged_bank) {
    encoded_size += entry.second.bytes.size() + 1;  // Per-message $7F.
  }
  MessagePlacementPlan plan;
  ASSIGN_OR_RETURN(
      plan, PlanMessagePlacement(merged_bank, layout, capacity, overflow));

  const std::string canonical_after =
      SerializeCanonicalBundle(merged_bank, overflow);
  const std::string proposed_source_sha =
      core::ComputeSourceArtifactSha256(canonical_after);
  const std::string asm_after =
      RenderAsmInclude(merged_bank, layout.first_expanded_id, plan, overflow,
                       proposed_source_sha);

  std::optional<std::string> asm_before;
  std::error_code include_exists_ec;
  if (fs::exists(asm_include_path, include_exists_ec)) {
    std::string existing_include;
    ASSIGN_OR_RETURN(
        existing_include,
        ReadTextFile(asm_include_path, "generated message ASM include"));
    asm_before = std::move(existing_include);
  } else if (include_exists_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot inspect generated message ASM include: %s",
                        include_exists_ec.message()));
  }
  if (asm_before.has_value() && *asm_before != expected_current_asm) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Generated message ASM include drifted from the current canonical "
        "bundle: %s",
        asm_include_path.string()));
  }

  MessageSourceSyncResult result{
      .canonical_bundle_path = canonical_bundle_path,
      .generated_asm_include_path = asm_include_path,
      .first_expanded_id = layout.first_expanded_id,
      .last_expanded_id = layout.first_expanded_id + merged_count - 1,
      .expanded_count = merged_count,
      .appended_count = appended_count,
      .incoming_updates = static_cast<int>(incoming_bank.size()),
      .encoded_size = encoded_size,
      .capacity = capacity,
      .primary_used = plan.primary_used,
      .primary_capacity = plan.primary_capacity,
      .spilled_count = plan.spilled_count,
      .first_spilled_id = layout.first_expanded_id + plan.first_spilled_local,
      .overflow_slots = plan.slot_usage,
      .source_sha256_before = source_sha_before,
      .proposed_source_sha256 = proposed_source_sha,
      .changed = canonical_before != canonical_after ||
                 !asm_before.has_value() || *asm_before != asm_after,
  };
  if (!options.write) {
    return result;
  }
  if (expected_sha != source_sha_before) {
    return absl::AbortedError(absl::StrFormat(
        "Canonical message source SHA-256 CAS failed: expected %s, got %s",
        expected_sha, source_sha_before));
  }
  if (!result.changed) {
    return result;
  }

  std::vector<core::SourceArtifactUpdate> updates;
  updates.push_back(core::SourceArtifactUpdate{
      .target = canonical_bundle_path,
      .before = canonical_before,
      .after = canonical_after,
  });
  updates.push_back(core::SourceArtifactUpdate{
      .target = asm_include_path,
      .before = asm_before,
      .after = asm_after,
  });
  RETURN_IF_ERROR(core::PublishSourceArtifacts(
      *write_locks, std::move(updates), expected_sha, [&]() -> absl::Status {
        // Reopen the canonical bundle through the strict source parser, not
        // just as bytes, before reporting a successful two-file publication.
        std::string reopened_canonical;
        ASSIGN_OR_RETURN(reopened_canonical,
                         ReadTextFile(canonical_bundle_path,
                                      "published canonical message bundle"));
        Json reopened_document;
        ASSIGN_OR_RETURN(
            reopened_document,
            ParseBundleDocument(reopened_canonical,
                                "Published canonical message bundle"));
        ExpandedSourceBank reopened_bank;
        ASSIGN_OR_RETURN(
            reopened_bank,
            ParseExpandedBank(reopened_document, layout.expanded_count,
                              ExpandedIdLimit(layout),
                              /*require_complete=*/true,
                              "Published canonical message bundle"));
        if (core::ComputeSourceArtifactSha256(reopened_canonical) !=
            proposed_source_sha) {
          return absl::DataLossError(
              "Published canonical message bundle SHA-256 readback failed");
        }
        return absl::OkStatus();
      }));
  result.wrote = true;
  return result;
}

}  // namespace yaze::editor
