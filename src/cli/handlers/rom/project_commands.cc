#include "cli/handlers/rom/project_commands.h"

#include <cctype>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "core/asar_wrapper.h"
#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/project_native_import.h"
#include "core/project_workspace.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/bps.h"
#include "util/file_util.h"
#include "util/macro.h"
#include "util/rom_hash.h"

ABSL_DECLARE_FLAG(std::string, rom);

namespace yaze {
namespace cli {
namespace handlers {

resources::CommandHandler::Descriptor
ProjectAdoptNativeOverworldCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Import Native Special Overworld";
  descriptor.summary =
      "Validate a complete initial-import image against its saved project, "
      "terrain and staged engine. Dry-run by default; --write publishes the "
      "ROM, descriptor and bundle hash together. Reopen and Save in yaze "
      "before Build. Does not compile, merge source or qualify gameplay.";
  descriptor.entries = {
      {"--project", "Saved .yaze descriptor or .yazeproj bundle", ""},
      {"--candidate", "Complete native ROM prepared by the importer", ""},
      {"--import-receipt", "Hash-bound initial-import receipt", ""},
      {"--expect-project-sha256", "Exact saved descriptor SHA256", ""},
      {"--write", "Publish after validation (default: dry run)", ""},
      {"--code-folder",
       "Separately staged engine source; never copied or merged", ""},
      {"--build-command", "Build command for the staged source adapter", ""},
      {"--build-target", "Compiled ROM output for the staged source", ""},
      {"--asm-entry", "Assembly entry point in the staged source", ""},
      {"--hack-manifest",
       "Staged manifest with matching development ROM/output", ""},
  };
  return descriptor;
}

absl::Status ProjectAdoptNativeOverworldCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs(
      {"project", "candidate", "import-receipt", "expect-project-sha256"});
}

absl::Status ProjectAdoptNativeOverworldCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
  project::NativeOverworldImportBuildSettings build;
  build.code_folder = parser.GetString("code-folder").value_or("");
  build.build_script = parser.GetString("build-command").value_or("");
  build.build_target = parser.GetString("build-target").value_or("");
  build.asm_entry_point = parser.GetString("asm-entry").value_or("");
  build.hack_manifest_file = parser.GetString("hack-manifest").value_or("");
  ASSIGN_OR_RETURN(auto plan,
                   project::PrepareNativeOverworldProjectImport(
                       project, *parser.GetString("candidate"),
                       *parser.GetString("import-receipt"),
                       *parser.GetString("expect-project-sha256"), build));
  const bool publish = parser.HasFlag("write");
  if (publish) {
    RETURN_IF_ERROR(plan.Publish().status());
  }
  formatter.AddField("status", publish ? "adopted" : "ready");
  formatter.AddField("dry_run", !publish);
  formatter.AddField("project", project.filepath);
  formatter.AddField("rom", project.rom_filename);
  formatter.AddField("image_sha256", plan.image_sha256);
  formatter.AddField("requires_editor_save", true);
  formatter.AddField("runtime_qualified", false);
  return absl::OkStatus();
}

namespace {

namespace fs = std::filesystem;

std::optional<std::string> ResolveAdoptRomArg(
    const resources::ArgumentParser& parser) {
  if (auto rom_arg = parser.GetString("rom");
      rom_arg.has_value() && !rom_arg->empty()) {
    return *rom_arg;
  }
  const std::string global_rom = absl::GetFlag(FLAGS_rom);
  if (!global_rom.empty()) {
    return global_rom;
  }
  return std::nullopt;
}

std::string NormalizeHexDigest(absl::string_view value) {
  std::string out(absl::StripAsciiWhitespace(value));
  if (absl::StartsWithIgnoreCase(out, "0x")) {
    out.erase(0, 2);
  }
  absl::AsciiStrToLower(&out);
  return out;
}

bool IsAllHexDigits(absl::string_view value) {
  for (char ch : value) {
    if (!std::isxdigit(static_cast<unsigned char>(ch))) {
      return false;
    }
  }
  return true;
}

bool IsExactHexDigest(absl::string_view value, size_t expected_len) {
  return value.size() == expected_len && IsAllHexDigits(value);
}

absl::StatusOr<std::optional<std::string>> ParseOldSha256Arg(
    const resources::ArgumentParser& parser) {
  const auto raw_arg = parser.GetString("old-sha256");
  if (!raw_arg.has_value()) {
    if (parser.HasFlag("old-sha256")) {
      return absl::InvalidArgumentError(
          "Missing value for --old-sha256 (expected 64 hex chars)");
    }
    return std::optional<std::string>(std::nullopt);
  }
  std::string normalized(absl::StripAsciiWhitespace(*raw_arg));
  absl::AsciiStrToLower(&normalized);
  if (!IsExactHexDigest(normalized, 64)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --old-sha256 value (expected 64 hex chars): %s", *raw_arg));
  }
  return std::optional<std::string>(normalized);
}

absl::StatusOr<std::string> ReadFileBytes(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open file: %s", path.string()));
  }
  std::ostringstream buffer;
  buffer << input.rdbuf();
  if (input.bad()) {
    return absl::DataLossError(
        absl::StrFormat("Failed reading file: %s", path.string()));
  }
  return buffer.str();
}

struct ProjectTargetInfo {
  bool is_bundle = false;
  fs::path bundle_root;
  fs::path descriptor_path;
};

// Validate the target project on disk BEFORE calling YazeProject::Open so
// --dry-run (or an incomplete bundle) never auto-creates a missing project.yaze.
absl::StatusOr<ProjectTargetInfo> ValidateProjectTargetBeforeOpen(
    const std::string& project_arg) {
  std::error_code ec;
  const fs::path input_path(project_arg);
  if (!fs::exists(input_path, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("Project path does not exist: %s", project_arg));
  }

  ProjectTargetInfo info;
  const std::string bundle_root_str =
      project::YazeProject::ResolveBundleRoot(project_arg);
  if (!bundle_root_str.empty()) {
    fs::path abs_input = fs::absolute(input_path, ec);
    if (ec) {
      abs_input = input_path;
      ec.clear();
    }
    abs_input = abs_input.lexically_normal();

    fs::path abs_bundle = fs::absolute(fs::path(bundle_root_str), ec);
    if (ec) {
      abs_bundle = fs::path(bundle_root_str);
      ec.clear();
    }
    abs_bundle = abs_bundle.lexically_normal();

    const fs::path canonical_bundle_project =
        (abs_bundle / "project.yaze").lexically_normal();
    std::error_code file_ec;
    const bool is_distinct_yaze_descriptor =
        absl::AsciiStrToLower(abs_input.extension().string()) == ".yaze" &&
        abs_input != canonical_bundle_project &&
        fs::is_regular_file(abs_input, file_ec) && !file_ec;
    if (is_distinct_yaze_descriptor) {
      info.is_bundle = false;
      info.descriptor_path = abs_input;
      return info;
    }

    if (!fs::is_regular_file(canonical_bundle_project, file_ec) || file_ec) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Project bundle is missing project.yaze: %s",
                          canonical_bundle_project.string()));
    }
    info.is_bundle = true;
    info.bundle_root = abs_bundle;
    info.descriptor_path = canonical_bundle_project;
    return info;
  }

  if (!fs::is_regular_file(input_path, ec) || ec) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Project path must be a .yaze descriptor or .yazeproj bundle: %s",
        project_arg));
  }
  fs::path abs_input = fs::absolute(input_path, ec);
  info.is_bundle = false;
  info.descriptor_path = (ec ? input_path : abs_input).lexically_normal();
  return info;
}

absl::Status CheckEditorLockFree(const project::YazeProject& project) {
  if (project.rom_metadata.editor_lock_file.empty()) {
    return absl::OkStatus();
  }
  const fs::path lock_path(
      project.GetAbsolutePath(project.rom_metadata.editor_lock_file));
  const core::EditorLockStatus lock_status =
      core::InspectEditorLockFile(lock_path);
  if (!lock_status.exists) {
    return absl::OkStatus();
  }
  if (!lock_status.parse_ok) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Refusing to adopt ROM: unreadable project editor lock %s (%s)",
        lock_status.lock_path, lock_status.error));
  }
  if (lock_status.is_live) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Refusing to adopt ROM while editor holds project lock (%s): %s",
        lock_status.lock_path, lock_status.description));
  }
  return absl::OkStatus();
}

struct BundleManifestPlan {
  bool exists = false;
  fs::path manifest_path;
  std::string raw_before;
  size_t raw_before_size = 0;
  std::string raw_before_sha256;
  std::string old_manifest_sha1;
  bool has_rom_checksum_key = false;
  bool has_rom_sha1_key = false;
  bool has_nonempty_rom_checksum = false;
  bool has_nonempty_rom_sha1 = false;
  bool has_any_hash = false;
  bool needs_update = false;
  bool use_surgical_checksum_splice = false;
  nlohmann::json parsed;
};

absl::StatusOr<BundleManifestPlan> InspectBundleManifest(
    const fs::path& bundle_root, const std::string& new_file_sha1) {
  BundleManifestPlan plan;
  plan.manifest_path = bundle_root / "manifest.json";
  std::error_code ec;
  if (!fs::exists(plan.manifest_path, ec) || ec) {
    return plan;
  }
  plan.exists = true;
  ASSIGN_OR_RETURN(plan.raw_before, ReadFileBytes(plan.manifest_path));
  plan.raw_before_size = plan.raw_before.size();
  plan.raw_before_sha256 = core::ComputeSourceArtifactSha256(plan.raw_before);
  plan.parsed = nlohmann::json::parse(plan.raw_before, nullptr,
                                      /*allow_exceptions=*/false);
  if (plan.parsed.is_discarded() || !plan.parsed.is_object()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Bundle manifest.json is malformed or not a JSON object: %s",
        plan.manifest_path.string()));
  }

  std::string raw_checksum;
  std::string norm_checksum;
  if (plan.parsed.contains("romChecksum")) {
    plan.has_rom_checksum_key = true;
    if (!plan.parsed.at("romChecksum").is_string()) {
      return absl::FailedPreconditionError(
          "manifest.json romChecksum must be a string");
    }
    raw_checksum = plan.parsed.at("romChecksum").get<std::string>();
    norm_checksum = NormalizeHexDigest(raw_checksum);
    plan.has_nonempty_rom_checksum = !norm_checksum.empty();
  }

  std::string norm_sha1;
  if (plan.parsed.contains("rom_sha1")) {
    plan.has_rom_sha1_key = true;
    if (!plan.parsed.at("rom_sha1").is_string()) {
      return absl::FailedPreconditionError(
          "manifest.json rom_sha1 must be a string");
    }
    norm_sha1 =
        NormalizeHexDigest(plan.parsed.at("rom_sha1").get<std::string>());
    plan.has_nonempty_rom_sha1 = !norm_sha1.empty();
  }

  plan.has_any_hash =
      plan.has_nonempty_rom_checksum || plan.has_nonempty_rom_sha1;
  if (plan.has_nonempty_rom_checksum) {
    plan.old_manifest_sha1 = norm_checksum;
  } else if (plan.has_nonempty_rom_sha1) {
    plan.old_manifest_sha1 = norm_sha1;
  }

  if (plan.has_nonempty_rom_checksum && norm_checksum != new_file_sha1) {
    plan.needs_update = true;
  }
  if (plan.has_nonempty_rom_sha1 && norm_sha1 != new_file_sha1) {
    plan.needs_update = true;
  }
  if (plan.has_nonempty_rom_checksum && plan.has_nonempty_rom_sha1 &&
      norm_checksum != norm_sha1) {
    plan.needs_update = true;
  }

  // Prefer the surgical regex splice when manifest.json uses only romChecksum
  // with pure hex (or empty) contents so existing JSON formatting stays intact.
  plan.use_surgical_checksum_splice = plan.has_rom_checksum_key &&
                                      !plan.has_rom_sha1_key &&
                                      IsAllHexDigits(raw_checksum);
  return plan;
}

fs::path AdoptionLedgerPath(const ProjectTargetInfo& target) {
  if (target.is_bundle) {
    return target.bundle_root / ".workspace" / "rom-adoptions.jsonl";
  }
  return target.descriptor_path.parent_path() /
         ("." + target.descriptor_path.filename().string() +
          ".adoptions.jsonl");
}

struct LedgerHistory {
  bool has_entries = false;
  std::string last_sha256;
};

LedgerHistory ReadAdoptionLedgerHistory(const fs::path& ledger_path) {
  LedgerHistory history;
  std::error_code ec;
  if (!fs::is_regular_file(ledger_path, ec) || ec) {
    return history;
  }
  auto bytes_or = ReadFileBytes(ledger_path);
  if (!bytes_or.ok()) {
    return history;
  }
  std::istringstream stream(*bytes_or);
  std::string line;
  while (std::getline(stream, line)) {
    const absl::string_view trimmed = absl::StripAsciiWhitespace(line);
    if (trimmed.empty()) {
      continue;
    }
    history.has_entries = true;
    auto entry = nlohmann::json::parse(trimmed.begin(), trimmed.end(), nullptr,
                                       /*allow_exceptions=*/false);
    if (!entry.is_discarded() && entry.is_object() &&
        entry.contains("new_sha256") && entry.at("new_sha256").is_string()) {
      const std::string candidate =
          NormalizeHexDigest(entry.at("new_sha256").get<std::string>());
      if (IsExactHexDigest(candidate, 64)) {
        history.last_sha256 = candidate;
      }
    }
  }
  return history;
}

absl::Status RestoreFileAtomically(const fs::path& path,
                                   absl::string_view contents) {
  std::error_code ec;
  fs::path write_target = path;
  if (fs::is_symlink(path, ec) && !ec) {
    const fs::path resolved = fs::canonical(path, ec);
    if (!ec) {
      write_target = resolved;
    }
  }
  std::error_code perm_ec;
  const auto prior_status = fs::status(write_target, perm_ec);
  const bool had_perms = !perm_ec && fs::exists(prior_status);
  RETURN_IF_ERROR(project::WriteProjectFileAtomically(
      write_target.string(), contents, /*replace_existing=*/true));
  if (had_perms) {
    fs::permissions(write_target, prior_status.permissions(), perm_ec);
  }
  return absl::OkStatus();
}

absl::Status AppendAdoptionRecord(const fs::path& ledger_path,
                                  const nlohmann::ordered_json& record) {
  std::error_code ec;
  if (!ledger_path.parent_path().empty()) {
    fs::create_directories(ledger_path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Cannot create adoption ledger directory %s: %s",
                          ledger_path.parent_path().string(), ec.message()));
    }
    if (!fs::is_directory(ledger_path.parent_path(), ec) || ec) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Adoption ledger parent path is not a directory: %s",
                          ledger_path.parent_path().string()));
    }
  }
  std::string existing;
  const bool ledger_exists = fs::exists(ledger_path, ec);
  if (ec) {
    return absl::InternalError(
        absl::StrFormat("Cannot stat adoption ledger %s: %s",
                        ledger_path.string(), ec.message()));
  }
  if (ledger_exists) {
    if (!fs::is_regular_file(ledger_path, ec) || ec) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Adoption ledger path is not a regular file: %s",
                          ledger_path.string()));
    }
    ASSIGN_OR_RETURN(existing, ReadFileBytes(ledger_path));
    if (!existing.empty() && existing.back() != '\n') {
      existing.push_back('\n');
    }
  }
  existing.append(record.dump());
  existing.push_back('\n');
  return project::WriteProjectFileAtomically(ledger_path.string(), existing,
                                             /*replace_existing=*/true);
}

}  // namespace

absl::StatusOr<ProjectAdoptRomCommandHandler::RollbackCopy>
ProjectAdoptRomCommandHandler::CaptureRollbackCopy(
    const std::filesystem::path& path) {
  if (path.empty()) {
    return absl::InvalidArgumentError(
        "Cannot capture rollback copy for empty path");
  }
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot capture rollback copy: not a regular file: %s", path.string()));
  }
  ASSIGN_OR_RETURN(std::string contents, ReadFileBytes(path));
  const std::string sha256 = core::ComputeSourceArtifactSha256(contents);
  if (!IsExactHexDigest(sha256, 64)) {
    return absl::InternalError(absl::StrFormat(
        "Failed to compute rollback SHA-256 for %s", path.string()));
  }
  RollbackCopy copy;
  copy.target_path = path;
  copy.expected_size = contents.size();
  copy.expected_sha256 = sha256;
  copy.contents = std::move(contents);
  return copy;
}

absl::Status ProjectAdoptRomCommandHandler::RecordPostWriteIdentity(
    RollbackCopy* copy) {
  if (copy == nullptr || copy->target_path.empty()) {
    return absl::InvalidArgumentError(
        "Cannot record post-write identity for empty rollback target");
  }
  ASSIGN_OR_RETURN(const std::string current_bytes,
                   ReadFileBytes(copy->target_path));
  const std::string current_sha256 =
      core::ComputeSourceArtifactSha256(current_bytes);
  if (!IsExactHexDigest(current_sha256, 64)) {
    return absl::InternalError(
        absl::StrFormat("Failed to compute post-write SHA-256 for %s",
                        copy->target_path.string()));
  }
  copy->post_write_size = current_bytes.size();
  copy->post_write_sha256 = current_sha256;
  return absl::OkStatus();
}

absl::Status ProjectAdoptRomCommandHandler::VerifyRollbackCopy(
    const RollbackCopy& copy) {
  if (copy.target_path.empty()) {
    return absl::InvalidArgumentError(
        "Refusing to restore rollback copy: target path is empty");
  }
  if (!IsExactHexDigest(copy.expected_sha256, 64)) {
    return absl::DataLossError(absl::StrFormat(
        "Refusing to restore %s: rollback copy has invalid expected SHA-256 "
        "('%s')",
        copy.target_path.string(), copy.expected_sha256));
  }
  const std::string actual_sha256 =
      core::ComputeSourceArtifactSha256(copy.contents);
  if (copy.contents.size() != copy.expected_size ||
      actual_sha256 != copy.expected_sha256) {
    return absl::DataLossError(absl::StrFormat(
        "Refusing to restore %s: saved rollback copy failed integrity check "
        "(expected size=%zu sha256=%s; actual size=%zu sha256=%s)",
        copy.target_path.string(), copy.expected_size, copy.expected_sha256,
        copy.contents.size(), actual_sha256));
  }
  return absl::OkStatus();
}

absl::Status ProjectAdoptRomCommandHandler::RestoreVerifiedRollbackCopy(
    const RollbackCopy& copy) {
  RETURN_IF_ERROR(VerifyRollbackCopy(copy));

  if (copy.post_write_size.has_value() != copy.post_write_sha256.has_value()) {
    return absl::DataLossError(absl::StrFormat(
        "Refusing to restore %s: incomplete post-write identity metadata",
        copy.target_path.string()));
  }
  if (copy.post_write_sha256.has_value()) {
    if (!IsExactHexDigest(*copy.post_write_sha256, 64)) {
      return absl::DataLossError(absl::StrFormat(
          "Refusing to restore %s: invalid post-write SHA-256 ('%s')",
          copy.target_path.string(), *copy.post_write_sha256));
    }
    auto current_or = ReadFileBytes(copy.target_path);
    if (!current_or.ok()) {
      return absl::AbortedError(absl::StrFormat(
          "Refusing to restore %s: cannot verify current file on disk (%s)",
          copy.target_path.string(), current_or.status().message()));
    }
    const std::string current_sha256 =
        core::ComputeSourceArtifactSha256(*current_or);
    if (current_or->size() != *copy.post_write_size ||
        current_sha256 != *copy.post_write_sha256) {
      return absl::AbortedError(absl::StrFormat(
          "Refusing to restore %s: file changed on disk after adoption write "
          "(expected size=%zu sha256=%s; actual size=%zu sha256=%s)",
          copy.target_path.string(), *copy.post_write_size,
          *copy.post_write_sha256, current_or->size(), current_sha256));
    }
  }

  return RestoreFileAtomically(copy.target_path, copy.contents);
}

resources::CommandHandler::Descriptor ProjectAdoptRomCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Adopt Project ROM Identity";
  descriptor.summary =
      "Verify a project's ROM file after an out-of-band write, refuse if the "
      "editor holds the project lock, update project expected_hash (and bundle "
      "manifest.json digest when present), and record old/new SHA-256 plus "
      "reason in the project adoption ledger.";
  descriptor.entries = {
      {"--project", "Existing .yaze descriptor or .yazeproj bundle", ""},
      {"--rom", "ROM file configured by the project to verify and adopt", ""},
      {"--old-sha256",
       "Optional 64-hex prior ROM SHA-256 used only when the adoption ledger "
       "is empty (ignored with a warning once the ledger has entries)",
       ""},
      {"--reason", "Human-readable reason for adopting the ROM identity", ""},
      {"--dry-run", "Validate and report planned hash changes without writing",
       ""},
  };
  return descriptor;
}

absl::Status ProjectAdoptRomCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto project_arg = parser.GetString("project");
  if (!project_arg.has_value() || project_arg->empty()) {
    return absl::InvalidArgumentError(
        "Missing required argument: --project <path>");
  }
  const auto rom_arg = ResolveAdoptRomArg(parser);
  if (!rom_arg.has_value() || rom_arg->empty()) {
    return absl::InvalidArgumentError(
        "Missing required argument: --rom <path>");
  }
  RETURN_IF_ERROR(ParseOldSha256Arg(parser).status());
  return absl::OkStatus();
}

absl::Status ProjectAdoptRomCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const std::string project_arg = *parser.GetString("project");
  const std::string rom_arg = *ResolveAdoptRomArg(parser);
  const std::string reason = parser.GetString("reason").value_or("");
  const bool dry_run = parser.HasFlag("dry-run");
  ASSIGN_OR_RETURN(const std::optional<std::string> old_sha256_arg,
                   ParseOldSha256Arg(parser));

  ASSIGN_OR_RETURN(const ProjectTargetInfo target,
                   ValidateProjectTargetBeforeOpen(project_arg));

  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(project_arg));

  if (project.rom_metadata.write_policy == project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Project is read-only; refusing to adopt ROM identity");
  }

  RETURN_IF_ERROR(CheckEditorLockFree(project));

  if (project.rom_filename.empty()) {
    return absl::FailedPreconditionError(
        "Project has no configured rom_filename; cannot adopt ROM identity");
  }

  std::error_code rom_ec;
  const fs::path rom_input(rom_arg);
  if (!fs::exists(rom_input, rom_ec) || rom_ec) {
    return absl::NotFoundError(
        absl::StrFormat("ROM file does not exist: %s", rom_arg));
  }
  if (!fs::is_regular_file(rom_input, rom_ec) || rom_ec) {
    return absl::InvalidArgumentError(
        absl::StrFormat("ROM path is not a regular file: %s", rom_arg));
  }
  fs::path rom_abs = fs::absolute(rom_input, rom_ec);
  if (rom_ec) {
    rom_abs = rom_input;
    rom_ec.clear();
  }
  rom_abs = rom_abs.lexically_normal();

  const fs::path configured_rom(project.GetAbsolutePath(project.rom_filename));
  std::error_code eq_ec;
  if (!fs::exists(configured_rom, eq_ec) || eq_ec ||
      !fs::equivalent(rom_abs, configured_rom, eq_ec) || eq_ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "--rom (%s) does not match project rom_filename (%s); refusing to "
        "adopt an unrelated ROM identity",
        rom_abs.string(), configured_rom.string()));
  }

  Rom loaded_rom;
  Rom::LoadOptions load_options;
  load_options.load_resource_labels = false;
  RETURN_IF_ERROR(loaded_rom.LoadFromFile(rom_abs.string(), load_options));

  ASSIGN_OR_RETURN(const std::string new_sha256,
                   core::ComputeSourceArtifactFileSha256(rom_abs));
  const std::string new_file_sha1 = util::ComputeFileSha1Hex(rom_abs.string());
  if (!IsExactHexDigest(new_file_sha1, 40)) {
    return absl::InternalError(absl::StrFormat(
        "Failed to compute SHA-1 for ROM: %s", rom_abs.string()));
  }
  const auto new_identity =
      util::ComputeRomIdentityHashes(loaded_rom.data(), loaded_rom.size());
  if (!IsExactHexDigest(new_identity.sha1, 40)) {
    return absl::InternalError(absl::StrFormat(
        "Failed to compute loaded ROM SHA-1 for: %s", rom_abs.string()));
  }

  const std::string old_expected_hash(
      absl::StripAsciiWhitespace(project.rom_metadata.expected_hash));
  const util::RomHashMatch hash_match = new_identity.Match(old_expected_hash);
  const bool needs_descriptor_update =
      hash_match != util::RomHashMatch::kSha1 &&
      hash_match != util::RomHashMatch::kCrc32;

  BundleManifestPlan manifest_plan;
  if (target.is_bundle) {
    ASSIGN_OR_RETURN(manifest_plan,
                     InspectBundleManifest(target.bundle_root, new_file_sha1));
  }
  const bool needs_manifest_update =
      manifest_plan.needs_update ||
      (manifest_plan.exists && !manifest_plan.has_any_hash &&
       needs_descriptor_update);
  const bool changed = needs_descriptor_update || needs_manifest_update;

  const fs::path ledger_path = AdoptionLedgerPath(target);
  const LedgerHistory ledger_history = ReadAdoptionLedgerHistory(ledger_path);
  std::string old_sha256;
  std::string old_sha256_source = "none";
  std::vector<std::string> warnings;
  if (ledger_history.has_entries) {
    old_sha256 = ledger_history.last_sha256;
    old_sha256_source = old_sha256.empty() ? "none" : "ledger";
    if (old_sha256_arg.has_value()) {
      std::string warning =
          !old_sha256.empty()
              ? absl::StrFormat(
                    "Ignoring --old-sha256 (%s) because adoption ledger %s "
                    "already has entries; using ledger old_sha256 (%s)",
                    *old_sha256_arg, ledger_path.string(), old_sha256)
              : absl::StrFormat(
                    "Ignoring --old-sha256 (%s) because adoption ledger %s "
                    "already has entries",
                    *old_sha256_arg, ledger_path.string());
      warnings.push_back(std::move(warning));
    }
  } else if (old_sha256_arg.has_value()) {
    old_sha256 = *old_sha256_arg;
    old_sha256_source = "flag";
  }

  const std::string target_expected_hash =
      needs_descriptor_update ? new_identity.sha1 : old_expected_hash;
  const std::string target_manifest_sha1 =
      needs_manifest_update ? new_file_sha1 : manifest_plan.old_manifest_sha1;

  bool descriptor_updated = false;
  bool manifest_updated = false;
  bool record_written = false;

  if (changed && !dry_run) {
    // Re-check editor lock immediately before mutating project metadata.
    RETURN_IF_ERROR(CheckEditorLockFree(project));

    // Capture verified rollback copies (size + sha256) before any metadata
    // writes occur so a later failure can verify and restore pre-write bytes.
    std::optional<RollbackCopy> descriptor_rollback;
    if (needs_descriptor_update) {
      ASSIGN_OR_RETURN(descriptor_rollback,
                       CaptureRollbackCopy(fs::path(project.filepath)));
    }
    std::optional<RollbackCopy> manifest_rollback;
    if (needs_manifest_update) {
      ASSIGN_OR_RETURN(manifest_rollback,
                       CaptureRollbackCopy(manifest_plan.manifest_path));
      if (manifest_rollback->expected_size != manifest_plan.raw_before_size ||
          manifest_rollback->expected_sha256 !=
              manifest_plan.raw_before_sha256) {
        return absl::AbortedError(absl::StrFormat(
            "Bundle manifest.json changed on disk before adoption write: %s",
            manifest_plan.manifest_path.string()));
      }
    }

    auto rollback_metadata = [&]() -> std::string {
      std::string errors;
      if (descriptor_updated) {
        absl::Status rb =
            descriptor_rollback.has_value()
                ? RestoreVerifiedRollbackCopy(*descriptor_rollback)
                : absl::DataLossError("missing descriptor rollback copy");
        if (rb.ok()) {
          descriptor_updated = false;
        } else {
          errors =
              absl::StrFormat("descriptor rollback failed (%s)", rb.message());
        }
      }
      if (manifest_updated) {
        absl::Status rb =
            manifest_rollback.has_value()
                ? RestoreVerifiedRollbackCopy(*manifest_rollback)
                : absl::DataLossError("missing manifest rollback copy");
        if (rb.ok()) {
          manifest_updated = false;
        } else {
          if (!errors.empty()) {
            errors.append("; ");
          }
          errors.append(
              absl::StrFormat("manifest rollback failed (%s)", rb.message()));
        }
      }
      return errors;
    };
    auto fail_with_rollback = [&](const absl::Status& cause) -> absl::Status {
      const std::string rollback_errors = rollback_metadata();
      if (rollback_errors.empty()) {
        return cause;
      }
      return absl::Status(
          cause.code(),
          absl::StrFormat("%s; %s", cause.message(), rollback_errors));
    };
    if (needs_descriptor_update) {
      absl::Status desc_status = project.UpdateDescriptorKeyOnDisk(
          "rom", "expected_hash", new_identity.sha1);
      if (!desc_status.ok() &&
          absl::StrContains(desc_status.message(), "not an INI project file")) {
        project.rom_metadata.expected_hash = new_identity.sha1;
        desc_status = project.Save();
      }
      if (!desc_status.ok()) {
        return desc_status;
      }
      descriptor_updated = true;
      absl::Status post_desc_status =
          RecordPostWriteIdentity(&(*descriptor_rollback));
      if (!post_desc_status.ok()) {
        return fail_with_rollback(post_desc_status);
      }
    }

    if (needs_manifest_update) {
      absl::Status manifest_status;
      if (manifest_plan.use_surgical_checksum_splice) {
        manifest_status = project::UpdateBundleManifestRomChecksum(
            target.bundle_root, new_file_sha1);
      } else {
        if (manifest_plan.has_nonempty_rom_checksum ||
            !manifest_plan.has_nonempty_rom_sha1) {
          manifest_plan.parsed["romChecksum"] = new_file_sha1;
        }
        if (manifest_plan.has_nonempty_rom_sha1) {
          manifest_plan.parsed["rom_sha1"] = new_file_sha1;
        }
        manifest_status = project::WriteProjectFileAtomically(
            manifest_plan.manifest_path.string(),
            manifest_plan.parsed.dump(2) + "\n", /*replace_existing=*/true);
      }
      if (!manifest_status.ok()) {
        return fail_with_rollback(manifest_status);
      }
      manifest_updated = true;
      absl::Status post_manifest_status =
          RecordPostWriteIdentity(&(*manifest_rollback));
      if (!post_manifest_status.ok()) {
        return fail_with_rollback(post_manifest_status);
      }
    }

    // Guard against concurrent modification of the ROM while adopting.
    const auto post_sha256 = core::ComputeSourceArtifactFileSha256(rom_abs);
    if (!post_sha256.ok() || *post_sha256 != new_sha256) {
      return fail_with_rollback(absl::AbortedError(
          "ROM file changed on disk while adopting identity; re-run "
          "project-adopt-rom after the concurrent writer stops"));
    }

    nlohmann::ordered_json record;
    record["adopted_at"] =
        absl::FormatTime(absl::RFC3339_full, absl::Now(), absl::UTCTimeZone());
    record["project"] = project.filepath;
    record["rom"] = rom_abs.string();
    record["old_expected_hash"] = old_expected_hash;
    record["new_expected_hash"] = target_expected_hash;
    record["old_manifest_sha1"] = manifest_plan.old_manifest_sha1;
    record["new_manifest_sha1"] = target_manifest_sha1;
    record["old_sha256"] = old_sha256;
    record["old_sha256_source"] = old_sha256_source;
    record["new_sha256"] = new_sha256;
    record["new_crc32"] = new_identity.crc32;
    record["reason"] = reason;
    const absl::Status append_status =
        ledger_append_hook_for_test_
            ? ledger_append_hook_for_test_(ledger_path, record.dump())
            : AppendAdoptionRecord(ledger_path, record);
    if (!append_status.ok()) {
      return fail_with_rollback(append_status);
    }
    record_written = true;
  }

  formatter.AddField("status",
                     !changed ? "noop" : (dry_run ? "dry_run" : "adopted"));
  formatter.AddField("changed", changed);
  formatter.AddField("dry_run", dry_run);
  formatter.AddField("project", project.filepath);
  formatter.AddField("rom", rom_abs.string());
  formatter.AddField("is_bundle", target.is_bundle);
  formatter.AddField("old_expected_hash", old_expected_hash);
  formatter.AddField("new_expected_hash", target_expected_hash);
  formatter.AddField("old_manifest_sha1", manifest_plan.old_manifest_sha1);
  formatter.AddField("new_manifest_sha1", target_manifest_sha1);
  formatter.AddField("old_sha256", old_sha256);
  formatter.AddField("old_sha256_source", old_sha256_source);
  formatter.AddField("new_sha256", new_sha256);
  formatter.AddField("new_sha1", new_identity.sha1);
  formatter.AddField("new_file_sha1", new_file_sha1);
  formatter.AddField("new_crc32", new_identity.crc32);
  formatter.AddField("reason", reason);
  formatter.AddField("needs_descriptor_update", needs_descriptor_update);
  formatter.AddField("needs_manifest_update", needs_manifest_update);
  formatter.AddField("descriptor_updated", descriptor_updated);
  formatter.AddField("manifest_updated", manifest_updated);
  formatter.AddField("record_written", record_written);
  formatter.AddField("record_path", ledger_path.string());
  for (const auto& warning : warnings) {
    std::cerr << "Warning: " << warning << '\n';
  }
  if (formatter.IsJson() || !warnings.empty()) {
    formatter.BeginArray("warnings");
    for (const auto& warning : warnings) {
      formatter.AddArrayItem(warning);
    }
    formatter.EndArray();
  }
  return absl::OkStatus();
}

absl::Status ProjectInitCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto project_opt = parser.GetString("project_name");

  if (!project_opt.has_value()) {
    return absl::InvalidArgumentError(
        "Missing required argument: project_name");
  }

  std::string project_name = project_opt.value();

  project::YazeProject project;
  auto status = project.Create(project_name, ".");
  if (!status.ok()) {
    return status;
  }

  formatter.AddField("status", "success");
  formatter.AddField("message",
                     "Successfully initialized project: " + project_name);
  formatter.AddField("project_name", project_name);

  return absl::OkStatus();
}

absl::Status ProjectBuildCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  project::YazeProject project;
  auto status = project.Open(".");
  if (!status.ok()) {
    return status;
  }
  if (project.rom_metadata.write_policy == project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Project builds are disabled by the project's read-only policy");
  }

  Rom build_rom;
  status = build_rom.LoadFromFile(project.rom_filename);
  if (!status.ok()) {
    return status;
  }

  // Apply BPS patches - cross-platform with std::filesystem
  namespace fs = std::filesystem;
  std::vector<std::string> bps_files;

  try {
    for (const auto& entry : fs::directory_iterator(project.patches_folder)) {
      if (entry.path().extension() == ".bps") {
        bps_files.push_back(entry.path().string());
      }
    }
  } catch (const fs::filesystem_error& e) {
    // Patches folder doesn't exist or not accessible
  }

  for (const auto& patch_file : bps_files) {
    std::ifstream patch_stream(patch_file, std::ios::binary);
    if (!patch_stream.is_open()) {
      return absl::InternalError("Failed to open BPS patch: " + patch_file);
    }

    std::vector<uint8_t> patch_data(
        (std::istreambuf_iterator<char>(patch_stream)),
        std::istreambuf_iterator<char>());
    if (patch_data.empty()) {
      return absl::InvalidArgumentError("BPS patch is empty: " + patch_file);
    }

    std::vector<uint8_t> patched_rom;
    auto apply_status =
        util::ApplyBpsPatch(build_rom.vector(), patch_data, patched_rom);
    if (!apply_status.ok()) {
      return absl::InternalError("Failed to apply BPS patch " + patch_file +
                                 ": " + std::string(apply_status.message()));
    }

    auto load_patched_status = build_rom.LoadFromData(patched_rom);
    if (!load_patched_status.ok()) {
      return absl::InternalError("Failed to load patched ROM after " +
                                 patch_file + ": " +
                                 std::string(load_patched_status.message()));
    }
  }

  // Run asar on assembly files - cross-platform
  std::vector<std::string> asm_files;
  try {
    for (const auto& entry : fs::directory_iterator(project.patches_folder)) {
      if (entry.path().extension() == ".asm") {
        asm_files.push_back(entry.path().string());
      }
    }
  } catch (const fs::filesystem_error& e) {
    // No asm files
  }

  // Apply ASM patches using Asar
  if (!asm_files.empty()) {
    core::AsarWrapper asar;
    auto init_status = asar.Initialize();
    if (!init_status.ok()) {
      formatter.AddField("warning",
                         "Asar not available, skipping ASM patches: " +
                             std::string(init_status.message()));
    } else {
      for (const auto& asm_file : asm_files) {
        auto rom_data = build_rom.vector();
        auto result = asar.ApplyPatch(asm_file, rom_data);

        if (!result.ok()) {
          return absl::InternalError("ASM patch failed for " + asm_file + ": " +
                                     std::string(result.status().message()));
        }

        if (result->success) {
          build_rom.LoadFromData(rom_data);
          formatter.AddField("asm_applied", asm_file);

          // Log extracted symbols count
          if (!result->symbols.empty()) {
            formatter.AddField(
                "symbols_" + fs::path(asm_file).stem().string(),
                std::to_string(result->symbols.size()) + " symbols");
          }
        } else {
          // Log errors but continue with other patches
          std::string error_msg = "Errors in " + asm_file + ":";
          for (const auto& error : result->errors) {
            error_msg += "\n  " + error;
          }
          formatter.AddField("error", error_msg);
          return absl::InternalError(error_msg);
        }
      }
    }
  }

  std::string output_file = project.name + ".sfc";
  status = build_rom.SaveToFile({.save_new = true, .filename = output_file});
  if (!status.ok()) {
    return status;
  }

  formatter.AddField("status", "success");
  formatter.AddField("message", "Successfully built project: " + project.name);
  formatter.AddField("project_name", project.name);
  formatter.AddField("output_file", output_file);

  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
