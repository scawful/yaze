import SwiftUI
import Security

/// The existing USB-installed pairing remains valid. A studio-only client needs
/// just one original page for project identity, never a ROM or a complete atlas.
struct StudioPair: Codable {
  let host, token: String
  let cert: Data
  let source: TabletWorldPage

  static let file = YazePencilStorage.directory.appendingPathComponent("Studio.json")
  static var linkFile: URL {
    FileManager.default.fileExists(atPath: file.path) ? file :
      YazePencilStorage.directory.appendingPathComponent("World.json")
  }
  static var installed: Bool {
    TabletWorldPage.installed || FileManager.default.fileExists(atPath: file.path)
  }

  static func parse(_ code: String) -> YazePencilPairing? {
    let prefix = "yaze-studio:"
    guard code.hasPrefix(prefix), code.utf8.count <= 3072,
          let invite = try? JSONDecoder().decode(YazePencilPairing.self, from: Data(code.dropFirst(prefix.count).utf8)),
          invite.host.range(of: #"^[A-Za-z0-9-]{1,63}\.local$"#, options: .regularExpression) != nil,
          invite.token.range(of: #"^[A-Za-z0-9_-]{43}$"#, options: .regularExpression) != nil,
          SecCertificateCreateWithData(nil, invite.cert as CFData) != nil else { return nil }
    return invite
  }

  @MainActor static func accept(_ invitation: YazePencilPairing) async throws {
    struct Reply: Decodable {
      let page: Int
      let source: TabletWorldPage
      let token: String
    }
    let page = 0x61
    let current = try? TabletWorldPage.source(page)
    let previous = try? Data(contentsOf: linkFile)
    let data = try await YazePencilClient().call("studio-pair", body: Data(), pageID: page, invitation: invitation, timeout: 10)
    try Task.checkCancellation()
    let reply = try JSONDecoder().decode(Reply.self, from: data)
    let source = reply.source
    guard reply.page == page, source.count == 4096, source.tiles.count == 1024,
          source.tiles.allSatisfy({ (0..<4096).contains($0) }),
          [source.base, source.art, source.pngHash].allSatisfy({ $0.count == 64 && $0.allSatisfy(\.isHexDigit) }),
          reply.token.range(of: #"^[A-Za-z0-9_-]{43}$"#, options: .regularExpression) != nil,
          previous == (try? Data(contentsOf: linkFile)),
          !installed || (current?.base == source.base && current?.base == (try? TabletWorldPage.source(page).base)) else { throw YazePencilError.stale }
    let link = Self(host: invitation.host, token: reply.token, cert: invitation.cert, source: source)
    try YazePencilStorage.prepare()
    try JSONEncoder().encode(link).write(to: file, options: [.atomic, .completeFileProtection])
    if !TabletWorldPage.installed { TabletResume.record(page, "Dungeon") }
  }
}

/// Confirm both the project revision and the editor session at the moment of
/// selection. Never fall back to an unguarded switch, a file path or a save.
struct StudioDesktop: Decodable {
  let area: Int
  let version, session: String
  let unsaved, navigation: Bool
  let opened: TabletLibraryKey?
  let workspaces: [TabletLibraryKey]?

  private struct Command: Encodable {
    let check: Bool?
    let key: TabletLibraryKey?
    let session: String?
  }
  private struct Request: Encodable { let anchor: String; let desktop: Command }

  static func supports(_ key: TabletLibraryKey) -> Bool {
    key.rosterEntry == nil && (key.kind == "room" && (0..<336).contains(key.id) && key.variant == -1 ||
      key.kind == "sheet" && (0..<223).contains(key.id) && key.variant == 0)
  }

  @MainActor static func request(area: Int, open key: TabletLibraryKey? = nil,
                                 previous: Self? = nil) async throws -> Self {
    let command: Command
    if let key {
      guard supports(key), let previous, previous.navigation, previous.area == area,
            key.version == previous.version else { throw YazePencilError.stale }
      command = Command(check: nil, key: key, session: previous.session)
    } else {
      command = Command(check: true, key: nil, session: nil)
    }
    let anchor = try TabletWorldPage.source(area).base
    let data = try await YazePencilClient().call("world", body: JSONEncoder().encode(
      Request(anchor: anchor, desktop: command)), pageID: area, timeout: key == nil ? 10 : 18)
    try Task.checkCancellation()
    let result = try JSONDecoder().decode(Self.self, from: data)
    guard result.area == area, [result.session, result.version].allSatisfy({ $0.count == 64 && $0.allSatisfy(\.isHexDigit) }),
          result.opened == key, key == nil || (result.session == previous?.session && result.version == key?.version),
          try TabletWorldPage.source(area).base == anchor else { throw YazePencilError.stale }
    if let views = result.workspaces {
      guard views.count <= 12, Set(views).count == views.count,
            views.allSatisfy({ $0.version == result.version && supports($0) })
      else { throw YazePencilError.invalid }
    }
    return result
  }
}

private struct StudioPageKey: EnvironmentKey {
  static let defaultValue: Int? = nil
}
extension EnvironmentValues {
  var studioPage: Int? {
    get { self[StudioPageKey.self] }
    set { self[StudioPageKey.self] = newValue }
  }
}

struct StudioMacLabel: LabelStyle {
  let compact: Bool
  @ViewBuilder func makeBody(configuration:Configuration) -> some View {
    if compact { Label(configuration).labelStyle(.iconOnly).frame(minWidth:44) }
    else { Label(configuration).labelStyle(.titleAndIcon) }
  }
}

struct StudioMacButton: View {
  let page: Int
  var target: TabletLibraryKey? = nil
  @State private var presented = false

  var body: some View {
    Button("Mac & Sync", systemImage:"desktopcomputer") { presented = true }
      .frame(minHeight:44)
      .accessibilityIdentifier("studio.document.mac")
      .fullScreenCover(isPresented:$presented) {
        StudioPage { StudioMac(page:page, target:target) }
      }
  }
}

struct StudioMac: View {
  let page: Int
  var target: TabletLibraryKey?
  var openReviews: (() -> Void)?
  @ObservedObject private var gateway = YazeSharedServices.shared.apiClient
  @AppStorage("Yaze.World.sync") private var enabled = true
  @State private var scanning = false
  @State private var invitation: YazePencilPairing?
  @State private var status = ""
  @State private var pairingStatus = ""
  @State private var host = ""
  @State private var working = false
  @State private var snapshot: StudioDesktop?
  @State private var cached: String?
  @State private var refresh = 0
  @State private var remote = false
  @State private var receipts: [StudioDelivery] = []
  @State private var failed = false
  @State private var sourcePage: Int?
  private struct Document: Identifiable { let id: TabletLibraryKey }
  @State private var document: Document?
  @State private var checking = false

  private var services: YazeSharedServices { .shared }
  private var activePage: Int { sourcePage ?? page }
  private var canOpen: Bool { target.map(StudioDesktop.supports) ?? false }

  private func syncStatus(open: Bool) async {
    let area = activePage
    guard enabled, !working, !host.isEmpty else { return }
    working = true
    defer { working = false }
    let previous = snapshot
    if !open { snapshot = nil }
    status = ""
    do {
      if open && target == nil { throw YazePencilError.stale }
      let result = try await StudioDesktop.request(area: area, open: open ? target : nil, previous: previous)
      guard enabled, activePage == area else { return }
      snapshot = result
      status = open ? "Selected in Yaze on Mac. No edits were sent." : "Desktop project verified."
    } catch is CancellationError { return }
    catch YazePencilError.stale {
      snapshot = nil
      status = "The desktop session or saved project differs. Check the project on Mac, then reconnect."
    } catch {
      snapshot = nil
      status = "Desktop unavailable. Open the same project with editor control enabled. Saved library access works separately."
    }
  }

  private func reopen(_ key: TabletLibraryKey, seen: StudioDesktop) async {
    let area = activePage
    guard enabled, !working, !checking, seen.workspaces?.contains(key) == true else { return }
    checking = true
    defer { checking = false }
    do {
      let current = try await StudioDesktop.request(area:area)
      guard current.session == seen.session, current.workspaces?.contains(key) == true,
            area == activePage, enabled else { throw YazePencilError.stale }
      let client = YazePencilClient()
      client.offline = true
      client.start(area,practice:false)
      var list = try? client.cachedLibrary(.catalog,page:area)
      if list?.version != key.version { list = try await client.fetchLibrary(.catalog,page:area) }
      let entries = key.kind == "room" ? list?.rooms : list?.sheets
      guard list?.version == key.version, entries?.contains(where:{ $0.id == key.id }) == true,
            area == activePage, enabled, snapshot?.session == current.session else { throw YazePencilError.stale }
      snapshot = current
      cached = key.version
      document = Document(id:key)
    } catch {
      if enabled { status = "Couldn’t match this desktop view. Check the session and saved project again." }
    }
  }

  private func connect(_ invite: YazePencilPairing) async {
    working = true
    defer { working = false }
    do {
      try await StudioPair.accept(invite)
      invitation = nil
      pairingStatus = "Paired. Return Home to open rooms and graphics."
      sourcePage = TabletResume.lastArea
      enabled = true
      refresh += 1
    } catch YazePencilError.stale {
      pairingStatus = "Different project. Your existing link and drafts were kept."
    } catch {
      pairingStatus = "Couldn’t pair. Check local network access and scan a fresh project code."
    }
  }

  @ViewBuilder private var connection: some View {
    Section("Saved project") {
      if !host.isEmpty {
        Toggle(isOn:$enabled) {
          VStack(alignment:.leading,spacing:4) {
            Text("Sync")
            Text(host).font(.footnote).foregroundStyle(.secondary)
          }
        }
      }
      if let invitation {
        Text("Use \(invitation.host) for this project?")
        Button("Pair project") { Task { await connect(invitation) } }.disabled(working)
        Button("Cancel", role: .cancel) { self.invitation = nil }.disabled(working)
      } else {
        Button(host.isEmpty ? "Pair project" : "Scan a new project code", systemImage: "qrcode.viewfinder") {
          scanning = true
        }.disabled(working)
      }
      if !pairingStatus.isEmpty { Text(pairingStatus).font(.callout) }
      if host.isEmpty {
        Text("On the Mac, open Pair Yaze in the project helper. Scan its code within two minutes.")
          .foregroundStyle(.secondary)
      }
      if !enabled && !host.isEmpty {
        Text("Downloads and review delivery are paused. Saved drafts stay available.")
      }
      if let cached {
        DisclosureGroup("Project details") {
          LabeledContent("Downloaded save", value: String(cached.prefix(10)))
          if let snapshot { LabeledContent("Mac save", value: String(snapshot.version.prefix(10))) }
        }.font(.callout)
      }
    }
  }

  @ViewBuilder private var desktop: some View {
    Section("Desktop Yaze") {
      if let snapshot {
        if snapshot.unsaved { Label("Unsaved changes on Mac", systemImage: "pencil.circle") }
        if openReviews != nil, let items = snapshot.workspaces, !items.isEmpty {
          Text("Open from Mac").font(.subheadline.weight(.medium))
          ForEach(items,id:\.self) { key in
            Button(String(format:key.kind == "room" ? "Open room $%03X here" : "Open sheet $%02X here",key.id),
                   systemImage:key.kind == "room" ? "square.grid.3x3" : "square.grid.4x3.fill") {
              Task { await reopen(key,seen:snapshot) }
            }.disabled(!enabled || checking || working)
              .accessibilityIdentifier("mac.open.\(key.kind).\(key.id)")
          }
          Text("Opens the saved project with any drafts on this device. Unsaved Mac edits stay on the Mac.")
            .font(.caption).foregroundStyle(.secondary)
        }
        if !snapshot.navigation {
          Text("Update desktop Yaze to open rooms and sheets from this device.")
        } else if let target {
          if !canOpen {
            Text("Open the default room or a global sheet to show it on Mac. The desktop cannot select this variant remotely.")
          } else if target.version != snapshot.version {
            Text("This preview belongs to another save. Refresh the library to open the current version.")
          } else {
            Button(String(format: target.kind == "room" ? "Show room $%03X on Mac" : "Show sheet $%02X on Mac", target.id),
                   systemImage: "macwindow") { Task { await syncStatus(open: true) } }
              .accessibilityIdentifier("studio.showOnMac")
              .disabled(working || !enabled)
          }
        }
      }
      if !status.isEmpty { Text(status).font(.callout).accessibilityIdentifier("studio.macStatus") }
      if working || checking {
        HStack {
          ProgressView()
          Text(checking ? "Opening document…" : snapshot == nil ? "Checking desktop…" : "Selecting on Mac…")
            .foregroundStyle(.secondary)
        }
      } else {
        Button("Check desktop session", systemImage: "arrow.clockwise") { refresh += 1 }
      }
    }
  }

  private var desktopTools: some View {
    Section("Desktop tools") {
      Button("Live Pencil & Overworld", systemImage: "applepencil") { remote = true }
      NavigationLink {
        DesktopConnectionView(apiClient: gateway, discovery: services.discovery, settingsStore: services.settingsStore,
                              autoConnector: services.autoConnector, embedded: true)
      } label: {
        Label(gateway.isConnected ? "Desktop connection" : "Connect desktop previews", systemImage: "network")
      }
      if let openReviews {
        Button("Reviews and inbox",systemImage:"tray",action:openReviews)
      }
      if gateway.isConnected {
        NavigationLink {
          RemoteRoomViewerView(apiClient: gateway, room: target.flatMap { $0.kind == "room" ? $0.id : nil } ?? 0)
        } label: { Label("Desktop room viewer", systemImage: "square.grid.3x3") }
        if let target, target.kind == "sheet", canOpen {
          NavigationLink { StudioDesktopSheet(client: gateway, sheet: target.id) } label: {
            Label("Desktop sheet preview", systemImage: "square.grid.4x3.fill")
          }
        }
        NavigationLink { RemoteCommandRunnerView(apiClient: gateway) } label: {
          Label("Desktop commands", systemImage: "terminal")
        }
      }
    }
  }

  private func receipt(_ record: StudioDelivery) -> some View {
    VStack(alignment:.leading,spacing:4) {
      Text(record.title).font(.headline)
      Text(record.date.formatted() + " · " + record.id.prefix(10)).font(.caption)
        .foregroundStyle(.secondary)
    }
  }

  @ViewBuilder private var history: some View {
    if !receipts.isEmpty || failed {
      Section("Sent for review") {
        if failed { Text("Some delivery records could not be read.") }
        if let last = receipts.first { receipt(last) }
        if receipts.count > 1 {
          DisclosureGroup("Earlier deliveries (\(receipts.count - 1))") {
            ForEach(receipts.dropFirst()) { record in receipt(record) }
          }
        }
        DisclosureGroup("Where to find reviews") {
          Text("In desktop Yaze, open View → Proposals → iPad.")
          if receipts.contains(where: { $0.spriteArt == true }) {
            Text("For sprites, choose Copy to Scratch. The indexed PNG stays in sync/sprite-review.")
          }
          if receipts.contains(where: { $0.objectArt == true }) {
            Text("For object art, check the room and entrance, then choose Copy to Scratch. Indexed tiles stay in sync/object-art.")
          }
          Text("Sending never applies changes.")
        }.font(.footnote)
      }
    }
  }

  var body: some View {
    List {
      if !host.isEmpty && enabled && (target != nil || openReviews != nil) { desktop }
      history
      connection
      if !host.isEmpty && enabled && target == nil && openReviews == nil { desktop }
      desktopTools
    }
    .navigationTitle("Mac & Sync").navigationBarTitleDisplayMode(.inline)
    .task(id: "\(refresh)-\(enabled)") {
      let area = activePage
      host = (try? JSONDecoder().decode(YazePencilPairing.self, from: Data(contentsOf: StudioPair.linkFile)).host) ?? ""
      cached = try? YazePencilClient().cachedLibrary(.catalog, page: area).version
      if StudioPair.installed {
        do { receipts = try StudioDelivery.list(area: area); failed = false }
        catch { failed = true }
      }
      if !enabled { snapshot = nil; status = "" }
      else { await syncStatus(open: false) }
    }
    .fullScreenCover(item:$document,onDismiss:{ refresh += 1 }) { item in
      TabletWorldEditor(initialEditor:item.id.kind == "room" ? "Dungeon" : "Graphics",selection:item.id)
    }
    .fullScreenCover(isPresented: $scanning) {
      QRPairingScannerView(project: true) { code in
        invitation = StudioPair.parse(code)
        pairingStatus = invitation == nil ? "Use the project code from Pair Yaze. Desktop preview codes go in Desktop connection." : ""
      }
    }
    .fullScreenCover(isPresented: $remote) {
      YazePencilWorkspace(desktopClient: gateway, settingsStore: services.settingsStore)
    }
  }
}

private struct StudioDesktopSheet: View {
  @ObservedObject var client: DesktopAPIClient
  let sheet: Int
  @State private var image: UIImage?
  @State private var camera = StudioCamera()
  @State private var attempt = 0
  @State private var error = false

  var body: some View {
    let host = client.connectedHost?.baseURL
    VStack {
      if let image {
        StudioViewport(camera: $camera, size: image.size, label: "Mac sheet", panOnly: true, touch: { _ in }) { context, view in
          context.draw(Image(uiImage: image).interpolation(.none), in: view.bounds)
        }
        StudioZoomTools(camera: $camera, focused: .constant(false), canFocus: false)
      } else if error { ContentUnavailableView("Sheet unavailable", systemImage: "network.slash") }
      else { ProgressView() }
    }
    .navigationTitle(String(format: "Desktop sheet $%02X", sheet))
    .toolbar { Button("Refresh", systemImage: "arrow.clockwise") { attempt += 1 } }
    .task(id: "\(String(describing: host))-\(attempt)-\(client.isConnected)") {
      image = nil
      error = false
      guard client.isConnected, let host, let data = try? await client.fetchSheetImage(sheetId: sheet),
            !Task.isCancelled, client.connectedHost?.baseURL == host,
            let result = UIImage(data: data) else { if !Task.isCancelled { error = true }; return }
      image = result
    }
  }
}

struct StudioDelivery: Codable, Identifiable {
  let id: String
  let title: String
  let date: Date
  var spriteArt: Bool? = nil
  var objectArt: Bool? = nil
  private static func folder(_ area: Int) throws -> URL {
    try TabletWorldPage.source(area).file(area).deletingLastPathComponent().appendingPathComponent("Delivered")
  }
  static func list(area: Int) throws -> [Self] {
    let folder = try folder(area)
    guard FileManager.default.fileExists(atPath: folder.path) else { return [] }
    return try FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)
      .filter { $0.pathExtension == "json" }.map { try JSONDecoder().decode(Self.self, from: Data(contentsOf: $0)) }
      .sorted { $0.date > $1.date }
  }
  func record(area: Int) throws {
    guard id.count == 64 && id.allSatisfy(\.isHexDigit) else { throw YazePencilError.invalid }
    let directory = try Self.folder(area)
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    try JSONEncoder().encode(self).write(to: directory.appendingPathComponent(id + ".json"), options: .atomic)
  }
}
