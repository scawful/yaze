import SwiftUI
import UIKit

/// View for discovering, pairing, and connecting to desktop yaze / z3ed instances.
struct DesktopConnectionView: View {
  @ObservedObject var apiClient: DesktopAPIClient
  private let externalDiscovery: DesktopDiscoveryService?
  private let externalSettingsStore: YazeSettingsStore?

  @StateObject private var fallbackDiscovery = DesktopDiscoveryService()
  @StateObject private var fallbackSettingsStore = YazeSettingsStore()

  init(
    apiClient: DesktopAPIClient,
    discovery: DesktopDiscoveryService? = nil,
    settingsStore: YazeSettingsStore? = nil
  ) {
    self.apiClient = apiClient
    self.externalDiscovery = discovery
    self.externalSettingsStore = settingsStore
  }

  var body: some View {
    DesktopConnectionContent(
      apiClient: apiClient,
      discovery: externalDiscovery ?? fallbackDiscovery,
      settingsStore: externalSettingsStore ?? fallbackSettingsStore
    )
  }
}

private struct DesktopConnectionContent: View {
  @ObservedObject var apiClient: DesktopAPIClient
  @ObservedObject var discovery: DesktopDiscoveryService
  @ObservedObject var settingsStore: YazeSettingsStore

  @State private var manualLabel = ""
  @State private var manualHost = ""
  @State private var manualPort = "8080"
  @State private var manualUseTLS = false
  @State private var bearerTokenDraft = ""
  @State private var revealToken = false
  @State private var tokenStatusMessage = ""

  private var validPort: UInt16? {
    guard let port = UInt16(manualPort), port > 0 else { return nil }
    return port
  }

  var body: some View {
    NavigationStack {
      List {
        connectionStatusSection
        authenticationSection

        if apiClient.isConnected {
          connectedCapabilitiesSection
          connectedActionsSection
        }

        savedHostsSection
        discoveredHostsSection
        manualConnectionSection
      }
      .navigationTitle("Desktop Connection")
      .navigationBarTitleDisplayMode(.inline)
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
        discovery.startBrowsing()
      }
      .onChange(of: apiClient.authToken) { _, newValue in
        if !newValue.isEmpty {
          bearerTokenDraft = newValue
        }
      }
    }
  }

  // MARK: - Sections

  private var connectionStatusSection: some View {
    Section {
      HStack {
        Image(systemName: apiClient.isConnected ? "checkmark.circle.fill" : "circle")
          .foregroundStyle(apiClient.isConnected ? .green : .secondary)
        VStack(alignment: .leading, spacing: 2) {
          Text(apiClient.isConnecting ? "Connecting…" : (apiClient.isConnected ? "Connected" : "Disconnected"))
            .font(.headline)
          if let host = apiClient.connectedHost {
            Text(host.baseURL)
              .font(.caption)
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
        if apiClient.isConnected || apiClient.isConnecting {
          Button(apiClient.isConnecting ? "Cancel" : "Disconnect") {
            apiClient.disconnect()
          }
          .buttonStyle(.bordered)
          .tint(.red)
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

  private var authenticationSection: some View {
    Section {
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

        Spacer()

        if !apiClient.authToken.isEmpty {
          Label("Keychain", systemImage: "key.fill")
            .font(.caption2)
            .foregroundStyle(.green)
        }
      }

      Button {
        if let raw = UIPasteboard.general.string,
           let result = CompanionPairingBootstrap.applyURLString(
             raw,
             settingsStore: settingsStore,
             apiClient: apiClient,
             connectNow: true
           ) {
          bearerTokenDraft = apiClient.authToken
          if let active = settingsStore.activeManualRemoteHost {
            manualLabel = active.label
            manualHost = active.host
            manualPort = "\(active.port)"
            manualUseTLS = active.useTLS
          }
          tokenStatusMessage = result
        } else {
          tokenStatusMessage = "Clipboard does not contain a yaze://pair?... link"
        }
      } label: {
        Label("Paste Pairing Link", systemImage: "link.badge.plus")
      }
      .buttonStyle(.bordered)

      if !tokenStatusMessage.isEmpty {
        Text(tokenStatusMessage)
          .font(.caption2)
          .foregroundStyle(.secondary)
      }
    } header: {
      Text("Authentication")
    } footer: {
      Text("Sent as Authorization: Bearer on all endpoints except /api/v1/health.")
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

  private var manualConnectionSection: some View {
    Section {
      HStack(spacing: 8) {
        Button("oracle-m5") {
          manualLabel = "oracle-m5 (Tailscale)"
          manualHost = "oracle-m5"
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

      TextField("Label (optional, e.g. Desktop M5)", text: $manualLabel)

      TextField("Host (IP, oracle-m5, or *.ts.net)", text: $manualHost)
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
    } header: {
      Text("Manual / Tailscale Connection")
    } footer: {
      Text("Saved hosts persist in settings.json for Tailscale (`oracle-m5` / `*.ts.net`) or direct LAN IP.")
    }
  }

  private var connectedActionsSection: some View {
    Section {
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
