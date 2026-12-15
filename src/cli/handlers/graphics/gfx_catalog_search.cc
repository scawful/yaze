#include "cli/handlers/graphics/gfx_catalog_search.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <string_view>

#include "absl/strings/numbers.h"
#include "core/catalog_search.h"
#include "nlohmann/json.hpp"

namespace yaze::cli {
namespace {
using Json = nlohmann::json;

bool HasText(const Json& row, const char* key) {
  auto it = row.find(key);
  if (it == row.end() || !it->is_string())
    return false;
  const auto& text = it->get_ref<const std::string&>();
  return !text.empty() && text.size() <= 4096 &&
         text.find('\0') == std::string::npos;
}

const char* EntryKey(const Json& doc) {
  if (!doc.is_object())
    return nullptr;
  if (doc.contains("schema_version") &&
      (!doc.at("schema_version").is_number_integer() ||
       doc.at("schema_version") != 1))
    return nullptr;

  const char* entries = nullptr;
  for (const auto* key : core::kMcgfxEntryKeys) {
    if (doc.contains(key) && doc.at(key).is_array()) {
      entries = key;
      break;
    }
  }
  if (doc.contains("references")) {
    if (entries || !doc.contains("schema_version") ||
        !doc.at("references").is_array())
      return nullptr;
    return "references";
  }
  if (doc.contains("schema")) {
    if (!doc.at("schema").is_string() ||
        doc.at("schema").get_ref<const std::string&>().rfind(
            "oos.mcgfx_object_catalog.v1", 0) != 0)
      return nullptr;
  } else if (!doc.contains("schema_version") &&
             !doc.contains("sheet_inventory") &&
             !doc.contains("catalog_type") && !doc.contains("catalog_name")) {
    return nullptr;
  }
  return entries;
}

// Read metadata only. The editor owns page decoding, hash checks and transfer.
std::string SearchFields(const Json& row, const std::string& catalog_hint,
                         bool mcgfx) {
  std::string fields;
  for (const auto* key :
       {"id", "title", "name", "material", "game", "group", "category",
        "credit", "notes", "symmetry_mode", "alignment_note", "source_origin",
        "system", "source_sheet"}) {
    auto it = row.find(key);
    if (it != row.end() && it->is_string()) {
      fields.append(it->get_ref<const std::string&>()).push_back(' ');
    }
  }
  // Search editor labels without presenting inferred values as provenance.
  if (mcgfx) {
    fields.append(core::kMcgfxGameLabel).push_back(' ');
    if (!HasText(row, "group") && !HasText(row, "system"))
      fields.append(catalog_hint).push_back(' ');
    if (!HasText(row, "category") && HasText(row, "class"))
      fields.append(row.at("class").get_ref<const std::string&>())
          .push_back(' ');
    if (!HasText(row, "symmetry_mode"))
      fields.append("full ");
  }
  auto targets = row.find("alttp_target_classes");
  if (targets != row.end() && targets->is_array()) {
    for (const auto& target : *targets) {
      if (target.is_string())
        fields.append(target.get_ref<const std::string&>()).push_back(' ');
      else if (target.is_number_integer())
        fields.append(target.dump()).push_back(' ');
    }
  }
  return fields;
}
}  // namespace

absl::Status GfxCatalogSearchCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.GetString("catalog").value_or("").empty() ||
      core::CatalogSearch(parser.GetString("query").value_or("")).empty())
    return absl::InvalidArgumentError(
        "Provide --catalog and a nonempty --query");
  int limit = 0;
  if (!absl::SimpleAtoi(parser.GetString("limit").value_or("20"), &limit) ||
      limit < 1 || limit > 100)
    return absl::InvalidArgumentError("--limit must be between 1 and 100");
  return absl::OkStatus();
}

absl::Status GfxCatalogSearchCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const auto path = parser.GetString("catalog").value_or("");
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file)
    return absl::NotFoundError("Cannot open catalog " + path);
  if (file.tellg() <= 0 || file.tellg() > 16 * 1024 * 1024)
    return absl::InvalidArgumentError("Catalog is empty or exceeds 16 MiB");
  file.seekg(0);
  const auto doc = Json::parse(file, nullptr, false);
  const auto* entry_key = EntryKey(doc);
  if (!entry_key)
    return absl::InvalidArgumentError(
        "Expected a v1 references or MCGFX catalog");
  const auto& rows = doc.at(entry_key);
  const bool mcgfx = !doc.contains("references");
  std::string catalog_hint = std::filesystem::path(path).stem().string();
  for (const auto* key : core::kMcgfxHintKeys) {
    if (HasText(doc, key)) {
      catalog_hint = doc.at(key).get<std::string>();
      break;
    }
  }

  const core::CatalogSearch query(parser.GetString("query").value_or(""));
  int limit = 20;
  absl::SimpleAtoi(parser.GetString("limit").value_or("20"), &limit);
  int count = 0;
  Json hits = Json::array();
  std::set<std::string_view> ids;
  for (const auto& row : rows) {
    if (!row.is_object() || !HasText(row, "id"))
      return absl::InvalidArgumentError("Catalog entry needs a string id");
    const auto& id = row.at("id").get_ref<const std::string&>();
    if (!ids.insert(id).second)
      return absl::InvalidArgumentError("Duplicate catalog entry ID: " + id);
    if (!query.Matches(SearchFields(row, catalog_hint, mcgfx)) ||
        ++count > limit)
      continue;
    Json hit = Json::object();
    for (const auto* key :
         {"id", "name", "title", "category", "material", "group", "game", "bpp",
          "pixel_size", "source_rect", "source_sheet", "source_origin",
          "source_sha256", "bbox", "credit", "system", "symmetry_mode",
          "alttp_target_classes", "color_reduction"}) {
      if (row.contains(key))
        hit[key] = row.at(key);
    }
    hits.push_back(std::move(hit));
  }
  formatter.AddField("catalog", path);
  formatter.AddField("metadata_only", true);
  formatter.AddField("entries", static_cast<int>(rows.size()));
  formatter.AddField("matches", count);
  formatter.AddField("truncated", count > limit);
  if (formatter.IsJson()) {
    formatter.AddRawJsonField("results", hits.dump());
  } else {
    for (const auto& hit : hits)
      formatter.AddField(hit.at("id").get<std::string>(), hit.dump());
  }
  return absl::OkStatus();
}
}  // namespace yaze::cli
