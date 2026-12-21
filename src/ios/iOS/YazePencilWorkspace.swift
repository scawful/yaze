import SwiftUI

/// Local project lifecycle. Opening a world never waits for a desktop session.
struct TabletWorldEditor: View {
  var initialEditor:String? = nil
  @StateObject private var document = YazePencilClient()

  var body: some View {
    Group {
      if document.offline {
        YazePencilCanvas(apiClient: document, initialEditor:initialEditor, restoreLocal:true)
      } else {
        ProgressView("Opening Oracle of Secrets…")
      }
    }
    .task {
      guard !document.offline else { return }
      let saved = TabletResume.lastArea
      document.offline = true
      document.initialMatch = false
      document.start((0..<192).contains(saved) ? saved : 0x61, practice: false)
    }
  }
}

struct YazePencilWorkspace: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var desktopClient: DesktopAPIClient
  @ObservedObject var settingsStore: YazeSettingsStore
  var resumeTarget: String? = nil
  @State private var resumeChecked = false
  @AppStorage("Yaze.PencilRemote.lastProject") private var lastMacProject = ""
  @State private var project: YazePencilProject?
  @State private var paired = false
  @State private var connecting = false
  @State private var connectionMessage = ""
  @State private var showDesktop = false
  @State private var refreshID = 0
  @StateObject private var client = YazePencilClient()
  @AppStorage("Yaze.PencilRemote.area") private var area = 0x61
  @State private var open = false
  @State private var notice = ""
  @State private var reviewing = false
  func start(_ practice: Bool, live:Bool = false, offline: Bool = false) {
    client.offline = offline
    if live, let project { lastMacProject = project.project }
    client.initialMatch = false
    client.live = live
    notice = ""
    client.start(area,practice:practice)
    open = true
  }
  @MainActor private func refreshProject() async {
    guard !open else { return }
    // Only the first explicit resume may open a canvas. Polls never navigate.
    let requested = resumeChecked ? nil : resumeTarget
    resumeChecked = true
    connecting = true
    defer { connecting = false }
    do {
      try YazePencilStorage.prepare()
      let url = YazePencilStorage.directory.appendingPathComponent("Mac.json")
      paired = FileManager.default.fileExists(atPath: url.path)
      guard paired else {
        project = nil
        connectionMessage = "No paired Mac on this iPad. Practice locally or open Desktop Connection."
        return
      }
      let state = try await client.projectStatus()
      guard !Task.isCancelled else { return }
      project = state
      connectionMessage = ""
      if let requested, !open, !showDesktop, !reviewing {
        if PencilResume.canJoin(expected: requested, active: state.project, live: state.live) {
          start(false, live: true)
        } else if !requested.isEmpty && requested != state.project {
          connectionMessage = "Open " + requested + " on your Mac to resume it. You can also join the current project below."
        } else if state.editor != "Overworld" {
          connectionMessage = "Open Overworld on your Mac to use Live Pencil."
        }
      }
    } catch YazePencilError.desktopUnavailable {
      guard !Task.isCancelled else { return }
      project = nil
      connectionMessage = "Mac connected. Open your project in Yaze on the Mac, then tap Connect."
    } catch {
      guard !Task.isCancelled else { return }
      project = nil
      connectionMessage = "Couldn’t reach the paired Mac. Check that Yaze is open and local network access is allowed."
    }
  }

  private var projectCard: some View {
    GroupBox {
      VStack(alignment: .leading, spacing: 10) {
        if let project {
          Text(project.project.isEmpty ? "No project open" : project.project)
            .font(.title2.bold()).textSelection(.enabled)
          LabeledContent("ROM", value: project.rom.isEmpty ? "None" : project.rom)
          LabeledContent("Editor", value: project.editor)
          if let sessions = project.sessions, sessions.count > 1 {
            DisclosureGroup("Open sessions (\(sessions.count))") {
              ForEach(sessions.indices, id: \.self) { index in
                let item = sessions[index]
                HStack {
                  Image(systemName: item.active ? "checkmark.circle.fill" : "circle")
                  Text(item.project + " · " + item.rom)
                  Spacer()
                  if item.unsaved { Text("Unsaved").foregroundStyle(.orange) }
                }.font(.callout)
              }
            }
          } else { LabeledContent("Open sessions", value: String(project.sessionCount)) }
          LabeledContent("Build", value: project.build)
          Label(project.unsaved ? "Unsaved changes on Mac" : "No pending changes on Mac",
                systemImage: project.unsaved ? "pencil.circle" : "checkmark.circle")
          Label(project.live ? "Live Pencil enabled" : "Live Pencil off",
                systemImage: project.live ? "applepencil" : "pause.circle")
        }
        if !connectionMessage.isEmpty {
          Text(connectionMessage).font(.callout)
        }
        ViewThatFits(in: .horizontal) {
          HStack { connectionButtons }
          VStack(alignment: .leading) { connectionButtons }
        }
      }.padding(4)
    } label: {
      Label("Mac project", systemImage: "desktopcomputer")
    }
  }

  @ViewBuilder private var connectionButtons: some View {
    Button {
      refreshID += 1
    } label: {
      HStack {
        if connecting { ProgressView() }
        Text(project == nil ? "Connect" : "Refresh")
      }.frame(minHeight: 44)
    }.disabled(connecting)
    Button("Desktop Connection") { showDesktop = true }.frame(minHeight: 44)
  }

  @State private var showConnection = false
  @State private var surface: TabletExtraKind?

  var body: some View {
    NavigationStack {
      VStack(spacing: 12) {
        HStack {
          if TabletWorldPage.installed {
            Button("Edit on iPad") { start(false, offline: true) }
              .buttonStyle(.borderedProminent)
          }
          Button("Join live canvas") { start(false, live: true) }
            .buttonStyle(.bordered).disabled(project?.live != true)
          Spacer()
          Button { showConnection = true } label: {
            Label(project?.project ?? "Mac", systemImage: "desktopcomputer")
          }
        }.controlSize(.large)
        WorldNavigator(area: area, extra: { surface = $0 }) { page in
          area = page
          start(false, offline: TabletWorldPage.installed)
        }
        if !notice.isEmpty { Text(notice) }
        HStack {
          Text(TabletWorldPage.installed ? "Choose a region to edit on this iPad." : "Choose a region for a Mac draft.")
          Spacer()
          Menu("More") {
            Button("Open Mac draft") { start(false) }.disabled(!paired)
            if client.draft, client.last != nil {
              Button("Send draft for review") {
                reviewing = true
                Task {
                  defer { reviewing = false }
                  do { try await client.offer(); notice = "Check Proposals in Yaze." }
                  catch { notice = "Check the Mac session and draft before retrying." }
                }
              }
            }
            Button("Practice locally") { start(true) }
          }
        }.font(.callout)
      }
      .padding().disabled(reviewing)
      .navigationTitle(TabletWorldPage.installed ? "Oracle of Secrets" : "Overworld")
      .navigationBarTitleDisplayMode(.inline)
      .sheet(item: $surface) { kind in
        TabletExtraMaps(kind: kind, host: area, version: nil)
      }
      .sheet(isPresented: $showConnection) {
        ScrollView {
          projectCard
          Text("To work live, open Overworld on your Mac and enable Live Pencil. Use Unified with Light and Special visible.")
        }.padding()
        .sheet(isPresented: $showDesktop) {
          DesktopConnectionView(apiClient: desktopClient, settingsStore: settingsStore)
        }
      }
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Back to Yaze") { dismiss() }.disabled(reviewing)
        }
      }
      .fullScreenCover(isPresented: $open, onDismiss: {
        if client.draft || client.offline { area = client.area }
        refreshID += 1
      }) {
        YazePencilCanvas(apiClient: client)
      }
      .task(id: refreshID) {
        guard !open else { return }
        await refreshProject()
        while paired && !Task.isCancelled && !open {
          do { try await Task.sleep(for: .seconds(5)) } catch { return }
          if !showDesktop && !reviewing { await refreshProject() }
        }
      }
    }
    .tint(.teal)
  }
}

// Pages meet at their actual edges. The visible terrain is the hit target.
struct TabletWorldButtons: View {
  let selected: Int
  let backgrounds: () -> Void
  let choose: (Int) -> Void
  private let worlds: [(short:String, name:String, icon:String, tint:Color)] = [
    ("LW","Light World","sun.max.fill",.orange),
    ("DW","Dark World","moon.fill",.purple),
    ("BG","Backgrounds and overlays","square.3.layers.3d",.teal)
  ]

  var body: some View {
    HStack(spacing:5) {
      ForEach(worlds.indices,id:\.self) { index in
        let world = worlds[index]
        let active = selected == index
        Button {
          if index == 2 { backgrounds() } else if !active { choose(index) }
        } label: {
          HStack(spacing:4) {
            Image(systemName:active ? "checkmark" : world.icon)
              .font(.caption.bold()).frame(width:15)
              .foregroundStyle(active ? Color.primary : world.tint)
            Text(world.short).font(.subheadline.bold())
          }
          .foregroundStyle(.primary)
          .padding(.horizontal,7).frame(minWidth:56,minHeight:36)
          .background(world.tint.opacity(active ? 0.32 : 0.10),in:RoundedRectangle(cornerRadius:10))
          .overlay(RoundedRectangle(cornerRadius:10).strokeBorder(world.tint.opacity(active ? 1 : 0.55),lineWidth:active ? 2 : 1))
          .frame(minHeight:44).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(world.name)
        .accessibilityAddTraits(active ? .isSelected : [])
      }
    }
  }
}

struct WorldNavigator: View {
  let area: Int
  let choose: (Int) -> Void
  @State private var world: Int
  let region: WorldArea?
  let extra: ((TabletExtraKind) -> Void)?
  init(area: Int, region: WorldArea? = nil, extra: ((TabletExtraKind) -> Void)? = nil, choose: @escaping (Int) -> Void) {
    self.area = area
    self.region = region
    self.extra = extra
    self.choose = choose
    _world = State(initialValue: area / 64 == 1 ? 1 : 0)
  }

  @ViewBuilder private var extraLinks:some View {
    if let extra {
      HStack {
        Button("Minish",systemImage:"leaf") { extra(.minish) }
      }.buttonStyle(.bordered).controlSize(.large)
    }
  }

  var body: some View {
    VStack(spacing: 10) {
      ViewThatFits {
        HStack {
          TabletWorldButtons(selected:world, backgrounds: { extra?(.overlays) }) { world = $0 }
          extraLinks
        }
        VStack {
          TabletWorldButtons(selected:world, backgrounds: { extra?(.overlays) }) { world = $0 }
          extraLinks
        }
      }
      GeometryReader { proxy in
        let side = floor(min(proxy.size.width, proxy.size.height) / 8)
        ScrollViewReader { reader in
          ScrollView {
            VStack(spacing:0) {
              ForEach(world == 1 ? [1] : [0, 2], id: \.self) { bank in
                grid(bank, side:side).id(bank)
              }
            }.frame(maxWidth:.infinity)
          }
          .onAppear { reader.scrollTo(area / 64, anchor:.top) }
          .onChange(of:world) { _, bank in reader.scrollTo(bank, anchor:.top) }
        }
      }
    }
  }

  private func grid(_ bank:Int, side:CGFloat) -> some View {
    LazyVGrid(columns: Array(repeating: GridItem(.fixed(side),spacing:0),count:8),spacing:0) {
      ForEach((bank * 64)..<(bank * 64 + 64), id: \.self) { page in
        Button { choose(page) } label: {
          WorldThumbnail(page: page)
            .frame(width: side,height: side)
            .overlay {
              if region == nil && area == page { Rectangle().strokeBorder(.mint,lineWidth:3) }
            }
        }.buttonStyle(.plain).accessibilityLabel("Region \(page % 8 + 1), \(page % 64 / 8 + 1)")
      }
    }
    .frame(width:side*8,height:side*8)
    .overlay {
      if let region {
        Canvas { context, _ in
          for p in bank*64..<(bank*64+64) where region.parents[p] == p {
            guard let last = region.members(p).last else { continue }
            let box = CGRect(x:CGFloat(p%8)*side,y:CGFloat(p%64/8)*side,
                             width:CGFloat(last%8-p%8+1)*side,height:CGFloat(last/8-p/8+1)*side)
            let active = region.parents[area] == p
            context.stroke(Path(box.insetBy(dx:1,dy:1)),
                           with:.color(active ? .mint : .white.opacity(0.6)),lineWidth:active ? 3 : 1)
          }
        }.allowsHitTesting(false)
      }
    }
  }
}

private struct WorldThumbnail: View {
  let page: Int
  @State private var artwork: UIImage?
  var body: some View {
    ZStack {
      Color.secondary.opacity(0.08)
      if let artwork { Image(uiImage:artwork).resizable().interpolation(.none) }
    }
    .task(id:page) {
      let tile = await Task.detached(priority:.utility) {
        TabletWorldPage.preview(page)?.preparingThumbnail(of: CGSize(width:192,height:192))
      }.value
      if !Task.isCancelled { artwork = tile }
    }
  }
}

// Only local, project-bound navigation survives a relaunch. Never restore a live session.
struct TabletResume: Codable {
  static let storage = "Yaze.Tablet.location.v1"
  let anchor: String
  let area: Int
  let editor: String
  let selection: TabletLibraryKey?

  static func read() -> Self? {
    guard let bytes = UserDefaults.standard.data(forKey:storage),
          let value = try? JSONDecoder().decode(Self.self,from:bytes),
          let source = try? TabletWorldPage.source(value.area), source.base == value.anchor else { return nil }
    return value
  }

  static func record(_ area:Int, _ editor:String, _ selection:TabletLibraryKey? = nil) {
    guard let page = try? TabletWorldPage.source(area),
          let data = try? JSONEncoder().encode(Self(anchor:page.base,area:area,editor:editor,selection:selection)) else { return }
    UserDefaults.standard.set(data,forKey:storage)
  }

  static var lastArea: Int {
    if let saved = read() { return saved.area }
    let old = UserDefaults.standard.object(forKey:"Yaze.PencilRemote.area") as? Int ?? 0x61
    return (0..<192).contains(old) ? old : 0x61
  }

  var title: String {
    if let key = selection {
      return String(format:key.kind == "room" ? "Room $%03X" : "Sheet $%02X",key.id)
    }
    return editor == "Overworld" ? String(format:"Overworld · $%02X",area) : editor
  }
}

struct TabletProjectHome: View {
  let open: (String?) -> Void
  let projects, projectFile, rom, classic, remote, connection, settings: () -> Void
  @State private var details = false
  @State private var preview: UIImage?
  private let installed = TabletWorldPage.installed
  private let recent = TabletResume.read()

  private var actions: some View {
    VStack(alignment:.leading, spacing:14) {
      Text("On this iPad").foregroundStyle(.secondary)
      Text("Oracle of Secrets").font(.largeTitle.bold())
      Text(recent?.title ?? String(format:"Overworld · $%02X",TabletResume.lastArea))
      HStack { continueButton; editors }
      LazyVGrid(columns:[GridItem(.adaptive(minimum:134))],spacing:8) {
        ForEach(["Overworld","Dungeon","Graphics"],id:\.self) { item in
          Button { open(item) } label: {
            Text(item).frame(maxWidth:.infinity,minHeight:34)
          }
        }
      }.buttonStyle(.bordered)
    }.padding(26).frame(maxWidth:.infinity,alignment:.leading)
  }

  private var continueButton: some View {
    Button("Continue") { open(nil) }.buttonStyle(.borderedProminent).controlSize(.large)
  }

  private var editors: some View {
    Menu("More") {
      ForEach(["Room palette","Sprites","Dialogue","Plan Art","Map squares"],id:\.self) { item in
        Button(item) { open(item) }
      }
    }.controlSize(.large).buttonStyle(.bordered)
  }

  var body: some View {
    GeometryReader { geo in
      ScrollView {
        VStack(alignment:.leading,spacing:20) {
          Text("Yaze").font(.title.bold())
          if installed {
            HStack(spacing:0) {
              actions
              if geo.size.width > 680, let preview {
                Image(uiImage:preview).interpolation(.none).resizable().scaledToFill()
                  .frame(width:min(390,geo.size.width * 0.39),height:300).clipped().accessibilityHidden(true)
              }
            }.background(.regularMaterial,in:RoundedRectangle(cornerRadius:24))
              .clipShape(RoundedRectangle(cornerRadius:24))
          }
          LazyVGrid(columns:[GridItem(.adaptive(minimum:154))],spacing:12) {
            Menu("Open…",systemImage:"folder") {
              Button("Manage projects",action:projects)
              Button("Project file…",action:projectFile)
              Button("ROM…",action:rom)
              Button("Classic editor",action:classic)
            }
            if installed {
              Button("Project status",systemImage:"arrow.triangle.2.circlepath") { details = true }
            }
            Menu("Mac",systemImage:"desktopcomputer") {
              Button("Manage connection",action:connection)
              Button("Remote workspace",action:remote)
            }
            Button("Settings",systemImage:"gearshape",action:settings)
          }.controlSize(.large).buttonStyle(.bordered)
        }.frame(maxWidth:850).padding(24)
          .frame(maxWidth:.infinity,minHeight:geo.size.height)
      }
      .background(Color(uiColor:.systemGroupedBackground).ignoresSafeArea())
    }
    .task {
      if let key = recent?.selection,
         let bytes = try? YazePencilClient().cachedLibrary(key,page:TabletResume.lastArea).image {
        preview = UIImage(data:bytes)
      } else { preview = TabletWorldPage.preview(TabletResume.lastArea) }
    }
    .sheet(isPresented:$details) { TabletProjectStatus(area:TabletResume.lastArea) }
  }
}

struct TabletProjectStatus: View {
  let area:Int
  @Environment(\.dismiss) private var dismiss
  @AppStorage("Yaze.World.sync") private var sync = true
  @State private var local:String?
  @State private var remote:String?
  @State private var checked:Date?
  @State private var checking = false
  @State private var problem = ""
  @State private var differences = [String]()
  @State private var scanned = false
  @State private var unreadable = 0
  @State private var attempt = 0
  private var paired:Bool { FileManager.default.fileExists(atPath:YazePencilStorage.directory.appendingPathComponent("World.json").path) }

  private func compare() async {
    checking = true
    defer { checking = false }
    problem = ""
    remote = nil
    checked = nil
    do {
      let client = YazePencilClient()
      let source = try TabletWorldPage.source(area)
      let body = try JSONSerialization.data(withJSONObject:["anchor":source.base,"library":["kind":"catalog","id":0,"variant":0,"version":""]])
      let bytes = try await client.call("world",body:body,pageID:area)
      try Task.checkCancellation()
      let result = try JSONDecoder().decode(TabletLibraryData.self,from:bytes)
      guard result.matches(.catalog), try TabletWorldPage.source(area).base == source.base else { throw YazePencilError.stale }
      local = try? client.cachedLibrary(.catalog,page:area).version
      remote = result.version
      checked = Date()
    } catch is CancellationError { return }
    catch YazePencilError.stale { problem = "Project mismatch. Check the paired Mac project." }
    catch { problem = "Couldn’t check the Mac. Verify Wi-Fi and the Mac helper." }
  }

  var body: some View {
    NavigationStack {
      List {
        Section {
          LabeledContent("World helper",value:paired ? "Paired" : "Not paired")
          Toggle("Sync while editing",isOn:$sync)
          if let local { LabeledContent("Cached catalog",value:String(local.prefix(12))) }
          else { Text("No catalog cached") }
          if let remote, let checked {
            LabeledContent("Mac save",value:String(remote.prefix(12)))
            if let local {
              Label(local == remote ? "Catalog matches Mac save" : "Mac save differs from cached catalog",
                    systemImage:local == remote ? "checkmark.circle" : "exclamationmark.triangle")
            }
            Text("Checked " + checked.formatted()).font(.caption)
          } else if !problem.isEmpty { Text(problem) }
          else if !checking { Text("Mac save not checked") }
          Button(checking ? "Checking…" : "Check Mac save") { attempt += 1 }.disabled(checking || !paired)
        } header: { Text("Oracle of Secrets") } footer: {
          Text("Checking compares catalog revisions only. Sync can send drafts for review. Open Changes and sync in Overworld for review and conflict status.")
        }
        Section("Terrain vs. last saved baseline") {
          if !scanned { ProgressView() }
          else if differences.isEmpty && unreadable == 0 { Text("No local tile differences") }
          if unreadable > 0 { Text("Pages unavailable: \(unreadable)") }
          ForEach(differences,id:\.self) { Text($0) }
          Text("Art, dialogue and other proposals are separate from these tile counts.").font(.footnote).foregroundStyle(.secondary)
        }
      }.navigationTitle("Project status").navigationBarTitleDisplayMode(.inline)
        .toolbar { Button("Done") { dismiss() } }
        .task(id:attempt) { if attempt > 0 { await compare() } }
        .task {
          local = try? YazePencilClient().cachedLibrary(.catalog,page:area).version
          var rows = [String](), missing = 0
          for id in 0..<192 {
            if Task.isCancelled { return }
            await Task.yield()
            do {
              let page = try TabletWorldPage.source(id)
              guard let draft = try page.draft(id) else { continue }
              let base = draft.baseline ?? page.tiles
              guard base.count == 1024, draft.tiles.count == 1024, draft.target == "\(page.base)-\(id)" else { missing += 1; continue }
              let count = zip(base,draft.tiles).filter { $0 != $1 }.count
              if count > 0 { rows.append(String(format:"Map $%02X · %d changed tiles",id,count)) }
            } catch { missing += 1 }
          }
          differences = rows; unreadable = missing; scanned = true
        }
    }
  }
}
