#include "cli/handlers/graphics/kit_page_import_commands.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <string_view>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "cli/handlers/game/overworld_preview_pack_commands.h"
#include "core/custom_gfx_manifest.h"
#include "core/source_artifact_publisher.h"
#include "util/indexed_png.h"
#include "util/macro.h"

namespace yaze {
namespace cli {
namespace handlers {
namespace {

namespace fs = std::filesystem;

constexpr int kMaxKitIndex = 7;

std::string Sha(const std::vector<uint8_t>& bytes) {
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

std::string CharName(int c) {
  return absl::StrFormat("%02X", c);
}

absl::StatusOr<fs::path> CodeFolderOf(const fs::path& project_file) {
  std::ifstream in(project_file);
  if (!in)
    return absl::NotFoundError("Cannot read " + project_file.string());
  std::string line;
  bool in_files = false;
  while (std::getline(in, line)) {
    std::string_view text = absl::StripAsciiWhitespace(line);
    if (absl::ConsumePrefix(&text, "[")) {
      in_files = absl::StripSuffix(text, "]") == "files";
      continue;
    }
    if (in_files && absl::ConsumePrefix(&text, "code_folder")) {
      text = absl::StripLeadingAsciiWhitespace(text);
      if (!absl::ConsumePrefix(&text, "="))
        continue;
      const fs::path folder(std::string(absl::StripAsciiWhitespace(text)));
      if (folder.empty())
        break;
      return folder.is_absolute() ? folder
                                  : project_file.parent_path() / folder;
    }
  }
  return absl::NotFoundError("No [files] code_folder in " +
                             project_file.string());
}

}  // namespace

absl::StatusOr<fs::path> ResolveKitCodeRoot(const fs::path& project) {
  const fs::path manifest = core::CustomGfxManifest::kDefaultRelativePath;
  std::error_code ec;
  fs::path root = project;
  if (fs::is_regular_file(project, ec)) {
    ASSIGN_OR_RETURN(root, CodeFolderOf(project));
  } else if (!fs::exists(project / manifest, ec) &&
             fs::is_regular_file(project / "project.yaze", ec)) {
    ASSIGN_OR_RETURN(root, CodeFolderOf(project / "project.yaze"));
  }
  if (!fs::is_regular_file(root / manifest, ec)) {
    return absl::NotFoundError("No " + manifest.string() + " under " +
                               root.string());
  }
  return fs::weakly_canonical(root, ec);
}

absl::StatusOr<std::vector<int>> ParseKitCharList(const std::string& text) {
  auto parse = [](std::string_view part) -> absl::StatusOr<int> {
    part = absl::StripAsciiWhitespace(part);
    if (!absl::ConsumePrefix(&part, "0x"))
      absl::ConsumePrefix(&part, "$");
    if (part.empty() || part.size() > 4)
      return absl::InvalidArgumentError("Invalid kit character");
    int value = 0;
    for (char c : part) {
      if (!absl::ascii_isxdigit(static_cast<unsigned char>(c)))
        return absl::InvalidArgumentError(
            absl::StrCat("Kit characters are hex: ", part));
      value =
          value * 16 +
          (absl::ascii_isdigit(static_cast<unsigned char>(c))
               ? c - '0'
               : absl::ascii_tolower(static_cast<unsigned char>(c)) - 'a' + 10);
    }
    return value;
  };
  std::vector<int> chars;
  std::set<int> seen;
  for (std::string_view part : absl::StrSplit(text, ',')) {
    const auto dash = part.find('-');
    int lo, hi;
    if (dash == std::string_view::npos) {
      ASSIGN_OR_RETURN(lo, parse(part));
      hi = lo;
    } else {
      ASSIGN_OR_RETURN(lo, parse(part.substr(0, dash)));
      ASSIGN_OR_RETURN(hi, parse(part.substr(dash + 1)));
    }
    if (hi < lo)
      return absl::InvalidArgumentError("Descending range in --chars");
    for (int c = lo; c <= hi; ++c) {
      if (!seen.insert(c).second)
        return absl::InvalidArgumentError("Repeated character in --chars");
      chars.push_back(c);
    }
  }
  if (chars.empty())
    return absl::InvalidArgumentError("--chars is empty");
  return chars;
}

resources::CommandHandler::Descriptor KitPageImportCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "kit-page-import";
  desc.summary =
      "Write named 8x8 characters of a kit's yaze 4bpp page from an indexed "
      "PNG (indices 0-7), with dry-run, readback and SHA-256.";
  return desc;
}

absl::Status KitPageImportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"project", "asset", "png", "chars"}));
  if (parser.HasFlag("dry-run") == parser.HasFlag("write")) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --dry-run or --write");
  }
  return absl::OkStatus();
}

absl::Status KitPageImportCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path code_root,
                   ResolveKitCodeRoot(*parser.GetString("project")));
  ASSIGN_OR_RETURN(
      auto manifest,
      core::CustomGfxManifest::LoadFromFile(
          code_root / core::CustomGfxManifest::kDefaultRelativePath,
          code_root));
  const std::string asset_id = *parser.GetString("asset");
  const auto asset_it =
      std::find_if(manifest.assets.begin(), manifest.assets.end(),
                   [&](const auto& a) { return a.id == asset_id; });
  if (asset_it == manifest.assets.end())
    return absl::NotFoundError("Unknown kit asset: " + asset_id);
  const auto& asset = *asset_it;
  if (asset.bpp != 4) {
    return absl::FailedPreconditionError(
        "kit-page-import writes 4bpp pages; asset is " +
        std::to_string(asset.bpp) + "bpp");
  }
  ASSIGN_OR_RETURN(
      const fs::path page_path,
      core::ResolveCustomGfxAssetPath(code_root, asset.yaze_4bpp_bin));
  ASSIGN_OR_RETURN(const auto before, util::ReadBinaryFile(page_path.string()));
  if (before.empty() || before.size() % 32 != 0) {
    return absl::DataLossError("Kit page is not whole 4bpp characters: " +
                               page_path.string());
  }
  const int page_chars = static_cast<int>(before.size() / 32);
  ASSIGN_OR_RETURN(const auto chars,
                   ParseKitCharList(*parser.GetString("chars")));
  for (int c : chars) {
    if (c >= page_chars) {
      return absl::OutOfRangeError(
          absl::StrFormat("Character %s is past the page's last character %s",
                          CharName(c), CharName(page_chars - 1)));
    }
  }

  ASSIGN_OR_RETURN(const auto png_bytes,
                   util::ReadBinaryFile(*parser.GetString("png")));
  ASSIGN_OR_RETURN(const auto png, util::DecodePng(png_bytes));
  if (!png.indexed) {
    return absl::InvalidArgumentError(
        "PNG must be indexed (palette indices 0-7)");
  }
  if (png.width % 8 != 0 || png.height % 8 != 0 || png.width == 0) {
    return absl::InvalidArgumentError(
        "PNG size must be a whole number of 8x8 cells");
  }
  const int columns = png.width / 8;
  const int cells = columns * (png.height / 8);
  const int page_rows = (page_chars + 15) / 16;
  // Whole-page PNG (Yaze's editable PNG may add a palette strip below).
  const bool whole_page = png.width == 128 && png.height / 8 >= page_rows;
  std::string layout;
  if (whole_page) {
    layout = "page";
  } else if (cells == static_cast<int>(chars.size())) {
    layout = "cells";
  } else {
    return absl::InvalidArgumentError(absl::StrFormat(
        "PNG must be the whole 128-px page or exactly %d cells for --chars "
        "(it has %d)",
        chars.size(), cells));
  }

  const uint16_t mask = asset.allowed_index_mask & 0x00FF;
  std::vector<uint8_t> after = before;
  std::vector<std::string> changed;
  int refused = 0;
  std::string first_refusal;
  for (size_t i = 0; i < chars.size(); ++i) {
    const int c = chars[i];
    const int cell = whole_page ? c : static_cast<int>(i);
    const int cx = (cell % (whole_page ? 16 : columns)) * 8;
    const int cy = (cell / (whole_page ? 16 : columns)) * 8;
    std::array<uint8_t, 64> pixels{};
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        const int index = png.indices[(cy + y) * png.width + cx + x];
        if (index > kMaxKitIndex ||
            !core::IsCustomGfxIndexAllowed(mask, index)) {
          if (refused++ == 0) {
            first_refusal =
                absl::StrFormat("character %s pixel (%d,%d) index %d",
                                CharName(c), x, y, index);
          }
        }
        pixels[y * 8 + x] = static_cast<uint8_t>(index & 15);
      }
    }
    EncodePackTile8(pixels, after.data() + c * 32);
    if (!std::equal(after.begin() + c * 32, after.begin() + c * 32 + 32,
                    before.begin() + c * 32)) {
      changed.push_back(CharName(c));
    }
  }
  if (refused > 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%d pixels use an index above %d or outside %s's allowed indices "
        "(%s); first: %s",
        refused, kMaxKitIndex, asset_id,
        core::FormatAllowedIndexSummary(asset.allowed_index_mask, 4),
        first_refusal));
  }

  std::vector<std::string> named;
  for (int c : chars)
    named.push_back(CharName(c));
  formatter.AddField("asset", asset_id);
  formatter.AddField("page", page_path.string());
  formatter.AddField("png_layout", layout);
  formatter.AddField("chars", absl::StrJoin(named, ","));
  formatter.AddField("changed_chars", absl::StrJoin(changed, ","));
  formatter.AddField("changed_char_count", static_cast<int>(changed.size()));
  formatter.AddField("sha256_before", Sha(before));
  formatter.AddField("sha256_after", Sha(after));
  if (parser.HasFlag("dry-run")) {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }
  if (!changed.empty()) {
    const fs::path temp = page_path.string() + ".yaze-tmp";
    {
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      if (!out.write(reinterpret_cast<const char*>(after.data()),
                     static_cast<std::streamsize>(after.size()))) {
        return absl::InternalError("Cannot write " + temp.string());
      }
    }
    std::error_code ec;
    fs::rename(temp, page_path, ec);
    if (ec) {
      return absl::InternalError("Cannot replace " + page_path.string() + ": " +
                                 ec.message());
    }
  }
  ASSIGN_OR_RETURN(const auto readback,
                   util::ReadBinaryFile(page_path.string()));
  if (readback != after) {
    return absl::DataLossError("Kit page readback differs: " +
                               page_path.string());
  }
  formatter.AddField("written", !changed.empty());
  formatter.AddField("readback_verified", true);
  formatter.AddField(
      "next",
      "python3 Scripts/Generate/kit_hand_edits.py yaze-sync " + asset_id);
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
