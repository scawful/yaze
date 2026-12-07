#include "rom/expanded_overworld_old_table_audit.h"

#include <algorithm>
#include <string>

#include "absl/status/status.h"
#include "rom/expanded_overworld_layout_descriptor.h"

namespace yaze::rom {

absl::StatusOr<LyraOldTableAudit> AuditLyraOldTables(
    const uint8_t* image, size_t size, std::optional<uint16_t> map_filter) {
  if (image == nullptr) {
    return absl::InvalidArgumentError("ROM image is null");
  }
  const auto layout = InspectLyraLayout(image, size);
  if (!IsNativeSpecialOverworldLayout(layout)) {
    return absl::FailedPreconditionError(
        layout.error.empty()
            ? "Old-table audit requires a valid native Lyra directory"
            : "Old-table audit requires a valid native Lyra directory: " +
                  layout.error);
  }
  LyraOldTableAudit audit;
  audit.revision = layout.revision;
  for (const auto& family : kLyraDualReadFamilies) {
    LyraOldTableFamilyResult result;
    result.family = &family;
    const auto entry =
        std::find_if(layout.entries.begin(), layout.entries.end(),
                     [&](const auto& e) { return e.id == family.table_id; });
    const uint32_t last_map = family.first_map + family.map_count;
    if (entry == layout.entries.end() || entry->stride == 0 ||
        entry->count < last_map) {
      ++audit.missing_families;
      audit.families.push_back(result);
      continue;
    }
    result.present = true;
    result.stride = entry->stride;
    result.current_pc = entry->pc_address;
    const size_t stride = entry->stride;
    if (family.old_pc + family.map_count * stride > size ||
        entry->pc_address + last_map * stride > size) {
      return absl::OutOfRangeError(
          std::string("Old or current table is outside the ROM: ") +
          family.name);
    }
    for (uint32_t map = family.first_map; map < last_map; ++map) {
      if (map_filter.has_value() && *map_filter != map)
        continue;
      const size_t old_at = family.old_pc + (map - family.first_map) * stride;
      const size_t cur_at = entry->pc_address + map * stride;
      ++result.compared;
      if (std::equal(image + old_at, image + old_at + stride, image + cur_at))
        continue;
      ++result.mismatches;
      LyraOldTableMismatch mismatch;
      mismatch.family = &family;
      mismatch.map_id = static_cast<uint16_t>(map);
      mismatch.old_pc = old_at;
      mismatch.current_pc = cur_at;
      mismatch.old_bytes.assign(image + old_at, image + old_at + stride);
      mismatch.current_bytes.assign(image + cur_at, image + cur_at + stride);
      audit.mismatches.push_back(std::move(mismatch));
    }
    audit.compared_rows += result.compared;
    audit.families.push_back(result);
  }
  std::stable_sort(
      audit.mismatches.begin(), audit.mismatches.end(),
      [](const auto& a, const auto& b) { return a.map_id < b.map_id; });
  return audit;
}

}  // namespace yaze::rom
