#include "core/project_internal.h"

namespace yaze {
namespace project {
namespace project_internal {

std::pair<std::string, std::string> ParseKeyValue(const std::string& line) {
  size_t eq_pos = line.find('=');
  if (eq_pos == std::string::npos)
    return {"", ""};

  std::string key = line.substr(0, eq_pos);
  std::string value = line.substr(eq_pos + 1);

  // Trim whitespace
  key.erase(0, key.find_first_not_of(" \t"));
  key.erase(key.find_last_not_of(" \t") + 1);
  value.erase(0, value.find_first_not_of(" \t"));
  value.erase(value.find_last_not_of(" \t") + 1);

  return {key, value};
}

std::string NormalizeDescriptorPath(const std::string& path) {
  if (path.empty()) {
    return "";
  }
  std::error_code ec;
  const auto abs = std::filesystem::absolute(path, ec).lexically_normal();
  return ec ? std::filesystem::path(path).lexically_normal().string()
            : abs.string();
}

std::optional<uint32_t> ParseHexUint32(const std::string& value) {
  if (value.empty()) {
    return std::nullopt;
  }
  std::string token = value;
  if (token.rfind("0x", 0) == 0 || token.rfind("0X", 0) == 0) {
    token = token.substr(2);
    try {
      return static_cast<uint32_t>(std::stoul(token, nullptr, 16));
    } catch (...) {
      return std::nullopt;
    }
  }
  try {
    return static_cast<uint32_t>(std::stoul(token, nullptr, 10));
  } catch (...) {
    return std::nullopt;
  }
}

void MigrateGfxGroupLabelKeys(
    std::unordered_map<std::string,
                       std::unordered_map<std::string, std::string>>& labels) {
  auto all_of = [](absl::string_view text, auto predicate) {
    return !text.empty() && std::all_of(text.begin(), text.end(), predicate);
  };
  auto is_decimal = [](char c) {
    return c >= '0' && c <= '9';
  };
  auto is_hex = [](char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
  };
  for (const char* type : {"blockset", "roomset", "spriteset", "paletteset"}) {
    auto found = labels.find(type);
    if (found == labels.end()) {
      continue;
    }
    std::unordered_map<std::string, std::string> migrated;
    // Pass 0: canonical decimal keys. Pass 1: old "0x"+decimal. Pass 2: hex.
    for (int pass = 0; pass < 3; ++pass) {
      for (const auto& [key, value] : found->second) {
        absl::string_view digits = key;
        const bool prefixed = absl::ConsumePrefix(&digits, "0x") ||
                              absl::ConsumePrefix(&digits, "0X");
        std::string canonical;
        if (pass == 0 && !prefixed && all_of(digits, is_decimal)) {
          canonical = std::string(digits);
        } else if (pass == 1 && prefixed && all_of(digits, is_decimal)) {
          canonical =
              std::to_string(std::stoul(std::string(digits), nullptr, 10));
        } else if (pass == 2 && !all_of(digits, is_decimal)) {
          // Real hex keys become decimal; anything else is kept as written.
          canonical =
              prefixed && all_of(digits, is_hex)
                  ? std::to_string(std::stoul(std::string(digits), nullptr, 16))
                  : key;
        }
        if (!canonical.empty()) {
          migrated.emplace(canonical, value);
        }
      }
    }
    found->second = std::move(migrated);
  }
}

// "0x55:0,1,2;0x54:3" -> {0x55: {0, 1, 2}, 0x54: {3}}

}  // namespace project_internal

using namespace project_internal;

namespace {

std::string ToLowerCopy(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

// Helper functions for parsing key-value pairs

bool SameDescriptorBackingFile(const std::string& target_path,
                               const std::string& target_norm,
                               const std::string& baseline_norm) {
  if (baseline_norm.empty() || target_norm == baseline_norm) {
    return true;
  }
#ifdef __EMSCRIPTEN__
  return false;
#else
  std::error_code eq_ec;
  return std::filesystem::equivalent(target_path, baseline_norm, eq_ec) &&
         !eq_ec;
#endif
}

absl::StatusOr<std::string> ReadDescriptorBytes(const std::string& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec ||
      std::filesystem::file_size(path, ec) > 16 * 1024 * 1024 || ec) {
    return absl::FailedPreconditionError(
        "Project descriptor is missing, unreadable or oversized");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::FailedPreconditionError(
        "Project descriptor is missing or unreadable");
  }
  std::string bytes{std::istreambuf_iterator<char>(input), {}};
  if (input.bad()) {
    return absl::DataLossError("Cannot read project descriptor");
  }
  return bytes;
}

std::string SanitizeStorageKey(absl::string_view input) {
  std::string key(input);
  for (char& c : key) {
    if (!std::isalnum(static_cast<unsigned char>(c))) {
      c = '_';
    }
  }
  if (key.empty()) {
    key = "project";
  }
  return key;
}

std::pair<std::string, std::string> ParseDefineToken(const std::string& value) {
  auto [key, parsed_value] = ParseKeyValue(value);
  if (key.empty()) {
    return {value, "1"};
  }
  return {key, parsed_value.empty() ? "1" : parsed_value};
}

std::string ResolveOptionalPath(const std::filesystem::path& base_dir,
                                const std::string& value) {
  if (value.empty()) {
    return {};
  }
  std::filesystem::path path(value);
  if (path.is_absolute()) {
    return path.lexically_normal().string();
  }
  return (base_dir / path).lexically_normal().string();
}

std::string BasenameLower(const std::string& path) {
  return ToLowerCopy(std::filesystem::path(path).filename().string());
}

uint64_t CurrentProcessIdForProjectSave() {
#if defined(_WIN32)
  return static_cast<uint64_t>(::GetCurrentProcessId());
#elif defined(__EMSCRIPTEN__)
  return 0;
#else
  return static_cast<uint64_t>(::getpid());
#endif
}

std::filesystem::path MakeProjectSaveTempPath(
    const std::filesystem::path& target_path) {
  static std::atomic<uint64_t> next_temp_id{0};
  std::filesystem::path temp_path = target_path;
  temp_path +=
      ".tmp." + std::to_string(CurrentProcessIdForProjectSave()) + "." +
      std::to_string(next_temp_id.fetch_add(1, std::memory_order_relaxed));
  return temp_path;
}

void RemoveProjectSaveTempFile(const std::filesystem::path& temp_path) {
  std::error_code remove_error;
  std::filesystem::remove(temp_path, remove_error);
}

absl::Status WriteProjectFileAtomicallyImpl(
    const std::filesystem::path& target_path, absl::string_view contents,
    bool replace_existing) {
#ifdef __EMSCRIPTEN__
  if (!replace_existing) {
    // MEMFS/IDBFS do not support hard links. Exclusive fopen keeps the existing
    // synchronous virtual-filesystem workflow without replacing a destination.
    FILE* file = std::fopen(target_path.c_str(), "wbx");
    if (file == nullptr) {
      if (errno == EEXIST) {
        return absl::AlreadyExistsError(absl::StrFormat(
            "Project file already exists: %s", target_path.string()));
      }
      return absl::InternalError(absl::StrFormat(
          "Cannot create project file: %s", target_path.string()));
    }
    const bool written = std::fwrite(contents.data(), 1, contents.size(),
                                     file) == contents.size();
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed) {
      RemoveProjectSaveTempFile(target_path);
      return absl::InternalError(absl::StrFormat(
          "Failed to write project file: %s", target_path.string()));
    }
    return absl::OkStatus();
  }
#endif
  const std::filesystem::path temp_path = MakeProjectSaveTempPath(target_path);
#if defined(_WIN32)
  HANDLE file = CreateFileW(temp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Cannot create temporary project file: %s", temp_path.string()));
  }

  size_t written_total = 0;
  while (written_total < contents.size()) {
    const DWORD chunk = static_cast<DWORD>(
        std::min<size_t>(contents.size() - written_total, 1024 * 1024));
    DWORD written = 0;
    if (!WriteFile(file, contents.data() + written_total, chunk, &written,
                   nullptr) ||
        written == 0) {
      CloseHandle(file);
      RemoveProjectSaveTempFile(temp_path);
      return absl::InternalError(absl::StrFormat(
          "Failed to write temporary project file: %s", temp_path.string()));
    }
    written_total += written;
  }
  if (!FlushFileBuffers(file)) {
    CloseHandle(file);
    RemoveProjectSaveTempFile(temp_path);
    return absl::InternalError(absl::StrFormat(
        "Failed to write temporary project file: %s", temp_path.string()));
  }
  if (!CloseHandle(file)) {
    RemoveProjectSaveTempFile(temp_path);
    return absl::InternalError(absl::StrFormat(
        "Failed to close temporary project file: %s", temp_path.string()));
  }
#else
  // Exclusive creation establishes ownership; never reopen the staging path.
  FILE* file = std::fopen(temp_path.c_str(), "wbx");
  if (file == nullptr) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Cannot create temporary project file: %s", temp_path.string()));
  }
  const bool written =
      std::fwrite(contents.data(), 1, contents.size(), file) == contents.size();
  const bool flushed = std::fflush(file) == 0;
  const bool closed = std::fclose(file) == 0;
  if (!written || !flushed) {
    RemoveProjectSaveTempFile(temp_path);
    return absl::InternalError(absl::StrFormat(
        "Failed to write temporary project file: %s", temp_path.string()));
  }
  if (!closed) {
    RemoveProjectSaveTempFile(temp_path);
    return absl::InternalError(absl::StrFormat(
        "Failed to close temporary project file: %s", temp_path.string()));
  }
#endif

  std::error_code rename_error;
#if defined(_WIN32)
  const DWORD move_flags =
      MOVEFILE_WRITE_THROUGH |
      (replace_existing ? MOVEFILE_REPLACE_EXISTING : static_cast<DWORD>(0));
  // A brief reader without FILE_SHARE_DELETE prevents atomic replacement on
  // Windows. Reuse the closed, flushed staging file until the reader releases
  // it, then return the original Win32 error if the destination stays locked.
  constexpr DWORD kMaxRetryDelayMs = 32;
  for (DWORD delay_ms = 1;
       !::MoveFileExW(temp_path.c_str(), target_path.c_str(), move_flags);
       delay_ms *= 2) {
    const DWORD error = ::GetLastError();
    if (!replace_existing || delay_ms > kMaxRetryDelayMs ||
        (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)) {
      rename_error =
          std::error_code(static_cast<int>(error), std::system_category());
      break;
    }
    ::Sleep(delay_ms);
  }
#elif defined(__EMSCRIPTEN__)
  std::filesystem::rename(temp_path, target_path, rename_error);
#else
  if (replace_existing) {
    std::filesystem::rename(temp_path, target_path, rename_error);
  } else if (::link(temp_path.c_str(), target_path.c_str()) != 0) {
    rename_error = std::error_code(errno, std::generic_category());
  } else {
    RemoveProjectSaveTempFile(temp_path);
  }
#endif
  if (rename_error) {
    RemoveProjectSaveTempFile(temp_path);
    bool target_already_exists = rename_error == std::errc::file_exists;
#if defined(_WIN32)
    target_already_exists = target_already_exists ||
                            rename_error.value() == ERROR_FILE_EXISTS ||
                            rename_error.value() == ERROR_ALREADY_EXISTS;
#endif
    if (!replace_existing && target_already_exists) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "Project file already exists: %s", target_path.string()));
    }
    return absl::InternalError(
        absl::StrFormat("Failed to replace project file %s: %s",
                        target_path.string(), rename_error.message()));
  }

  return absl::OkStatus();
}

}  // namespace

absl::Status WriteProjectFileAtomically(absl::string_view target_path,
                                        absl::string_view contents,
                                        bool replace_existing) {
  return WriteProjectFileAtomicallyImpl(
      std::filesystem::path(std::string(target_path)), contents,
      replace_existing);
}

std::string RomRoleToString(RomRole role) {
  switch (role) {
    case RomRole::kBase:
      return "base";
    case RomRole::kPatched:
      return "patched";
    case RomRole::kRelease:
      return "release";
    case RomRole::kDev:
    default:
      return "dev";
  }
}

RomRole ParseRomRole(absl::string_view value) {
  std::string lower = ToLowerCopy(std::string(value));
  if (lower == "base") {
    return RomRole::kBase;
  }
  if (lower == "patched") {
    return RomRole::kPatched;
  }
  if (lower == "release") {
    return RomRole::kRelease;
  }
  return RomRole::kDev;
}

std::string RomWritePolicyToString(RomWritePolicy policy) {
  switch (policy) {
    case RomWritePolicy::kAllow:
      return "allow";
    case RomWritePolicy::kBlock:
      return "block";
    case RomWritePolicy::kReadOnly:
      return "read_only";
    case RomWritePolicy::kWarn:
    default:
      return "warn";
  }
}

RomWritePolicy ParseRomWritePolicy(absl::string_view value) {
  std::string lower = ToLowerCopy(std::string(value));
  if (lower == "allow") {
    return RomWritePolicy::kAllow;
  }
  if (lower == "block") {
    return RomWritePolicy::kBlock;
  }
  if (lower == "read_only") {
    return RomWritePolicy::kReadOnly;
  }
  return RomWritePolicy::kWarn;
}

// YazeProject Implementation
YazeProject::~YazeProject() {
  auto& provider = zelda3::GetResourceLabels();
  if (provider.hack_manifest() == &hack_manifest) {
    provider.SetHackManifest(nullptr);
  }
  if (provider.GetAllProjectLabels() == &resource_labels) {
    provider.SetProjectLabels(nullptr);
  }
}

absl::Status YazeProject::Create(const std::string& project_name,
                                 const std::string& base_path) {
  name = project_name;
  filepath = base_path + "/" + project_name + ".yaze";

  // Initialize metadata
  auto now = std::chrono::system_clock::now();
  auto time_t = std::chrono::system_clock::to_time_t(now);
  std::stringstream ss;
  ss << std::put_time(std::localtime(&time_t), "%Y-%m-%d %H:%M:%S");

  metadata.created_date = ss.str();
  metadata.last_modified = ss.str();
  metadata.yaze_version = YAZE_VERSION_STRING;
  metadata.version = "2.0";
  metadata.created_by = "YAZE";
  metadata.project_id = GenerateProjectId();

  InitializeDefaults();

#ifndef __EMSCRIPTEN__
  // Create project directory structure
  std::filesystem::path project_dir(base_path + "/" + project_name);
  std::filesystem::create_directories(project_dir);
  std::filesystem::create_directories(project_dir / "code");
  std::filesystem::create_directories(project_dir / "assets");
  std::filesystem::create_directories(project_dir / "patches");
  std::filesystem::create_directories(project_dir / "backups");
  std::filesystem::create_directories(project_dir / "output");

  // Set folder paths
  code_folder = (project_dir / "code").string();
  assets_folder = (project_dir / "assets").string();
  patches_folder = (project_dir / "patches").string();
  rom_backup_folder = (project_dir / "backups").string();
  output_folder = (project_dir / "output").string();
  labels_filename = (project_dir / "labels.txt").string();
  symbols_filename = (project_dir / "symbols.txt").string();
#else
  // WASM: keep paths relative; persistence handled by WasmStorage/IDBFS
  code_folder = "code";
  assets_folder = "assets";
  patches_folder = "patches";
  rom_backup_folder = "backups";
  output_folder = "output";
  labels_filename = "labels.txt";
  symbols_filename = "symbols.txt";
#endif

  return Save();
}

// static
std::string YazeProject::ResolveBundleRoot(const std::string& path) {
  if (path.empty()) {
    return {};
  }

  // Walk up the path hierarchy looking for a directory whose filename
  // (extension) is ".yazeproj". The first match from the leaf upward wins.
  std::error_code ec;
  auto current = std::filesystem::path(path).lexically_normal();

  for (; !current.empty(); current = current.parent_path()) {
    if (current.extension() == ".yazeproj") {
      // Must be an existing directory to count as a valid bundle root.
      if (std::filesystem::is_directory(current, ec) && !ec) {
        return current.string();
      }
    }
    // Guard against infinite loop at the filesystem root.
    if (current == current.parent_path()) {
      break;
    }
  }

  return {};
}

// static
bool YazeProject::IsPrivateDraftDescriptorPath(absl::string_view project_path) {
  if (project_path.empty()) {
    return false;
  }
  std::string filename =
      std::filesystem::path(std::string(project_path)).filename().string();
  absl::AsciiStrToLower(&filename);
  return filename == "private.yaze" ||
         absl::EndsWith(filename, ".private.yaze");
}

bool YazeProject::NormalizePrivateDraftWritePolicy() {
  if (IsPrivateDraftDescriptorPath(filepath) &&
      rom_metadata.write_policy == RomWritePolicy::kBlock) {
    rom_metadata.write_policy = RomWritePolicy::kWarn;
    return true;
  }
  return false;
}

absl::Status YazeProject::Open(const std::string& project_path) {
  // Resolve bundle root: if the user opened a file *inside* a .yazeproj
  // bundle, normalize to the bundle root directory so the existing
  // .yazeproj handling takes over.
  std::string resolved_path = project_path;
  const std::string bundle_root = ResolveBundleRoot(project_path);
  if (!bundle_root.empty() && bundle_root != project_path) {
    // Redirect files inside a `.yazeproj` bundle to the bundle root unless
    // the caller explicitly opened a distinct `.yaze` descriptor file (e.g.
    // an isolated build sandbox `<bundle>/.workspace/.../project.yaze` or a
    // `.private.yaze` sidecar). Opening `<bundle>/project.yaze` still
    // normalizes to `bundle_root`.
    std::filesystem::path input_path(project_path);
    std::filesystem::path canonical_bundle_project =
        std::filesystem::path(bundle_root) / "project.yaze";
#ifndef __EMSCRIPTEN__
    std::error_code norm_ec;
    const auto abs_input = std::filesystem::absolute(input_path, norm_ec);
    if (!norm_ec)
      input_path = abs_input;
    norm_ec.clear();
    const auto abs_canonical =
        std::filesystem::absolute(canonical_bundle_project, norm_ec);
    if (!norm_ec)
      canonical_bundle_project = abs_canonical;
#endif
    input_path = input_path.lexically_normal();
    canonical_bundle_project = canonical_bundle_project.lexically_normal();
    std::error_code file_ec;
    const bool is_distinct_yaze_descriptor =
        absl::AsciiStrToLower(input_path.extension().string()) == ".yaze" &&
        input_path != canonical_bundle_project &&
        std::filesystem::is_regular_file(input_path, file_ec) && !file_ec;
    if (!is_distinct_yaze_descriptor) {
      resolved_path = bundle_root;
    }
  }

#ifndef __EMSCRIPTEN__
  // Keep the project root stable even when a caller supplies a relative path.
  // All project-relative files and registry fallbacks must resolve beside the
  // project, not against whichever working directory happens to be active
  // later in the session.
  std::error_code absolute_ec;
  const auto absolute_path =
      std::filesystem::absolute(resolved_path, absolute_ec).lexically_normal();
  if (!absolute_ec) {
    resolved_path = absolute_path.string();
  }
#endif

  filepath = resolved_path;

#ifdef __EMSCRIPTEN__
  // Prefer persistent storage in WASM builds
  auto storage_key = MakeStorageKey("project");
  auto storage_or = platform::WasmStorage::LoadProject(storage_key);
  if (storage_or.ok()) {
    return ParseFromString(storage_or.value());
  }
#endif

  // Determine format and load accordingly
  absl::Status load_status;
  if (resolved_path.ends_with(".yazeproj")) {
    format = ProjectFormat::kYazeNative;

    const std::filesystem::path bundle_path(resolved_path);
    std::error_code ec;
    if (!std::filesystem::exists(bundle_path, ec) || ec ||
        !std::filesystem::is_directory(bundle_path, ec) || ec) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Project bundle does not exist: %s", resolved_path));
    }

    // Bundle convention: store the actual project config at the root so both
    // desktop and iOS can open the same `.yazeproj` directory.
    const std::filesystem::path project_file = bundle_path / "project.yaze";
    filepath = project_file.string();

    if (!std::filesystem::exists(project_file, ec) || ec) {
      // Create a minimal portable project file for the bundle if missing.
      ResetDescriptorBaseline();
      InitializeDefaults();
      name = bundle_path.stem().string();

      // Initialize metadata timestamps (Create() normally does this).
      auto now = std::chrono::system_clock::now();
      auto time_t = std::chrono::system_clock::to_time_t(now);
      std::stringstream ss;
      ss << std::put_time(std::localtime(&time_t), "%Y-%m-%d %H:%M:%S");
      if (metadata.created_date.empty()) {
        metadata.created_date = ss.str();
      }
      metadata.last_modified = ss.str();
      if (metadata.yaze_version.empty()) {
        metadata.yaze_version = YAZE_VERSION_STRING;
      }
      if (metadata.version.empty()) {
        metadata.version = "2.0";
      }
      if (metadata.created_by.empty()) {
        metadata.created_by = "YAZE";
      }
      if (metadata.project_id.empty()) {
        metadata.project_id = GenerateProjectId();
      }

      // Bundle layout defaults (paths stored as absolute; serializer writes
      // relative values for portability).
      const std::filesystem::path rom_candidate = bundle_path / "rom";
      // Always set the expected bundle ROM path even if the file is not yet
      // present on disk (e.g. still downloading from iCloud). The load
      // attempt in LoadProjectWithRom() handles the missing-file case without
      // corrupting the project by saving a temporary path.
      rom_filename = rom_candidate.string();

      const std::filesystem::path project_dir = bundle_path / "project";
      const std::filesystem::path code_dir = bundle_path / "code";
      if (std::filesystem::exists(project_dir, ec) &&
          std::filesystem::is_directory(project_dir, ec) && !ec) {
        code_folder = project_dir.string();
      } else if (std::filesystem::exists(code_dir, ec) &&
                 std::filesystem::is_directory(code_dir, ec) && !ec) {
        code_folder = code_dir.string();
      }

      assets_folder = (bundle_path / "assets").string();
      patches_folder = (bundle_path / "patches").string();
      rom_backup_folder = (bundle_path / "backups").string();
      output_folder = (bundle_path / "output").string();
      labels_filename = (bundle_path / "labels.txt").string();
      symbols_filename = (bundle_path / "symbols.txt").string();

      load_status = SaveToYazeFormat();
    } else {
      load_status = LoadFromYazeFormat(project_file.string());
    }
  } else if (resolved_path.ends_with(".yaze")) {
    format = ProjectFormat::kYazeNative;

    // Try to detect if it's JSON format by peeking at first character
    std::ifstream file(resolved_path, std::ios::binary);
    if (file.is_open()) {
      std::string content{std::istreambuf_iterator<char>(file), {}};
      if (file.bad()) {
        return absl::DataLossError(
            absl::StrFormat("Cannot read project file: %s", resolved_path));
      }

#ifdef YAZE_ENABLE_JSON_PROJECT_FORMAT
      if (!content.empty() && content.front() == '{') {
        LOG_DEBUG("Project", "Detected JSON format project file");
        load_status = LoadFromJsonFormat(resolved_path);
      } else {
        load_status = ParseFromString(content);
      }
#else
      load_status = ParseFromString(content);
#endif
      if (load_status.ok()) {
        ResetDescriptorBaseline(std::move(content),
                                NormalizeDescriptorPath(resolved_path));
      }
    } else {
      return absl::InvalidArgumentError(
          absl::StrFormat("Cannot open project file: %s", resolved_path));
    }
  } else if (resolved_path.ends_with(".zsproj")) {
    format = ProjectFormat::kZScreamCompat;
    ResetDescriptorBaseline();
    load_status = ImportFromZScreamFormat(resolved_path);
  } else {
    return absl::InvalidArgumentError("Unsupported project file format");
  }

  if (!load_status.ok()) {
    return load_status;
  }

  // Normalize project-relative paths so downstream code never depends on the
  // process working directory (important for iOS and portable bundles).
  NormalizePathsToAbsolute();
  if (NormalizePrivateDraftWritePolicy()) {
    LOG_INFO("Project",
             "Private draft descriptor '%s' defaulted write_policy from block "
             "to warn",
             filepath.c_str());
  }

  // Auto-load z3dk project config if discoverable.
  TryLoadZ3dkConfig();

  // Auto-load hack manifest if configured or discoverable
  TryLoadHackManifest();

  return absl::OkStatus();
}

absl::Status YazeProject::Save() {
  return SaveToYazeFormat();
}

absl::Status YazeProject::SaveAllowingExternalDescriptorOverwrite() {
  return SaveToYazeFormat(/*replace_existing=*/true, /*updates=*/{},
                          /*validator=*/{},
                          /*expected_descriptor=*/std::nullopt,
                          /*allow_external_descriptor_overwrite=*/true);
}

void YazeProject::ResetDescriptorBaseline(std::optional<std::string> bytes,
                                          std::string normalized_path) {
  descriptor_baseline_ = std::make_shared<DescriptorBaseline>(
      DescriptorBaseline{std::move(bytes), std::move(normalized_path)});
}

void YazeProject::RecordSavedDescriptorBaseline(
    std::string bytes, const std::string& target_path) {
  std::string norm = NormalizeDescriptorPath(target_path);
  if (descriptor_baseline_ != nullptr &&
      SameDescriptorBackingFile(target_path, norm,
                                descriptor_baseline_->path)) {
    descriptor_baseline_->bytes = std::move(bytes);
    descriptor_baseline_->path = std::move(norm);
  } else {
    ResetDescriptorBaseline(std::move(bytes), std::move(norm));
  }
}

void YazeProject::RestoreDescriptorBaselineBytes(
    std::optional<std::string> bytes) {
  if (descriptor_baseline_ == nullptr) {
    descriptor_baseline_ = std::make_shared<DescriptorBaseline>();
  }
  descriptor_baseline_->bytes = std::move(bytes);
}

absl::Status YazeProject::CheckDescriptorUnchangedOnDisk() const {
#ifdef __EMSCRIPTEN__
  return absl::OkStatus();
#else
  if (filepath.empty() || descriptor_baseline_ == nullptr ||
      !descriptor_baseline_->bytes.has_value()) {
    return absl::OkStatus();
  }
  const std::string target_norm = NormalizeDescriptorPath(filepath);
  if (!SameDescriptorBackingFile(filepath, target_norm,
                                 descriptor_baseline_->path)) {
    return absl::OkStatus();
  }
  auto disk_bytes = ReadDescriptorBytes(filepath);
  if (!disk_bytes.ok()) {
    std::error_code ec;
    if (!std::filesystem::exists(filepath, ec) && !ec) {
      return absl::FailedPreconditionError(
          "Project descriptor changed on disk since open");
    }
    // Existing non-regular/unreadable target (e.g., directory at descriptor
    // path) is a write failure, not an external edit. Callers still flush
    // drafts, then the write reports the path error.
    return absl::OkStatus();
  }
  if (*disk_bytes != *descriptor_baseline_->bytes) {
    return absl::FailedPreconditionError(
        "Project descriptor changed on disk since open");
  }
  return absl::OkStatus();
#endif
}

absl::Status YazeProject::RefreshDescriptorBaselineFromDisk() {
#ifdef __EMSCRIPTEN__
  return absl::UnimplementedError(
      "Descriptor baseline refresh requires filesystem storage");
#else
  if (filepath.empty()) {
    return absl::FailedPreconditionError("Project file path is empty");
  }
  ASSIGN_OR_RETURN(auto disk_bytes, ReadDescriptorBytes(filepath));
  RecordSavedDescriptorBaseline(std::move(disk_bytes), filepath);
  return absl::OkStatus();
#endif
}

absl::Status YazeProject::UpdateDescriptorKeyOnDisk(absl::string_view section,
                                                    absl::string_view key,
                                                    absl::string_view value) {
#ifdef __EMSCRIPTEN__
  return absl::UnimplementedError(
      "Surgical descriptor updates require filesystem storage");
#else
  if (filepath.empty()) {
    return absl::FailedPreconditionError("Project file path is empty");
  }
  RETURN_IF_ERROR(CheckDescriptorUnchangedOnDisk());
  ASSIGN_OR_RETURN(auto updated,
                   UpdateProjectDescriptorKey(filepath, section, key, value));
  RecordSavedDescriptorBaseline(std::move(updated), filepath);
  if (section == "rom" && key == "expected_hash") {
    rom_metadata.expected_hash = std::string(value);
  } else if (section == "graphics_sheets" && key == "source_spec_sha1") {
    graphics_sheets.source_spec_sha1 = std::string(value);
  } else if (section == "graphics_sheets" && key == "custom_gfx_manifest") {
    graphics_sheets.custom_gfx_manifest = std::string(value);
  } else if (section == "graphics_sheets" && key == "sheet_associations_file") {
    graphics_sheets.sheet_associations_file = std::string(value);
  }
  return absl::OkStatus();
#endif
}

absl::StatusOr<std::string> YazeProject::SaveWithSourceArtifacts(
    std::vector<core::SourceArtifactUpdate> updates,
    core::SourceArtifactReadbackValidator validator,
    const std::string& expected_descriptor) {
  RETURN_IF_ERROR(SaveToYazeFormat(true, std::move(updates),
                                   std::move(validator), expected_descriptor));
  return SerializeToString();
}

absl::Status YazeProject::SaveNew() {
  return SaveToYazeFormat(false);
}

absl::Status YazeProject::LoadFromString(const std::string& content,
                                         const std::string& project_path) {
  RETURN_IF_ERROR(LoadDescriptorFromString(content, project_path));
  TryLoadZ3dkConfig();
  TryLoadHackManifest();
  return absl::OkStatus();
}

absl::Status YazeProject::LoadDescriptorFromString(
    const std::string& content, const std::string& project_path) {
  if (project_path.empty()) {
    return absl::InvalidArgumentError("Project file path cannot be empty");
  }

  *this = YazeProject();

#ifndef __EMSCRIPTEN__
  std::error_code ec;
  const auto absolute_path =
      std::filesystem::absolute(project_path, ec).lexically_normal();
  filepath =
      ec ? std::filesystem::path(project_path).lexically_normal().string()
         : absolute_path.string();
#else
  filepath = project_path;
#endif
  format = ProjectFormat::kYazeNative;
  try {
    RETURN_IF_ERROR(ParseFromString(content));
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid project file value: %s", error.what()));
  }
  NormalizePathsToAbsolute();
  return absl::OkStatus();
}

absl::Status YazeProject::ValidateSavedSourceBindings(
    const std::string& content) const {
  YazeProject saved;
  saved.filepath = filepath;
  try {
    RETURN_IF_ERROR(saved.ParseFromString(content));
    saved.NormalizePathsToAbsolute();
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(
        std::string("Invalid saved project bindings: ") + error.what());
  }
  // Reopening the saved descriptor applies the source-registry labels over its
  // own (TryLoadHackManifest), so apply the active registry the same way:
  // missing or stale descriptor copies of registry labels are not edits, while
  // unsaved active edits, deletions and non-registry labels must still differ.
  // Do not reload a temporary project's manifest: that changes the global label
  // provider.
  for (const auto& [type, labels] :
       hack_manifest.project_registry().all_resource_labels) {
    for (const auto& [id, label] : labels) {
      saved.resource_labels[type][id] = label;
    }
  }
  ASSIGN_OR_RETURN(const auto live_text, SerializeToString());
  ASSIGN_OR_RETURN(const auto saved_text, saved.SerializeToString());
  const auto bindings = [](const std::string& text) {
    std::map<std::pair<std::string, std::string>, std::string> values;
    std::istringstream input(text);
    std::string line, section;
    while (std::getline(input, line)) {
      const auto trimmed = absl::StripAsciiWhitespace(line);
      if (trimmed.empty() || trimmed.front() == '#')
        continue;
      if (trimmed.front() == '[' && trimmed.back() == ']') {
        section = std::string(trimmed.substr(1, trimmed.size() - 2));
        continue;
      }
      // These sections are transient application preferences, not sources.
      if (section == "workspace" || section == "keybindings" ||
          section == "editor_visibility" || section == "agent_settings")
        continue;
      const auto [key, value] = ParseKeyValue(std::string(trimmed));
      if (key.empty() || (section == "project" &&
                          (key == "last_modified" || key == "created_date")))
        continue;
      values[{section, key}] = value;
    }
    return values;
  };
  const auto live_bindings = bindings(live_text);
  const auto saved_bindings = bindings(saved_text);
  const auto mismatch = [](const auto& key) {
    return absl::FailedPreconditionError(
        "Saved project source bindings differ from the active project: [" +
        key.first + "] " + key.second);
  };
  for (const auto& [key, value] : live_bindings) {
    const auto saved = saved_bindings.find(key);
    if (saved == saved_bindings.end() || saved->second != value)
      return mismatch(key);
  }
  for (const auto& [key, value] : saved_bindings) {
    if (live_bindings.find(key) == live_bindings.end())
      return mismatch(key);
  }
  return absl::OkStatus();
}

namespace {
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
absl::Status ExpandedRunError(const std::string& message) {
  return absl::FailedPreconditionError("Expanded run target unavailable: " +
                                       message);
}
absl::Status ExpandedRunRequire(bool valid, const std::string& message) {
  return valid ? absl::OkStatus() : ExpandedRunError(message);
}
std::string ExpandedRunPathText(const std::filesystem::path& path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}
absl::StatusOr<std::string> ExpandedRunCanonical(const std::string& text) {
  const auto path = std::filesystem::u8path(text);
  if (text.empty() || !path.is_absolute()) {
    return ExpandedRunError("an absolute evidence path is required");
  }
  std::error_code error;
  const auto canonical = std::filesystem::weakly_canonical(path, error);
  if (error) {
    return ExpandedRunError("cannot resolve evidence path: " + text);
  }
  return ExpandedRunPathText(canonical);
}
#endif
}  // namespace

absl::StatusOr<std::optional<std::string>>
YazeProject::ResolveExpandedBuildRunTarget(
    const std::string& editing_source_path) const {
  return ResolveExpandedBuildWithEvidence(editing_source_path, nullptr);
}

absl::StatusOr<std::optional<std::string>>
YazeProject::ResolveExpandedBuildWithEvidence(
    const std::string& editing_source_path,
    std::vector<std::string>* evidence_paths) const {
  if (evidence_paths)
    evidence_paths->clear();
  if (lyra_build_request_file.empty()) {
    return std::optional<std::string>{};
  }
#if !defined(YAZE_WITH_JSON) || defined(__EMSCRIPTEN__)
  return absl::UnimplementedError(
      "Expanded run target verification requires desktop JSON support");
#else
  namespace fs = std::filesystem;
  if (!project_opened() || native_save_producer_file.empty() ||
      native_save_transfer_proof_file.empty() || lyra_terrain_file.empty() ||
      build_target.empty() || code_folder.empty() ||
      editing_source_path.empty()) {
    return ExpandedRunError("complete saved expanded references are required");
  }
  try {
    ASSIGN_OR_RETURN(const auto descriptor, ExpandedRunCanonical(filepath));
    const auto resolve = [&](const std::string& ref) {
      return ExpandedRunCanonical(GetAbsolutePath(ref));
    };
    ASSIGN_OR_RETURN(const auto rom, resolve(rom_filename));
    ASSIGN_OR_RETURN(const auto terrain, resolve(lyra_terrain_file));
    ASSIGN_OR_RETURN(const auto request_path, resolve(lyra_build_request_file));
    ASSIGN_OR_RETURN(const auto producer_path,
                     resolve(native_save_producer_file));
    ASSIGN_OR_RETURN(const auto future_proof,
                     resolve(native_save_transfer_proof_file));
    ASSIGN_OR_RETURN(const auto candidate, resolve(build_target));
    ASSIGN_OR_RETURN(const auto engine, resolve(code_folder));
    ASSIGN_OR_RETURN(
        const auto authority,
        core::GetNativeSaveContext(editing_source_path, descriptor));
    const fs::path target = fs::u8path(candidate);
    const auto relative =
        target.lexically_relative(fs::u8path(engine) / "Roms");
    RETURN_IF_ERROR(ExpandedRunRequire(
        target.filename() == "oos168x.sfc" && !relative.empty() &&
            !relative.is_absolute() && *relative.begin() != ".." &&
            !relative.parent_path().empty(),
        "build_target must name a generation under the project engine"));

    // These are freshness joins for artifacts already authenticated by Oracle's
    // compiler. They do not reproduce allocation or native-verifier policy.
    uint64_t remaining = 8ULL * 1024 * 1024 * 1024;
    std::vector<Json> observed;
    const auto check_file = [&](const Json& row) -> absl::Status {
      ASSIGN_OR_RETURN(const auto name,
                       ExpandedRunCanonical(row.at("path").get<std::string>()));
      const auto path = fs::u8path(name);
      const auto expected = row.at("sha256").get<std::string>();
      std::error_code file_error;
      const auto size = fs::file_size(path, file_error);
      RETURN_IF_ERROR(ExpandedRunRequire(
          !file_error && fs::is_regular_file(path, file_error) && !file_error &&
              fs::u8path(row.at("path").get<std::string>()) == path &&
              expected.size() == 64 && size <= 1024ULL * 1024 * 1024 &&
              size <= remaining,
          "an evidence file is missing, changed, or exceeds its bounds"));
      remaining -= size;
      for (const char* key : {"size", "bytes"}) {
        if (row.contains(key)) {
          RETURN_IF_ERROR(
              ExpandedRunRequire(row.at(key).is_number_unsigned() &&
                                     row.at(key).get<uint64_t>() == size,
                                 "an evidence byte count differs"));
        }
      }
      ASSIGN_OR_RETURN(const auto actual,
                       core::ComputeSourceArtifactFileSha256(path));
      return ExpandedRunRequire(actual == expected,
                                "evidence changed: " + name);
    };
    const auto check = [&](const Json& row) -> absl::Status {
      RETURN_IF_ERROR(ExpandedRunRequire(observed.size() < 8192,
                                         "too many evidence bindings"));
      RETURN_IF_ERROR(check_file(row));
      observed.push_back(row);
      return absl::OkStatus();
    };
    const auto rows = [&](const Json& values) -> absl::Status {
      RETURN_IF_ERROR(ExpandedRunRequire(
          (values.is_array() || values.is_object()) && values.size() <= 4096,
          "an evidence binding collection is malformed"));
      for (const auto& row : values)
        RETURN_IF_ERROR(check(row));
      return absl::OkStatus();
    };
    const auto read_text =
        [&](const std::string& name) -> absl::StatusOr<std::string> {
      std::error_code file_error;
      const auto path = fs::u8path(name);
      const auto size = fs::file_size(path, file_error);
      RETURN_IF_ERROR(
          ExpandedRunRequire(!file_error && size <= 16 * 1024 * 1024,
                             "metadata is missing or too large"));
      std::ifstream stream(path, std::ios::binary);
      std::string raw(static_cast<size_t>(size), '\0');
      stream.read(raw.data(), static_cast<std::streamsize>(raw.size()));
      char extra;
      RETURN_IF_ERROR(ExpandedRunRequire(
          stream.gcount() == static_cast<std::streamsize>(raw.size()) &&
              !stream.get(extra) && !stream.bad(),
          "metadata changed while reading"));
      RETURN_IF_ERROR(check(Json{
          {"path", name}, {"sha256", core::ComputeSourceArtifactSha256(raw)}}));
      return raw;
    };
    const auto load = [&](const std::string& name) -> absl::StatusOr<Json> {
      ASSIGN_OR_RETURN(const auto raw, read_text(name));
      auto document =
          Json::parse(raw, [](int depth, Json::parse_event_t, Json&) {
            if (depth > 64)
              throw std::runtime_error("evidence nesting is too deep");
            return true;
          });
      RETURN_IF_ERROR(ExpandedRunRequire(document.is_object(),
                                         "evidence JSON must be an object"));
      return document;
    };
    const auto same_path = [&](const Json& value,
                               const std::string& expected) -> absl::Status {
      ASSIGN_OR_RETURN(const auto path,
                       ExpandedRunCanonical(value.get<std::string>()));
      return ExpandedRunRequire(path == expected,
                                "evidence belongs to another path");
    };
    const auto sibling = [&](const char* name) {
      return ExpandedRunPathText(target.parent_path() / name);
    };
    ASSIGN_OR_RETURN(const auto build, load(sibling("oos168x.build.json")));
    RETURN_IF_ERROR(
        ExpandedRunRequire(core::IsSuccessfulBuildReceipt(build),
                           "the selected build is incomplete or failed"));
    RETURN_IF_ERROR(same_path(build.at("root"), engine));
    const auto& artifacts = build.at("artifacts");
    for (const char* key :
         {"output_rom", "symbols", "lyra_prepare", "lyra_verification"}) {
      RETURN_IF_ERROR(
          ExpandedRunRequire(artifacts.at(key).contains("size"),
                             "a build artifact byte count is absent"));
      RETURN_IF_ERROR(check(artifacts.at(key)));
    }
    RETURN_IF_ERROR(check(build.at("base_rom")));
    RETURN_IF_ERROR(same_path(build.at("base_rom").at("path"), rom));
    RETURN_IF_ERROR(
        same_path(artifacts.at("output_rom").at("path"), candidate));
    RETURN_IF_ERROR(
        ExpandedRunRequire(artifacts.at("output_rom").at("size") == 0x400000,
                           "the expanded output must be exactly 4 MiB"));
    RETURN_IF_ERROR(
        same_path(artifacts.at("symbols").at("path"), sibling("oos168x.sym")));
    RETURN_IF_ERROR(same_path(artifacts.at("lyra_verification").at("path"),
                              sibling("oos168x.lyra-verification.json")));
    ASSIGN_OR_RETURN(
        const auto prepared,
        load(artifacts.at("lyra_prepare").at("path").get<std::string>()));
    ASSIGN_OR_RETURN(
        const auto verified,
        load(artifacts.at("lyra_verification").at("path").get<std::string>()));
    RETURN_IF_ERROR(ExpandedRunRequire(
        prepared.at("kind") == "lyra.current_build_prepare.v1" &&
            verified.at("kind") == "lyra.current_build_verification.v1" &&
            verified.at("compiled_consumers_verified") == true &&
            verified.at("prepared_sha256") ==
                artifacts.at("lyra_prepare").at("sha256") &&
            verified.at("compiled_rom_sha256") ==
                artifacts.at("output_rom").at("sha256") &&
            verified.at("symbols_sha256") ==
                artifacts.at("symbols").at("sha256") &&
            verified.at("saved_rom_sha256") ==
                build.at("base_rom").at("sha256") &&
            prepared.at("saved_rom_sha256") == verified.at("saved_rom_sha256"),
        "compiled verification does not bind this build"));
    for (const char* flag :
         {"selected", "allocation_granted", "producer_enforcement_verified",
          "runtime_admission", "ordinary_build_ready"}) {
      RETURN_IF_ERROR(ExpandedRunRequire(
          prepared.at(flag).is_boolean() && prepared.at(flag).get<bool>(),
          "expanded build admission is incomplete"));
    }
    RETURN_IF_ERROR(
        ExpandedRunRequire(!prepared.contains("runtime_scope"),
                           "a private preview is not an ordinary run target"));
    RETURN_IF_ERROR(same_path(prepared.at("project"), descriptor));
    RETURN_IF_ERROR(same_path(prepared.at("base_rom"), rom));
    RETURN_IF_ERROR(same_path(prepared.at("request"), request_path));
    RETURN_IF_ERROR(rows(prepared.at("inputs")));
    const Json* request_binding = nullptr;
    for (const auto& row : prepared.at("inputs")) {
      ASSIGN_OR_RETURN(const auto path,
                       ExpandedRunCanonical(row.at("path").get<std::string>()));
      if (path == request_path)
        request_binding = &row;
    }
    RETURN_IF_ERROR(
        ExpandedRunRequire(request_binding != nullptr,
                           "the preparation omits its request binding"));
    RETURN_IF_ERROR(check(*request_binding));
    ASSIGN_OR_RETURN(const auto request, load(request_path));
    const auto& live = request.at("live");
    const auto& plan = prepared.at("terrain_plan");
    RETURN_IF_ERROR(ExpandedRunRequire(
        request.at("kind") == "lyra.current_save_transfer_request.v1" &&
            plan.at("target") == request.at("target") &&
            plan.at("transfer_id") == request.at("transfer_id") &&
            plan.at("generation") == live.at("generation") &&
            plan.at("operation_id") == live.at("operation_id") &&
            plan.at("save_context") == live.at("save_context"),
        "the prepared transfer or saved generation differs"));
    RETURN_IF_ERROR(same_path(request.at("target").at("path"), candidate));
    RETURN_IF_ERROR(same_path(live.at("project"), descriptor));
    RETURN_IF_ERROR(same_path(live.at("producer").at("path"), producer_path));
    RETURN_IF_ERROR(same_path(live.at("enforcement_receipt"), future_proof));
    RETURN_IF_ERROR(same_path(live.at("inputs").at("rom").at("path"), rom));
    RETURN_IF_ERROR(
        same_path(live.at("inputs").at("project").at("path"), descriptor));
    RETURN_IF_ERROR(
        same_path(live.at("inputs").at("terrain").at("path"), terrain));
    RETURN_IF_ERROR(rows(live.at("inputs")));
    RETURN_IF_ERROR(rows(request.at("inputs")));
    for (const char* key : {"producer", "save_receipt", "save_context"})
      RETURN_IF_ERROR(check(live.at(key)));
    for (const char* key : {"observation", "save_snapshot", "producer_snapshot",
                            "context_snapshot"})
      RETURN_IF_ERROR(check(request.at(key)));
    const auto& producer = live.at("producer_identity");
    RETURN_IF_ERROR(check(producer.at("editor")));
    RETURN_IF_ERROR(check(producer.at("verifier")));
    RETURN_IF_ERROR(rows(producer.at("source_bindings")));
    RETURN_IF_ERROR(check(plan.at("enforcement_receipt")));
    if (request.contains("native_verification"))
      RETURN_IF_ERROR(check(request.at("native_verification")));
    if (plan.at("enforcement_owner") == "oracle.current_builder") {
      RETURN_IF_ERROR(ExpandedRunRequire(
          plan.at("enforcement_receipt") == request.at("native_verification"),
          "the builder enforcement binding differs"));
    } else {
      RETURN_IF_ERROR(
          ExpandedRunRequire(plan.at("enforcement_owner") == "legacy_producer",
                             "the enforcement owner is unsupported"));
      RETURN_IF_ERROR(
          same_path(plan.at("enforcement_receipt").at("path"), future_proof));
    }

    const auto receipt_path = descriptor + ".native-save.json";
    RETURN_IF_ERROR(
        same_path(live.at("save_receipt").at("path"), receipt_path));
    RETURN_IF_ERROR(same_path(live.at("save_context").at("path"),
                              ExpandedRunPathText(authority.path)));
    ASSIGN_OR_RETURN(const auto receipt, load(receipt_path));
    ASSIGN_OR_RETURN(const auto context,
                     load(ExpandedRunPathText(authority.path)));
    RETURN_IF_ERROR(ExpandedRunRequire(
        receipt.at("kind") == "yaze.native_save.v1" &&
            receipt.at("bindings_complete") == true &&
            receipt.at("binding_errors") == Json::array() &&
            live.at("generation").is_number_unsigned() &&
            live.at("generation").get<uint64_t>() > 0 &&
            live.at("operation_id").is_string() &&
            !live.at("operation_id").get_ref<const std::string&>().empty() &&
            receipt.at("generation") == live.at("generation") &&
            receipt.at("operation_id") == live.at("operation_id") &&
            context.at("kind") == "yaze.native_save_context.v1" &&
            context.at("state") == "committed" &&
            context.at("native_commit").at("generation") ==
                live.at("generation") &&
            context.at("native_commit").at("operation_id") ==
                live.at("operation_id"),
        "native Save completion or current context differs"));
    RETURN_IF_ERROR(same_path(receipt.at("receipt_path"), receipt_path));
    RETURN_IF_ERROR(same_path(context.at("native_commit").at("receipt_path"),
                              receipt_path));
    RETURN_IF_ERROR(same_path(context.at("editing_source_path"),
                              authority.editing_source_path));
    RETURN_IF_ERROR(same_path(context.at("project_path"), descriptor));
    RETURN_IF_ERROR(same_path(context.at("rom_path"), rom));
    const Json* saved_producer = nullptr;
    for (const auto& row : receipt.at("artifacts")) {
      if (row.at("role") == "producer")
        saved_producer = &row;
    }
    RETURN_IF_ERROR(ExpandedRunRequire(
        saved_producer != nullptr &&
            context.at("producer") == *saved_producer &&
            saved_producer->at("sha256") == producer.at("editor").at("sha256"),
        "native Save and context producers differ"));
    ASSIGN_OR_RETURN(const auto editor_path,
                     ExpandedRunCanonical(
                         producer.at("editor").at("path").get<std::string>()));
    RETURN_IF_ERROR(same_path(saved_producer->at("path"), editor_path));
    ASSIGN_OR_RETURN(const auto saved_descriptor, read_text(descriptor));
    RETURN_IF_ERROR(ValidateSavedSourceBindings(saved_descriptor));
    for (const auto& binding : observed)
      RETURN_IF_ERROR(check_file(binding));
    if (evidence_paths) {
      std::vector<std::string> paths;
      paths.reserve(observed.size());
      for (const auto& binding : observed)
        paths.push_back(binding.at("path").get<std::string>());
      *evidence_paths = std::move(paths);
    }
    return std::optional<std::string>(candidate);
  } catch (const std::exception& error) {
    return ExpandedRunError(
        std::string("invalid or incomplete build evidence: ") + error.what());
  }
#endif
}
absl::Status YazeProject::SaveAs(const std::string& new_path) {
  if (!graphics_sheets.source_spec.empty() ||
      !graphics_sheets.source_spec_sha1.empty()) {
    std::error_code old_error, new_error;
    const auto old_owner =
        std::filesystem::weakly_canonical(filepath, old_error);
    const auto new_owner =
        std::filesystem::weakly_canonical(new_path, new_error);
    if (old_error || new_error || old_owner != new_owner)
      return absl::FailedPreconditionError(
          "Graphics source Save As requires an independent source owner");
  }
  std::string old_filepath = filepath;
  const RomWritePolicy old_write_policy = rom_metadata.write_policy;
  filepath = new_path;
  NormalizePrivateDraftWritePolicy();

  auto status = Save();
  if (!status.ok()) {
    filepath = old_filepath;  // Restore on failure
    rom_metadata.write_policy = old_write_policy;
  }

  return status;
}

bool YazeProject::IsOracleCompatible() const {
  return hack_manifest.loaded() &&
         (hack_manifest.oracle_progression_state().has_value() ||
          ToLowerCopy(hack_manifest.hack_name()).find("oracle") !=
              std::string::npos);
}

absl::Status YazeProject::SaveAsWithLyraTerrain(
    const std::string& new_path, const core::LyraTerrainDocument& terrain,
    const std::optional<std::string>& expected_source_bytes) {
  if (!graphics_sheets.source_spec.empty() ||
      !graphics_sheets.source_spec_sha1.empty())
    return absl::FailedPreconditionError(
        "Graphics source Save As requires an independent source owner");
#ifdef __EMSCRIPTEN__
  return absl::UnimplementedError(
      "Saving an independent Lyra project copy requires filesystem storage");
#else
  namespace fs = std::filesystem;
  if (!project_opened() || lyra_terrain_file.empty() || new_path.empty()) {
    return absl::FailedPreconditionError(
        "An open project and Lyra terrain are required for Save As");
  }
  auto read =
      [](const fs::path& path) -> absl::StatusOr<std::optional<std::string>> {
    std::error_code ec;
    if (!fs::exists(path, ec) && !ec) {
      return std::nullopt;
    }
    if (ec || !fs::is_regular_file(path, ec) || ec ||
        fs::file_size(path, ec) > 16 * 1024 * 1024 || ec) {
      return absl::FailedPreconditionError(
          "Project Save As source or destination is not a readable file");
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
      return absl::PermissionDeniedError("Cannot read project Save As file");
    }
    std::string bytes{std::istreambuf_iterator<char>(stream), {}};
    if (stream.bad()) {
      return absl::DataLossError(
          "Could not finish reading project Save As file");
    }
    return std::optional<std::string>(std::move(bytes));
  };

  auto candidate = *this;
  // Preserve the original meaning of every relative asset before relocating.
  candidate.NormalizePathsToAbsolute();
  std::error_code ec;
  const fs::path source_project = fs::absolute(candidate.filepath, ec);
  if (ec) {
    return absl::InvalidArgumentError("Cannot resolve the source project path");
  }
  const fs::path source_terrain = candidate.lyra_terrain_file;
  const fs::path destination = fs::absolute(new_path, ec).lexically_normal();
  if (ec) {
    return absl::InvalidArgumentError(
        "Cannot resolve the project Save As path");
  }
  fs::path destination_terrain = destination;
  destination_terrain.replace_extension(".lyra-terrain.json");
  candidate.filepath = destination.string();
  candidate.lyra_terrain_file = destination_terrain.string();
  candidate.NormalizePrivateDraftWritePolicy();

  const std::vector<fs::path> targets = {destination, destination_terrain};
  std::vector<fs::path> read_only_targets = {source_project, source_terrain};
  if (!candidate.rom_filename.empty()) {
    read_only_targets.push_back(candidate.rom_filename);
  }
  if (!candidate.lyra_build_request_file.empty()) {
    read_only_targets.push_back(candidate.lyra_build_request_file);
  }
  for (const auto& reference : {candidate.native_save_producer_file,
                                candidate.native_save_transfer_proof_file,
                                candidate.native_save_receipt_file}) {
    if (!reference.empty()) {
      read_only_targets.push_back(reference);
    }
  }
  ASSIGN_OR_RETURN(
      auto lock,
      core::AcquireSourceArtifactPublicationLock(
          targets, {"Lyra project", "Lyra project files"}, read_only_targets));
  ASSIGN_OR_RETURN(auto original_project, read(source_project));
  if (!original_project) {
    return absl::NotFoundError("The original project file is missing");
  }
  ASSIGN_OR_RETURN(auto original_terrain, read(source_terrain));
  if (original_terrain != expected_source_bytes) {
    return absl::FailedPreconditionError(
        "Lyra terrain changed on disk; refusing stale Save As");
  }
  ASSIGN_OR_RETURN(auto previous_destination, read(destination));
  ASSIGN_OR_RETURN(auto previous_terrain, read(destination_terrain));
  if (previous_terrain) {
    return absl::AlreadyExistsError(
        "The destination project already owns Lyra terrain; choose another "
        "project name");
  }
  auto now =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::stringstream timestamp;
  timestamp << std::put_time(std::localtime(&now), "%Y-%m-%d %H:%M:%S");
  candidate.metadata.last_modified = timestamp.str();
  if (candidate.music_persistence.storage_key.empty()) {
    candidate.music_persistence.storage_key = candidate.MakeStorageKey("music");
  }
  ASSIGN_OR_RETURN(auto descriptor, candidate.SerializeToString());
  const std::string terrain_bytes = terrain.Serialize();
  RETURN_IF_ERROR(core::PublishSourceArtifacts(
      *lock,
      {{source_project, original_project, *original_project},
       {destination, previous_destination, descriptor},
       {destination_terrain, std::nullopt, terrain_bytes}},
      core::ComputeSourceArtifactSha256(*original_project),
      [&]() -> absl::Status {
        ASSIGN_OR_RETURN(auto source_after, read(source_terrain));
        if (source_after != expected_source_bytes) {
          return absl::FailedPreconditionError(
              "Lyra terrain changed during Save As");
        }
        ASSIGN_OR_RETURN(auto saved, read(destination_terrain));
        if (!saved) {
          return absl::DataLossError("Saved Lyra terrain is missing");
        }
        return core::LyraTerrainDocument::Parse(*saved, terrain.profile())
            .status();
      }));
  candidate.RecordSavedDescriptorBaseline(descriptor, destination.string());
  *this = std::move(candidate);
  return absl::OkStatus();
#endif
}

std::string YazeProject::MakeStorageKey(absl::string_view suffix) const {
  std::string base;
  if (!metadata.project_id.empty()) {
    base = metadata.project_id;
  } else if (!name.empty()) {
    base = name;
  } else if (!filepath.empty()) {
    base = std::filesystem::path(filepath).stem().string();
  }
  base = SanitizeStorageKey(base);
  if (suffix.empty()) {
    return base;
  }
  return absl::StrFormat("%s_%s", base, suffix);
}

absl::Status YazeProject::Validate() const {
  std::vector<std::string> errors;

  if (name.empty())
    errors.push_back("Project name is required");
  if (filepath.empty())
    errors.push_back("Project file path is required");
  if (rom_filename.empty())
    errors.push_back("ROM file is required");

#ifndef __EMSCRIPTEN__
  // Check if files exist
  if (!rom_filename.empty() &&
      !std::filesystem::exists(GetAbsolutePath(rom_filename))) {
    errors.push_back("ROM file does not exist: " + rom_filename);
  }

  if (!code_folder.empty() &&
      !std::filesystem::exists(GetAbsolutePath(code_folder))) {
    errors.push_back("Code folder does not exist: " + code_folder);
  }

  if (!labels_filename.empty() &&
      !std::filesystem::exists(GetAbsolutePath(labels_filename))) {
    errors.push_back("Labels file does not exist: " + labels_filename);
  }

  if (!hack_manifest_file.empty()) {
    if (!std::filesystem::exists(GetAbsolutePath(hack_manifest_file))) {
      errors.push_back("Hack manifest file does not exist: " +
                       hack_manifest_file);
    } else if (!hack_manifest.loaded()) {
      errors.push_back("Hack manifest file failed to load: " +
                       hack_manifest_file);
    }
  }
#endif  // __EMSCRIPTEN__

  if (!errors.empty()) {
    return absl::InvalidArgumentError(absl::StrJoin(errors, "; "));
  }

  return absl::OkStatus();
}

std::vector<std::string> YazeProject::GetMissingFiles() const {
  std::vector<std::string> missing;

#ifndef __EMSCRIPTEN__
  if (!rom_filename.empty() &&
      !std::filesystem::exists(GetAbsolutePath(rom_filename))) {
    missing.push_back(rom_filename);
  }
  if (!labels_filename.empty() &&
      !std::filesystem::exists(GetAbsolutePath(labels_filename))) {
    missing.push_back(labels_filename);
  }
  if (!symbols_filename.empty() &&
      !std::filesystem::exists(GetAbsolutePath(symbols_filename))) {
    missing.push_back(symbols_filename);
  }
  if (!hack_manifest_file.empty() &&
      !std::filesystem::exists(GetAbsolutePath(hack_manifest_file))) {
    missing.push_back(hack_manifest_file);
  }
#endif  // __EMSCRIPTEN__

  return missing;
}

absl::Status YazeProject::RepairProject() {
#ifdef __EMSCRIPTEN__
  // In the web build, filesystem layout is virtual; nothing to repair eagerly.
  return absl::OkStatus();
#else
  // Create missing directories
  std::vector<std::string> folders = {code_folder, assets_folder,
                                      patches_folder, rom_backup_folder,
                                      output_folder};

  for (const auto& folder : folders) {
    if (!folder.empty()) {
      std::filesystem::path abs_path = GetAbsolutePath(folder);
      if (!std::filesystem::exists(abs_path)) {
        std::filesystem::create_directories(abs_path);
      }
    }
  }

  // Create missing files with defaults
  if (!labels_filename.empty()) {
    std::filesystem::path abs_labels = GetAbsolutePath(labels_filename);
    if (!std::filesystem::exists(abs_labels)) {
      std::ofstream labels_file(abs_labels);
      labels_file << "# yaze Resource Labels\n";
      labels_file << "# Format: [type] key=value\n\n";
      labels_file.close();
    }
  }

  return absl::OkStatus();
#endif
}

std::string YazeProject::GetDisplayName() const {
  if (!metadata.description.empty()) {
    return metadata.description;
  }
  return name.empty() ? "Untitled Project" : name;
}

std::string YazeProject::GetRelativePath(
    const std::string& absolute_path) const {
  if (absolute_path.empty() || filepath.empty())
    return absolute_path;

  std::filesystem::path project_dir =
      std::filesystem::path(filepath).parent_path();
  std::filesystem::path abs_path(absolute_path);

  try {
    std::filesystem::path relative =
        std::filesystem::relative(abs_path.lexically_normal(), project_dir);
    // Persist relative paths in a platform-neutral format for project files.
    return relative.generic_string();
  } catch (...) {
    // Return normalized absolute path if relative conversion fails.
    return abs_path.lexically_normal().generic_string();
  }
}

std::string YazeProject::GetAbsolutePath(
    const std::string& relative_path) const {
  if (relative_path.empty() || filepath.empty())
    return relative_path;

  std::filesystem::path project_dir =
      std::filesystem::path(filepath).parent_path();
  std::filesystem::path abs_path(relative_path);
  if (abs_path.is_absolute()) {
    abs_path = abs_path.lexically_normal();
    abs_path.make_preferred();
    return abs_path.string();
  }
  abs_path = (project_dir / abs_path).lexically_normal();
  abs_path.make_preferred();

  return abs_path.string();
}

void YazeProject::NormalizePathsToAbsolute() {
#ifdef __EMSCRIPTEN__
  // Web builds rely on a virtual filesystem and often use relative paths.
  return;
#endif
  if (filepath.empty()) {
    return;
  }

  auto normalize = [this](std::string* path) {
    if (!path || path->empty()) {
      return;
    }
    *path = GetAbsolutePath(*path);
  };

  normalize(&rom_filename);
  normalize(&rom_backup_folder);
  normalize(&code_folder);
  normalize(&assets_folder);
  normalize(&patches_folder);
  normalize(&labels_filename);
  normalize(&symbols_filename);
  normalize(&custom_objects_folder);
  normalize(&hack_manifest_file);
  normalize(&sprite_catalog_file);
  normalize(&sprite_source_root);
  normalize(&overworld_graphics_preview);
  normalize(&overworld_shape_presets);
  normalize(&overworld_scratch);
  for (auto& book : overworld_reference_books)
    normalize(&book);
  normalize(&overworld_flight_paths);
  normalize(&sprite_requirements_file);
  normalize(&dungeon_tile_patterns);
  normalize(&custom_collision_json);
  normalize(&terrain_catalog_file);
  normalize(&lyra_terrain_file);
  normalize(&lyra_build_request_file);
  normalize(&native_save_producer_file);
  normalize(&native_save_transfer_proof_file);
  normalize(&native_save_receipt_file);
  normalize(&palette_catalog_file);
  normalize(&art_catalog_file);
  for (auto& asset : sprite_assets) {
    normalize(&asset.zsm_path);
    for (auto& source : asset.graphics_sources) {
      if (source.kind == "bin") {
        normalize(&source.path);
      }
    }
  }
  normalize(&output_folder);

  for (auto& rom_path : additional_roms) {
    if (!rom_path.empty()) {
      rom_path = GetAbsolutePath(rom_path);
    }
  }
}

std::vector<std::string> YazeProject::AtlasAnnotationPaths() const {
  std::vector<std::string> paths;
  paths.reserve(atlas.annotations.size());
  for (const auto& path : atlas.annotations) {
    paths.push_back(GetAbsolutePath(path));
  }
  return paths;
}

std::string YazeProject::AtlasSymbolsPath() const {
  return GetAbsolutePath(atlas.symbols);
}

std::string YazeProject::PlanningFilePath() const {
  return GetAbsolutePath(planning.file);
}

std::string YazeProject::PlanningQueueFilePath() const {
  return GetAbsolutePath(planning.queue_file);
}

std::string YazeProject::PlanningLocksFilePath() const {
  return GetAbsolutePath(planning.locks_file);
}

std::string YazeProject::ReviewBoardsDirectoryPath() const {
  if (!planning.review_boards_dir.empty()) {
    return GetAbsolutePath(planning.review_boards_dir);
  }
  if (!workspace_folders.app_data_folder.empty()) {
    std::filesystem::path dir = std::filesystem::path(GetAbsolutePath(
                                    workspace_folders.app_data_folder)) /
                                "review_boards";
    dir = dir.lexically_normal();
    dir.make_preferred();
    return dir.string();
  }
  return {};
}

std::string YazeProject::ProposalsDirectoryPath() const {
  if (!planning.proposals_dir.empty()) {
    return GetAbsolutePath(planning.proposals_dir);
  }
  if (!workspace_folders.proposal_folder.empty()) {
    return GetAbsolutePath(workspace_folders.proposal_folder);
  }
  return {};
}

std::string YazeProject::PlanningCheckpointsFilePath() const {
  return GetAbsolutePath(planning.checkpoints_file);
}

std::string YazeProject::PlanningExpectationsFilePath() const {
  return GetAbsolutePath(planning.expectations_file);
}

std::string YazeProject::OverworldShapePresetsPath() const {
  if (!overworld_shape_presets.empty()) {
    return GetAbsolutePath(overworld_shape_presets);
  }
  if (filepath.empty()) {
    return {};
  }
  std::filesystem::path default_path =
      std::filesystem::path(filepath).parent_path() /
      "overworld_shape_presets.json";
  default_path = default_path.lexically_normal();
  default_path.make_preferred();
  return default_path.string();
}

std::string YazeProject::OverworldScratchPath() const {
  if (!overworld_scratch.empty()) {
    return GetAbsolutePath(overworld_scratch);
  }
  if (!code_folder.empty()) {
    std::filesystem::path default_path =
        std::filesystem::path(GetAbsolutePath(code_folder)) / "Overworld" /
        "scratch_sets.json";
    default_path = default_path.lexically_normal();
    default_path.make_preferred();
    return default_path.string();
  }
  if (filepath.empty()) {
    return {};
  }
  std::filesystem::path default_path =
      std::filesystem::path(filepath).parent_path() /
      "overworld_scratch_sets.json";
  default_path = default_path.lexically_normal();
  default_path.make_preferred();
  return default_path.string();
}

std::string YazeProject::OverworldFlightPathsPath() const {
  if (!overworld_flight_paths.empty()) {
    return GetAbsolutePath(overworld_flight_paths);
  }
  if (!code_folder.empty()) {
    std::filesystem::path candidate =
        std::filesystem::path(GetAbsolutePath(code_folder)) / "Data" /
        "overworld" / "magic_bean_spots.json";
    candidate = candidate.lexically_normal();
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      candidate.make_preferred();
      return candidate.string();
    }
  }
  return {};
}

std::string YazeProject::SpriteRequirementsPath() const {
  if (!sprite_requirements_file.empty()) {
    return GetAbsolutePath(sprite_requirements_file);
  }
  if (!code_folder.empty()) {
    std::filesystem::path candidate =
        std::filesystem::path(GetAbsolutePath(code_folder)) / "Data" / "qa" /
        "sprite_requirements.json";
    candidate = candidate.lexically_normal();
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      candidate.make_preferred();
      return candidate.string();
    }
  }
  return {};
}

std::string YazeProject::ResolveConfiguredOutputRomPath() const {
  namespace fs = std::filesystem;
  const auto is_regular_file = [](const fs::path& path) {
    std::error_code ec;
    return !path.empty() && fs::is_regular_file(path, ec) && !ec;
  };
  const auto same_file = [](const fs::path& lhs, const fs::path& rhs) {
    if (lhs.empty() || rhs.empty()) {
      return false;
    }
    if (lhs.lexically_normal() == rhs.lexically_normal()) {
      return true;
    }
    std::error_code ec;
    return fs::equivalent(lhs, rhs, ec) && !ec;
  };

  const fs::path active_rom_path =
      rom_filename.empty() ? fs::path{}
                           : fs::path(GetAbsolutePath(rom_filename));

  auto accept_candidate = [&](const fs::path& raw_path) -> std::string {
    fs::path candidate = raw_path.lexically_normal();
    if (!is_regular_file(candidate)) {
      return {};
    }
    if (!active_rom_path.empty() && same_file(candidate, active_rom_path)) {
      return {};
    }
    candidate.make_preferred();
    return candidate.string();
  };

  if (hack_manifest.loaded()) {
    const auto& pipeline = hack_manifest.build_pipeline();
    if (!pipeline.patched_rom.empty()) {
      bool manifest_matches_project = true;
      if (!pipeline.dev_rom.empty() && !active_rom_path.empty()) {
        const fs::path manifest_dev(GetAbsolutePath(pipeline.dev_rom));
        if (is_regular_file(manifest_dev) && is_regular_file(active_rom_path) &&
            !same_file(manifest_dev, active_rom_path)) {
          manifest_matches_project = false;
        }
      }
      if (manifest_matches_project) {
        if (auto found =
                accept_candidate(GetAbsolutePath(pipeline.patched_rom));
            !found.empty()) {
          return found;
        }
        if (!hack_manifest_file.empty()) {
          const fs::path manifest_dir =
              fs::path(GetAbsolutePath(hack_manifest_file)).parent_path();
          if (auto found =
                  accept_candidate(manifest_dir / pipeline.patched_rom);
              !found.empty()) {
            return found;
          }
        }
        if (!code_folder.empty()) {
          const fs::path code_dir(GetAbsolutePath(code_folder));
          if (auto found = accept_candidate(code_dir / pipeline.patched_rom);
              !found.empty()) {
            return found;
          }
        }
      }
    }
  }

  if (!build_target.empty()) {
    if (auto found = accept_candidate(GetAbsolutePath(build_target));
        !found.empty()) {
      return found;
    }
  }

  if (!output_folder.empty()) {
    const fs::path output_dir(GetAbsolutePath(output_folder));
    std::error_code dir_ec;
    if (fs::is_directory(output_dir, dir_ec) && !dir_ec) {
      if (!symbols_filename.empty()) {
        const std::string stem = fs::path(symbols_filename).stem().string();
        if (!stem.empty()) {
          for (const char* ext : {".sfc", ".smc"}) {
            if (auto found = accept_candidate(output_dir / (stem + ext));
                !found.empty()) {
              return found;
            }
          }
        }
      }
      if (!name.empty()) {
        for (const char* ext : {".sfc", ".smc"}) {
          if (auto found = accept_candidate(output_dir / (name + ext));
              !found.empty()) {
            return found;
          }
        }
      }
      std::vector<std::string> rom_candidates;
      for (const auto& entry : fs::directory_iterator(output_dir, dir_ec)) {
        if (dir_ec || !entry.is_regular_file(dir_ec)) {
          continue;
        }
        const std::string ext = ToLowerCopy(entry.path().extension().string());
        if (ext != ".sfc" && ext != ".smc") {
          continue;
        }
        if (auto found = accept_candidate(entry.path()); !found.empty()) {
          rom_candidates.push_back(std::move(found));
        }
      }
      if (rom_candidates.size() == 1) {
        return rom_candidates.front();
      }
    }
  }

  return {};
}

bool YazeProject::IsEmpty() const {
  return name.empty() && rom_filename.empty() && code_folder.empty();
}

absl::Status YazeProject::ImportFromZScreamFormat(
    const std::string& project_path) {
  // TODO: Implement ZScream format parsing when format specification is
  // available For now, create a basic project that can be manually configured

  std::filesystem::path zs_path(project_path);
  name = zs_path.stem().string() + "_imported";
  zscream_project_file = project_path;

  InitializeDefaults();

  return absl::OkStatus();
}

void YazeProject::ReloadHackManifest() {
  TryLoadHackManifest();
}

std::filesystem::path YazeProject::ResolvePlanningDirectory() const {
  auto check_base =
      [](const std::filesystem::path& base) -> std::filesystem::path {
    if (base.empty()) {
      return {};
    }
    const auto planning = base / "Docs" / "Dev" / "Planning";
    std::error_code ec;
    return std::filesystem::exists(planning, ec) ? planning
                                                 : std::filesystem::path{};
  };

  if (!code_folder.empty()) {
    if (auto dir =
            check_base(std::filesystem::path(GetAbsolutePath(code_folder)));
        !dir.empty()) {
      return dir;
    }
  }
  if (!hack_manifest_file.empty()) {
    const auto manifest_path =
        std::filesystem::path(GetAbsolutePath(hack_manifest_file));
    if (auto dir = check_base(manifest_path.parent_path()); !dir.empty()) {
      return dir;
    }
  }
  if (!filepath.empty()) {
    if (auto dir = check_base(std::filesystem::path(filepath).parent_path());
        !dir.empty()) {
      return dir;
    }
  }
  return {};
}

bool YazeProject::ReloadProjectRegistry() {
  const auto planning_dir = ResolvePlanningDirectory();
  if (planning_dir.empty()) {
    return false;
  }
  const auto base = planning_dir.parent_path().parent_path().parent_path();
  const auto previous_labels =
      hack_manifest.project_registry().all_resource_labels;
  auto status = hack_manifest.LoadProjectRegistry(base.string());
  if (!status.ok()) {
    LOG_WARN("Project", "Failed to reload project registry from %s: %s",
             base.string().c_str(), std::string(status.message()).c_str());
    return false;
  }

  for (const auto& [type_key, old_labels] : previous_labels) {
    auto type_it = resource_labels.find(type_key);
    if (type_it == resource_labels.end()) {
      continue;
    }
    for (const auto& [id_str, old_label] : old_labels) {
      auto entry_it = type_it->second.find(id_str);
      if (entry_it != type_it->second.end() && entry_it->second == old_label) {
        type_it->second.erase(entry_it);
      }
    }
    if (type_it->second.empty()) {
      resource_labels.erase(type_it);
    }
  }

  for (const auto& [type_key, new_labels] :
       hack_manifest.project_registry().all_resource_labels) {
    auto& type_map = resource_labels[type_key];
    for (const auto& [id_str, new_label] : new_labels) {
      if (!type_map.contains(id_str)) {
        type_map[id_str] = new_label;
      }
    }
  }
  return true;
}

void YazeProject::ReloadZ3dkSettings() {
  TryLoadZ3dkConfig();
}

std::string YazeProject::GetZ3dkArtifactPath(
    absl::string_view artifact_name) const {
  std::filesystem::path base_dir;
  if (!output_folder.empty()) {
    base_dir = output_folder;
  } else if (!z3dk_settings.config_path.empty()) {
    base_dir = std::filesystem::path(z3dk_settings.config_path).parent_path();
  } else if (!code_folder.empty()) {
    base_dir = code_folder;
  } else if (!filepath.empty()) {
    base_dir = std::filesystem::path(filepath).parent_path();
  }

  if (base_dir.empty()) {
    return std::string(artifact_name);
  }
  return (base_dir / std::string(artifact_name)).lexically_normal().string();
}

void YazeProject::TryLoadZ3dkConfig() {
  z3dk_settings = Z3dkSettings{};

#if defined(YAZE_WITH_Z3DK) && __has_include("z3dk_core/config.h")
  std::vector<std::filesystem::path> candidates;
  auto add_candidate = [&candidates](const std::filesystem::path& candidate) {
    if (candidate.empty()) {
      return;
    }
    auto normalized = candidate.lexically_normal();
    if (std::find(candidates.begin(), candidates.end(), normalized) ==
        candidates.end()) {
      candidates.push_back(normalized);
    }
  };

  if (!code_folder.empty()) {
    std::filesystem::path code_path(code_folder);
    if (!std::filesystem::is_directory(code_path)) {
      code_path = code_path.parent_path();
    }
    add_candidate(code_path / "z3dk.toml");
  }

  if (!hack_manifest_file.empty()) {
    add_candidate(std::filesystem::path(hack_manifest_file).parent_path() /
                  "z3dk.toml");
  }

  if (!filepath.empty()) {
    add_candidate(std::filesystem::path(filepath).parent_path() / "z3dk.toml");
  }

  for (const auto& candidate : candidates) {
    if (!std::filesystem::exists(candidate)) {
      continue;
    }

    std::string error;
    z3dk::Config config = z3dk::LoadConfigFile(candidate.string(), &error);
    if (!error.empty()) {
      LOG_WARN("Project", "Failed to parse z3dk config '%s': %s",
               candidate.string().c_str(), error.c_str());
      continue;
    }

    const std::filesystem::path base_dir = candidate.parent_path();
    z3dk_settings.loaded = true;
    z3dk_settings.config_path = candidate.string();
    if (config.preset.has_value()) {
      z3dk_settings.preset = *config.preset;
    }

    z3dk_settings.include_paths.reserve(config.include_paths.size());
    for (const auto& include_path : config.include_paths) {
      z3dk_settings.include_paths.push_back(
          ResolveOptionalPath(base_dir, include_path));
    }

    z3dk_settings.defines.reserve(config.defines.size());
    for (const auto& define : config.defines) {
      z3dk_settings.defines.push_back(ParseDefineToken(define));
    }

    z3dk_settings.main_files.reserve(config.main_files.size());
    for (const auto& main_file : config.main_files) {
      z3dk_settings.main_files.push_back(
          ResolveOptionalPath(base_dir, main_file));
    }

    if (config.std_includes_path.has_value()) {
      z3dk_settings.std_includes_path =
          ResolveOptionalPath(base_dir, *config.std_includes_path);
    }
    if (config.std_defines_path.has_value()) {
      z3dk_settings.std_defines_path =
          ResolveOptionalPath(base_dir, *config.std_defines_path);
    }
    if (config.mapper.has_value()) {
      z3dk_settings.mapper = *config.mapper;
    }
    if (config.rom_size.has_value()) {
      z3dk_settings.rom_size = *config.rom_size;
    }
    if (config.symbols_format.has_value()) {
      z3dk_settings.symbols_format = *config.symbols_format;
    }
    z3dk_settings.lsp_log_enabled = config.lsp_log_enabled;
    if (config.lsp_log_path.has_value()) {
      z3dk_settings.lsp_log_path =
          ResolveOptionalPath(base_dir, *config.lsp_log_path);
    }

    z3dk_settings.emits.reserve(config.emits.size());
    for (const auto& emit_path : config.emits) {
      z3dk_settings.emits.push_back(ResolveOptionalPath(base_dir, emit_path));
    }

    for (const auto& range : config.prohibited_memory_ranges) {
      z3dk_settings.prohibited_memory_ranges.push_back(
          {.start = range.start, .end = range.end, .reason = range.reason});
    }

    z3dk_settings.warn_unused_symbols =
        config.warn_unused_symbols.value_or(true);
    z3dk_settings.warn_branch_outside_bank =
        config.warn_branch_outside_bank.value_or(true);
    z3dk_settings.warn_unknown_width = config.warn_unknown_width.value_or(true);
    z3dk_settings.warn_org_collision = config.warn_org_collision.value_or(true);
    z3dk_settings.warn_unauthorized_hook =
        config.warn_unauthorized_hook.value_or(true);
    z3dk_settings.warn_stack_balance = config.warn_stack_balance.value_or(true);
    z3dk_settings.warn_hook_return = config.warn_hook_return.value_or(true);

    if (config.rom_path.has_value()) {
      z3dk_settings.rom_path = ResolveOptionalPath(base_dir, *config.rom_path);
    }
    if (config.symbols_path.has_value()) {
      z3dk_settings.symbols_path =
          ResolveOptionalPath(base_dir, *config.symbols_path);
    }

    for (const auto& emit_path : z3dk_settings.emits) {
      const std::string basename = BasenameLower(emit_path);
      if (basename.ends_with(".mlb") &&
          z3dk_settings.artifact_paths.symbols_mlb.empty()) {
        z3dk_settings.artifact_paths.symbols_mlb = emit_path;
      } else if (basename == "sourcemap.json") {
        z3dk_settings.artifact_paths.sourcemap_json = emit_path;
      } else if (basename == "annotations.json") {
        z3dk_settings.artifact_paths.annotations_json = emit_path;
      } else if (basename == "hooks.json") {
        z3dk_settings.artifact_paths.hooks_json = emit_path;
      } else if (basename == "lint.json") {
        z3dk_settings.artifact_paths.lint_json = emit_path;
      }
    }

    if (z3dk_settings.artifact_paths.symbols_mlb.empty()) {
      if (!z3dk_settings.symbols_path.empty() &&
          BasenameLower(z3dk_settings.symbols_path).ends_with(".mlb")) {
        z3dk_settings.artifact_paths.symbols_mlb = z3dk_settings.symbols_path;
      } else {
        z3dk_settings.artifact_paths.symbols_mlb =
            GetZ3dkArtifactPath("symbols.mlb");
      }
    }
    if (z3dk_settings.artifact_paths.sourcemap_json.empty()) {
      z3dk_settings.artifact_paths.sourcemap_json =
          GetZ3dkArtifactPath("sourcemap.json");
    }
    if (z3dk_settings.artifact_paths.annotations_json.empty()) {
      z3dk_settings.artifact_paths.annotations_json =
          GetZ3dkArtifactPath("annotations.json");
    }
    if (z3dk_settings.artifact_paths.hooks_json.empty()) {
      z3dk_settings.artifact_paths.hooks_json =
          GetZ3dkArtifactPath("hooks.json");
    }
    if (z3dk_settings.artifact_paths.lint_json.empty()) {
      z3dk_settings.artifact_paths.lint_json = GetZ3dkArtifactPath("lint.json");
    }

    LOG_INFO("Project",
             "Loaded z3dk config from %s (%zu include paths, %zu defines)",
             z3dk_settings.config_path.c_str(),
             z3dk_settings.include_paths.size(), z3dk_settings.defines.size());
    return;
  }
#endif
}

void YazeProject::TryLoadHackManifest() {
#ifdef __EMSCRIPTEN__
  hack_manifest.Clear();
  zelda3::GetResourceLabels().SetHackManifest(nullptr);
  return;  // Hack manifests not supported in web builds
#endif

  // Clear previous state so we never keep a stale manifest across project loads.
  hack_manifest.Clear();
  zelda3::GetResourceLabels().SetHackManifest(nullptr);

  std::filesystem::path loaded_manifest_path;
  auto load_manifest = [&](const std::filesystem::path& candidate,
                           bool update_project_setting) -> bool {
    if (candidate.empty() || !std::filesystem::exists(candidate)) {
      return false;
    }
    auto status = hack_manifest.LoadFromFile(candidate.string());
    if (!status.ok()) {
      LOG_WARN("Project", "Failed to load hack manifest %s: %s",
               candidate.string().c_str(),
               std::string(status.message()).c_str());
      return false;
    }
    loaded_manifest_path = candidate;
    if (update_project_setting) {
      hack_manifest_file = GetRelativePath(candidate.string());
    }
    LOG_DEBUG("Project", "Loaded hack manifest: %s",
              candidate.string().c_str());
    zelda3::GetResourceLabels().SetHackManifest(&hack_manifest);
    return true;
  };

  // Priority 1: An explicit hack_manifest_file setting is authoritative. Do
  // not silently replace a missing or malformed configured manifest with an
  // auto-discovered file; project validation must surface the bad reference.
  const bool has_explicit_manifest = !hack_manifest_file.empty();
  if (has_explicit_manifest) {
    (void)load_manifest(GetAbsolutePath(hack_manifest_file), false);
  }

  // Priority 2: Auto-discover hack_manifest.json in code_folder.
  if (!has_explicit_manifest && !hack_manifest.loaded() &&
      !code_folder.empty()) {
    auto code_path = GetAbsolutePath(code_folder);
    auto candidate = std::filesystem::path(code_path) / "hack_manifest.json";
    (void)load_manifest(candidate, true);
  }

  // Priority 3: Fallback to the project file directory (or its parent).
  if (!has_explicit_manifest && !hack_manifest.loaded() && !filepath.empty()) {
    const std::filesystem::path project_dir =
        std::filesystem::path(filepath).parent_path();
    (void)load_manifest(project_dir / "hack_manifest.json", true);
    if (!hack_manifest.loaded() && project_dir.has_parent_path()) {
      (void)load_manifest(project_dir.parent_path() / "hack_manifest.json",
                          true);
    }
  }

  if (hack_manifest.loaded()) {
    zelda3::GetResourceLabels().SetHackManifest(&hack_manifest);
  }

  auto planning_base =
      [&](const std::filesystem::path& base) -> std::filesystem::path {
    if (base.empty()) {
      return {};
    }
    const auto planning = base / "Docs" / "Dev" / "Planning";
    std::error_code ec;
    return std::filesystem::exists(planning, ec) ? planning
                                                 : std::filesystem::path{};
  };

  std::filesystem::path planning_dir;
  // Prefer configured code_folder when valid.
  if (!code_folder.empty()) {
    planning_dir =
        planning_base(std::filesystem::path(GetAbsolutePath(code_folder)));
  }

  // Fallback to the manifest directory if code_folder is stale/misconfigured.
  if (planning_dir.empty() && !loaded_manifest_path.empty()) {
    planning_dir = planning_base(loaded_manifest_path.parent_path());
  }

  // Last fallback: project directory.
  if (planning_dir.empty() && !filepath.empty()) {
    planning_dir = planning_base(std::filesystem::path(filepath).parent_path());
  }

  bool registry_loaded = false;
  if (!planning_dir.empty()) {
    const auto base = planning_dir.parent_path().parent_path().parent_path();
    auto status = hack_manifest.LoadProjectRegistry(base.string());
    if (!status.ok()) {
      LOG_WARN("Project", "Failed to load project registry from %s: %s",
               base.string().c_str(), std::string(status.message()).c_str());
    } else {
      registry_loaded = hack_manifest.HasProjectRegistry();
    }
  }

  if (!registry_loaded) {
    if (!hack_manifest.loaded()) {
      return;
    }
    LOG_WARN("Project",
             "Hack manifest loaded but project registry was not found "
             "(code_folder='%s', manifest='%s')",
             code_folder.c_str(), loaded_manifest_path.string().c_str());
    return;
  }

  // Inject all Oracle resource labels into project resource_labels.
  size_t injected = 0;
  for (const auto& [type_key, labels] :
       hack_manifest.project_registry().all_resource_labels) {
    for (const auto& [id_str, label] : labels) {
      resource_labels[type_key][id_str] = label;
      ++injected;
    }
  }
  LOG_DEBUG("Project", "Loaded project registry: %zu resource labels injected",
            injected);
}

void YazeProject::InitializeDefaults() {
  sprite_catalog_file.clear();
  sprite_source_root.clear();
  sprite_assets.clear();
  terrain_catalog_file.clear();
  lyra_terrain_file.clear();
  overlay_terrain.clear();
  minish_terrain.clear();
  lyra_build_request_file.clear();
  native_save_producer_file.clear();
  native_save_transfer_proof_file.clear();
  native_save_receipt_file.clear();
  palette_catalog_file.clear();
  art_catalog_file.clear();
  graphics_sheets = GraphicsSheetSettings{};
  overworld_shape_presets.clear();
  overworld_scratch.clear();
  overworld_reference_books.clear();
  overworld_flight_paths.clear();
  sprite_requirements_file.clear();
  dungeon_tile_patterns.clear();
  if (metadata.project_id.empty()) {
    metadata.project_id = GenerateProjectId();
  }

  // Initialize default feature flags
  feature_flags.overworld.kLoadCustomOverworld = false;
  feature_flags.overworld.kApplyZSCustomOverworldASM = false;
  feature_flags.kSaveDungeonMaps = true;
  feature_flags.dungeon.kSaveObjects = true;
  feature_flags.dungeon.kSaveSprites = true;
  feature_flags.dungeon.kSaveRoomHeaders = true;
  feature_flags.dungeon.kSaveTorches = true;
  feature_flags.dungeon.kSavePits = true;
  feature_flags.dungeon.kSaveBlocks = true;
  feature_flags.dungeon.kSaveCollision = true;
  feature_flags.dungeon.kSaveChests = true;
  feature_flags.dungeon.kSavePotItems = true;
  feature_flags.dungeon.kSaveEntrances = true;
  feature_flags.dungeon.kSavePalettes = true;
  feature_flags.kSaveGraphicsSheet = true;
  // REMOVED: kLogInstructions (deprecated)

  // Initialize default workspace settings
  workspace_settings.font_global_scale = 1.0f;
  workspace_settings.dark_mode = true;
  workspace_settings.ui_theme = "default";
  workspace_settings.autosave_enabled = true;
  workspace_settings.autosave_interval_secs = 300.0f;  // 5 minutes
  workspace_settings.backup_on_save = true;
  workspace_settings.backup_retention_count = 20;
  workspace_settings.backup_keep_daily = true;
  workspace_settings.backup_keep_daily_days = 14;
  workspace_settings.show_grid = true;
  workspace_settings.show_collision = false;

  // Initialize default dungeon overlay settings (minecart tracks)
  dungeon_overlay.track_tiles.clear();
  for (uint16_t tile = 0xB0; tile <= 0xBE; ++tile) {
    dungeon_overlay.track_tiles.push_back(tile);
  }
  dungeon_overlay.track_stop_tiles = {0xB7, 0xB8, 0xB9, 0xBA};
  dungeon_overlay.track_switch_tiles = {0xD0, 0xD1, 0xD2, 0xD3};
  dungeon_overlay.track_object_ids = {0x31};
  dungeon_overlay.minecart_sprite_ids = {0xA3};

  rom_metadata.role = RomRole::kDev;
  rom_metadata.expected_hash.clear();
  rom_metadata.write_policy = RomWritePolicy::kWarn;

  // Initialize default build configurations
  build_configurations = {"Debug", "Release", "Distribution"};
  build_target.clear();
  run_script.clear();
  asm_entry_point = "asm/main.asm";
  asm_sources = {"asm"};
  last_build_hash.clear();
  build_number = 0;

  track_changes = true;

  music_persistence.persist_custom_music = true;
  music_persistence.storage_key = MakeStorageKey("music");
  music_persistence.last_saved_at.clear();

  if (metadata.created_by.empty()) {
    metadata.created_by = "YAZE";
  }
}

std::string YazeProject::GenerateProjectId() const {
  auto now = std::chrono::system_clock::now().time_since_epoch();
  auto timestamp =
      std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
  return absl::StrFormat("yaze_project_%lld", timestamp);
}

const char* CapabilityTierName(ProjectCapabilityTier tier) {
  switch (tier) {
    case ProjectCapabilityTier::kVanilla:
      return "Vanilla ALTTP";
    case ProjectCapabilityTier::kZScreamCompatible:
      return "ZScream-Compatible";
    case ProjectCapabilityTier::kYazeExpanded:
      return "Yaze Expanded";
    case ProjectCapabilityTier::kCustom:
    default:
      return "Custom";
  }
}

ProjectCapabilityTier InferCapabilityTier(
    const core::FeatureFlags::Flags& flags) {
  const bool has_any_expanded =
      flags.overworld.kEnableSpecialWorldExpansion ||
      flags.kEnableExpandedGraphicsSheets || flags.kEnableExpandedEntrances ||
      flags.kEnableExpandedTransports || flags.kEnableCompiledWallKits ||
      flags.kEnableCustomObjects;
  const bool has_full_expanded =
      flags.overworld.kLoadCustomOverworld &&
      flags.overworld.kEnableSpecialWorldExpansion &&
      flags.kEnableExpandedGraphicsSheets && flags.kEnableExpandedEntrances &&
      flags.kEnableExpandedTransports && flags.kEnableCompiledWallKits &&
      flags.kEnableCustomObjects;
  if (has_full_expanded) {
    return ProjectCapabilityTier::kYazeExpanded;
  }
  if (!flags.overworld.kLoadCustomOverworld && !has_any_expanded) {
    return ProjectCapabilityTier::kVanilla;
  }
  if (flags.overworld.kLoadCustomOverworld && !has_any_expanded) {
    return ProjectCapabilityTier::kZScreamCompatible;
  }
  return ProjectCapabilityTier::kCustom;
}

void ApplyCapabilityTier(ProjectCapabilityTier tier,
                         core::FeatureFlags::Flags* flags) {
  if (flags == nullptr) {
    return;
  }
  switch (tier) {
    case ProjectCapabilityTier::kVanilla:
      flags->overworld.kLoadCustomOverworld = false;
      flags->overworld.kApplyZSCustomOverworldASM = false;
      flags->overworld.kEnableSpecialWorldExpansion = false;
      flags->overworld.kSaveOverworldMaps = true;
      flags->overworld.kSaveOverworldEntrances = true;
      flags->overworld.kSaveOverworldExits = true;
      flags->overworld.kSaveOverworldItems = true;
      flags->kEnableExpandedGraphicsSheets = false;
      flags->kEnableExpandedEntrances = false;
      flags->kEnableExpandedTransports = false;
      flags->kEnableCompiledWallKits = false;
      flags->kEnableCustomObjects = false;
      break;
    case ProjectCapabilityTier::kZScreamCompatible:
      flags->overworld.kApplyZSCustomOverworldASM = false;
      flags->overworld.kLoadCustomOverworld = true;
      flags->overworld.kEnableSpecialWorldExpansion = false;
      flags->overworld.kSaveOverworldMaps = true;
      flags->overworld.kSaveOverworldEntrances = true;
      flags->overworld.kSaveOverworldExits = true;
      flags->overworld.kSaveOverworldItems = true;
      flags->overworld.kSaveOverworldProperties = true;
      flags->kSaveAllPalettes = true;
      flags->kSaveGfxGroups = true;
      flags->kSaveDungeonMaps = true;
      flags->kSaveGraphicsSheet = true;
      flags->kEnableExpandedGraphicsSheets = false;
      flags->kEnableExpandedEntrances = false;
      flags->kEnableExpandedTransports = false;
      flags->kEnableCompiledWallKits = false;
      flags->kEnableCustomObjects = false;
      break;
    case ProjectCapabilityTier::kYazeExpanded:
      flags->overworld.kLoadCustomOverworld = true;
      flags->overworld.kEnableSpecialWorldExpansion = true;
      flags->overworld.kSaveOverworldMaps = true;
      flags->overworld.kSaveOverworldEntrances = true;
      flags->overworld.kSaveOverworldExits = true;
      flags->overworld.kSaveOverworldItems = true;
      flags->overworld.kSaveOverworldProperties = true;
      flags->kSaveAllPalettes = true;
      flags->kSaveGfxGroups = true;
      flags->kSaveDungeonMaps = true;
      flags->kSaveGraphicsSheet = true;
      flags->kEnableExpandedGraphicsSheets = true;
      flags->kEnableExpandedEntrances = true;
      flags->kEnableExpandedTransports = true;
      flags->kEnableCompiledWallKits = true;
      flags->kEnableCustomObjects = true;
      flags->dungeon.kSaveCollision = true;
      flags->dungeon.kSaveWaterFillZones = true;
      break;
    case ProjectCapabilityTier::kCustom:
    default:
      break;
  }
}

}  // namespace project
}  // namespace yaze
