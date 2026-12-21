#pragma once
#include <charconv>
#include <optional>
#include <string>
#include <string_view>

#include "app/editor/overworld/stamp_arming.h"

namespace yaze::editor {

// Opt in per set via one variant:<family> and explicit map:XX tags. Titles,
// preview locks and categories alone cannot authorize a physical destination.
struct VariantPick {
  StampArmPlan plan;
  uint64_t page_id = 0, pattern_id = 0;
  int map_id = -1;
  int source = -1;
  std::string page_name;
};

inline std::optional<std::string> ScratchFamily(
    const zelda3::ScratchPage& page) {
  for (const auto& tag : page.tags)
    if (tag.starts_with("variant:"))
      return tag.substr(8);
  return std::nullopt;
}

inline VariantPick ResolveScratchVariant(
    const zelda3::ScratchWorkspaceState& book, std::string_view family,
    std::string_view pattern, int physical_map, int x, int y) {
  VariantPick out;
  const auto refuse = [](std::string why) {
    VariantPick result;
    result.plan.error = std::move(why);
    return result;
  };
  if (family.empty() || pattern.empty() || physical_map < 0 ||
      physical_map > 255 || x < 0 || x >= 32 || y < 0 || y >= 32)
    return refuse("Choose a named brush and a physical page");
  const auto key = absl::StrCat("variant:", family);
  for (const auto& page : book.pages) {
    if (!page.in_use ||
        std::find(page.tags.begin(), page.tags.end(), key) == page.tags.end())
      continue;
    int family_count = 0;
    bool covers = false;
    for (std::string_view tag : page.tags) {
      if (tag.starts_with("variant:"))
        ++family_count;
      if (!tag.starts_with("map:"))
        continue;
      tag.remove_prefix(4);
      // Signed parsing accepts "-0" as page zero.
      unsigned int id = 0;
      auto [end, ec] =
          std::from_chars(tag.data(), tag.data() + tag.size(), id, 16);
      if (tag.size() != 2 || ec != std::errc() ||
          end != tag.data() + tag.size())
        return refuse("Use map:XX with two hexadecimal digits");
      covers |= id == static_cast<unsigned int>(physical_map);
    }
    if (family_count != 1)
      return refuse("Choose one variant family per set");
    if (!covers)
      continue;
    for (const auto& candidate : page.patterns) {
      if (candidate.name != pattern)
        continue;
      if (out.plan.ok)
        return refuse("Two brushes match this page. Resolve the overlap first");
      if (!page.id || !candidate.id || page.width > 32 || page.height > 32 ||
          candidate.x < 0 || candidate.y < 0 || candidate.width < 1 ||
          candidate.height < 1 || candidate.width > page.width ||
          candidate.height > page.height ||
          candidate.x > page.width - candidate.width ||
          candidate.y > page.height - candidate.height)
        return refuse("The named region is outside its source set");
      if (candidate.width > 32 - x || candidate.height > 32 - y)
        return refuse("Move the whole brush inside one page");
      out.plan = PlanStampArm(page, candidate, physical_map);
      if (!out.plan.ok || !out.plan.brush.valid())
        return refuse("Variant has no usable cells");
      if (page.lock_preview_map && !page.HasPreviewOverrides())
        out.source = page.source_map;
      out.map_id = physical_map;
      out.page_id = page.id;
      out.pattern_id = candidate.id;
      out.page_name = page.name;
    }
  }
  if (!out.plan.ok)
    return refuse(
        "No matching variant for this page. Choose another brush or switch to "
        "Manual");
  return out;
}
}  // namespace yaze::editor
