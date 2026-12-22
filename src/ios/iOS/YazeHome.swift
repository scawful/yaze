import SwiftUI

/// A document on Home always carries its exact cache identity. A catalog
/// refresh, entrance change or project replacement invalidates the thumbnail.
private struct HomeDocument: Identifiable {
  let id: TabletLibraryKey
  let title: String
  let detail: String
  let image: UIImage?
  var colors: [UInt32] = []
  var number: String { String(format:id.kind == "room" ? "$%03X" : "$%02X",id.id) }
  var route: String { id.kind == "room" ? "Dungeon" : id.kind == "sheet" ? "Graphics" : "Sprites" }
}

private struct HomeLibrary {
  let area: Int
  let catalog: TabletLibraryData
  var rooms = [HomeDocument]()
  var sheets = [HomeDocument]()
  var sprites = [HomeDocument]()
  var people = [SpriteStudioPacket.Entry]()
  var receipt: StudioDelivery?

  @MainActor static func read(_ page: Int) async -> Self? {
    let client = YazePencilClient()
    guard let catalog = try? client.cachedLibrary(.catalog,page:page) else { return nil }
    var home = Self(area:page,catalog:catalog)
    let downloaded = client.downloaded(page:page,version:catalog.version)
    let recent = TabletResume.recent(page,version:catalog.version)
    home.receipt = try? StudioDelivery.list(area:page).first
    for kind in ["room","sheet"] {
      let room = kind == "room"
      let entries = (room ? catalog.rooms : catalog.sheets) ?? []
      let names = Dictionary(uniqueKeysWithValues:entries.map { ($0.id, $0.name) })
      var keys = recent.filter { $0.kind == kind }
      // A room's default render and each selected entrance can coexist.
      // Only request known sheet windows. Never substitute a global sheet.
      for entry in entries {
        let variants = room ? [-1] : (0xDF...0xFE).contains(entry.id) ? [0,1,2,3,4] : [0]
        for variant in variants {
          let key = TabletLibraryKey(kind:kind,id:entry.id,variant:variant,version:catalog.version)
          if downloaded.contains(key.filename), !keys.contains(key) { keys.append(key) }
        }
        if keys.count >= 12 { break }
      }
      for key in keys.prefix(12) {
        guard !Task.isCancelled else { return nil }
        guard let name = names[key.id], let data = try? client.cachedLibrary(key,page:page),
              let bytes = data.image, let source = UIImage(data:bytes) else { continue }
        if room {
          let entrance = key.variant < 0 ? "Default" : String(format:"Entrance $%02X",key.variant)
          var image = source
          var detail = "\(entrance) · \(data.objects?.count ?? 0) objects"
          if let drawing = try? StudioRoom.localDrawing(data,key:key), let raster = drawing.image {
            image = UIImage(cgImage:raster)
            detail = entrance + (drawing.skipped == 0 ? " · Local art" : " · Partial preview")
          }
          let folder = TabletConstruction.folder
          if FileManager.default.fileExists(atPath:TabletConstruction.file(key,in:folder).path),
             let plan = try? TabletConstruction(room:data,key:key,folder:folder), plan.rows != plan.original {
            detail = entrance + " · Saved layout"
          }
          home.rooms.append(HomeDocument(id:key,title:name,detail:detail,image:image))
          if home.rooms.count == 4 { break }
        } else {
          let window = data.window == "global" ? "Global" :
            ["Light World","Dark World","Special","Dungeon","Minish"][key.variant]
          var image = source
          var detail = window
          var inks: [UInt32] = []
          if let model = try? TabletPainting(sheet:data,folder:TabletPainting.folder),
             let binding = model.bindings.first, let preview = try? StudioDrawingChoice.preview(model) {
            inks = binding.page.colors.map(TabletPainting.rgba)
            if let draft = model.sheetImage(binding, source:preview.0) { image = UIImage(cgImage:draft) }
            if preview.1 != "Source" { detail += " · " + preview.1 }
          }
          home.sheets.append(HomeDocument(id:key,title:name,detail:detail,image:image,colors:inks))
          if home.sheets.count == 4 { break }
        }
        await Task.yield()
      }
    }
    let source = SpriteStudioSource(client:client,page:page,enabled:false,version:catalog.version,room:nil)
    let directory = TabletLibraryKey(kind:"sprites",id:0,variant:0,version:catalog.version)
    home.people = (try? await source.load(directory).0.directory) ?? []
    let portraitRows = home.people.filter { $0.drawing != nil || $0.thumbnail != nil || $0.pose != nil }
    func spriteKey(_ entry: SpriteStudioPacket.Entry) -> TabletLibraryKey {
      entry.location(version:catalog.version)
    }
    let ordered = recent.filter { $0.kind == "sprite" }.compactMap { key in
      home.people.first { spriteKey($0) == key }
    }
    for row in ordered + portraitRows {
      guard !Task.isCancelled else { return nil }
      let key = spriteKey(row)
      guard !home.sprites.contains(where:{ $0.id == key }) else { continue }
      var image = row.thumbnail.flatMap { UIImage(data:$0) }
      var detail = row.pose.map { "\($0.frames.count) frames" } ?? row.category
      if let drawing = row.drawing {
        let art = StudioNPC(entry:row,drawing:drawing,version:catalog.version,shared:1)
        if let model = try? art.open(), let (bytes,kind) = try? StudioDrawingChoice.preview(model),
           let draft = StudioPixelBoard.image(bytes,map:.portrait(bytes),
                                              palettes:[drawing.colors.map(StudioPose.rgba)]) {
          image = UIImage(cgImage:draft)
          detail = kind == "Source" ? "Artwork" : kind
        }
      } else if let pose = row.pose, let frame = pose.frames.first {
        var art = [TabletLibraryKey:SpriteStudioPacket.Art]()
        for cell in frame {
          guard let tile = SpriteStudioPacket.key(cell,room:nil,row:nil,version:catalog.version), art[tile] == nil
          else { continue }
          art[tile] = try? await source.load(tile).0.spriteArt
        }
        if let sheet = frame.first?.sheet,
           let preview = StudioPose(entry:row,version:catalog.version,frame:0,clip:0,sheet:sheet,
                                    room:nil,override:nil,art:art),
           let binding = art.first(where:{ $0.key.id == sheet })?.value {
          var indices = binding.indices
          let sheetKey = TabletLibraryKey(kind:"sheet",id:sheet,variant:0,version:catalog.version)
          if let packet = try? client.cachedLibrary(sheetKey,page:page), preview.matches(packet),
             let model = try? TabletPainting(sheet:packet,folder:TabletPainting.folder),
             let (draft,label) = try? StudioDrawingChoice.preview(model), draft.count == 4096 {
            indices = draft
            if label != "Source" { detail = label }
          }
          if let map = preview.map(frame:0,bytes:indices),
             let result = StudioPixelBoard.image(indices,map:map,palettes:preview.palettes) {
            image = UIImage(cgImage:result)
          }
        }
      }
      // Keep recent shortcuts, but give other shelf positions to actual
      // artwork. Geometry-only entries stay available in search and Sprites.
      guard image != nil || recent.contains(key) else { continue }
      home.sprites.append(HomeDocument(id:key,title:row.name,detail:detail,image:image))
      if home.sprites.count == 6 { break }
      await Task.yield()
    }
    guard !Task.isCancelled, (try? client.cachedLibrary(.catalog,page:page).version) == catalog.version
    else { return nil }
    return home
  }
}

/// Home shares the same route for a thumbnail, search hit and library item.
/// Editors own their whole screen until the document is closed.
struct YazeHome: View {
  let reviews: () -> Void
  var openTab: ((CompanionTabView.Tab) -> Void)? = nil

  private enum Destination {
    case project(String, TabletLibraryKey? = nil)
    case gallery(StudioGallery.Start)
    case extra(TabletExtraKind)
    case mac, settings, tools, status
    case atlas, showcase, agents, oracleTools
  }
  private struct Launch: Identifiable {
    let id = UUID()
    let destination: Destination
  }
  @ObservedObject private var apiClient = YazeSharedServices.shared.apiClient
  @State private var launch: Launch?
  @State private var library: HomeLibrary?
  @State private var drawings = [StudioDrawing]()
  @AppStorage(HomeDrawing.storage) private var looseFrame = Data()
  @State private var installed = StudioPair.installed
  @State private var linked = false
  @State private var query = ""
  @State private var editor = ""
  @State private var refresh = 0
  @State private var loading = true
  @State private var syncHint = ""
  @State private var readID = UUID()
  @State private var worldPreview: UIImage?
  @AppStorage("Yaze.World.sync") private var sync = true
  @Environment(\.dynamicTypeSize) private var typeSize
  @Environment(\.scenePhase) private var phase

  private func open(_ destination: Destination) {
    launch = Launch(destination:destination)
  }

  private func reload(fetch: Bool = false) async {
    let id = UUID()
    readID = id
    loading = true
    defer { if readID == id { loading = false } }
    let page = TabletResume.lastArea
    installed = StudioPair.installed
    linked = FileManager.default.fileExists(atPath:StudioPair.linkFile.path)
    drawings = (try? StudioDrawing.files().prefix(6).compactMap { try? StudioDrawing.load($0) }) ?? []
    syncHint = ""
    worldPreview = TabletWorldPage.installed ? TabletWorldPage.preview(page) : nil
    guard installed else { library = nil; return }
    let client = YazePencilClient()
    let cached = try? client.cachedLibrary(.catalog,page:page)
    if library?.area != page || library?.catalog.version != cached?.version { library = nil }
    // A first pairing gets the index without another trip through a browser.
    // Otherwise Home stays useful offline and pull-to-refresh is explicit.
    if linked && sync && (fetch || cached == nil) {
      client.offline = true
      client.start(page,practice:false)
      do {
        syncHint = cached == nil ? "Loading the room and graphics index from your Mac…" : ""
        _ = try await client.fetchLibrary(.catalog,page:page)
        if readID == id { syncHint = "" }
      } catch {
        guard !Task.isCancelled, readID == id else { return }
        syncHint = cached == nil ? "Connect to your Mac and pull down to load the library." :
          "Mac unavailable. Showing downloaded documents."
      }
    }
    guard !Task.isCancelled, readID == id, TabletResume.lastArea == page else { return }
    let value = await HomeLibrary.read(page)
    if !Task.isCancelled, readID == id, TabletResume.lastArea == page { library = value }
  }

  private var macState: String {
    if linked { return sync ? "Paired" : "Sync paused" }
    return installed ? "Offline" : "Pair Mac"
  }

  private func header(_ wide: Bool) -> some View {
    HStack(spacing:wide ? 22 : 12) {
      Text("Yaze").font(.title.bold()).accessibilityIdentifier("yaze.home")
      Spacer(minLength:2)
      Button {
        YazeWorkspaceSwitcher.openImGui()
      } label: {
        Label(wide ? "ImGui editors" : "ImGui",systemImage:"macwindow")
          .font(.subheadline.weight(.semibold)).frame(minHeight:44)
      }.accessibilityLabel("ImGui editors").accessibilityIdentifier("home.imgui")
        .accessibilityValue(editor)
      Button { open(.mac) } label: {
        HStack(spacing:6) {
          Image(systemName:"desktopcomputer")
          VStack(alignment:.leading,spacing:0) {
            Text(wide ? "Mac & Sync" : "Mac").font(.subheadline.weight(.semibold))
            if wide { Text(macState).font(.caption).foregroundStyle(.secondary) }
          }
        }.frame(minWidth:44,minHeight:44)
      }.accessibilityLabel("Mac & Sync").accessibilityValue(macState).accessibilityIdentifier("studio.mac")
      Button("Settings",systemImage:"gearshape") { open(.settings) }
        .labelStyle(.iconOnly).frame(width:44,height:44)
    }.foregroundStyle(.primary)
      .padding(.leading,wide ? 28 : 16).padding(.trailing,wide ? 22 : 8).padding(.vertical,4)
      .background(.bar).overlay(alignment:.bottom) { Divider() }
  }

  private func section(_ title: String, count: Int? = nil, action: @escaping () -> Void) -> some View {
    Button(action:action) {
      HStack(spacing:7) {
        Text(title).font(.title3.bold()).foregroundStyle(.primary)
        Image(systemName:"chevron.forward").font(.callout.bold()).foregroundStyle(Color.studioAccent)
        Spacer()
        if let count, count > 0 { Text("\(count)").font(.subheadline.monospacedDigit()).foregroundStyle(.secondary) }
      }.frame(minHeight:44).contentShape(Rectangle())
    }.buttonStyle(.plain).accessibilityLabel(title)
  }

  private func strip(_ words: [UInt32]) -> some View {
    HStack(spacing:1) {
      ForEach(words.indices,id:\.self) { i in
        let w = words[i]
        Color(red:Double(w & 255)/255,green:Double((w>>8)&255)/255,blue:Double((w>>16)&255)/255)
      }
    }.frame(height:9).clipShape(RoundedRectangle(cornerRadius:3)).accessibilityHidden(true)
  }

  private func preview(_ doc: HomeDocument, maxHeight: CGFloat) -> some View {
    let room = doc.id.kind == "room"
    let sprite = doc.id.kind == "sprite"
    return Button { open(.project(doc.route,doc.id)) } label: {
      VStack(alignment:.leading,spacing:7) {
        ZStack {
          Color(uiColor:.secondarySystemFill)
          if let image = doc.image {
            Image(uiImage:image).resizable().interpolation(.none).scaledToFit()
              .padding(room ? 0 : sprite ? 8 : 4)
          } else {
            Image(systemName:"figure.walk.motion").font(.title).foregroundStyle(.secondary)
          }
        }.frame(height:maxHeight).clipShape(RoundedRectangle(cornerRadius:9))
        if !doc.colors.isEmpty { strip(doc.colors) }
        HStack(spacing:5) {
          Text(doc.number).monospaced().foregroundStyle(Color.studioAccent)
          Text(doc.title).lineLimit(1)
        }.font(.subheadline.weight(.semibold))
        Text(doc.detail).font(.caption).foregroundStyle(.secondary).lineLimit(1)
      }.contentShape(Rectangle())
    }.buttonStyle(.plain)
      .accessibilityLabel("\(doc.route) \(doc.number) \(doc.title), \(doc.detail)")
      .accessibilityIdentifier("home.\(doc.id.kind).\(doc.id.id).\(doc.id.variant)")
  }

  @ViewBuilder private func roomShelf(_ wide: Bool) -> some View {
    let rows = library?.rooms ?? []
    VStack(alignment:.leading,spacing:4) {
      section("Dungeon",count:library?.catalog.rooms?.count) { open(.project("Dungeon")) }
      if let first = rows.first {
        if wide {
          preview(first,maxHeight:330)
          if rows.count > 1 {
            HStack(alignment:.top,spacing:12) {
              ForEach(rows.dropFirst()) { row in preview(row,maxHeight:104) }
            }.padding(.top,8)
          }
        } else {
          ScrollView(.horizontal) {
            HStack(alignment:.top,spacing:16) {
              ForEach(rows) { row in
                Button { open(.project(row.route,row.id)) } label: {
                  HStack(spacing:14) {
                    if let image = row.image {
                      Image(uiImage:image).resizable().interpolation(.none).scaledToFit()
                        .frame(width:116,height:116).clipShape(RoundedRectangle(cornerRadius:8))
                    }
                    VStack(alignment:.leading,spacing:5) {
                      Text(row.number).font(.callout.monospaced().weight(.semibold)).foregroundStyle(Color.studioAccent)
                      Text(row.title).font(.headline).lineLimit(2)
                      Text(row.detail).font(.caption).foregroundStyle(.secondary)
                    }.multilineTextAlignment(.leading)
                  }.frame(minWidth:252,alignment:.leading).contentShape(Rectangle())
                }.buttonStyle(.plain).accessibilityIdentifier("home.room.\(row.id.id).\(row.id.variant)")
              }
            }
          }.scrollIndicators(.hidden)
        }
      } else if let catalog = library?.catalog {
        indexRows(catalog, rooms:true, count:wide ? 5 : 3)
      } else { missing("Dungeon",title:"Browse rooms by name or number",symbol:"square.grid.3x3") }
    }
  }

  /// Freshly paired libraries can open real documents before a thumbnail
  /// has been downloaded. These rows carry the same key as a search hit.
  private func indexRows(_ catalog:TabletLibraryData, rooms:Bool, count:Int) -> some View {
    let entries = (rooms ? catalog.rooms : catalog.sheets) ?? []
    return ForEach(entries.prefix(count)) { entry in
      let key = TabletLibraryKey(kind:rooms ? "room" : "sheet",id:entry.id,
                                 variant:rooms ? -1 : 0,version:catalog.version)
      Button { open(.project(rooms ? "Dungeon" : "Graphics",key)) } label: {
        HStack(spacing:12) {
          Text(String(format:rooms ? "$%03X" : "$%02X",entry.id)).monospaced()
            .foregroundStyle(Color.studioAccent)
          Text(entry.name).lineLimit(2)
          Spacer()
          Image(systemName:"arrow.down.circle").foregroundStyle(.secondary)
        }.font(.callout).frame(minHeight:44).contentShape(Rectangle())
          .multilineTextAlignment(.leading)
      }.buttonStyle(.plain).accessibilityIdentifier("index.\(key.kind).\(entry.id)")
    }
  }

  private func missing(_ route: String, title: String, symbol: String) -> some View {
    Button { open(.project(route)) } label: {
      Label(title,systemImage:symbol).font(.callout)
        .frame(maxWidth:.infinity,minHeight:44,alignment:.leading)
        .multilineTextAlignment(.leading)
    }
  }

  private func artwork(_ wide: Bool) -> some View {
    let sheets = library?.sheets ?? []
    let sprites = library?.sprites ?? []
    return VStack(alignment:.leading,spacing:4) {
      section("Graphics",count:library?.catalog.sheets?.count) { open(.project("Graphics")) }
      if sheets.isEmpty, let catalog = library?.catalog {
        indexRows(catalog,rooms:false,count:wide ? 3 : 2)
      } else if sheets.isEmpty {
        missing("Graphics",title:"Find a sheet or graphics window",symbol:"square.grid.4x3.fill")
      } else {
        ScrollView(.horizontal) {
          HStack(alignment:.top,spacing:14) {
            ForEach(sheets) { doc in
              preview(doc,maxHeight:wide ? 100 : 78).frame(width:wide ? 385 : 284)
            }
          }
        }.scrollIndicators(.hidden)
      }
      Divider().padding(.top,12)
      section("Sprites",count:library?.people.count) { open(.project("Sprites")) }
      if sprites.isEmpty {
        missing("Sprites",title:"Find character art or animation",symbol:"figure.walk.motion")
      } else {
        ScrollView(.horizontal) {
          HStack(alignment:.top,spacing:12) {
            ForEach(sprites) { doc in
              preview(doc,maxHeight:wide ? 106 : 84).frame(width:wide ? 144 : 134)
            }
          }
        }.scrollIndicators(.hidden)
      }
    }
  }

  @ViewBuilder private func drawingArea(_ wide: Bool) -> some View {
    if (!installed && drawings.isEmpty) || looseFrame.contains(where:{ $0 != 0 }) {
      HomeDrawing(wide:wide) { bytes in open(.gallery(.sketch(bytes))) }
      Divider()
    }
    myDrawings
  }

  private var myDrawings: some View {
    VStack(alignment:.leading,spacing:4) {
      section("My drawings") { open(.gallery(.browse)) }
      if !drawings.isEmpty {
        ScrollView(.horizontal) {
          HStack(alignment:.top,spacing:16) {
            ForEach(drawings) { item in
              Button { open(.gallery(.drawing(item.id))) } label: {
                VStack(alignment:.leading,spacing:7) {
                  if let image = item.thumbnail {
                    Image(decorative:image,scale:1).resizable().interpolation(.none).scaledToFit()
                      .frame(width:222,height:80).background(.quaternary,in:RoundedRectangle(cornerRadius:8))
                  }
                  Text(item.name).font(.subheadline.weight(.medium)).lineLimit(1)
                }.frame(width:222,alignment:.leading)
              }.buttonStyle(.plain).accessibilityLabel(item.name).accessibilityIdentifier("home.drawing.\(item.id)")
            }
          }
        }.scrollIndicators(.hidden)
      }
      ViewThatFits(in:.horizontal) {
        HStack(spacing:22) { fileActions }.fixedSize(horizontal:true,vertical:false)
        VStack(alignment:.leading,spacing:4) { fileActions }
      }
    }
  }

  @ViewBuilder private var fileActions: some View {
    Button("New drawing",systemImage:"plus") { open(.gallery(.create)) }.frame(minHeight:44)
    Button("Import PNG",systemImage:"square.and.arrow.down") { open(.gallery(.importPNG)) }.frame(minHeight:44)
  }

  private func find(_ query: String) -> [HomeDocument] {
    guard let library else { return [] }
    var result = [HomeDocument]()
    for kind in ["room","sheet"] {
      let room = kind == "room"
      for entry in (room ? library.catalog.rooms : library.catalog.sheets) ?? [] {
        let item = TabletBrowserItem(id:room ? .room(entry.id) : .sheet(entry.id),name:entry.name,detail:entry.detail)
        if item.matches(query) {
          let key = TabletLibraryKey(kind:kind,id:entry.id,variant:room ? -1 : 0,version:library.catalog.version)
          result.append(HomeDocument(id:key,title:entry.name,detail:entry.detail,image:nil))
        }
      }
    }
    for entry in library.people {
      guard TabletBrowserItem(id:.object(entry.sprite),name:entry.title,detail:entry.category).matches(query) else { continue }
      let key = entry.location(version:library.catalog.version)
      result.append(HomeDocument(id:key,title:entry.name,detail:entry.category,image:nil))
    }
    return result
  }

  @ViewBuilder private var searchResults: some View {
    let results = find(query)
    if results.isEmpty {
      ContentUnavailableView("No matches in this library",systemImage:"magnifyingglass",
        description:Text("Try a name or hex ID. Open Sprites to download its directory."))
    } else {
      LazyVStack(alignment:.leading,spacing:0) {
        ForEach(results) { item in
          Button { open(.project(item.route,item.id)) } label: {
            HStack(spacing:12) {
              Text(item.number).font(.subheadline.monospaced().weight(.semibold)).foregroundStyle(Color.studioAccent)
              VStack(alignment:.leading,spacing:2) {
                Text(item.title).font(.headline)
                Text(item.route + (item.id.kind == "sprite" && item.id.variant >= 0
                                   ? String(format:" · subtype $%02X",item.id.variant) : ""))
                  .font(.caption).foregroundStyle(.secondary)
              }
              Spacer()
              Image(systemName:"chevron.forward").font(.caption).foregroundStyle(.secondary)
            }.multilineTextAlignment(.leading).padding(.vertical,10).contentShape(Rectangle())
          }.buttonStyle(.plain).accessibilityIdentifier("find.\(item.id.kind).\(item.id.id).\(item.id.variant)")
          Divider()
        }
      }
    }
  }

  private var search: some View {
    HStack(spacing:8) {
      Image(systemName:"magnifyingglass").foregroundStyle(.secondary)
      TextField("Rooms, sheets, sprites or $ID",text:$query)
        .textInputAutocapitalization(.never).autocorrectionDisabled()
        .accessibilityIdentifier("home.search")
      if !query.isEmpty {
        Button("Clear search",systemImage:"xmark.circle.fill") { query = "" }.labelStyle(.iconOnly)
          .frame(width:44,height:44)
      }
    }.padding(.horizontal,12).frame(minHeight:44)
      .background(Color(uiColor:.tertiarySystemFill),in:RoundedRectangle(cornerRadius:12))
  }

  private func overworldCard(_ wide: Bool) -> some View {
    let area = TabletResume.lastArea
    return VStack(alignment: .leading, spacing: 8) {
      Button { open(.project("Overworld")) } label: {
        HStack(spacing: 14) {
          if let image = worldPreview {
            Image(uiImage: image).resizable().interpolation(.none).scaledToFit()
              .frame(width: wide ? 88 : 72, height: wide ? 88 : 72)
              .clipShape(RoundedRectangle(cornerRadius: 8))
          } else {
            RoundedRectangle(cornerRadius: 8).fill(Color(uiColor: .secondarySystemFill))
              .frame(width: wide ? 88 : 72, height: wide ? 88 : 72)
              .overlay { Image(systemName: "map").font(.title2).foregroundStyle(.secondary) }
          }
          VStack(alignment: .leading, spacing: 4) {
            Text("Overworld").font(.headline)
            Text(String(format: "Area $%02X · Terrain, sprites & properties", area))
              .font(.caption).foregroundStyle(.secondary).lineLimit(2)
          }.multilineTextAlignment(.leading)
          Spacer()
          Image(systemName: "chevron.forward").font(.caption).foregroundStyle(.secondary)
        }.contentShape(Rectangle())
      }.buttonStyle(.plain).accessibilityIdentifier("home.overworld")
      if library != nil {
        ScrollView(.horizontal) {
          HStack(spacing: 8) {
            quickChip("Palettes", icon: "paintpalette", id: "home.quick.palettes") { open(.project("Palettes")) }
            quickChip("Dialogue", icon: "text.bubble", id: "home.quick.dialogue") { open(.project("Dialogue")) }
            quickChip("Reference", icon: "book.pages", id: "home.quick.reference") { open(.project("Reference")) }
            quickChip("Overlays", icon: "square.3.layers.3d", id: "home.quick.overlays") { open(.extra(.overlays)) }
            quickChip("Minish", icon: "leaf", id: "home.quick.minish") { open(.extra(.minish)) }
          }
        }.scrollIndicators(.hidden)
      }
    }
  }

  private func quickChip(_ title: String, icon: String, id: String, action: @escaping () -> Void) -> some View {
    Button(action: action) {
      Label(title, systemImage: icon)
        .font(.subheadline.weight(.medium))
        .padding(.horizontal, 12).frame(minHeight: 40)
        .background(Color(uiColor: .tertiarySystemFill), in: Capsule())
    }.buttonStyle(.plain).foregroundStyle(.primary).accessibilityIdentifier(id)
  }

  private func planningSection(_ wide: Bool) -> some View {
    let connected = apiClient.isConnected
    return VStack(alignment: .leading, spacing: 8) {
      HStack {
        Text("Planning & Reviews").font(.title3.bold())
        Spacer()
        if connected {
          Label("Live", systemImage: "dot.radiowaves.left.and.right")
            .font(.caption.weight(.medium)).foregroundStyle(.green)
        }
      }
      ScrollView(.horizontal) {
        HStack(spacing: 8) {
          quickChip("Inbox", icon: "tray.full", id: "home.planning.inbox") {
            if let openTab { openTab(.proposals) } else { reviews() }
          }
          quickChip("Reviews", icon: "checklist.checked", id: "home.planning.reviews") {
            if let openTab { openTab(.reviews) } else { reviews() }
          }
          quickChip("Board", icon: "diamond.fill", id: "home.planning.board") {
            if let openTab { openTab(.board) } else { reviews() }
          }
          quickChip("Atlas", icon: "map", id: "home.planning.atlas") { open(.atlas) }
          quickChip("Showcase", icon: "photo.on.rectangle.angled", id: "home.planning.showcase") { open(.showcase) }
          quickChip("Agents", icon: "person.2", id: "home.planning.agents") { open(.agents) }
          quickChip("Oracle tools", icon: "point.3.connected.trianglepath.dotted", id: "home.planning.tools") { open(.oracleTools) }
          if installed {
            quickChip("Reference", icon: "book.pages", id: "home.planning.reference") { open(.project("Reference")) }
          }
        }
      }.scrollIndicators(.hidden)
    }
  }

  private func project(_ wide: Bool) -> some View {
    VStack(alignment:.leading,spacing:10) {
      HStack {
        Text("Oracle of Secrets").font(.title2.bold())
        Spacer()
        if loading { ProgressView() }
        else if !wide {
          Button(macState) { open(.mac) }.font(.caption.weight(.medium)).frame(minHeight:44)
        }
      }
      if !syncHint.isEmpty { Text(syncHint).font(.footnote).foregroundStyle(.secondary) }
      if TabletWorldPage.installed {
        overworldCard(wide)
        Divider()
      }
      if library != nil { search }
      if !query.isEmpty && library != nil {
        searchResults
      } else {
        if wide {
          HStack(alignment:.top,spacing:24) {
            roomShelf(true).frame(maxWidth:.infinity)
            artwork(true).frame(maxWidth:.infinity)
          }
        } else {
          roomShelf(false)
          Divider()
          artwork(false)
        }
        if let receipt = library?.receipt {
          Button { open(.mac) } label: {
            Label {
              Text("Sent for review · \(receipt.title) · ") + Text(receipt.date,style:.relative)
            } icon: { Image(systemName:"checkmark.circle") }
          }.font(.footnote).frame(minHeight:44)
        }
      }
    }
  }

  private var files: some View {
    VStack(alignment:.leading,spacing:6) {
      section("Projects") { YazeWorkspaceSwitcher.openFiles(.projects) }
      ViewThatFits(in:.horizontal) {
        HStack(spacing:20) { openActions }.fixedSize(horizontal:true,vertical:false)
        VStack(alignment:.leading,spacing:4) { openActions }
      }
    }
  }

  @ViewBuilder private var openActions: some View {
    Button("Open ROM",systemImage:"doc") { YazeWorkspaceSwitcher.openFiles(.openRom) }.frame(minHeight:44)
    Button("Open project",systemImage:"folder") { YazeWorkspaceSwitcher.openFiles(.openProject) }.frame(minHeight:44)
  }

  private var tools: some View {
    VStack(alignment:.leading,spacing:4) {
      Button("Project tools",systemImage:"wrench.and.screwdriver") { open(.tools) }
        .frame(minHeight:44).accessibilityIdentifier("home.tools")
    }
  }

  private func content(_ wide: Bool) -> some View {
    ScrollView {
      VStack(alignment:.leading,spacing:12) {
        if installed {
          project(wide)
          Divider()
        }
        if query.isEmpty || library == nil {
          if installed {
            planningSection(wide)
            Divider()
          }
          if wide {
            HStack(alignment:.top,spacing:24) {
              VStack(alignment:.leading,spacing:8) { drawingArea(true) }
                .frame(maxWidth:.infinity)
              VStack(alignment:.leading,spacing:12) {
                if installed { tools; Divider() }
                files
              }.frame(maxWidth:.infinity)
            }
          } else {
            drawingArea(false)
            if installed { Divider(); tools }
            Divider()
            files
          }
          if !installed {
            Divider()
            planningSection(wide)
            Divider()
            Button { open(.mac) } label: {
              VStack(alignment:.leading,spacing:6) {
                Label("Pair project",systemImage:"qrcode.viewfinder").font(.headline)
                Text("Scan the project code on your Mac to open rooms, sheets and character art.")
                  .foregroundStyle(.secondary).font(.callout).multilineTextAlignment(.leading)
              }.padding(.vertical,8)
            }
          }
        }
      }.frame(maxWidth:1180,alignment:.leading)
        .padding(.horizontal,wide ? 28 : 16).padding(.vertical,wide ? 24 : 8)
        .frame(maxWidth:.infinity)
    }.scrollDismissesKeyboard(.immediately).refreshable { await reload(fetch:true) }
  }

  @ViewBuilder private func destination(_ route: Destination) -> some View {
    switch route {
    case let .project(editor,key):
      TabletWorldEditor(initialEditor:editor,selection:key)
    case let .gallery(action):
      NavigationStack {
        StudioGallery(start:action).toolbar {
          ToolbarItem(placement:.topBarLeading) {
            Button("Home",systemImage:"house") { launch = nil }.accessibilityIdentifier("gallery.home")
          }
        }
      }
    case let .extra(kind):
      TabletExtraMaps(kind: kind, host: TabletResume.lastArea, version: library?.catalog.version)
    case .mac:
      StudioPage { StudioMac(page:TabletResume.lastArea,openReviews:showReviews) }
    case .settings:
      SettingsView(settingsStore:YazeSharedServices.shared.settingsStore)
    case .status:
      TabletProjectStatus(area:TabletResume.lastArea)
    case .atlas:
      StudioPage {
        WorldAtlasBrowserView(apiClient: YazeSharedServices.shared.apiClient)
      }
    case .showcase:
      StudioPage {
        ShowcaseBrowserView(apiClient: YazeSharedServices.shared.apiClient)
      }
    case .agents:
      StudioPage {
        AgentsStatusView(apiClient: YazeSharedServices.shared.apiClient)
      }
    case .oracleTools:
      VStack(spacing: 0) {
        HStack {
          Button("Home", systemImage: "house") { launch = nil }
            .frame(minHeight: 44).accessibilityIdentifier("oracleTools.home")
          Spacer()
          Button("ImGui editors", systemImage: "macwindow") { YazeWorkspaceSwitcher.openImGui() }
            .frame(minHeight: 44)
        }.padding(.horizontal).background(.bar).overlay(alignment: .bottom) { Divider() }
        OracleToolsTab(settingsStore: YazeSharedServices.shared.settingsStore,
                       apiClient: YazeSharedServices.shared.apiClient)
      }
    case .tools:
      StudioPage {
        List {
          Section("Editing tools") {
            ForEach(["Palettes", "Dialogue", "Reference", "Room palette", "Plan Art", "Map squares"], id: \.self) { name in
              Button(name) { launch = Launch(destination: .project(name)) }
                .frame(minHeight: 44)
                .accessibilityIdentifier("home.tools.\(name.lowercased().replacingOccurrences(of: " ", with: "-"))")
            }
          }
          Section("Planning & Oracle") {
            Button("Oracle tools (Story & Annotations)", systemImage: "point.3.connected.trianglepath.dotted") {
              launch = Launch(destination: .oracleTools)
            }.frame(minHeight: 44)
            Button("World Atlas", systemImage: "map") { launch = Launch(destination: .atlas) }.frame(minHeight: 44)
            Button("Showcase", systemImage: "photo.on.rectangle.angled") { launch = Launch(destination: .showcase) }.frame(minHeight: 44)
            Button("Agents & Locks", systemImage: "person.2") { launch = Launch(destination: .agents) }.frame(minHeight: 44)
          }
          if TabletWorldPage.installed {
            Section("Overworld surfaces") {
              Button("Overlays (BG)", systemImage: "square.3.layers.3d") { launch = Launch(destination: .extra(.overlays)) }.frame(minHeight: 44)
              Button("Minish pages", systemImage: "leaf") { launch = Launch(destination: .extra(.minish)) }.frame(minHeight: 44)
              Button("Project status", systemImage: "arrow.triangle.2.circlepath") {
                launch = Launch(destination: .status)
              }.frame(minHeight: 44)
            }
          }
        }.navigationTitle("Project tools")
      }
    }
  }

  @State private var requestReviews = false
  private func showReviews() { requestReviews = true; launch = nil }

  var body: some View {
    GeometryReader { geo in
      let wide = geo.size.width >= 740 && !typeSize.isAccessibilitySize
      VStack(spacing:0) {
        header(wide)
        content(wide)
      }
    }
    .accessibilityHidden(launch != nil)
    .background(Color(uiColor:.systemBackground).ignoresSafeArea())
    .tint(.studioAccent)
    .task(id:refresh) {
      if launch == nil { await reload() }
    }
    .onChange(of:launch?.id) { _, id in if id != nil { refresh += 1 } }
    .onChange(of:phase) { _, state in if state == .active && launch == nil { refresh += 1 } }
    .onReceive(NotificationCenter.default.publisher(for:.yazeWorkspaceSwitchMode)) { note in
      if note.userInfo?["mode"] as? String == "companion" {
        editor = YazeIOSBridge.currentEditorType() ?? ""
        refresh += 1
      }
    }
    .fullScreenCover(item:$launch,onDismiss:{
      refresh += 1
      if requestReviews { requestReviews = false; reviews() }
    }) { item in destination(item.destination).tint(.studioAccent) }
  }
}

/// When there is no project or saved artwork, the page itself is a drawing
/// surface. Preserve the loose frame until it has an actual drawing file.
struct HomeDrawing: View {
  static let storage = "Yaze.Home.firstFrame"
  let wide: Bool
  let expand: (Data) -> Void
  @AppStorage(HomeDrawing.storage) private var bytes = Data(repeating:0,count:4096)
  @State private var brush = StudioBrush(ink:5)
  @State private var undo = [Data]()
  @State private var redo = [Data]()
  private static let map = StudioPixelMap(width:16,height:16,offsets:(0..<256).map { $0/16*128+$0%16 })
  private static let palette = StudioDrawing(name:"").colors.map(StudioPose.rgba)

  private var drawing: Data {
    bytes.count == 4096 && bytes.allSatisfy({ $0 < 16 }) ? bytes : Data(repeating:0,count:4096)
  }
  private func change(_ update: Data) {
    undo.append(drawing)
    if undo.count > 64 { undo.removeFirst() }
    redo.removeAll()
    bytes = update
  }

  var body: some View {
    VStack(alignment:.leading,spacing:8) {
      HStack {
        Text("16 × 16 sprite").font(.headline)
        Spacer()
        Button("Undo",systemImage:"arrow.uturn.backward") {
          if let old = undo.popLast() { redo.append(drawing); bytes = old }
        }.disabled(undo.isEmpty)
        Button("Redo",systemImage:"arrow.uturn.forward") {
          if let next = redo.popLast() { undo.append(drawing); bytes = next }
        }.disabled(redo.isEmpty)
        Button("Fit",systemImage:"arrow.up.left.and.arrow.down.right") { brush.camera = StudioCamera() }
      }.labelStyle(.iconOnly).buttonStyle(StudioButtonStyle())
      StudioPixelBoard(brush:$brush,map:Self.map,bytes:drawing,palettes:[Self.palette],
                       writable:true,label:"Home sprite canvas",commit:change)
        .frame(height:wide ? 360 : 218)
        .background(Color(uiColor:.secondarySystemBackground),in:RoundedRectangle(cornerRadius:12))
      StudioSwatches(palette:Self.palette,selected:Int(brush.ink),choose:{ brush.chooseInk($0) })
      HStack {
        Button("Edit full sheet",systemImage:"square.grid.4x3.fill") { expand(drawing) }
          .frame(minHeight:44)
        Spacer()
        Button("Clear") { change(Data(repeating:0,count:4096)) }
          .frame(minWidth:44,minHeight:44).disabled(!drawing.contains(where:{ $0 != 0 }))
      }
    }
  }
}
