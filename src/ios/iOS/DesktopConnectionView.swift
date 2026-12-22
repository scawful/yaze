import SwiftUI
import UIKit

/// View for discovering, pairing, and connecting to desktop yaze / z3ed instances.
struct DesktopConnectionView: View {
  @ObservedObject var apiClient: DesktopAPIClient
  private let externalDiscovery: DesktopDiscoveryService?
  private let externalSettingsStore: YazeSettingsStore?
  private let externalAutoConnector: GatewayAutoConnector?
  private let onScanQR: (() -> Void)?
  private let onOpenImGui: (() -> Void)?
  private let embedded: Bool

  @StateObject private var fallbackDiscovery = DesktopDiscoveryService()
  @StateObject private var fallbackSettingsStore = YazeSettingsStore()
  @StateObject private var fallbackAutoConnector = GatewayAutoConnector()

  init(
    apiClient: DesktopAPIClient,
    discovery: DesktopDiscoveryService? = nil,
    settingsStore: YazeSettingsStore? = nil,
    autoConnector: GatewayAutoConnector? = nil,
    onScanQR: (() -> Void)? = nil,
    onOpenImGui: (() -> Void)? = nil,
    embedded: Bool = false
  ) {
    self.embedded = embedded
    self.apiClient = apiClient
    self.externalDiscovery = discovery
    self.externalSettingsStore = settingsStore
    self.externalAutoConnector = autoConnector
    self.onScanQR = onScanQR
    self.onOpenImGui = onOpenImGui
  }

  var body: some View {
    DesktopConnectionContent(
      apiClient: apiClient,
      discovery: externalDiscovery ?? fallbackDiscovery,
      settingsStore: externalSettingsStore ?? fallbackSettingsStore,
      autoConnector: externalAutoConnector ?? fallbackAutoConnector,
      externalScanQR: onScanQR,
      embedded: embedded,
      onOpenImGui: onOpenImGui
    )
  }
}

private struct DesktopConnectionContent: View {
  @ObservedObject var apiClient: DesktopAPIClient
  @ObservedObject var discovery: DesktopDiscoveryService
  @ObservedObject var settingsStore: YazeSettingsStore
  @ObservedObject var autoConnector: GatewayAutoConnector
  let externalScanQR: (() -> Void)?
  let embedded: Bool
  let onOpenImGui: (() -> Void)?

  @State private var manualLabel = ""
  @State private var manualHost = ""
  @State private var manualPort = "8080"
  @State private var manualUseTLS = false
  @State private var bearerTokenDraft = ""
  @State private var revealToken = false
  @State private var tokenStatusMessage = ""
  @State private var showAdvancedSetup = false
  @State private var showInternalQRScanner = false

  private var validPort: UInt16? {
    guard let port = UInt16(manualPort), port > 0 else { return nil }
    return port
  }

  private var effectiveRoute: GatewayAutoConnector.RouteKind {
    GatewayAutoConnector.routeKind(
      for: apiClient.connectedHost,
      connected: apiClient.isConnected,
      probing: autoConnector.isProbing || apiClient.isConnecting
    )
  }

  var body: some View {
    if embedded { content } else { NavigationStack { content } }
  }

  private var content: some View {
      List {
        connectionStatusSection
        if let onOpenImGui {
          workspaceSection(onOpenImGui: onOpenImGui)
        }
        quickPairSection

        if apiClient.isConnected {
          connectedCapabilitiesSection
          connectedActionsSection
        }

        savedHostsSection
        discoveredHostsSection
        advancedSetupSection
      }
      .navigationTitle("Desktop Connection")
      .navigationBarTitleDisplayMode(.inline)
      .fullScreenCover(isPresented: $showInternalQRScanner) {
        QRPairingScannerView { code in
          applyClipboardOrQR(code)
        }
      }
      .onAppear {
        if bearerTokenDraft.isEmpty {
          bearerTokenDraft = apiClient.authToken
        }
        if let active = settingsStore.activeManualRemoteHost, manualHost.isEmpty {
          manualLabel = active.label
          manualHost = active.host
          manualPort = "\(active.port)"
          manualUseTLS = active.useTLS
        }
        if discovery === YazeSharedServices.shared.discovery {
          YazeSharedServices.shared.startIfNeeded(discover:true)
        } else {
          discovery.startBrowsing()
        }
      }
      .onChange(of: apiClient.authToken) { _, newValue in
        if !newValue.isEmpty {
          bearerTokenDraft = newValue
        }
      }
  }

  private func applyClipboardOrQR(_ raw: String) {
    if let result = CompanionPairingBootstrap.applySmartClipboard(
      raw,
      settingsStore: settingsStore,
      apiClient: apiClient,
      connectNow: false
    ) {
      bearerTokenDraft = apiClient.authToken
      if let active = settingsStore.activeManualRemoteHost {
        manualLabel = active.label
        manualHost = active.host
        manualPort = "\(active.port)"
        manualUseTLS = active.useTLS
      }
      tokenStatusMessage = result
      autoConnector.connectBestAvailable(
        settingsStore: settingsStore,
        discovery: discovery,
        apiClient: apiClient,
        force: true
      )
    } else {
      tokenStatusMessage = "Clipboard does not hold a yaze://pair link, URL, or Bearer token"
    }
  }

  // MARK: - Sections

  private var connectionStatusSection: some View {
    Section {
      HStack {
        Image(systemName: apiClient.isConnected ? "checkmark.circle.fill" : (effectiveRoute == .connecting ? "arrow.triangle.2.circlepath.circle.fill" : "circle"))
          .foregroundStyle(apiClient.isConnected ? .green : (effectiveRoute == .connecting ? .blue : .secondary))
        VStack(alignment: .leading, spacing: 3) {
          HStack(spacing: 6) {
            Text(effectiveRoute == .connecting ? "Connecting…" : (apiClient.isConnected ? "Connected" : "Disconnected"))
              .font(.headline)
            Text(effectiveRoute.rawValue)
              .font(.caption2.weight(.semibold))
              .padding(.horizontal, 7)
              .padding(.vertical, 2)
              .background((apiClient.isConnected ? Color.green : Color.secondary).opacity(0.16))
              .foregroundStyle(apiClient.isConnected ? .green : .secondary)
              .clipShape(Capsule())
          }
          if let host = apiClient.connectedHost {
            Text(host.baseURL)
              .font(.caption.monospaced())
              .foregroundStyle(.secondary)
          } else if !autoConnector.lastProbeSummary.isEmpty {
            Text(autoConnector.lastProbeSummary)
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
          if let health = apiClient.health {
            HStack(spacing: 6) {
              if !health.service.isEmpty {
                Text(health.service)
              }
              if !health.version.isEmpty {
                Text("v\(health.version)")
              }
              if let sha = health.romSha1, !sha.isEmpty {
                Text("ROM \(sha.prefix(8))")
                  .monospaced()
              }
            }
            .font(.caption2)
            .foregroundStyle(.secondary)
          }
        }
        Spacer()
        if apiClient.isConnected || apiClient.isConnecting || autoConnector.isProbing {
          Button(apiClient.isConnected ? "Disconnect" : "Cancel") {
            apiClient.disconnect()
          }
          .buttonStyle(.bordered)
          .tint(.red)
        } else {
          Button("Reconnect") {
            discovery.startBrowsing()
            autoConnector.connectBestAvailable(
              settingsStore: settingsStore,
              discovery: discovery,
              apiClient: apiClient,
              force: true
            )
          }
          .buttonStyle(.borderedProminent)
        }
      }

      if !apiClient.lastError.isEmpty {
        Label(apiClient.lastError, systemImage: "exclamationmark.triangle.fill")
          .font(.caption)
          .foregroundStyle(.orange)
      }
    } header: {
      Text("Status")
    }
  }

  private var quickPairSection: some View {
    Section {
      HStack(spacing: 10) {
        Button {
          if let externalScanQR {
            externalScanQR()
          } else {
            showInternalQRScanner = true
          }
        } label: {
          Label("Scan Pairing QR", systemImage: "qrcode.viewfinder")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)

        Button {
          applyClipboardOrQR(UIPasteboard.general.string ?? "")
        } label: {
          Label("Paste Link", systemImage: "doc.on.clipboard")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.bordered)
      }

      HStack {
        if !apiClient.authToken.isEmpty {
          Label("Bearer Token Saved in Keychain", systemImage: "key.fill")
            .font(.caption)
            .foregroundStyle(.green)
        } else {
          Label("No Bearer token saved yet", systemImage: "key")
            .font(.caption)
            .foregroundStyle(.secondary)
        }
        Spacer()
      }

      if !tokenStatusMessage.isEmpty {
        Text(tokenStatusMessage)
          .font(.caption2)
          .foregroundStyle(.secondary)
      }
    } header: {
      Text("Quick Pair")
    } footer: {
      Text("Run ~/.yaze/gateway/yaze-gateway pair-qr --open on your Mac and scan with the camera, or paste any yaze://pair link or token.")
    }
  }

  @ViewBuilder
  private var connectedCapabilitiesSection: some View {
    if let health = apiClient.health {
      Section("Gateway Capabilities") {
        HStack(spacing: 8) {
          Label(health.authRequired ? "Bearer Auth On" : "Auth Off",
                systemImage: health.authRequired ? "lock.fill" : "lock.open")
            .font(.caption)
            .foregroundStyle(health.authRequired ? .green : .orange)
          Spacer()
          Label(health.boardProxy ? "Board Proxy Ready" : "Board Proxy Off",
                systemImage: health.boardProxy ? "network" : "network.slash")
            .font(.caption)
            .foregroundStyle(health.boardProxy ? .green : .secondary)
        }

        if !health.capabilities.isEmpty {
          ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 6) {
              ForEach(health.capabilities, id: \.self) { cap in
                Text(cap)
                  .font(.caption2.weight(.medium))
                  .padding(.horizontal, 8)
                  .padding(.vertical, 3)
                  .background(Color.accentColor.opacity(0.14))
                  .clipShape(Capsule())
              }
            }
          }
        }
      }
    }
  }

  private var savedHostsSection: some View {
    Section {
      Toggle("Auto-Connect on Launch", isOn: Binding(
        get: { settingsStore.settings.remote.autoConnect },
        set: { settingsStore.setRemoteAutoConnect($0) }
      ))

      if settingsStore.settings.remote.manualHosts.isEmpty {
        Text("No saved hosts yet. Connect once below to save LAN or Tailscale hosts.")
          .font(.caption)
          .foregroundStyle(.secondary)
      } else {
        ForEach(settingsStore.settings.remote.manualHosts) { saved in
          let isActive = saved.id == settingsStore.settings.remote.activeDesktopHostId
          Button {
            settingsStore.setActiveRemoteHostId(saved.id)
            apiClient.connect(to: saved.asDiscoveredHost)
          } label: {
            HStack {
              VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                  Text(saved.label.isEmpty ? saved.host : saved.label)
                    .font(.subheadline.weight(.semibold))
                  if saved.isTailscale {
                    Text("Tailscale")
                      .font(.caption2.weight(.semibold))
                      .padding(.horizontal, 6)
                      .padding(.vertical, 1)
                      .background(Color.purple.opacity(0.16))
                      .foregroundStyle(.purple)
                      .clipShape(Capsule())
                  }
                }
                Text("\(saved.useTLS ? "https" : "http")://\(saved.host):\(saved.port)")
                  .font(.caption.monospaced())
                  .foregroundStyle(.secondary)
              }
              Spacer()
              if isActive && apiClient.isConnected {
                Image(systemName: "checkmark.circle.fill")
                  .foregroundStyle(.green)
              } else {
                Image(systemName: "arrow.right.circle")
                  .foregroundStyle(.blue)
              }
            }
          }
          .buttonStyle(.plain)
          .swipeActions(edge: .trailing) {
            Button(role: .destructive) {
              settingsStore.removeManualRemoteHost(id: saved.id)
            } label: {
              Label("Delete", systemImage: "trash")
            }
          }
        }
      }
    } header: {
      Text("Saved & Tailscale Hosts")
    }
  }

  private var discoveredHostsSection: some View {
    Section {
      if discovery.discoveredHosts.isEmpty {
        HStack(spacing: 8) {
          if discovery.isSearching {
            ProgressView()
              .scaleEffect(0.8)
            Text("Searching _yaze._tcp on LAN…")
              .font(.subheadline)
              .foregroundStyle(.secondary)
          } else {
            Text("No LAN instances found")
              .font(.subheadline)
              .foregroundStyle(.secondary)
          }
        }
      } else {
        ForEach(discovery.discoveredHosts) { host in
          Button {
            apiClient.connect(to: host)
          } label: {
            HStack {
              VStack(alignment: .leading, spacing: 3) {
                HStack(spacing: 6) {
                  Text(host.name)
                    .font(.headline)
                  if !host.version.isEmpty {
                    Text("v\(host.version)")
                      .font(.caption2)
                      .foregroundStyle(.secondary)
                  }
                }
                HStack(spacing: 6) {
                  if !host.host.isEmpty {
                    Text(host.baseURL)
                      .font(.caption.monospaced())
                      .foregroundStyle(.secondary)
                  } else {
                    Text("Resolving…")
                      .font(.caption)
                      .foregroundStyle(.tertiary)
                  }
                  if !host.romTitle.isEmpty {
                    Text(host.romTitle)
                      .font(.caption2)
                      .padding(.horizontal, 6)
                      .padding(.vertical, 2)
                      .background(.blue.opacity(0.15))
                      .clipShape(Capsule())
                  }
                }
                if !host.capabilityList.isEmpty {
                  Text(host.capabilityList.joined(separator: " · "))
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                }
              }
              Spacer()
              Image(systemName: "arrow.right.circle")
                .foregroundStyle(.blue)
            }
          }
          .buttonStyle(.plain)
          .disabled(host.host.isEmpty)
        }
      }
    } header: {
      HStack {
        Text("Discovered LAN Hosts")
        Spacer()
        if discovery.isSearching {
          ProgressView()
            .scaleEffect(0.6)
        }
      }
    }
  }

  private var advancedSetupSection: some View {
    Section {
      DisclosureGroup("Advanced Setup", isExpanded: $showAdvancedSetup) {
        HStack {
          if revealToken {
            TextField("Bearer token (~/.yaze/remote-api.token)", text: $bearerTokenDraft)
              .font(.caption.monospaced())
              .autocorrectionDisabled()
              .textInputAutocapitalization(.never)
          } else {
            SecureField("Bearer token (~/.yaze/remote-api.token)", text: $bearerTokenDraft)
              .font(.caption.monospaced())
              .autocorrectionDisabled()
              .textInputAutocapitalization(.never)
          }
          Button {
            revealToken.toggle()
          } label: {
            Image(systemName: revealToken ? "eye.slash" : "eye")
              .foregroundStyle(.secondary)
          }
          .buttonStyle(.plain)
        }

        HStack {
          Button("Save Token") {
            apiClient.setAuthToken(bearerTokenDraft, persistToKeychain: true)
            tokenStatusMessage = apiClient.authToken.isEmpty ? "Token cleared" : "Saved to Keychain"
            if let host = apiClient.connectedHost {
              apiClient.connect(to: host)
            }
          }
          .buttonStyle(.borderedProminent)

          if !apiClient.authToken.isEmpty || !bearerTokenDraft.isEmpty {
            Button("Clear", role: .destructive) {
              bearerTokenDraft = ""
              apiClient.setAuthToken("", persistToKeychain: true)
              tokenStatusMessage = "Token removed"
            }
            .buttonStyle(.bordered)
          }
        }

        HStack(spacing: 8) {
          Button("Oracle M5 (LAN)") {
            manualLabel = "Oracle M5 (LAN)"
            manualHost = "Oracle-M5.local"
            manualPort = "8080"
            manualUseTLS = false
          }
          .buttonStyle(.bordered)
          .font(.caption)

          Button("Oracle M5 (Tailscale)") {
            manualLabel = "Oracle M5 (Tailscale)"
            manualHost = "oracle-m5.tail23ff5d.ts.net"
            manualPort = "8080"
            manualUseTLS = false
          }
          .buttonStyle(.bordered)
          .font(.caption)

          Button("localhost") {
            manualLabel = "Localhost"
            manualHost = "127.0.0.1"
            manualPort = "8080"
            manualUseTLS = false
          }
          .buttonStyle(.bordered)
          .font(.caption)
        }

        TextField("Label (optional, e.g. Oracle M5)", text: $manualLabel)

        TextField("Host (IP, Oracle-M5.local, or *.ts.net)", text: $manualHost)
          .textContentType(.URL)
          .autocorrectionDisabled()
          .textInputAutocapitalization(.never)

        TextField("Port", text: $manualPort)
          .keyboardType(.numberPad)

        Toggle("Use HTTPS (TLS)", isOn: $manualUseTLS)

        Button("Connect & Save Host") {
          guard let port = validPort else { return }
          let trimmedHost = manualHost.trimmingCharacters(in: .whitespacesAndNewlines)
          let saved = settingsStore.saveManualRemoteHost(
            label: manualLabel,
            host: trimmedHost,
            port: port,
            useTLS: manualUseTLS
          )
          apiClient.connect(to: saved.asDiscoveredHost)
        }
        .disabled(
          apiClient.isConnecting || validPort == nil ||
            manualHost.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
        )
      }
    } footer: {
      Text("Manual host entry and raw Bearer token override for custom hosts.")
    }
  }

  @ViewBuilder
  private func workspaceSection(onOpenImGui: @escaping () -> Void) -> some View {
    Section("Full ImGui Editor") {
      Button {
        onOpenImGui()
      } label: {
        Label("Switch to Full ImGui Editor", systemImage: "macwindow")
          .font(.subheadline.weight(.semibold))
      }

      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 8) {
          ForEach(["Dungeon", "Overworld", "Graphics", "Palette", "Sprite", "Emulator"], id: \.self) { editor in
            Button(editor) {
              YazeWorkspaceSwitcher.openImGui(editor: editor)
            }
            .buttonStyle(.bordered)
            .font(.caption)
          }
        }
      }
    }
  }

  private var connectedActionsSection: some View {
    Section {
      NavigationLink {
        RomInspectorView(apiClient: apiClient)
      } label: {
        Label("ROM Inspector (Dungeon / Overworld / GFX)", systemImage: "square.grid.3x3.fill")
      }

      NavigationLink {
        RemoteRoomViewerView(apiClient: apiClient)
      } label: {
        Label("Room Viewer", systemImage: "square.grid.3x3")
      }

      NavigationLink {
        RemoteCommandRunnerView(apiClient: apiClient)
      } label: {
        Label("Command Runner", systemImage: "terminal")
      }

      NavigationLink {
        RemoteAnnotationReviewView(apiClient: apiClient, isEmbeddedInNavigationStack: true)
      } label: {
        Label("Annotation Review", systemImage: "note.text")
      }

      NavigationLink {
        AgentsStatusView(apiClient: apiClient)
      } label: {
        Label("Agents & Locks", systemImage: "person.2.wave.2")
      }
    } header: {
      Text("Remote Tools")
    }
  }
}
