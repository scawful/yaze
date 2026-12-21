#include "core/compiled_build_receipt.h"

#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)

#include <algorithm>
#include <exception>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "core/asar_wrapper.h"
#include "core/compiled_overworld_graphics.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "util/rom_hash.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr uint64_t kMaxReceiptBytes = 16 * 1024 * 1024;
constexpr uint64_t kMaxArtifactBytes = 1024ULL * 1024 * 1024;
constexpr uint64_t kMaxRomBytes = 64 * 1024 * 1024;

// Use absl::string_view in helpers passed to absl::StrCat: older system
// Abseil (e.g. Ubuntu 22.04) defines absl::string_view distinct from
// std::string_view, so absl::AlphaNum does not accept std::string_view.
absl::Status Refused(absl::string_view message) {
  return absl::FailedPreconditionError(
      absl::StrCat("Compiled build receipt refused: ", message));
}

std::string PathText(const fs::path& path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

absl::StatusOr<fs::path> Canonical(const std::string& text,
                                   absl::string_view what) {
  const auto path = fs::u8path(text);
  if (text.empty() || !path.is_absolute()) {
    return Refused(absl::StrCat(what, " requires an absolute path"));
  }
  std::error_code error;
  auto canonical = fs::weakly_canonical(path, error);
  if (error) {
    return Refused(absl::StrCat("cannot resolve ", what, ": ", text));
  }
  return canonical;
}

absl::StatusOr<std::string> ReadBounded(const fs::path& path, uint64_t limit,
                                        absl::string_view what) {
  std::error_code error;
  const bool regular = fs::is_regular_file(path, error);
  const auto size = regular && !error ? fs::file_size(path, error) : 0;
  if (!regular || error || size > limit) {
    return Refused(
        absl::StrCat(what, " is missing or too large: ", PathText(path)));
  }
  std::ifstream stream(path, std::ios::binary);
  std::string raw(static_cast<size_t>(size), '\0');
  stream.read(raw.data(), static_cast<std::streamsize>(raw.size()));
  char extra;
  if (stream.gcount() != static_cast<std::streamsize>(raw.size()) ||
      stream.get(extra) || stream.bad()) {
    return Refused(absl::StrCat(what, " changed while reading"));
  }
  return raw;
}

// A recorded artifact whose canonical path still holds its recorded bytes.
absl::StatusOr<fs::path> CheckArtifact(const Json& row, absl::string_view what,
                                       bool require_size) {
  const auto& text = row.at("path").get_ref<const std::string&>();
  ASSIGN_OR_RETURN(auto path, Canonical(text, what));
  if (fs::u8path(text) != path) {
    return Refused(absl::StrCat(what, " path is not canonical: ", text));
  }
  std::error_code error;
  const bool regular = fs::is_regular_file(path, error);
  const auto size = regular && !error ? fs::file_size(path, error) : 0;
  if (!regular || error || size > kMaxArtifactBytes) {
    return Refused(absl::StrCat(what, " is missing: ", text));
  }
  const auto& expected = row.at("sha256").get_ref<const std::string&>();
  if (expected.size() != 64) {
    return Refused(absl::StrCat(what, " has no SHA-256"));
  }
  if (row.contains("size")) {
    if (!row.at("size").is_number_unsigned() ||
        row.at("size").get<uint64_t>() != size) {
      return Refused(absl::StrCat(what, " byte count differs: ", text));
    }
  } else if (require_size) {
    return Refused(absl::StrCat(what, " byte count is absent"));
  }
  ASSIGN_OR_RETURN(const auto actual, ComputeSourceArtifactFileSha256(path));
  if (actual != expected) {
    return Refused(absl::StrCat(what, " changed since the build: ", text));
  }
  return path;
}

// The digest and byte count a receipt row records. Its path is only where the
// build wrote those bytes: a later copy or move holds the same artifact.
struct RecordedBytes {
  std::string path;
  std::string sha256;
  uint64_t size = 0;
};

absl::StatusOr<RecordedBytes> Recorded(const Json& row,
                                       absl::string_view what) {
  RecordedBytes recorded{row.at("path").get<std::string>(),
                         row.at("sha256").get<std::string>()};
  if (recorded.sha256.size() != 64) {
    return Refused(absl::StrCat(what, " has no SHA-256"));
  }
  if (!row.contains("size") || !row.at("size").is_number_unsigned()) {
    return Refused(absl::StrCat(what, " byte count is absent"));
  }
  recorded.size = row.at("size").get<uint64_t>();
  if (recorded.size > kMaxRomBytes) {
    return Refused(absl::StrCat(what, " byte count is too large"));
  }
  return recorded;
}

bool MatchesRecorded(std::string_view bytes, const RecordedBytes& recorded) {
  return bytes.size() == recorded.size &&
         ComputeSourceArtifactSha256(bytes) == recorded.sha256;
}

// `text` when it is a canonical absolute path to a regular file that holds
// exactly the recorded bytes; empty otherwise.
fs::path HolderOf(const std::string& text, const RecordedBytes& recorded) {
  const auto path = fs::u8path(text);
  std::error_code error;
  if (text.empty() || !path.is_absolute()) {
    return {};
  }
  auto canonical = fs::weakly_canonical(path, error);
  if (error || canonical != path || !fs::is_regular_file(canonical, error) ||
      error || fs::file_size(canonical, error) != recorded.size || error) {
    return {};
  }
  const auto actual = ComputeSourceArtifactFileSha256(canonical);
  if (!actual.ok() || *actual != recorded.sha256) {
    return {};
  }
  return canonical;
}

}  // namespace

bool IsSuccessfulBuildReceipt(const Json& build) {
  return build.at("schema_version") == 1 &&
         (build.at("state") == "completed" ||
          build.at("state") == "completed_with_gaps") &&
         build.at("finish").at("exit_code") == 0 &&
         build.at("finish").at("required_gaps") == Json::array();
}

namespace {
Json ParseReceipt(const std::string& bytes) {
  return Json::parse(bytes, [](int depth, Json::parse_event_t, Json&) {
    if (depth > 64)
      throw std::runtime_error("receipt nesting is too deep");
    return true;
  });
}

// Like ParseReceipt, and a repeated key in any object is an error: the last
// duplicate would otherwise silently win.
Json ParseUniqueKeys(const std::string& bytes) {
  std::vector<std::set<std::string>> seen;
  return Json::parse(
      bytes, [&seen](int depth, Json::parse_event_t event, Json& parsed) {
        if (depth > 64)
          throw std::runtime_error("manifest nesting is too deep");
        if (event == Json::parse_event_t::object_start) {
          seen.emplace_back();
        } else if (event == Json::parse_event_t::object_end) {
          seen.pop_back();
        } else if (event == Json::parse_event_t::key &&
                   !seen.back().insert(parsed.get<std::string>()).second) {
          throw std::runtime_error("duplicate key in manifest");
        }
        return true;
      });
}

// A split bundle can rebind the dialogue pair and the canonical cart table.
// Check each rebound file against the retained snapshot and compare the
// entire resulting document. Older builds rebound only the dialogue pair.
absl::Status VerifyRewrittenManifest(const fs::path& root, const fs::path& code,
                                     const fs::path& retained_path,
                                     const fs::path& published_path,
                                     const Json& recorded,
                                     std::vector<std::string>& inputs) {
  try {
    ASSIGN_OR_RETURN(const auto checked,
                     CheckArtifact(recorded, "the retained manifest",
                                   /*require_size=*/true));
    if (checked != retained_path) {
      return Refused("the retained manifest is not the compiler's");
    }
    ASSIGN_OR_RETURN(
        const auto retained_bytes,
        ReadBounded(retained_path, kMaxReceiptBytes, "the retained manifest"));
    ASSIGN_OR_RETURN(const auto expected_row,
                     Recorded(recorded, "the retained manifest"));
    if (!MatchesRecorded(retained_bytes, expected_row)) {
      return Refused("the retained manifest changed while reading");
    }
    ASSIGN_OR_RETURN(const auto published_bytes,
                     ReadBounded(published_path, kMaxReceiptBytes,
                                 "the published manifest"));
    auto expected = ParseUniqueKeys(retained_bytes);
    const auto published = ParseUniqueKeys(published_bytes);
    if (!expected.is_object() || !published.is_object()) {
      return Refused("the published manifest must be an object");
    }
    std::vector<std::string> touched;
    const auto bind = [&](Json& source, const char* key) -> absl::Status {
      if (!source.contains(key) || !source.at(key).is_string()) {
        return Refused(
            absl::StrCat("the published manifest source lacks ", key));
      }
      const auto configured = fs::u8path(source.at(key).get<std::string>());
      fs::path relative;
      auto part = configured.begin();
      if (configured.is_absolute() || configured.has_root_name() ||
          part == configured.end() || *part != "source-native") {
        return Refused("a source path is not under source-native");
      }
      for (++part; part != configured.end(); ++part) {
        if (part->empty() || *part == "." || *part == "..") {
          return Refused("a source path escapes its folder");
        }
        relative /= *part;
      }
      if (relative.empty()) {
        return Refused("a source path names no file");
      }
      const auto old_file = root / relative;
      const auto new_file = code / relative;
      std::error_code size_error;
      const auto size = fs::file_size(old_file, size_error);
      const auto digest =
          size_error
              ? absl::StatusOr<std::string>(absl::InternalError("unreadable"))
              : ComputeSourceArtifactFileSha256(old_file);
      if (size_error || !digest.ok()) {
        return Refused(absl::StrCat("the snapshot source is missing: ",
                                    PathText(relative)));
      }
      const RecordedBytes bytes{PathText(old_file), *digest, size};
      if (HolderOf(PathText(old_file), bytes).empty() ||
          HolderOf(PathText(new_file), bytes).empty()) {
        return Refused(absl::StrCat(
            "the project source differs from the build: ", PathText(relative)));
      }
      touched.push_back(PathText(old_file));
      touched.push_back(PathText(new_file));
      source[key] = PathText(fs::path(code.filename()) / relative);
      return absl::OkStatus();
    };
    if (expected.contains("messages") &&
        expected.at("messages").contains("source")) {
      auto& dialogue = expected.at("messages").at("source");
      RETURN_IF_ERROR(bind(dialogue, "canonical_bundle_path"));
      RETURN_IF_ERROR(bind(dialogue, "generated_asm_include_path"));
    }
    if (expected.contains("minecart_tracks") &&
        published.contains("minecart_tracks") &&
        expected.at("minecart_tracks").dump() !=
            published.at("minecart_tracks").dump()) {
      auto& tracks = expected.at("minecart_tracks");
      if (!tracks.is_object() || tracks.size() != 1 ||
          !tracks.contains("source")) {
        return Refused("unexpected published manifest minecart layout");
      }
      auto& table = tracks.at("source");
      if (!table.is_object() || table.size() != 3 ||
          table.value("format", "") != "yaze-minecart-track-table" ||
          !table.contains("version") ||
          !table.at("version").is_number_integer() ||
          table.at("version") != 1 ||
          table.value("path", "") !=
              "source-native/Sprites/Objects/data/minecart_tracks.asm") {
        return Refused("unexpected published manifest minecart table");
      }
      RETURN_IF_ERROR(bind(table, "path"));
    }
    if (touched.empty()) {
      return Refused("the published manifest has no verified source rewrite");
    }
    // dump() orders keys and keeps integer/float spelling distinct, so any
    // other field (graphics layout included) that moved fails here.
    if (expected.dump() != published.dump()) {
      return Refused(
          "the published manifest differs beyond verified source paths");
    }
    inputs.insert(inputs.end(), touched.begin(), touched.end());
    return absl::OkStatus();
  } catch (const std::exception& error) {
    return Refused(absl::StrCat("malformed manifest: ", error.what()));
  }
}

// Dev Build runs in a private snapshot and publishes its receipt verbatim.
// A matching path pattern or ROM hash alone cannot bind it to this project.
// Require the bundle's published receipt, its retained compiler counterpart,
// and the exact native Save that both identifies and hashes the authoring pair.
absl::Status VerifyPublishedSnapshot(const project::YazeProject& project,
                                     const fs::path& root,
                                     const fs::path& receipt,
                                     const std::string& raw, const Json& build,
                                     CompiledBuildIdentity& identity) {
  ASSIGN_OR_RETURN(const auto descriptor,
                   Canonical(project.filepath, "the project"));
  const auto bundle = descriptor.parent_path();
  const auto stage = root.parent_path();
  ASSIGN_OR_RETURN(const auto target,
                   Canonical(project.GetAbsolutePath(project.build_target),
                             "the project build target"));
  auto published = target;
  published.replace_extension(".build.json");
  if (bundle.extension() != ".yazeproj" ||
      stage.parent_path() != bundle / ".workspace" / "dev-builds" ||
      stage.filename().string().find("compiler-") != 0 ||
      root.filename() != "source-native" ||
      target.parent_path() != bundle / "source-native" / "Roms" ||
      receipt != published) {
    return Refused("the receipt was built from another code folder");
  }
  const auto saved = fs::u8path(PathText(descriptor) + ".native-save.json");
  const auto saved_copy = stage / saved.filename();
  const auto compiler_receipt = root / "Roms" / receipt.filename();
  const auto marker = stage / ".published";
  const auto compiler_output = root / "Roms" / target.filename();
  const auto staged_rom = stage / "rom";
  for (const auto& path : {marker, saved, saved_copy, compiler_receipt,
                           compiler_output, staged_rom, target}) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || fs::canonical(path, ec) != path ||
        ec) {
      return Refused(absl::StrCat("missing or redirected Dev Build input: ",
                                  PathText(path)));
    }
    identity.publication_inputs.push_back(PathText(path));
  }
  ASSIGN_OR_RETURN(
      const auto issued,
      ReadBounded(compiler_receipt, kMaxReceiptBytes, "the compiler receipt"));
  if (issued != raw) {
    return Refused("the published and retained Build receipts differ");
  }
  ASSIGN_OR_RETURN(
      const auto original,
      ReadBounded(saved, kMaxReceiptBytes, "the project Save receipt"));
  ASSIGN_OR_RETURN(const auto copy, ReadBounded(saved_copy, kMaxReceiptBytes,
                                                "the compiler Save receipt"));
  if (original != copy) {
    return Refused("the project Save differs from the compiler Save");
  }
  const auto save = ParseReceipt(original);
  if (save.at("kind") != "yaze.native_save.v1" ||
      save.at("bindings_complete") != true ||
      save.at("receipt_path") != PathText(saved) ||
      !save.at("artifacts").is_array()) {
    return Refused("the compiler Save does not identify this project");
  }
  ASSIGN_OR_RETURN(const auto base,
                   Canonical(project.GetAbsolutePath(project.rom_filename),
                             "the project ROM"));
  bool has_project = false, has_rom = false;
  for (const auto& row : save.at("artifacts")) {
    const auto& role = row.at("role");
    if (role != "project" && role != "rom")
      continue;
    const bool is_project = role == "project";
    bool& seen = is_project ? has_project : has_rom;
    const auto& path = is_project ? descriptor : base;
    if (seen || row.at("path") != PathText(path) ||
        !row.at("bytes").is_number_unsigned() ||
        HolderOf(PathText(path),
                 {PathText(path), row.at("sha256").get<std::string>(),
                  row.at("bytes").get<uint64_t>()})
            .empty()) {
      return Refused("the project or ROM differs from the compiler Save");
    }
    seen = true;
  }
  if (!has_project || !has_rom) {
    return Refused("the compiler Save lacks a project or ROM binding");
  }
  const auto& artifacts = build.at("artifacts");
  ASSIGN_OR_RETURN(const auto recorded_base,
                   CheckArtifact(build.at("base_rom"), "the staged ROM", true));
  ASSIGN_OR_RETURN(
      const auto recorded_output,
      CheckArtifact(artifacts.at("output_rom"), "the compiler output", true));
  if (recorded_base != staged_rom || recorded_output != compiler_output) {
    return Refused(
        "the Build artifacts do not belong to the compiler snapshot");
  }
  // The graphics layout is loaded from the published manifest. Verifying
  // only the retained copy would miss edits to that layout after Build.
  if (!project.hack_manifest_file.empty()) {
    auto manifest = compiler_output;
    manifest.replace_extension(".manifest.json");
    const auto& recorded = artifacts.at("manifest");
    ASSIGN_OR_RETURN(
        const auto active,
        Canonical(project.GetAbsolutePath(project.hack_manifest_file),
                  "the project manifest"));
    if (recorded.at("path") != PathText(manifest) ||
        active != target.parent_path() / "hack_manifest.json") {
      return Refused("the manifest is outside the published Build");
    }
    auto published_row = recorded;
    published_row["path"] = PathText(active);
    // Exact bytes are the fast path. Check split source bindings otherwise.
    const auto exact =
        CheckArtifact(published_row, "the published manifest", true);
    if (!exact.ok()) {
      ASSIGN_OR_RETURN(const auto code,
                       Canonical(project.GetAbsolutePath(project.code_folder),
                                 "the project code folder"));
      const auto rewritten = VerifyRewrittenManifest(
          root, code, manifest, active, recorded, identity.publication_inputs);
      if (!rewritten.ok()) {
        return absl::FailedPreconditionError(absl::StrCat(
            exact.status().message(),
            " (publication rewrite check: ", rewritten.message(), ")"));
      }
    }
    identity.publication_inputs.push_back(PathText(active));
  }
  identity.native_save_sha256 = ComputeSourceArtifactSha256(original);
  return absl::OkStatus();
}

absl::StatusOr<CompiledBuildIdentity> VerifyReceipt(
    const fs::path& receipt_path, const project::YazeProject* project,
    const uint8_t* loaded_rom, size_t loaded_size,
    BuildReceiptRoot policy = BuildReceiptRoot::kProjectCode) {
  try {
    CompiledBuildIdentity identity;
    ASSIGN_OR_RETURN(const auto receipt,
                     Canonical(PathText(receipt_path), "the receipt"));
    ASSIGN_OR_RETURN(const auto raw,
                     ReadBounded(receipt, kMaxReceiptBytes, "the receipt"));
    const auto build = ParseReceipt(raw);
    if (!build.is_object()) {
      return Refused("the receipt must be a JSON object");
    }
    if (!IsSuccessfulBuildReceipt(build)) {
      return Refused("the build is incomplete or failed");
    }

    ASSIGN_OR_RETURN(const auto root,
                     Canonical(build.at("root").get_ref<const std::string&>(),
                               "the receipt root"));
    const auto& artifacts = build.at("artifacts");
    fs::path base;
    fs::path output;  // Empty when only the loaded ROM holds the output.
    if (project) {
      ASSIGN_OR_RETURN(const auto code_folder,
                       Canonical(project->GetAbsolutePath(project->code_folder),
                                 "the project code folder"));
      if (root != code_folder) {
        if (policy != BuildReceiptRoot::kProjectOrPublishedSnapshot) {
          return Refused("the receipt was built from another code folder");
        }
        RETURN_IF_ERROR(VerifyPublishedSnapshot(*project, root, receipt, raw,
                                                build, identity));
      }
      // Bind ROMs by content. A build may stage a copy of the project ROM and
      // publish its cartridge somewhere else; paths only say where the bytes
      // were when the receipt was written.
      ASSIGN_OR_RETURN(const auto recorded_base,
                       Recorded(build.at("base_rom"), "the base ROM"));
      ASSIGN_OR_RETURN(
          base, Canonical(project->GetAbsolutePath(project->rom_filename),
                          "the project ROM"));
      ASSIGN_OR_RETURN(const auto base_bytes,
                       ReadBounded(base, kMaxRomBytes, "the project ROM"));
      if (!MatchesRecorded(base_bytes, recorded_base)) {
        if (fs::u8path(recorded_base.path).lexically_normal() == base) {
          return Refused(absl::StrCat("the base ROM changed since the build: ",
                                      recorded_base.path));
        }
        return Refused(
            "the receipt's base ROM is not the project ROM (SHA-256 or byte "
            "count differs)");
      }
      if (!project->rom_metadata.expected_hash.empty()) {
        const auto* data = reinterpret_cast<const uint8_t*>(base_bytes.data());
        if (util::ComputeRomIdentityHashes(data, base_bytes.size())
                .Match(project->rom_metadata.expected_hash) ==
            util::RomHashMatch::kMismatch) {
          return Refused(
              "the project ROM does not match the project's expected ROM "
              "identity");
        }
      }

      ASSIGN_OR_RETURN(const auto recorded_output,
                       Recorded(artifacts.at("output_rom"), "the output ROM"));
      if (recorded_output.sha256 == recorded_base.sha256) {
        return Refused("the output ROM aliases the base ROM");
      }
      if (loaded_rom != nullptr &&
          !MatchesRecorded(
              std::string_view(reinterpret_cast<const char*>(loaded_rom),
                               loaded_size),
              recorded_output)) {
        return Refused("the loaded ROM is not the receipt's output");
      }
      // The build target holds the latest Build. When it exists with other
      // bytes this receipt was superseded, wherever copies of its cart remain.
      ASSIGN_OR_RETURN(
          const auto target,
          Canonical(project->GetAbsolutePath(project->build_target),
                    "the project build target"));
      std::error_code target_error;
      if (fs::exists(target, target_error) || target_error) {
        if (HolderOf(PathText(target), recorded_output).empty()) {
          return Refused(absl::StrCat(
              "the output ROM changed since the build (superseded by a later "
              "Build at the project build target): ",
              PathText(target)));
        }
        output = target;
      } else {
        output = HolderOf(recorded_output.path, recorded_output);
      }
      if (output.empty() && loaded_rom == nullptr) {
        return Refused(absl::StrCat(
            "the output ROM changed since the build or was moved, and the "
            "project build target does not exist: ",
            recorded_output.path));
      }
    } else {
      ASSIGN_OR_RETURN(
          base, CheckArtifact(build.at("base_rom"), "the base ROM", true));
      ASSIGN_OR_RETURN(output, CheckArtifact(artifacts.at("output_rom"),
                                             "the output ROM", true));
    }
    std::error_code alias_error;
    if (!output.empty() &&
        (output == base || fs::equivalent(output, base, alias_error))) {
      return Refused("the output ROM aliases the base ROM");
    }
    if (artifacts.contains("manifest")) {
      ASSIGN_OR_RETURN(const auto manifest,
                       CheckArtifact(artifacts.at("manifest"),
                                     "the output manifest", false));
      identity.manifest_path = PathText(manifest);
      identity.manifest_sha256 =
          artifacts.at("manifest").at("sha256").get<std::string>();
    }

    if (policy == BuildReceiptRoot::kProjectOrPublishedSnapshot &&
        artifacts.contains("symbols")) {
      identity.publication_inputs.push_back(
          artifacts.at("symbols").at("path").get<std::string>());
      if (!output.empty()) {
        auto companion = output;
        identity.publication_inputs.push_back(
            PathText(companion.replace_extension(".sym")));
      }
    }
    identity.receipt_path = PathText(receipt);
    identity.receipt_sha256 = ComputeSourceArtifactSha256(raw);
    identity.state = build.at("state").get<std::string>();
    identity.base_rom_path = PathText(base);
    identity.base_rom_sha256 =
        build.at("base_rom").at("sha256").get<std::string>();
    identity.output_rom_path = PathText(output);
    identity.output_rom_sha256 =
        artifacts.at("output_rom").at("sha256").get<std::string>();
    identity.output_rom_size =
        artifacts.at("output_rom").at("size").get<uint64_t>();
    return identity;
  } catch (const std::exception& error) {
    return Refused(absl::StrCat("malformed receipt: ", error.what()));
  }
}

}  // namespace

absl::StatusOr<CompiledPlacementSymbols> ReadCompiledPlacementSymbols(
    const CompiledBuildIdentity& build) {
  ASSIGN_OR_RETURN(const auto raw,
                   ReadBounded(fs::u8path(build.receipt_path), kMaxReceiptBytes,
                               "the receipt"));
  if (ComputeSourceArtifactSha256(raw) != build.receipt_sha256)
    return Refused("receipt changed before resolving authored placements");
  try {
    const auto document = ParseReceipt(raw);
    const auto& record = document.at("artifacts").at("symbols");
    ASSIGN_OR_RETURN(const auto path,
                     CheckArtifact(record, "the Build symbols", true));
    AsarWrapper symbols;
    RETURN_IF_ERROR(symbols.LoadSymbolsFromFile(PathText(path)));
    ASSIGN_OR_RETURN(const auto actual, ComputeSourceArtifactFileSha256(path));
    if (actual != record.at("sha256").get<std::string>())
      return Refused("Build symbols changed while reading placement addresses");
    const auto rooms = symbols.FindSymbol("Oracle_ExpandedObjPlacement_Rooms");
    const auto find = symbols.FindSymbol("Oracle_ExpandedObjPlacement_Find");
    const auto draw =
        symbols.FindSymbol("Oracle_ExpandedObjPlacement_DrawThirdList");
    if (!rooms || !find || !draw)
      return Refused("missing Oracle authored placement symbols");
    return CompiledPlacementSymbols{rooms->address, find->address, draw->address,
                                    PathText(path), actual};
  } catch (const std::exception& error) {
    return Refused(absl::StrCat("placement symbols unavailable: ", error.what()));
  }
}

absl::StatusOr<ResidentGraphicsTables> ReadResidentGraphicsTables(
    const CompiledBuildIdentity& build) {
  ASSIGN_OR_RETURN(const auto raw,
                   ReadBounded(fs::u8path(build.receipt_path), kMaxReceiptBytes,
                               "the receipt"));
  if (ComputeSourceArtifactSha256(raw) != build.receipt_sha256) {
    return Refused("the receipt changed before reading resident graphics");
  }
  ResidentGraphicsTables tables;
  try {
    const auto document = ParseReceipt(raw);
    const auto& artifacts = document.at("artifacts");
    if (!artifacts.contains("symbols"))
      return tables;
    const auto& record = artifacts.at("symbols");
    ASSIGN_OR_RETURN(const auto path,
                     CheckArtifact(record, "the Build symbols", true));
    AsarWrapper symbols;
    RETURN_IF_ERROR(symbols.LoadSymbolsFromFile(PathText(path)));
    tables.symbols_sha256 = record.at("sha256").get<std::string>();
    ASSIGN_OR_RETURN(const auto actual, ComputeSourceArtifactFileSha256(path));
    if (actual != tables.symbols_sha256) {
      return Refused("the Build symbols changed while reading");
    }
    auto address = [&](const char* name) -> uint32_t {
      const auto symbol = symbols.FindSymbol(name);
      return symbol ? symbol->address : 0;
    };
    tables.pages = address("LyraResidentPageDirectory");
    if (!tables.pages)
      return tables;
    tables.animations = address("LyraResidentAnimationDirectory");
    tables.overlays = address("LyraResidentOverlayDirectory");
    tables.palettes = address("SpecialOverworldPaletteDirectory");
    tables.transfers = address("SharedGraphicsParentProfiles");
    if (!tables.animations || !tables.palettes || !tables.transfers ||
        address("LyraResidentPageDirectory_End") != tables.pages + 64 * 8 ||
        address("LyraResidentAnimationDirectory_End") !=
            tables.animations + 64 * 11 ||
        address("SpecialOverworldPaletteDirectory_End") !=
            tables.palettes + 64 * 3 ||
        (tables.overlays && address("LyraResidentOverlayDirectory_End") !=
                                tables.overlays + 64 * 16)) {
      return Refused("unsupported resident graphics directories");
    }
    return tables;
  } catch (const std::exception& error) {
    return Refused(
        absl::StrCat("malformed resident graphics metadata: ", error.what()));
  }
}

absl::StatusOr<CompiledBuildIdentity> VerifyProjectBuildReceipt(
    const project::YazeProject& project, const fs::path& receipt_path,
    const uint8_t* loaded_rom, size_t loaded_size, BuildReceiptRoot policy) {
  if (project.filepath.empty() || project.rom_filename.empty() ||
      project.code_folder.empty() || project.build_target.empty()) {
    return Refused(
        "the project must declare its ROM, code folder and build target");
  }
  return VerifyReceipt(receipt_path, &project, loaded_rom, loaded_size, policy);
}

absl::Status HackManifest::RefreshPublishedCartBinding(
    project::YazeProject& active, project::YazeProject& session,
    const std::string& completed_sha, bool has_cart_draft) {
  auto& a = active.hack_manifest.minecart_track_layout_.source;
  auto& b = session.hack_manifest.minecart_track_layout_.source;
  constexpr char kOld[] =
      "source-native/Sprites/Objects/data/minecart_tracks.asm";
  constexpr char kNew[] =
      "compiler-source/Sprites/Objects/data/minecart_tracks.asm";
  if (!a || a->path != kOld || active.code_folder != "compiler-source" ||
      active.hack_manifest_file != "source-native/Roms/hack_manifest.json")
    return absl::OkStatus();
  if (has_cart_draft || a != b || active.filepath != session.filepath ||
      active.code_folder != session.code_folder ||
      active.hack_manifest_file != session.hack_manifest_file ||
      active.rom_filename != session.rom_filename ||
      active.build_target != session.build_target ||
      !active.hack_manifest.loaded() || !session.hack_manifest.loaded())
    return Refused("cart draft or project context changed during Build");

  // Never move a working source or follow an alias. Only recover the known
  // missing path after the publisher has actually changed the manifest.
  std::error_code ec;
  const auto old =
      fs::symlink_status(fs::u8path(active.GetAbsolutePath(kOld)), ec);
  if (old.type() != fs::file_type::not_found) {
    if (ec)
      return Refused("cannot check the previous cart source");
    return absl::OkStatus();
  }
  HackManifest published;
  ASSIGN_OR_RETURN(
      const auto manifest_bytes,
      ReadBounded(fs::u8path(active.GetAbsolutePath(active.hack_manifest_file)),
                  kMaxReceiptBytes, "the published manifest"));
  RETURN_IF_ERROR(published.LoadFromString(manifest_bytes));
  const auto& next = published.minecart_track_layout().source;
  if (next == a)
    return absl::OkStatus();
  if (!next || next->path != kNew || a->format != next->format ||
      a->version != next->version)
    return Refused("unexpected cart source after Build");

  auto receipt = fs::u8path(active.GetAbsolutePath(active.build_target));
  receipt.replace_extension(".build.json");
  ASSIGN_OR_RETURN(
      const auto identity,
      VerifyProjectBuildReceipt(active, receipt, nullptr, 0,
                                BuildReceiptRoot::kProjectOrPublishedSnapshot));
  if (identity.native_save_sha256.empty() ||
      identity.output_rom_sha256 != completed_sha)
    return Refused("cart source does not belong to the completed Build");
  ASSIGN_OR_RETURN(const auto descriptor,
                   Canonical(active.filepath, "the project"));
  const auto& inputs = identity.publication_inputs;
  const auto table = descriptor.parent_path() / kNew;
  const auto snapshot =
      fs::u8path(identity.manifest_path).parent_path().parent_path() /
      "Sprites/Objects/data/minecart_tracks.asm";
  for (const auto& file : {table, snapshot}) {
    if (std::find(inputs.begin(), inputs.end(), PathText(file)) == inputs.end())
      return Refused("cart table was not verified by this Build");
  }
  a = next;
  b = next;
  return absl::OkStatus();
}

absl::StatusOr<CompiledBuildIdentity> VerifyCatalogBuildReceipt(
    const fs::path& receipt_path, const uint8_t* base, size_t size,
    const fs::path& manifest_path) {
  ASSIGN_OR_RETURN(auto build,
                   VerifyReceipt(receipt_path, nullptr, nullptr, 0));
  ASSIGN_OR_RETURN(auto manifest,
                   Canonical(PathText(manifest_path), "the selected manifest"));
  if (build.manifest_path.empty() ||
      manifest != fs::u8path(build.manifest_path)) {
    return Refused(
        "the selected manifest is not the build's recorded manifest");
  }
  if (!base || ComputeSourceArtifactSha256(std::string_view(
                   reinterpret_cast<const char*>(base), size)) !=
                   build.base_rom_sha256) {
    return Refused("the authoring bytes do not match the receipt's base ROM");
  }
  return build;
}

absl::Status CheckCompiledBuildBytes(const CompiledBuildIdentity& build,
                                     const uint8_t* data, size_t size) {
  if (data == nullptr || size != build.output_rom_size ||
      ComputeSourceArtifactSha256(
          std::string_view(reinterpret_cast<const char*>(data), size)) !=
          build.output_rom_sha256) {
    return Refused("the loaded ROM is not the receipt's output");
  }
  return absl::OkStatus();
}

}  // namespace yaze::core

#else

#include "core/compiled_overworld_graphics.h"
#include "core/hack_manifest.h"
namespace yaze::core {

absl::StatusOr<CompiledPlacementSymbols> ReadCompiledPlacementSymbols(
    const CompiledBuildIdentity&) {
  return absl::UnimplementedError("Placement symbols require JSON support");
}

absl::StatusOr<ResidentGraphicsTables> ReadResidentGraphicsTables(
    const CompiledBuildIdentity&) {
  return absl::UnimplementedError(
      "Compiled build receipts require desktop JSON support");
}

bool IsSuccessfulBuildReceipt(const nlohmann::json&) {
  return false;
}

absl::Status HackManifest::RefreshPublishedCartBinding(project::YazeProject&,
                                                       project::YazeProject&,
                                                       const std::string&,
                                                       bool) {
  return absl::UnimplementedError(
      "Compiled build receipts require desktop JSON support");
}

absl::StatusOr<CompiledBuildIdentity> VerifyProjectBuildReceipt(
    const project::YazeProject&, const std::filesystem::path&, const uint8_t*,
    size_t, BuildReceiptRoot) {
  return absl::UnimplementedError(
      "Compiled build receipts require desktop JSON support");
}

absl::StatusOr<CompiledBuildIdentity> VerifyCatalogBuildReceipt(
    const std::filesystem::path&, const uint8_t*, size_t,
    const std::filesystem::path&) {
  return absl::UnimplementedError(
      "Compiled build receipts require desktop JSON support");
}

absl::Status CheckCompiledBuildBytes(const CompiledBuildIdentity&,
                                     const uint8_t*, size_t) {
  return absl::UnimplementedError(
      "Compiled build receipts require desktop JSON support");
}

}  // namespace yaze::core

#endif
