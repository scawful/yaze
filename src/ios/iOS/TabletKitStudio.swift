import Foundation
import SwiftUI
import UIKit

// A graphics donor supplies the room's main blockset only. Keep the library
// key (including Automatic) intact for navigation and camera tools.
struct KitGraphicsSource {
  let resolved: TabletLibraryKey?
  let label: String

  init(_ key: TabletLibraryKey, data: TabletLibraryData) {
    guard key.kind == "room", (0..<336).contains(key.id), key.variant >= -1,
          data.matches(key), let candidates = data.entrances,
          candidates.allSatisfy({ (0...255).contains($0) }) else {
      resolved = nil
      label = "Open the saved room again to verify its graphics."
      return
    }
    let ids = Set(candidates)
    if key.variant >= 0 {
      guard ids.contains(key.variant) else {
        resolved = nil
        label = "Choose a listed source under Graphics entrance."
        return
      }
      resolved = key
      label = String(format:"Graphics donor $%02X · selected",key.variant)
      return
    }
    guard ids.count == 1, let id = ids.first else {
      resolved = nil
      if ids.isEmpty {
        label = data.entranceSource == "neighbour"
          ? "Inherited graphics only. No verified donor is listed for Kit Studio."
          : "No graphics donor listed. Refresh the room from the Mac."
      } else {
        label = "Choose Graphics from… under Graphics entrance to compare these donors."
      }
      return
    }
    if let declared = data.defaultEntrance, declared != -1 && declared != id {
      resolved = nil
      label = "Room default differs from the listed donor. Choose Graphics from… explicitly."
      return
    }
    resolved = TabletLibraryKey(kind:key.kind,id:key.id,variant:id,version:key.version)
    let source: String
    switch data.entranceSource {
    case "direct": source = "direct entrance"
    case "dungeon_map": source = "dungeon map"
    default: source = "only listed donor"
    }
    label = String(format:"Graphics donor $%02X · automatic · %@",id,source)
  }
}

// Read-only gallery metadata. Door index is the original stream index,
// independent of the display order or the wall's object list.
struct TabletKitCatalog: Decodable {
  struct Row: Decodable, Identifiable {
    let id, title, profile, owner, warning: String
    let rooms, abyss, nativeGrand, overrides: [Int]
    let shared, frameUsers: [String]
    let frames: [String:String]
    let image: Data?
    let available: Bool
  }
  struct Door: Decodable, Identifiable {
    let type: Int
    let name: String
    let slug: String?
    let base: Int?
    let compiled, custom, portal: Bool
    let faces: [String:Int]
    var id: Int { type }
  }
  struct Instance: Codable, Equatable, Identifiable {
    let index, position, type, x, y: Int
    let face: String
    var id: Int { index }
  }
  let room: TabletLibraryKey
  let revision, current, profile, kit: String
  let counts: [String:Int]
  let rows: [Row]
  let doors: [Door]
  let instances: [Instance]
  let image: Data
  let offsets: [Int]
  let grand: Bool
  static let directions = ["North","South","West","East"]

  func matches(_ key: TabletLibraryKey, data: TabletLibraryData) -> Bool {
    guard room == KitGraphicsSource(key,data:data).resolved,
          revision.count == 64, revision.allSatisfy({ $0.isHexDigit }), !image.isEmpty,
          Set(rows.map(\.id)).count == rows.count, !rows.contains(where: { $0.id == "current" }),
          Set(doors.map(\.type)).count == doors.count, Set(instances.map(\.index)).count == instances.count,
          let saved = data.doorRows, saved.count == instances.count else { return false }
    return instances.allSatisfy { item in
      saved.indices.contains(item.index) && saved[item.index].index == item.index &&
      saved[item.index].type == item.type && saved[item.index].direction == item.face &&
      saved[item.index].position == item.position && saved[item.index].x == item.x &&
      saved[item.index].y == item.y && Self.directions.contains(item.face)
    }
  }

  func supports(_ door: Door, at item: Instance) -> Bool {
    guard door.compiled, door.faces[item.face] != nil, (0...254).contains(door.type),
          ![20,22].contains(item.type), !(item.type == 18 && ["North","South"].contains(item.face))
    else { return false }
    return instances.filter { $0.position == item.position && $0.face == item.face }.count == 1
  }

  func binding(_ request: KitSelection) throws -> [Int]? {
    guard request.choice == "current" || rows.contains(where: { $0.id == request.choice && $0.available })
    else { throw KitError.incompatible }
    if request.index == nil && request.type == nil {
      guard request.choice != "current" else { throw KitError.incompatible }
      return nil
    }
    guard let item = instances.first(where: { $0.index == request.index }),
          let door = doors.first(where: { $0.type == request.type }), supports(door, at: item),
          let face = Self.directions.firstIndex(of: item.face) else { throw KitError.incompatible }
    return [item.index, item.position, face, item.type, door.type]
  }

  func frame(_ door: Door, at item: Instance, preview: KitPreview?) -> String {
    guard supports(door, at: item) else { return "Unsupported face, marker or shared opening" }
    if door.type >= 128 { return door.portal ? "Expanded portal · review route" : "Expanded composition" }
    if door.type == 10 && item.face == "South" {
      return (preview?.grand ?? grand) ? "Custom grand exit" : "Native grand exit"
    }
    guard let offset = door.faces[item.face], offset >= 0,
          (preview?.offsets ?? offsets).contains(offset) else { return "Native frame" }
    let row = preview.map { value in rows.first { $0.id == value.choice } } ?? nil
    let label = row?.frames[String(offset)] ?? "Custom frame"
    return label + String(format:" · $%04X",offset)
  }
}

enum KitError: Error { case incompatible, stale }

struct KitSelection: Codable, Equatable {
  var choice = "current"
  var index, type: Int?
}

struct KitPreview: Codable, Equatable {
  let room: TabletLibraryKey
  let revision, choice: String
  let door: [Int]?
  let image: Data
  let offsets: [Int]
  let grand: Bool
  let warnings: [String]

  func validate(_ catalog: TabletKitCatalog, selection: KitSelection) throws {
    guard room == catalog.room, revision == catalog.revision, choice == selection.choice,
          !image.isEmpty, door == (try catalog.binding(selection)) else { throw KitError.stale }
  }
}

// An editable proposal is independent from the room builder and TabletDoors.
// Keep the reviewed pixels so a cold reopen does not need a second render.
struct KitProposal: Codable, Equatable {
  let selection: KitSelection
  let preview: KitPreview
  var note: String

  static func file(_ key: TabletLibraryKey, folder: URL) -> URL {
    folder.appendingPathComponent(key.version + "-" + key.filename)
  }

  static func load(_ catalog: TabletKitCatalog, folder: URL) throws -> Self? {
    let file = file(catalog.room, folder: folder)
    do {
      let item = try JSONDecoder().decode(Self.self, from: Data(contentsOf: file))
      try item.preview.validate(catalog, selection: item.selection)
      return item
    } catch CocoaError.fileReadNoSuchFile { return nil }
  }

  func save(_ catalog: TabletKitCatalog, replacing previous: Self?, folder: URL) throws {
    try preview.validate(catalog, selection: selection)
    guard try Self.load(catalog, folder: folder) == previous else { throw KitError.stale }
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try JSONEncoder().encode(self).write(to: Self.file(catalog.room, folder: folder), options: .atomic)
  }
}

// MARK: - Kit interface
struct TabletKitStudio: View {
  let client: YazePencilClient
  let page: Int
  let enabled: Bool
  let room: TabletLibraryData
  let key: TabletLibraryKey
  @State private var catalog: TabletKitCatalog?
  @State private var selection = KitSelection()
  @State private var preview: KitPreview?
  @State private var saved: KitProposal?
  @State private var note = ""
  @State private var query = ""
  @State private var busy = false
  @State private var ready = false
  @State private var status = ""
  @State private var showingOriginal = false
  @State private var confirmClose = false
  @Environment(\.dismiss) private var dismiss

  private struct Request: Encodable {
    let room: TabletLibraryKey
    let revision, choice: String?
    let index, type: Int?
  }
  private struct Envelope: Encodable {
    let anchor: String
    let kitStudio: Request
  }
  private var folder: URL { URL.applicationSupportDirectory.appendingPathComponent("Yaze/KitProposals") }
  private var graphics: KitGraphicsSource { KitGraphicsSource(key,data:room) }
  private var draft: KitProposal? {
    preview.map { KitProposal(selection: selection, preview: $0, note: note) }
  }
  private var changed: Bool {
    selection != (saved?.selection ?? KitSelection()) || note != (saved?.note ?? "") ||
      (preview != nil && draft != saved)
  }

  private func fetch(_ value: KitSelection?) async throws -> Data {
    guard let donor = graphics.resolved, enabled, client.offline, client.area == page else { throw KitError.stale }
    let anchor = try TabletWorldPage.source(page).base
    let request = Request(room:donor, revision:value == nil ? nil : catalog?.revision,
                          choice:value?.choice,index:value?.index,type:value?.type)
    let body = try JSONEncoder().encode(Envelope(anchor:anchor,kitStudio:request))
    let bytes = try await client.call("world",body:body,pageID:page)
    try Task.checkCancellation()
    guard client.offline, client.area == page, try TabletWorldPage.source(page).base == anchor
    else { throw KitError.stale }
    return bytes
  }

  private func load(refresh: Bool) async {
    guard !busy, let donor = graphics.resolved else { return }
    let cache = KitProposal.file(donor, folder:folder.appendingPathComponent("Catalogs"))
    busy = true
    defer { busy = false }
    do {
      let bytes: Data
      if !refresh, let data = try? Data(contentsOf:cache) { bytes = data }
      else { bytes = try await fetch(nil) }
      let result = try JSONDecoder().decode(TabletKitCatalog.self,from:bytes)
      guard result.matches(key,data:room), Self.valid(result.image) else { throw KitError.stale }
      try FileManager.default.createDirectory(at:cache.deletingLastPathComponent(),withIntermediateDirectories:true)
      try bytes.write(to:cache,options:.atomic)
      catalog = result
      ready = false
      saved = try KitProposal.load(result,folder:folder)
      if let saved, !Self.valid(saved.preview.image) { throw KitError.stale }
      restore()
      ready = true
    } catch {
      status = "Cannot verify this catalog or proposal. Keep the saved draft and refresh from the paired Mac."
    }
  }

  private static func valid(_ bytes: Data) -> Bool {
    guard let image = UIImage(data:bytes)?.cgImage else { return false }
    return image.width == 512 && image.height == 512
  }

  private func restore() {
    selection = saved?.selection ?? KitSelection()
    note = saved?.note ?? ""
    preview = saved?.preview
    showingOriginal = false
    status = saved == nil ? "" : "Reopened iPad proposal."
  }

  private func render(_ data: TabletKitCatalog) async {
    guard !busy else { return }
    busy = true
    defer { busy = false }
    let request = selection
    preview = nil
    do {
      _ = try data.binding(request)
      let bytes = try await fetch(request)
      let result = try JSONDecoder().decode(KitPreview.self, from:bytes)
      try result.validate(data,selection:request)
      guard request == selection, Self.valid(result.image) else { throw KitError.stale }
      preview = result
      showingOriginal = false
      status = "Preview only. Check both sides of the opening."
    } catch { status = "Preview unavailable. Check the entrance, source files and door face, then refresh." }
  }

  private func save(_ data: TabletKitCatalog) {
    guard let draft, ready else { return }
    do {
      try draft.save(data,replacing:saved,folder:folder)
      saved = draft
      status = "Saved proposal on iPad. Room and door instances unchanged."
    } catch { status = "A newer draft or catalog needs review. Your selection remains open." }
  }

  private func gallery(_ data: TabletKitCatalog) -> some View {
    VStack(alignment:.leading, spacing:8) {
      Text("\(data.counts["kits"] ?? 0) kits · \(data.counts["profiles"] ?? 0) profiles · \(data.counts["assets"] ?? 0) gallery assets")
        .font(.subheadline)
      TextField("Find a kit, asset or profile", text:$query).textFieldStyle(.roundedBorder)
      Button("Use current walls") {
        selection.choice = "current"; preview = nil
      }.frame(minHeight:44)
      ScrollView(.horizontal) {
        LazyHStack {
          ForEach(data.rows.filter { row in
            query.isEmpty || [row.title,row.profile,row.owner].joined(separator:" ").localizedCaseInsensitiveContains(query)
          }) { row in
            Button {
              selection.choice = row.id
              preview = nil
              status = row.warning
            } label: {
              VStack(alignment:.leading) {
                if let bytes = row.image, let thumb = UIImage(data:bytes) {
                  Image(uiImage:thumb).resizable().interpolation(.none).aspectRatio(4,contentMode:.fit)
                } else {
                  Label("Render to view",systemImage:"rectangle.dashed").frame(minHeight:40)
                }
                Text(row.title).lineLimit(2).font(.subheadline)
                Text(row.available ? (row.id.hasPrefix("asset:") ? "Gallery pages" : "Profile / indexed") : row.warning)
                  .font(.caption).lineLimit(2)
                if row.id == selection.choice { Label("Selected",systemImage:"checkmark.circle") }
              }.padding(8).frame(width:196,alignment:.leading)
            }.buttonStyle(.bordered).tint(row.available ? .accentColor : .secondary)
          }
        }
      }
      if let row = data.rows.first(where:{ $0.id == selection.choice }) {
        Text(row.title).font(.headline)
        Text("Owner · \(row.owner)   \(row.profile)")
        if !row.warning.isEmpty { Label(row.warning,systemImage:"exclamationmark.triangle") }
        if row.overrides.contains(key.id) { Text("This room declares a sheet override. Check the native preview.") }
        if row.nativeGrand.contains(key.id) { Text("This room keeps its native grand exit.") }
        DisclosureGroup("Reuse · \(row.rooms.count) primary · \(row.abyss.count) Abyss") {
          ForEach([("Primary",row.rooms),("Abyss",row.abyss)],id:\.0) { name, ids in
            Text(name + "  " + ids.map { String(format:"$%03X",$0) }.joined(separator:" "))
          }
          Text(row.shared.joined(separator:" · "))
          if !row.frameUsers.isEmpty {
            Text("Door document shared by " + row.frameUsers.joined(separator:", "))
          }
        }
      }
    }
  }

  private func doors(_ data: TabletKitCatalog) -> some View {
    VStack(alignment:.leading) {
      Text("Door frame").font(.headline)
      Picker("Opening", selection:$selection.index) {
        Text("Keep all doors").tag(Int?.none)
        ForEach(data.instances) { item in
          Text("#\(item.index) · \(item.face) \(item.position)").tag(Optional(item.index))
        }
      }.onChange(of:selection.index) { _, index in
        if index != saved?.selection.index || preview != saved?.preview {
          selection.type = nil
          preview = nil
        }
      }
      if let item = data.instances.first(where:{ $0.index == selection.index }) {
        Picker("Proposed type",selection:$selection.type) {
          Text("Choose a door").tag(Int?.none)
          ForEach(data.doors) { door in
            Text(String(format:"$%02X ",door.type) + door.name + (door.compiled ? "" : " · not compiled"))
              .tag(Optional(door.type)).disabled(!data.supports(door,at:item))
          }
        }.onChange(of:selection.type) { _, value in
          if value != preview?.door?.last { preview = nil }
        }
        if let option = data.doors.first(where:{ $0.type == selection.type }) {
          Text((preview == nil ? "Current walls · " : "Preview · ") + data.frame(option,at:item,preview:preview))
          if let slug = option.slug {
            Text(slug + (option.custom ? " · custom graphics" : "") +
                 (option.base.map { String(format:" · base $%02X",$0) } ?? ""))
          }
        }
        if !data.doors.contains(where:{ data.supports($0,at:item) }) {
          Text("No compatible frame. Paired openings and markers stay protected.")
        }
      }
      NavigationLink("Inspect door instances") { TabletDoors(room:room) }
        .frame(minHeight:44)
    }
  }

  private func comparison(_ data: TabletKitCatalog) -> some View {
    VStack {
      if preview != nil {
        Picker("Compare", selection:$showingOriginal) {
          Text("Saved room").tag(true)
          Text("Proposal").tag(false)
        }.pickerStyle(.segmented)
      }
      if let image = UIImage(data:showingOriginal ? data.image : (preview?.image ?? data.image)) {
        Image(uiImage:image).resizable().interpolation(.none).aspectRatio(contentMode:.fit)
          .accessibilityLabel(preview == nil || showingOriginal ? "Saved room" : "Proposed room")
        if let item = data.instances.first(where:{ $0.index == selection.index }),
           let crop = image.cgImage?.cropping(to:CGRect(x:max(0,item.x*8-48),y:max(0,item.y*8-48),
                                                         width:128,height:128)) {
          Image(uiImage:UIImage(cgImage:crop)).resizable().interpolation(.none)
            .aspectRatio(contentMode:.fit).frame(maxHeight:180).accessibilityLabel("Selected opening")
        }
      }
    }
  }

  private func controls(_ data: TabletKitCatalog) -> some View {
    VStack(alignment:.leading,spacing:12) {
      Text([data.current,data.profile,data.kit].filter { !$0.isEmpty }.joined(separator:" · "))
      Text("Saved room only. Wall shapes and door placements stay in their own editors.").font(.footnote)
      gallery(data)
      doors(data)
      Button("Preview in room",systemImage:"eye") { Task { await render(data) } }
        .disabled(!enabled || !ready || !validRequest(data))
      if let preview {
        ForEach(preview.warnings,id:\.self) { warning in Label(warning,systemImage:"exclamationmark.triangle") }
        TextField("Proposal notes",text:$note,axis:.vertical).textFieldStyle(.roundedBorder)
        Button("Save iPad proposal",systemImage:"square.and.arrow.down") { save(data) }
          .disabled(!ready || !changed || !preview.warnings.isEmpty)
      }
      if changed { Button("Revert selection") { restore() } }
    }.buttonStyle(.bordered)
  }

  private func validRequest(_ data: TabletKitCatalog) -> Bool {
    do { _ = try data.binding(selection); return true } catch { return false }
  }

  var body: some View {
    VStack(alignment:.leading) {
      Text(String(format:"Room $%03X",key.id)).font(.headline)
      Text(graphics.label).font(.subheadline)
      if busy { ProgressView("Reading room graphics…") }
      if !status.isEmpty { Text(status) }
      if let catalog {
        GeometryReader { space in
          if space.size.width >= 740 {
            HStack(alignment:.top) {
              ScrollView { comparison(catalog) }.frame(width:space.size.width*0.47)
              ScrollView { controls(catalog) }
            }
          } else {
            ScrollView { comparison(catalog); controls(catalog) }
          }
        }
      }
    }.padding().navigationTitle("Wall kits & doors")
      .disabled(busy)
      .navigationBarBackButtonHidden(changed)
      .interactiveDismissDisabled(changed)
      .toolbar {
        if changed {
          ToolbarItem(placement:.cancellationAction) { Button("Close") { confirmClose = true } }
        }
        ToolbarItem(placement:.primaryAction) {
          Button("Refresh",systemImage:"arrow.clockwise") { Task { await load(refresh:true) } }
            .disabled(graphics.resolved == nil || !enabled || busy || changed)
        }
      }
      .safeAreaInset(edge:.top) {
        if changed && confirmClose {
          StudioExitBar(save: nil, discard: { dismiss() }, cancel: { confirmClose = false })
        }
      }
      .onChange(of:changed) { _, value in if !value { confirmClose = false } }
      .task { if catalog == nil { await load(refresh:false) } }
  }
}
