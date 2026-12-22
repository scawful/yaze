#include "app/editor/planning/plan_work_list.h"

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
#include "app/gui/core/icons.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "nlohmann/json.hpp"
#include "zelda3/common.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {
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

std::string TargetLabel(std::string_view target) {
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
          TargetLabel(target.get_ref<const std::string&>()).empty())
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
    if (absl::StrContainsIgnoreCase(title, word) ||
        absl::StrContainsIgnoreCase(owner, word) ||
        absl::StrContainsIgnoreCase(state, word) ||
        absl::StrContainsIgnoreCase(change, word) ||
        absl::StrContainsIgnoreCase(edit, word) ||
        absl::StrContainsIgnoreCase(next, word) ||
        std::ranges::any_of(targets, [word](const auto& t) {
          return absl::StrContainsIgnoreCase(t, word) ||
                 absl::StrContainsIgnoreCase(TargetLabel(t), word);
        }))
      continue;
    return false;
  }
  return true;
}

void PlanWorkList::Refresh(const std::string& plan_path, double now,
                           bool force) {
  if (plan_path_ != plan_path) {
    *this = PlanWorkList{};
    plan_path_ = plan_path;
    force = true;
  }
  if (plan_path.empty() || (!force && now < refresh_at_))
    return;
  refresh_at_ = now + 3;
  auto path = fs::path(plan_path).replace_extension(".work.json");
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(path, ec))) {
    snapshot_ = {};
    error_.clear();
    mtime_ = {};
    selected_.clear();
    return;
  }
  const auto updated = fs::last_write_time(path, ec);
  if (!ec && !force && updated == mtime_ && !snapshot_.as_of.empty())
    return;
  snapshot_ = {};
  error_ = "Cannot read the planning work report";
  const auto bytes = fs::file_size(path, ec);
  if (ec || bytes > kMaxReportBytes)
    return;
  std::ifstream f(path, std::ios::binary);
  std::string data(static_cast<size_t>(bytes), '\0');
  if (!f.read(data.data(), data.size()) ||
      f.peek() != std::char_traits<char>::eof())
    return;
  auto result = PlanWorkSnapshot::Parse(data);
  if (!result.ok()) {
    error_ = std::string(result.status().message());
    return;
  }
  snapshot_ = std::move(*result);
  mtime_ = updated;
  error_.clear();
  copied_until_ = 0;
}

std::string PlanWorkList::Draw(const std::string& plan_path,
                               std::string_view saved) {
  const double now = ImGui::GetTime();
  Refresh(plan_path, now);
  if (!error_.empty()) {
    ImGui::PushTextWrapPos(0.f);
    gui::ColoredText(error_.c_str(), gui::GetWarningColor());
    ImGui::PopTextWrapPos();
    return {};
  }
  if (snapshot_.items.empty())
    return {};
  std::string jump;
  const float em = ImGui::GetFontSize();
  const auto& style = ImGui::GetStyle();
  const float button = ImGui::GetFrameHeight();
  ImGui::SeparatorText("Project work");
  ImGui::SetNextItemWidth(std::max(
      1.f, ImGui::GetContentRegionAvail().x - button - style.ItemSpacing.x));
  ImGui::InputTextWithHint("##work-search", "Find a level, owner or room",
                           &filter_);
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_REFRESH "##ReloadWork", button))
    Refresh(plan_path, now, true);
  ImGui::SetItemTooltip("Reload the project work report");
  if (snapshot_.items.empty())
    return {};
  ImGui::TextDisabled("%s", snapshot_.as_of.c_str());
  if (!snapshot_.MatchesSave(saved)) {
    ImGui::PushTextWrapPos(0.f);
    gui::ColoredText("Save mismatch or unknown. Recheck before merging.",
                     gui::GetWarningColor());
    ImGui::PopTextWrapPos();
  }
  const PlanWorkItem* focus = nullptr;
  size_t count = 0;
  for (const auto& item : snapshot_.items) {
    if (!item.Matches(filter_))
      continue;
    if (!focus || item.id == selected_)
      focus = &item;
    ++count;
  }
  if (!focus) {
    ImGui::TextDisabled("No matching work");
    return {};
  }
  if (count > 1 &&
      ImGui::BeginListBox("##work-areas",
                          ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() *
                                             std::min<size_t>(count, 6) +
                                         style.FramePadding.y * 2))) {
    const float tag =
        ImGui::CalcTextSize("Blocked").x + style.ItemInnerSpacing.x * 2;
    for (const auto& item : snapshot_.items) {
      if (!item.Matches(filter_))
        continue;
      ImGui::PushID(item.id.c_str());
      const auto pos = ImGui::GetCursorScreenPos();
      const float width = ImGui::GetContentRegionAvail().x;
      if (ImGui::Selectable("##area", focus == &item)) {
        selected_ = item.id;
        focus = &item;
        copied_until_ = 0;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\n%s", item.title.c_str(), item.owner.c_str());
      auto* draw = ImGui::GetWindowDrawList();
      draw->AddText(pos, ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    item.state.c_str());
      draw->PushClipRect({pos.x + tag, pos.y},
                         {pos.x + std::max(tag, width), pos.y + em}, true);
      draw->AddText({pos.x + tag, pos.y}, ImGui::GetColorU32(ImGuiCol_Text),
                    item.title.c_str());
      draw->PopClipRect();
      ImGui::PopID();
    }
    ImGui::EndListBox();
  }
  if (selected_ != focus->id) {
    selected_ = focus->id;
    copied_until_ = 0;
  }
  ImGui::TextWrapped("%s", focus->title.c_str());
  ImGui::PushTextWrapPos(0.f);
  if (count == 1)
    ImGui::TextDisabled("%s · %s", focus->state.c_str(), focus->owner.c_str());
  else
    ImGui::TextDisabled("%s", focus->owner.c_str());
  ImGui::PopTextWrapPos();
  bool first = true;
  for (const auto& target : focus->targets) {
    const auto label = TargetLabel(target);
    if (!first && ImGui::GetContentRegionAvail().x +
                          ImGui::GetCursorScreenPos().x -
                          ImGui::GetItemRectMax().x >
                      ImGui::CalcTextSize(label.c_str()).x +
                          2 * style.FramePadding.x + style.ItemSpacing.x)
      ImGui::SameLine();
    if (ImGui::SmallButton(label.c_str()))
      jump = target;
    ImGui::SetItemTooltip(
        "Open the current project here. No changes are applied.");
    first = false;
  }
  ImGui::TextWrapped("%s", focus->change.c_str());
  ImGui::Spacing();
  ImGui::TextDisabled("In Yaze");
  ImGui::TextWrapped("%s", focus->edit.c_str());
  ImGui::Spacing();
  ImGui::TextDisabled("Last check");
  ImGui::TextWrapped("%s", focus->proof.c_str());
  ImGui::Spacing();
  ImGui::TextDisabled("Next");
  ImGui::TextWrapped("%s", focus->next.c_str());
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy request")) {
    ImGui::SetClipboardText(snapshot_.Brief(*focus).c_str());
    copied_until_ = now + 2.0;
  }
  ImGui::SetItemTooltip(
      "Copy this task, checks and cleanup steps. Nothing is sent.");
  if (copied_until_ > now) {
    ImGui::SameLine();
    ImGui::TextDisabled("Copied");
  }
  if (ImGui::TreeNode("Checks and cleanup")) {
    ImGui::TextWrapped("%s", focus->check.c_str());
    ImGui::TextWrapped("%s", focus->cleanup.c_str());
    ImGui::TreePop();
  }
  ImGui::Spacing();
  return jump;
}

}  // namespace yaze::editor
