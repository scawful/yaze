#ifndef YAZE_CORE_CATALOG_SEARCH_H_
#define YAZE_CORE_CATALOG_SEARCH_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"

namespace yaze::core {

// Keep the editor and metadata-only search on the same MCGFX defaults.
inline constexpr const char* kMcgfxEntryKeys[] = {"entries", "objects", "items",
                                                  "catalog"};
inline constexpr const char* kMcgfxHintKeys[] = {"catalog_type", "catalog_name",
                                                 "domain"};
inline constexpr char kMcgfxGameLabel[] =
    "The Legend of Zelda: The Minish Cap / Oracle";

// Match all terms across metadata fields, in any order. Keep punctuation
// intact so a precise asset ID still narrows the search.
class CatalogSearch {
 public:
  explicit CatalogSearch(std::string_view query) {
    for (auto word :
         absl::StrSplit(query, absl::ByAsciiWhitespace(), absl::SkipEmpty())) {
      terms_.push_back(absl::AsciiStrToLower(word));
    }
  }

  bool empty() const { return terms_.empty(); }

  bool Matches(std::string fields) const {
    absl::AsciiStrToLower(&fields);
    for (const auto& term : terms_) {
      if (fields.find(term) == std::string::npos)
        return false;
    }
    return true;
  }

 private:
  std::vector<std::string> terms_;
};

}  // namespace yaze::core
#endif  // YAZE_CORE_CATALOG_SEARCH_H_
