import Foundation
import CryptoKit
import SwiftUI

// Inclusive sheet coordinates, independent of flips in the room assembly.
struct SheetRect: Equatable {
  let x, y, width, height: Int

  init?(_ a: Int, _ b: Int, _ c: Int, _ d: Int) {
    guard (0..<128).contains(a), (0..<128).contains(c),
          (0..<32).contains(b), (0..<32).contains(d) else { return nil }
    x = min(a, c)
    y = min(b, d)
    width = abs(c-a) + 1
    height = abs(d-b) + 1
  }
}

struct SheetClip: Codable {
  let width, height: Int
  private(set) var bytes: [UInt8]

  init(_ selection: SheetRect, in source: Data) {
    width = selection.width
    height = selection.height
    bytes = []
    for y in selection.y..<(selection.y + selection.height) {
      let start = y * 128 + selection.x
      bytes.append(contentsOf: source[start..<(start + selection.width)])
    }
  }

  init(ink: UInt8, filling selection: SheetRect) {
    width = selection.width
    height = selection.height
    bytes = Array(repeating: ink, count: width * height)
  }

  func flipped(horizontal: Bool) -> Self {
    var result = self
    for y in 0..<height {
      for x in 0..<width {
        let from = horizontal ? y * width + width-1-x : (height-1-y) * width + x
        result.bytes[y * width + x] = bytes[from]
      }
    }
    return result
  }
}

enum SheetFailure: LocalizedError {
  case protectedSource, ambiguous, overflow, ink
  var errorDescription: String? {
    switch self {
    case .protectedSource: return "Read only. This source is reserved or lacks Mac clearance."
    case .ambiguous: return "Read only. Check the source window and matching sheet revisions."
    case .overflow: return "Move the paste inside the sheet. No pixels were clipped."
    case .ink: return "The clipboard contains indices outside this sheet’s color range."
    }
  }
}

extension TabletPainting {
  func checkSheet(_ page: Int) throws {
    guard bindings.indices.contains(page) else { throw SheetFailure.ambiguous }
    let target = bindings[page]
    let source = target.page
    let windowed = (0xDF...0xFE).contains(source.sheet)
    let windows = windowed ? ["Light World", "Dark World", "Special", "Dungeon", "Minish"] : ["Global"]
    guard source.sheet < 255, windows.contains(source.window),
          pixels[target.key]?.count == 4096 else { throw SheetFailure.ambiguous }
    for b in bindings {
      let same = b.page.window == source.window && b.page.sheet == source.sheet
      guard same || b.page.backing != source.backing else { throw SheetFailure.ambiguous }
      if same {
        guard b.key == target.key, b.limit == target.limit else { throw SheetFailure.ambiguous }
        guard b.page.permits(revision: room.version, digest: b.digest, limit: b.limit) else { throw SheetFailure.protectedSource }
      }
    }
  }

  // The caller installs the validated raster in one TabletPainting stroke.
  func sheetUpdate(page: Int, selection: SheetRect, clip: SheetClip, transparent: Bool) throws -> Data {
    try checkSheet(page)
    let binding = bindings[page]
    return try clip.pasted(into: pixels[binding.key]!, at: selection,
                           limit: binding.limit, transparent: transparent)
  }
}

// A read-only handoff. The current draft raster can differ from the original fingerprint.
struct TabletSelectedSheet {
  let revision, window, fingerprint, key: String
  let sheet, limit: Int
  let indices: Data
  let writable: Bool

  func matches(revision: String, window: String, sheet: Int, fingerprint: String) -> Bool {
    self.revision == revision && self.window == window && self.sheet == sheet && self.fingerprint == fingerprint
  }

  init(model: TabletPainting, page: Int) throws {
    guard model.bindings.indices.contains(page) else { throw SheetFailure.ambiguous }
    let b = model.bindings[page]
    guard let raster = model.pixels[b.key] else { throw SheetFailure.ambiguous }
    revision = model.room.version
    window = b.page.window
    sheet = b.page.sheet
    fingerprint = b.digest
    key = b.key
    limit = b.limit
    indices = raster
    writable = (try? model.checkSheet(page)) != nil
  }

  init(packet: TabletLibraryData) throws {
    let context = TabletLibraryKey(kind: "sheet", id: packet.id, variant: packet.variant, version: packet.version)
    let windows = ["lw":"Light World", "dw":"Dark World", "special":"Special",
                   "dungeon":"Dungeon", "minish":"Minish", "global":"Global"]
    guard packet.matches(context), (0..<255).contains(packet.id),
          let art = packet.art, art.pages.count == 1, let page = art.pages.first,
          page.window == windows[packet.window ?? ""], page.sheet == packet.id,
          page.backing == 0, page.colors.count == 16, page.colors.allSatisfy({ (0...32767).contains($0) }),
          let sheets = art.sheets, sheets.count == 1, let backing = sheets.first,
          backing.indices.count == 4096, [3,7,15].contains(backing.limit),
          backing.indices.allSatisfy({ $0 <= backing.limit }),
          backing.fingerprint == packet.sheetDigest,
          SHA256.hash(data: backing.indices).map({ String(format:"%02x",$0) }).joined() == backing.fingerprint
    else { throw SheetFailure.ambiguous }
    revision = packet.version
    window = page.window
    fingerprint = backing.fingerprint
    sheet = packet.id
    key = "\(window)-\(sheet)-\(fingerprint)"
    indices = backing.indices
    limit = backing.limit
    writable = page.permits(revision: packet.version, digest: backing.fingerprint, limit: backing.limit)
  }
}

extension TabletLibraryData.Art.Page {
  func permits(revision: String, digest: String, limit: Int) -> Bool {
    reserved == false && owner == "Shared sheet" && limit == 7 &&
      clearance == "\(revision)/\(window)/\(sheet)/\(digest)"
  }
}

extension SheetClip {
  func pasted(into source: Data, at selection: SheetRect, limit: Int, transparent: Bool) throws -> Data {
    guard (1...128).contains(width), (1...32).contains(height), bytes.count == width * height,
          selection.x + width <= 128, selection.y + height <= 32, source.count == 4096
    else { throw SheetFailure.overflow }
    guard bytes.allSatisfy({ $0 <= limit }) else { throw SheetFailure.ink }
    var result = source
    for (i, value) in bytes.enumerated() where !transparent || value != 0 {
      result[(selection.y + i / width) * 128 + selection.x + i % width] = value
    }
    return result
  }

  static func readClipboard(_ file: URL) throws -> SheetClip {
    let clip = try JSONDecoder().decode(Self.self, from: Data(contentsOf: file))
    guard (1...128).contains(clip.width), (1...32).contains(clip.height),
          clip.bytes.count == clip.width * clip.height, clip.bytes.allSatisfy({ $0 < 16 })
    else { throw SheetFailure.ink }
    return clip
  }

  func copy(to file: URL) throws {
    try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
    try JSONEncoder().encode(self).write(to: file, options: .atomic)
  }
}

// A study holds only an independent drawing. It never enters the painting draft
// or a review proposal. Moving art back requires an explicit validated paste.
struct SheetStudy {
  enum Kind: String, CaseIterable { case scratch = "Scratch", a = "Variation A", b = "Variation B" }
  private let file: URL
  private var saved: Data?
  private(set) var raster: Data
  private var history = [Data]()
  private var future = [Data]()
  var dirty: Bool { saved != raster }
  var canUndo: Bool { !history.isEmpty }
  var canRedo: Bool { !future.isEmpty }

  init(_ kind: Kind, source: TabletSelectedSheet, folder: URL, context: String = "") throws {
    let scope = [source.revision, source.key, String(source.limit), kind.rawValue, context].joined(separator: "/")
    let id = SHA256.hash(data: Data(scope.utf8)).map { String(format:"%02x",$0) }.joined()
    file = folder.appendingPathComponent(id + ".indices")
    do { saved = try Data(contentsOf: file) } catch CocoaError.fileReadNoSuchFile { saved = nil }
    raster = saved ?? (kind == .scratch ? Data(repeating: 0, count: 4096) : source.indices)
    guard raster.count == 4096, raster.allSatisfy({ $0 <= source.limit }) else { throw SheetFailure.ink }
  }

  mutating func replace(_ data: Data, limit: Int) throws {
    guard data.count == 4096, data.allSatisfy({ $0 <= limit }) else { throw SheetFailure.ink }
    guard data != raster else { return }
    history.append(raster)
    if history.count > 64 { history.removeFirst() }
    future.removeAll()
    raster = data
  }

  mutating func undo() {
    if let previous = history.popLast() { future.append(raster); raster = previous }
  }
  mutating func redo() {
    if let next = future.popLast() { history.append(raster); raster = next }
  }
  mutating func save() throws {
    let current: Data?
    do { current = try Data(contentsOf: file) } catch CocoaError.fileReadNoSuchFile { current = nil }
    guard current == saved else { throw CocoaError(.fileWriteFileExists) }
    try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
    try raster.write(to: file, options: .atomic)
    saved = raster
  }
}

// MARK: - Sheet view
struct TabletSheetDestination: View {
  let packet: TabletLibraryData
  let tile: Int
  let context: String

  init(packet: TabletLibraryData, tile: Int) {
    self.packet = packet
    self.tile = tile
    context = ""
  }

  // Contextual routes must supply the actual host binding, never an inferred
  // window or the underlying overlay number. Keep the caller's camera intact.
  init?(packet: TabletLibraryData, tile: Int, revision: String, window: String,
        sheet: Int, fingerprint: String, targetKey: String, sourceDigest: String, phase: Int) {
    guard (0..<64).contains(tile), !targetKey.isEmpty, phase >= 0,
          sourceDigest.count == 64, sourceDigest.allSatisfy({ $0.isHexDigit }),
          let source = try? TabletSelectedSheet(packet: packet),
          source.matches(revision: revision, window: window, sheet: sheet, fingerprint: fingerprint)
    else { return nil }
    self.packet = packet
    self.tile = tile
    context = "\(targetKey) · \(sourceDigest) · \(phase)"
  }

  @State private var painting: TabletPainting?
  @State private var error = false

  var body: some View {
    Group {
      if !(0..<64).contains(tile) {
        Text("Selected Tile8 unavailable.")
      } else if let value = Binding($painting) {
        TabletSheetStudio(model: value, initialTile: tile, context: context)
      } else if error {
        Text("Cannot match this sheet to its saved revision. Refresh the library.")
      } else { ProgressView() }
    }.task {
      guard painting == nil else { return }
      do { painting = try TabletPainting(sheet: packet, folder: TabletPainting.folder) }
      catch { self.error = true }
    }
  }
}

struct TabletSheetStudio: View {
  @Binding var model: TabletPainting
  @State private var page = 0
  @State private var selection = SheetRect(0, 0, 0, 0)!
  @State private var clipboard: SheetClip?
  @State private var transparent = true
  @State private var ink: UInt8 = 1
  @State private var zoom = 1
  @State private var tool = "Select"
  @State private var message = ""

  @State private var study: SheetStudy?
  @State private var mode: SheetStudy.Kind?
  @State private var discard = false
  @Environment(\.dismiss) private var dismiss

  private let context: String
  init(model: Binding<TabletPainting>, initialPage: Int = 0, initialTile: Int? = nil, context: String = "") {
    self.context = context
    _model = model
    _page = State(initialValue: initialPage)
    if let tile = initialTile, (0..<64).contains(tile) {
      let x = tile % 16 * 8, y = tile / 16 * 8
      _selection = State(initialValue: SheetRect(x, y, x+7, y+7)!)
    }
  }

  private var folder: URL { TabletPainting.folder.appendingPathComponent("Studies") }
  private var clipboardFile: URL { folder.appendingPathComponent("Clipboard.json") }
  private var dirty: Bool { study?.dirty ?? model.dirty }
  private var needsClose: Bool {
    study?.dirty == true || (model.room.kind == "sheet" && model.dirty)
  }

  private func switchTo(_ next: SheetStudy.Kind?) {
    do {
      if study?.dirty == true { try study?.save() }
      if let next {
        let source = try TabletSelectedSheet(model: model, page: page)
        study = try SheetStudy(next, source: source, folder: folder, context: context)
      } else { study = nil }
      mode = next
      message = ""
      tool = "Select"
    } catch { message = "Could not switch drawings. Check for a newer save." }
  }

  private var binding: TabletPainting.Binding { model.bindings[page] }
  private var bytes: Data { study?.raster ?? model.pixels[binding.key]! }
  private var restriction: String? {
    if study != nil { return nil }
    do { try model.checkSheet(page); return nil }
    catch { return error.localizedDescription }
  }

  private func label(_ index: Int) -> String {
    let p = model.bindings[index].page
    if model.room.kind == "sheet" { return String(format: "$%02X", p.sheet) + " · " + p.window }
    return String(format: "$%02X", p.sheet) + " · \(p.window) · Slot \(p.slot) · Row \(p.row)"
  }

  private func apply(_ clip: SheetClip, skipZero: Bool = false) {
    do {
      if study != nil {
        let updated = try clip.pasted(into: bytes, at: selection, limit: binding.limit, transparent: skipZero)
        try study?.replace(updated, limit: binding.limit)
      } else {
        try model.editSheet(page: page, selection: selection, clip: clip, transparent: skipZero)
      }
      selection = SheetRect(selection.x, selection.y, selection.x + clip.width - 1,
                            selection.y + clip.height - 1)!
      message = ""
    } catch { message = error.localizedDescription }
  }

  private func color(_ index: Int, tile: Int) -> Color {
    let word = binding.page.colors[binding.color(index, tile: tile)]
    return Color(red: Double(word & 31)/31, green: Double((word >> 5) & 31)/31,
                 blue: Double((word >> 10) & 31)/31)
  }

  private func canvas(_ scale: CGFloat) -> some View {
    let raster = bytes
    let palette = (0..<64).map { tile in (0...binding.limit).map { color($0, tile: tile) } }
    return Canvas { context, _ in
      for (offset, value) in raster.enumerated() {
        let x = offset % 128, y = offset / 128
        let tile = y / 8 * 16 + x / 8
        let shade = palette[tile][Int(value)]
        let fill = value == 0 ? Color.gray.opacity((x+y).isMultiple(of: 2) ? 0.25 : 0.45) : shade
        let box = CGRect(x: CGFloat(x)*scale, y: CGFloat(y)*scale, width: scale, height: scale)
        context.fill(Path(box), with: .color(fill))
      }
      for tile in 0..<64 {
        let box = CGRect(x: CGFloat(tile%16)*8*scale, y: CGFloat(tile/16)*8*scale,
                         width: scale*8, height: scale*8)
        context.stroke(Path(box), with: .color(.gray.opacity(0.6)), lineWidth: 1)
      }
      let outline = Path(CGRect(x: CGFloat(selection.x)*scale, y: CGFloat(selection.y)*scale,
                                width: CGFloat(selection.width)*scale, height: CGFloat(selection.height)*scale))
      context.stroke(outline, with: .color(.black), lineWidth: 4)
      context.stroke(outline, with: .color(.white), lineWidth: 2)
    }
    .frame(width: scale*128, height: scale*32)
    .contentShape(Rectangle())
    .accessibilityLabel("Indexed sheet. Selection at \(selection.x), \(selection.y)")
    .gesture(DragGesture(minimumDistance: 0).onChanged { value in
      let a = value.startLocation, b = value.location
      guard let rect = SheetRect(Int(floor(a.x/scale)), Int(floor(a.y/scale)),
                                 Int(floor(b.x/scale)), Int(floor(b.y/scale))) else { return }
      selection = rect
      message = ""
    }.onEnded { value in
      let a = value.startLocation, b = value.location
      guard tool == "Fill",
            let rect = SheetRect(Int(floor(a.x/scale)), Int(floor(a.y/scale)),
                                 Int(floor(b.x/scale)), Int(floor(b.y/scale))) else { return }
      selection = rect
      apply(SheetClip(ink: ink, filling: rect))
    }, including: tool == "Pan" ? .none : .all)
  }

  private var controls: some View {
    VStack(alignment: .leading) {
      Picker("Sheet and palette row", selection: $page) {
        ForEach(model.bindings.indices, id: \.self) { i in Text(label(i)).tag(i) }
      }.disabled(study != nil).onChange(of: page) { _, _ in
        ink = 1
        tool = "Select"
        message = ""
      }
      HStack {
        Menu {
          Button("Shared sheet") { switchTo(nil) }
          ForEach(SheetStudy.Kind.allCases, id: \.self) { kind in
            Button(kind.rawValue) { switchTo(kind) }
          }
        } label: {
          Label(mode?.rawValue ?? "Shared sheet", systemImage: "square.stack").frame(minHeight: 44)
        }
        Text(dirty ? "Unsaved" : "Saved").font(.caption)
      }
      Text((binding.page.owner ?? "Unverified") + " · " + model.room.version.prefix(8))
        .font(.caption.monospaced())
      if !context.isEmpty { Text(context).font(.caption.monospaced()).lineLimit(2) }
      if let restriction {
        Label(restriction, systemImage: "lock")
        Button("Edit Variation A", systemImage:"pencil") { switchTo(.a) }
      }
      if model.room.kind == "sheet", !dirty, bytes != model.original[binding.key],
         study != nil || restriction == nil {
        TabletMacReview(key:model.room, study:mode?.rawValue, fingerprint:binding.digest,
                        pixels:bytes, message:$message)
      }
      if study != nil && model.dirty { Text("Shared edits remain unsaved. Return to Shared sheet to save them.") }
      Picker("Tool", selection: $tool) {
        Text("Select").tag("Select")
        if restriction == nil { Text("Fill").tag("Fill") }
        Text("Pan").tag("Pan")
      }.pickerStyle(.segmented)
      Stepper("Zoom ×\(zoom)", value: $zoom, in: 1...6)
      Text("X \(selection.x)  Y \(selection.y)  ·  \(selection.width) × \(selection.height)  ·  Index \(bytes[selection.y * 128 + selection.x])")
        .monospacedDigit()
      ScrollView(.horizontal) {
        HStack {
          ForEach(0...binding.limit, id: \.self) { i in
            let tile = selection.y / 8 * 16 + selection.x / 8
            Button { ink = UInt8(i) } label: {
              Text(i == 0 ? "∅" : String(i))
                .foregroundStyle(.white).padding(4).background(.black.opacity(0.75), in: Circle())
                .frame(width: 44, height: 44)
                .background(i == 0 ? Color.gray : color(i, tile: tile), in: RoundedRectangle(cornerRadius: 6))
                .overlay(RoundedRectangle(cornerRadius: 6).stroke(ink == i ? Color.accentColor : .clear, lineWidth: 3))
            }.accessibilityLabel(i == 0 ? "Transparent index zero" : "Index \(i)")
              .accessibilityAddTraits(ink == i ? .isSelected : [])
          }
        }.padding(2)
      }
      ScrollView(.horizontal) {
        HStack {
          Button("Copy") {
            let copy = SheetClip(selection, in: bytes)
            do { try copy.copy(to: clipboardFile); clipboard = copy; message = "Copied indices." }
            catch { message = "Clipboard unavailable. Previous copy kept." }
          }
          Group {
            Button("Paste") { if let clipboard { apply(clipboard, skipZero: transparent) } }
              .disabled(clipboard == nil)
            Button("Fill selection") { apply(SheetClip(ink: ink, filling: selection)) }
            Button("Flip H") { apply(SheetClip(selection, in: bytes).flipped(horizontal: true)) }
            Button("Flip V") { apply(SheetClip(selection, in: bytes).flipped(horizontal: false)) }
          }.disabled(restriction != nil)
        }.buttonStyle(.bordered).controlSize(.large)
      }
      if let clipboard {
        Toggle("Skip index zero on paste · \(clipboard.width) × \(clipboard.height)", isOn: $transparent)
      }
      if !message.isEmpty { Text(message) }
      Text(model.room.kind == "sheet" ? "Save on iPad first. Send a review copy to Mac without changing the project." :
        study != nil ? "Local drawing. Switching drawings saves it. Copy and paste to transfer pixels." :
        "Shared iPad draft. Undo and Save include object edits. Mac review only includes tiles used by the object.")
        .font(.footnote).foregroundStyle(.secondary)
    }
  }

  var body: some View {
    if !model.bindings.indices.contains(page) {
      Text("Selected sheet unavailable. Reselect the source.")
    } else {
      GeometryReader { proxy in
        VStack {
          ScrollView([.horizontal, .vertical]) {
            canvas(max(1, floor(proxy.size.width / 128)) * CGFloat(zoom))
          }.frame(height: min(proxy.size.height * 0.48, proxy.size.width * CGFloat(zoom) / 4))
          ScrollView { controls }
        }
      }.padding()
        .navigationTitle("Sheet Studio")
        .onAppear { clipboard = try? SheetClip.readClipboard(clipboardFile) }
        .interactiveDismissDisabled(model.dirty || dirty)
        .navigationBarBackButtonHidden(needsClose)
        .confirmationDialog("Discard unsaved drawing?", isPresented: $discard) {
          Button("Discard", role: .destructive) {
            if study != nil { study = nil; mode = nil; tool = "Select" }
            else { dismiss() }
          }
          Button("Keep editing", role: .cancel) {}
        }
        .toolbar {
          if needsClose {
            ToolbarItem(placement: .cancellationAction) { Button(study != nil ? "Return" : "Close") {
              if study != nil && study?.dirty == false { switchTo(nil) }
              else { discard = true }
            } }
          }
          ToolbarItemGroup(placement: .primaryAction) {
            Button("Undo") {
              if study != nil { study?.undo() } else { model.undo() }
              message = ""
            }.disabled(!(study?.canUndo ?? model.canUndo))
            Button("Redo") {
              if study != nil { study?.redo() } else { model.redo() }
              message = ""
            }.disabled(!(study?.canRedo ?? model.canRedo))
            Button("Save") {
              do {
                if study != nil { try study?.save() } else { try model.save() }
                message = "Saved to iPad."
              }
              catch { message = "Save failed. Your edits remain open. Check storage or another draft revision." }
            }.disabled(!dirty)
          }
        }
    }
  }
}
