import Foundation
import Combine

extension Notification.Name {
  static let yazeSettingsReload = Notification.Name("yaze.settings.reload")
}

struct YazeSettings: Codable {
  struct General: Codable {
    var fontGlobalScale: Double = 1.0
    var backupRom: Bool = false
    var saveNewAuto: Bool = true
    var autosaveEnabled: Bool = true
    var autosaveInterval: Double = 300.0
    var recentFilesLimit: Int = 10
    var lastRomPath: String = ""
    var lastProjectPath: String = ""
    var showWelcomeOnStartup: Bool = true
    var restoreLastSession: Bool = true
    var preferHmagicSpriteNames: Bool = true

    enum CodingKeys: String, CodingKey {
      case fontGlobalScale = "font_global_scale"
      case backupRom = "backup_rom"
      case saveNewAuto = "save_new_auto"
      case autosaveEnabled = "autosave_enabled"
      case autosaveInterval = "autosave_interval"
      case recentFilesLimit = "recent_files_limit"
      case lastRomPath = "last_rom_path"
      case lastProjectPath = "last_project_path"
      case showWelcomeOnStartup = "show_welcome_on_startup"
      case restoreLastSession = "restore_last_session"
      case preferHmagicSpriteNames = "prefer_hmagic_sprite_names"
    }
  }

  struct Editor: Codable {
    var backupBeforeSave: Bool = true
    var defaultEditor: Int = 0

    enum CodingKeys: String, CodingKey {
      case backupBeforeSave = "backup_before_save"
      case defaultEditor = "default_editor"
    }
  }

  struct Performance: Codable {
    var vsync: Bool = true
    var targetFps: Int = 60
    var cacheSizeMb: Int = 512
    var undoHistorySize: Int = 50

    enum CodingKeys: String, CodingKey {
      case vsync
      case targetFps = "target_fps"
      case cacheSizeMb = "cache_size_mb"
      case undoHistorySize = "undo_history_size"
    }
  }

  struct AiHost: Codable, Identifiable {
    var id: String
    var label: String
    var baseUrl: String
    var apiType: String
    var supportsVision: Bool
    var supportsTools: Bool
    var supportsStreaming: Bool
    var allowInsecure: Bool
    var apiKey: String? = nil
    var credentialId: String

    enum CodingKeys: String, CodingKey {
      case id
      case label
      case baseUrl = "base_url"
      case apiType = "api_type"
      case supportsVision = "supports_vision"
      case supportsTools = "supports_tools"
      case supportsStreaming = "supports_streaming"
      case allowInsecure = "allow_insecure"
      case apiKey = "api_key"
      case credentialId = "credential_id"
    }
  }

  struct AiProfile: Codable, Identifiable {
    var id: String { name }
    var name: String
    var model: String
    var temperature: Double
    var topP: Double
    var maxOutputTokens: Int
    var supportsVision: Bool
    var supportsTools: Bool

    enum CodingKeys: String, CodingKey {
      case name
      case model
      case temperature
      case topP = "top_p"
      case maxOutputTokens = "max_output_tokens"
      case supportsVision = "supports_vision"
      case supportsTools = "supports_tools"
    }
  }

  struct Ai: Codable {
    var provider: Int = 0
    var model: String = ""
    var ollamaUrl: String = "http://localhost:11434"
    var geminiApiKey: String = ""
    var temperature: Double = 0.25
    var maxTokens: Int = 2048
    var proactive: Bool = true
    var autoLearn: Bool = true
    var multimodal: Bool = true
    var hosts: [AiHost] = []
    var activeHostId: String = ""
    var profiles: [AiProfile] = []
    var activeProfile: String = ""
    var remoteBuildHostId: String = ""

    enum CodingKeys: String, CodingKey {
      case provider
      case model
      case ollamaUrl = "ollama_url"
      case geminiApiKey = "gemini_api_key"
      case temperature
      case maxTokens = "max_tokens"
      case proactive
      case autoLearn = "auto_learn"
      case multimodal
      case hosts
      case activeHostId = "active_host_id"
      case profiles
      case activeProfile = "active_profile"
      case remoteBuildHostId = "remote_build_host_id"
    }
  }

  struct Logging: Codable {
    var level: Int = 1
    var toFile: Bool = false
    var filePath: String = ""
    var aiRequests: Bool = true
    var romOperations: Bool = true
    var guiAutomation: Bool = true
    var proposals: Bool = true

    enum CodingKeys: String, CodingKey {
      case level
      case toFile = "to_file"
      case filePath = "file_path"
      case aiRequests = "ai_requests"
      case romOperations = "rom_operations"
      case guiAutomation = "gui_automation"
      case proposals
    }
  }

  struct Shortcuts: Codable {
    var panel: [String: String] = [:]
    var global: [String: String] = [:]
    var editor: [String: String] = [:]
  }

  struct Sidebar: Codable {
    var visible: Bool = true
    var panelExpanded: Bool = true
    var activeCategory: String = ""

    enum CodingKeys: String, CodingKey {
      case visible
      case panelExpanded = "panel_expanded"
      case activeCategory = "active_category"
    }
  }

  struct StatusBar: Codable {
    var visible: Bool = false
  }

  struct Layouts: Codable {
    var panelVisibility: [String: [String: Bool]] = [:]
    var pinnedPanels: [String: Bool] = [:]
    var savedLayouts: [String: [String: Bool]] = [:]

    enum CodingKeys: String, CodingKey {
      case panelVisibility = "panel_visibility"
      case pinnedPanels = "pinned_panels"
      case savedLayouts = "saved_layouts"
    }
  }

  struct Filesystem: Codable {
    var projectRootPaths: [String] = []
    var defaultProjectRoot: String = ""
    var useFilesApp: Bool = true
    var useIcloudSync: Bool = true

    enum CodingKeys: String, CodingKey {
      case projectRootPaths = "project_root_paths"
      case defaultProjectRoot = "default_project_root"
      case useFilesApp = "use_files_app"
      case useIcloudSync = "use_icloud_sync"
    }
  }

  struct ManualHost: Codable, Identifiable, Hashable {
    var id: String = UUID().uuidString
    var label: String
    var host: String
    var port: Int = 8080
    var useTLS: Bool = false

    enum CodingKeys: String, CodingKey {
      case id, label, host, port
      case useTLS = "use_tls"
    }

    init(id: String = UUID().uuidString, label: String, host: String, port: Int = 8080, useTLS: Bool = false) {
      self.id = id
      self.label = label
      self.host = host
      self.port = port
      self.useTLS = useTLS
    }

    init(from decoder: Decoder) throws {
      let container = try decoder.container(keyedBy: CodingKeys.self)
      id = try container.decodeIfPresent(String.self, forKey: .id) ?? UUID().uuidString
      label = try container.decodeIfPresent(String.self, forKey: .label) ?? ""
      host = try container.decode(String.self, forKey: .host)
      port = try container.decodeIfPresent(Int.self, forKey: .port) ?? 8080
      useTLS = try container.decodeIfPresent(Bool.self, forKey: .useTLS) ?? false
    }

    var isTailscale: Bool {
      let lower = host.lowercased()
      return lower.hasSuffix(".ts.net") || lower == "oracle-m5" || lower.hasPrefix("100.")
    }

    var asDiscoveredHost: DiscoveredHost {
      let safePort = UInt16(clamping: max(1, min(port, Int(UInt16.max))))
      return DiscoveredHost(
        id: id,
        name: label.isEmpty ? host : label,
        host: host,
        port: safePort,
        useTLS: useTLS
      )
    }
  }

  struct Remote: Codable {
    var activeDesktopHostId: String = ""
    var manualHosts: [ManualHost] = []
    var autoConnect: Bool = true

    enum CodingKeys: String, CodingKey {
      case activeDesktopHostId = "active_desktop_host_id"
      case manualHosts = "manual_hosts"
      case autoConnect = "auto_connect"
    }
  }

  struct Mobile: Codable {
    var compactToolbar: Bool = true
    var showQuickActions: Bool = false
    var showStatusPills: Bool = false
    var largeTouchTargets: Bool = true
    var touchScale: Double = 1.0

    enum CodingKeys: String, CodingKey {
      case compactToolbar = "compact_toolbar"
      case showQuickActions = "show_quick_actions"
      case showStatusPills = "show_status_pills"
      case largeTouchTargets = "large_touch_targets"
      case touchScale = "touch_scale"
    }
  }

  var version: Int = 1
  var general: General = General()
  var editor: Editor = Editor()
  var performance: Performance = Performance()
  var ai: Ai = Ai()
  var logging: Logging = Logging()
  var shortcuts: Shortcuts = Shortcuts()
  var sidebar: Sidebar = Sidebar()
  var statusBar: StatusBar = StatusBar()
  var layouts: Layouts = Layouts()
  var filesystem: Filesystem = Filesystem()
  var remote: Remote = Remote()
  var mobile: Mobile = Mobile()
}

final class YazeSettingsStore: ObservableObject {
  static let remoteTokenKeychainKey = "yaze.remote.api.bearer_token"
  static let offlineProposalQueueDefaultsKey = "yaze.companion.offline_proposal_queue.v1"
  static let cachedProposalsDefaultsKey = "yaze.companion.cached_proposals.v1"
  static let lastProposalSyncDefaultsKey = "yaze.companion.last_proposal_sync.v1"

  @Published var settings: YazeSettings = YazeSettings()
  @Published var statusMessage: String = ""
  @Published var loadError: String = ""

  private let fileURL: URL
  private let encoder = JSONEncoder()
  private let decoder = JSONDecoder()

  var settingsFileURL: URL {
    fileURL
  }

  init(fileURL: URL? = nil, observeNotifications: Bool = true) {
    if let fileURL {
      self.fileURL = fileURL
    } else {
      let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
      let root = documents?.appendingPathComponent("Yaze", isDirectory: true)
      self.fileURL = root?.appendingPathComponent("settings.json") ?? URL(fileURLWithPath: "settings.json")
    }
    encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
    if observeNotifications {
      NotificationCenter.default.addObserver(
        forName: .yazeSettingsReload,
        object: nil,
        queue: .main
      ) { [weak self] _ in
        self?.load()
      }
    }
    load()
  }

  func load() {
    loadError = ""
    do {
      try ensureDirectory()
      guard FileManager.default.fileExists(atPath: fileURL.path) else {
        settings = defaultSettings()
        try save()
        return
      }
      let data = try Data(contentsOf: fileURL)
      if data.isEmpty {
        settings = defaultSettings()
        return
      }
      settings = try decoder.decode(YazeSettings.self, from: data)
      normalizeSettings()
    } catch {
      loadError = error.localizedDescription
      settings = defaultSettings()
    }
  }

  func save() throws {
    try ensureDirectory()
    let data = try encoder.encode(settings)
    try data.write(to: fileURL, options: [.atomic])
    statusMessage = "Saved settings.json"
  }

  func saveAndReport() {
    do {
      try save()
    } catch {
      statusMessage = "Save failed: \(error.localizedDescription)"
    }
  }

  func updateCurrentRomPath(_ path: String) {
    settings.general.lastRomPath = path
    saveAndReport()
  }

  func updateCurrentProjectPath(_ path: String) {
    settings.general.lastProjectPath = path
    saveAndReport()
  }

  @discardableResult
  func saveManualRemoteHost(label: String, host: String, port: UInt16, useTLS: Bool = false) -> YazeSettings.ManualHost {
    let trimmedHost = host.trimmingCharacters(in: .whitespacesAndNewlines)
    let trimmedLabel = label.trimmingCharacters(in: .whitespacesAndNewlines)
    let effectiveLabel = trimmedLabel.isEmpty ? trimmedHost : trimmedLabel
    let intPort = Int(port)

    if let idx = settings.remote.manualHosts.firstIndex(where: {
      $0.host.caseInsensitiveCompare(trimmedHost) == .orderedSame && $0.port == intPort
    }) {
      settings.remote.manualHosts[idx].label = effectiveLabel
      settings.remote.manualHosts[idx].useTLS = useTLS
      settings.remote.activeDesktopHostId = settings.remote.manualHosts[idx].id
      saveAndReport()
      return settings.remote.manualHosts[idx]
    }

    let entry = YazeSettings.ManualHost(
      id: "manual-\(trimmedHost.lowercased()):\(port)",
      label: effectiveLabel,
      host: trimmedHost,
      port: intPort,
      useTLS: useTLS
    )
    settings.remote.manualHosts.insert(entry, at: 0)
    settings.remote.activeDesktopHostId = entry.id
    saveAndReport()
    return entry
  }

  func removeManualRemoteHost(id: String) {
    settings.remote.manualHosts.removeAll { $0.id == id }
    if settings.remote.activeDesktopHostId == id {
      settings.remote.activeDesktopHostId = settings.remote.manualHosts.first?.id ?? ""
    }
    saveAndReport()
  }

  func setActiveRemoteHostId(_ id: String) {
    settings.remote.activeDesktopHostId = id
    saveAndReport()
  }

  func setRemoteAutoConnect(_ enabled: Bool) {
    settings.remote.autoConnect = enabled
    saveAndReport()
  }

  var activeManualRemoteHost: YazeSettings.ManualHost? {
    if !settings.remote.activeDesktopHostId.isEmpty,
       let match = settings.remote.manualHosts.first(where: { $0.id == settings.remote.activeDesktopHostId }) {
      return match
    }
    return settings.remote.manualHosts.first
  }

  private func normalizeSettings() {
    if settings.ai.hosts.isEmpty, !settings.ai.ollamaUrl.isEmpty {
      let host = YazeSettings.AiHost(
        id: "ollama-local",
        label: "Ollama (local)",
        baseUrl: settings.ai.ollamaUrl,
        apiType: "ollama",
        supportsVision: false,
        supportsTools: true,
        supportsStreaming: true,
        allowInsecure: false,
        credentialId: ""
      )
      settings.ai.hosts.append(host)
    }
    if settings.ai.activeHostId.isEmpty {
      settings.ai.activeHostId = settings.ai.hosts.first?.id ?? ""
    }
    if settings.ai.remoteBuildHostId.isEmpty {
      settings.ai.remoteBuildHostId = settings.ai.activeHostId
    }
    if settings.ai.profiles.isEmpty, !settings.ai.model.isEmpty {
      settings.ai.profiles.append(YazeSettings.AiProfile(
        name: "default",
        model: settings.ai.model,
        temperature: settings.ai.temperature,
        topP: 0.95,
        maxOutputTokens: settings.ai.maxTokens,
        supportsVision: false,
        supportsTools: true
      ))
      settings.ai.activeProfile = "default"
    }
    if settings.filesystem.projectRootPaths.isEmpty {
      settings.filesystem.projectRootPaths = [fileURL.deletingLastPathComponent().path]
      settings.filesystem.defaultProjectRoot = settings.filesystem.projectRootPaths.first ?? ""
    }
  }

  private func ensureDirectory() throws {
    let dir = fileURL.deletingLastPathComponent()
    if !FileManager.default.fileExists(atPath: dir.path) {
      try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    }
  }

  private func defaultSettings() -> YazeSettings {
    var defaults = YazeSettings()
    defaults.filesystem.projectRootPaths = [fileURL.deletingLastPathComponent().path]
    defaults.filesystem.defaultProjectRoot = defaults.filesystem.projectRootPaths.first ?? ""
    return defaults
  }
}
