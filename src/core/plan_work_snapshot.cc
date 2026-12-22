#include "core/plan_work_snapshot.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <set>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "nlohmann/json.hpp"
#include "zelda3/common.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::core {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr size_t kMaxReportBytes = 512 * 1024;

std::string Field(const Json& obj, const char* key, size_t limit = 500) {
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_string())
    return {};
  const auto& s = it->get_ref<const std::string&>();
  if (s.size() > limit || absl::StripAsciiWhitespace(s).empty() ||
      s.find("##") != std::string::npos ||
      std::ranges::any_of(
          s, [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
    return {};
  return s;
}

}  // namespace

std::string PlanWorkTargetLabel(std::string_view target) {
  const auto colon = target.find(":0x");
  if (colon == target.npos)
    return {};
  auto kind = target.substr(0, colon);
  auto digits = target.substr(colon + 3);
  if (digits.size() < 2 || digits.size() > 3)
    return {};
  unsigned number = 0;
  auto [end, err] =
      std::from_chars(digits.data(), digits.data() + digits.size(), number, 16);
  if (err != std::errc{} || end != digits.data() + digits.size())
    return {};
  if (kind == "room" && number < zelda3::kMaxExpandedDungeonRooms)
    return absl::StrCat("Room $", digits);
  if (kind == "map" && number < zelda3::kExpandedMapCount)
    return absl::StrCat("Map $", digits);
  if (kind == "sprite" && number <= 0xFF)
    return absl::StrCat("Sprite $", digits);
  if (kind == "message" && number < 0x1000)
    return absl::StrCat("Text $", digits);
  return {};
}

namespace {
bool IsSha1(std::string_view sha) {
  return sha.size() == 40 && std::ranges::all_of(sha, [](unsigned char c) {
           return absl::ascii_isxdigit(c);
         });
}
}  // namespace

absl::StatusOr<PlanWorkSnapshot> PlanWorkSnapshot::Parse(
    std::string_view text) {
  if (text.size() > kMaxReportBytes)
    return absl::ResourceExhaustedError("Work report is too large");
  const auto root = Json::parse(text, nullptr, false);
  if (!root.is_object() || Field(root, "schema") != "yaze.plan-work.v1" ||
      !root.contains("items") || !root["items"].is_array() ||
      root["items"].size() > 128)
    return absl::InvalidArgumentError("Invalid planning work report");
  PlanWorkSnapshot result;
  result.as_of = Field(root, "as_of", 32);
  result.saved_sha1 = Field(root, "saved_sha1", 40);
  absl::Time stamp;
  std::string error;
  if (!IsSha1(result.saved_sha1) ||
      !absl::ParseTime("%Y-%m-%d %H:%M UTC", result.as_of, &stamp, &error))
    return absl::InvalidArgumentError(
        "Check the work report date and saved ROM identity");
  std::set<std::string> ids;
  for (const auto& obj : root["items"]) {
    PlanWorkItem item;
    item.id = Field(obj, "id", 64);
    item.title = Field(obj, "title", 80);
    item.owner = Field(obj, "owner", 100);
    item.state = Field(obj, "state", 24);
    item.change = Field(obj, "change");
    item.edit = Field(obj, "edit");
    item.proof = Field(obj, "proof");
    item.next = Field(obj, "next");
    item.check = Field(obj, "check");
    item.cleanup = Field(obj, "cleanup");
    if (item.id.empty() || !ids.insert(item.id).second || item.title.empty() ||
        item.owner.empty() || item.change.empty() || item.edit.empty() ||
        item.proof.empty() || item.next.empty() || item.check.empty() ||
        item.cleanup.empty() ||
        (item.state != "Draft" && item.state != "Review" &&
         item.state != "Saved" && item.state != "Blocked" &&
         item.state != "Tools" && item.state != "Held") ||
        !obj.contains("targets") || !obj["targets"].is_array() ||
        obj["targets"].size() > 12)
      return absl::InvalidArgumentError(
          absl::StrCat("Check work item ", result.items.size() + 1));
    for (const auto& target : obj["targets"]) {
      if (!target.is_string() ||
          PlanWorkTargetLabel(target.get_ref<const std::string&>()).empty())
        return absl::InvalidArgumentError(
            absl::StrCat("Invalid editor target for ", item.title));
      if (std::ranges::contains(item.targets,
                                target.get_ref<const std::string&>()))
        return absl::InvalidArgumentError("Repeated editor target");
      item.targets.push_back(target.get<std::string>());
    }
    result.items.push_back(std::move(item));
  }
  return result;
}

bool PlanWorkSnapshot::MatchesSave(std::string_view saved) const {
  return IsSha1(saved) && absl::EqualsIgnoreCase(saved_sha1, saved);
}

std::string PlanWorkSnapshot::Brief(const PlanWorkItem& item) const {
  return absl::StrCat(item.title, " · ", item.owner, "\n", item.next, "\n\n",
                      item.change, "\n", item.edit, "\n",
                      absl::StrJoin(item.targets, ", "), "\nRecorded ", as_of,
                      " against save ", saved_sha1, ". ", item.proof,
                      "\nRecheck the current owner, saved input and open "
                      "drafts before editing. ",
                      "Work privately. This request grants no permission to "
                      "change a live project.",
                      "\n\n", item.check, "\n", item.cleanup);
}

bool PlanWorkItem::Matches(std::string_view search) const {
  for (std::string_view word : absl::StrSplit(search, ' ', absl::SkipEmpty())) {
    if (absl::StrContainsIgnoreCase(id, word) ||
        absl::StrContainsIgnoreCase(title, word) ||
        absl::StrContainsIgnoreCase(owner, word) ||
        absl::StrContainsIgnoreCase(state, word) ||
        absl::StrContainsIgnoreCase(change, word) ||
        absl::StrContainsIgnoreCase(edit, word) ||
        absl::StrContainsIgnoreCase(next, word) ||
        std::ranges::any_of(targets, [word](const auto& t) {
          return absl::StrContainsIgnoreCase(t, word) ||
                 absl::StrContainsIgnoreCase(PlanWorkTargetLabel(t), word);
        }))
      continue;
    return false;
  }
  return true;
}

std::filesystem::path PlanWorkSnapshot::PathForPlan(
    const std::string& plan_path) {
  return fs::path(plan_path).replace_extension(".work.json");
}

absl::StatusOr<PlanWorkSnapshot> PlanWorkSnapshot::Load(
    const std::string& plan_path) {
  if (plan_path.empty())
    return absl::InvalidArgumentError("Select a plan first");
  const auto path = PathForPlan(plan_path);
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(path, ec))) {
    return absl::NotFoundError("No regular work report beside this plan");
  }
  const auto bytes = fs::file_size(path, ec);
  if (ec)
    return absl::UnavailableError("Cannot read the planning work report");
  if (bytes > kMaxReportBytes)
    return absl::ResourceExhaustedError("Work report is too large");
  std::ifstream f(path, std::ios::binary);
  std::string data(static_cast<size_t>(bytes), '\0');
  if (!f.read(data.data(), data.size()) ||
      f.peek() != std::char_traits<char>::eof())
    return absl::UnavailableError("Cannot read the planning work report");
  return Parse(data);
}

}  // namespace yaze::core
