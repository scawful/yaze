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

  func rotated() -> Self {
    guard width == height else { return self }
    var result = self
    for y in 0..<height {
      for x in 0..<width { result.bytes[x*width + width-1-y] = bytes[y*width+x] }
    }
    return result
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
    guard room.kind != "spriteDrawing" else { throw SheetFailure.protectedSource }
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

  mutating func replaceSheet(page: Int, data: Data) throws {
    try checkSheet(page)
    guard data.count == 4096, data.allSatisfy({ $0 <= bindings[page].limit }) else { throw SheetFailure.ink }
    let full = SheetRect(0, 0, 127, 31)!
    try editSheet(page: page, selection: full, clip: SheetClip(full, in: data), transparent: false)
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

// A detached drawing can be shared for review, but it never enters the source
// painting draft. Transferring pixels requires a validated paste.
struct SheetStudy {
  enum Kind: String, CaseIterable { case scratch = "Scratch", a = "Variation A", b = "Variation B" }
  private let file: URL
  private var saved: Data?
  private(set) var raster: Data
  private var history = [Data]()
  private var future = [Data]()
  private let seed: Data
  var dirty: Bool { (saved ?? seed) != raster }
  var hasSaved: Bool { saved != nil }
  var canUndo: Bool { !history.isEmpty }
  var canRedo: Bool { !future.isEmpty }

  init(_ kind: Kind, source: TabletSelectedSheet, folder: URL, context: String = "") throws {
    let scope = [source.revision, source.key, String(source.limit), kind.rawValue, context].joined(separator: "/")
    try self.init(scope: scope, source: source.indices, limit: source.limit, folder: folder, blank: kind == .scratch)
  }

  init(scope: String, source: Data, limit: Int, folder: URL, blank: Bool = false) throws {
    guard !source.isEmpty, source.count <= 65536, source.allSatisfy({ $0 <= limit }) else { throw SheetFailure.ink }
    let id = SHA256.hash(data: Data(scope.utf8)).map { String(format:"%02x",$0) }.joined()
    file = folder.appendingPathComponent(id + ".indices")
    do { saved = try Data(contentsOf: file) } catch CocoaError.fileReadNoSuchFile { saved = nil }
    seed = blank ? Data(repeating: 0, count: source.count) : source
    raster = saved ?? seed
    guard raster.count == source.count, raster.allSatisfy({ $0 <= limit }) else { throw SheetFailure.ink }
  }

  // A taller indexed PNG is one drawing, one history and one file. Apply
  // each 128 × 32 edit to the selected page and keep the rest byte-for-byte.
  mutating func replacePage(_ data: Data, index: Int, limit: Int) throws {
    guard data.count == 4096, (0..<(raster.count / 4096)).contains(index) else {
      throw SheetFailure.ambiguous
    }
    var next = raster
    next.replaceSubrange(index*4096..<(index+1)*4096, with: data)
    try replace(next, limit: limit)
  }

  mutating func replace(_ data: Data, limit: Int) throws {
    guard data.count == seed.count, data.allSatisfy({ $0 <= limit }) else { throw SheetFailure.ink }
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
  var sprite: StudioPose?
  var closeSheet: (() -> Void)?
  var usage: ((Int) -> TabletWhereUsed)?

  init(packet: TabletLibraryData, tile: Int, sprite: StudioPose? = nil,
       closeSheet: (() -> Void)? = nil, usage: ((Int) -> TabletWhereUsed)? = nil) {
    self.closeSheet = closeSheet
    self.sprite = sprite
    self.usage = usage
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
        TabletSheetStudio(model: value, initialTile: tile, context: context, sprite: sprite,
                          closeSheet: closeSheet, usage: usage)
      } else if error {
        Text("Cannot match this sheet to its saved revision. Refresh the library.")
      } else { ProgressView() }
    }.toolbar {
      if let closeSheet, painting == nil || !(0..<64).contains(tile) {
        ToolbarItem(placement: .cancellationAction) { Button("Done", action: closeSheet) }
      }
    }.task {
      guard painting == nil else { return }
      do {
        if let sprite, !sprite.matches(packet) { throw SheetFailure.ambiguous }
        painting = try TabletPainting(sheet: packet, folder: TabletPainting.folder)
      }
      catch { self.error = true }
    }
  }
}

struct TabletSheetStudio: View {
  @Binding var model: TabletPainting
  @State private var page: Int
  @State private var packPage = 0
  @State private var selection: SheetRect
  @State private var clipboard: SheetClip?
  @State private var transparent = true
  @State private var brush = StudioBrush()
  @State private var playback: StudioPlayback
  @State private var message = ""
  @State private var study: SheetStudy?
  @State private var document: StudioDrawing.Document?
  @State private var mode: SheetStudy.Kind?
  @State private var leaving = false
  @State private var opened = false
  @AppStorage("Yaze.World.sync") private var sync = true
  @Environment(\.studioPage) private var studioPage
  @Environment(\.dismiss) private var dismiss
  @Environment(\.scenePhase) private var phase

  private let context: String
  private let sprite: StudioPose?
  private let artwork: StudioNPC?
  private let closeSheet: (() -> Void)?
  private let usage: ((Int) -> TabletWhereUsed)?

  init(model: Binding<TabletPainting>, initialPage: Int = 0, initialTile: Int? = nil,
       context: String = "", sprite: StudioPose? = nil, artwork: StudioNPC? = nil,
       document: StudioDrawing.Document? = nil, closeSheet: (() -> Void)? = nil, usage: ((Int) -> TabletWhereUsed)? = nil) {
    self.closeSheet = closeSheet
    _document = State(initialValue:document)
    self.context = context
    self.sprite = sprite
    self.artwork = artwork
    self.usage = usage
    _model = model
    _page = State(initialValue: initialPage)
    let tile = min(63, max(0, initialTile ?? 0))
    let x = tile%16*8, y = tile/16*8
    _selection = State(initialValue: SheetRect(x, y, x+7, y+7)!)
    _playback = State(initialValue: StudioPlayback(frame: sprite?.initialFrame ?? 0,
                                                 clip: sprite?.initialClip ?? -1, frames: sprite != nil))
  }

  private var folder: URL { TabletPainting.folder.appendingPathComponent("Studies") }
  private var clipboardFile: URL { folder.appendingPathComponent("Clipboard.json") }
  private var binding: TabletPainting.Binding { model.bindings[page] }
  private var raster: Data { document?.drawing.pixels ?? study?.raster ?? model.pixels[binding.key]! }
  private var original: Data { document?.saved.pixels ?? model.original[binding.key]! }
  private func visibleSheet(_ data: Data) -> Data {
    data.count == 4096 ? data : data.subdata(in: packPage*4096..<(packPage+1)*4096)
  }
  private var bytes: Data { visibleSheet(raster) }
  private var base: Data { visibleSheet(original) }
  private var dirty: Bool { document?.dirty ?? study?.dirty ?? model.dirty }
  private var needsClose: Bool { document?.dirty == true || study?.dirty == true || (model.room.kind == "sheet" && model.dirty) }
  private var restriction: String? {
    if study != nil || document != nil { return nil }
    do { try model.checkSheet(page); return nil }
    catch { return error.localizedDescription }
  }
  private var tile: Int { brush.cursor / 1024 * 16 + brush.cursor % 128 / 8 }
  private var grid: StudioFrameGrid { playback.grid }
  private var previewKey: String { "Yaze.Studio.Preview.\(model.room.version).\(binding.key)" }

  private func storePreview() {
    guard sprite == nil, let settings = try? JSONEncoder().encode(playback.preview) else { return }
    UserDefaults.standard.set(settings, forKey:previewKey)
  }
  private var count: Int { sprite?.pose.frames.count ?? grid.count }

  private func label(_ index: Int) -> String {
    let p = model.bindings[index].page
    let code = String(format: "$%02X", p.sheet) + " · " + p.window
    return model.room.kind == "sheet" ? code : code + " · Slot \(p.slot) · Row \(p.row)"
  }

  private func switchTo(_ next: SheetStudy.Kind?) {
    guard next != mode else { return }
    do {
      if study?.dirty == true && !save() { return }
      if next != nil && model.dirty {
        message = "Save shared edits before starting a separate drawing."
        return
      }
      if let next {
        let source = try TabletSelectedSheet(model: model, page: page)
        study = try SheetStudy(next, source: source, folder: folder, context: context)
      } else { study = nil }
      mode = next
      if sprite != nil || artwork != nil || (model.room.kind == "sheet" && context.isEmpty) {
        StudioDrawingChoice.store(next, source: binding, version: model.room.version)
      }
      message = ""
      brush.choose(restriction == nil ? .brush : .pan)
    } catch { message = "Could not load this drawing. Check storage or a newer save." }
  }

  @discardableResult private func save() -> Bool {
    do {
      if document != nil { try document?.save() }
      else if study != nil { try study?.save() } else { try model.save() }
      message = "Saved on this device."
      leaving = false
      return true
    } catch {
      message = "Save failed. Your edits remain open. Check storage or a newer draft."
      return false
    }
  }

  private func replace(_ data: Data) {
    do {
      if document != nil {
        try document?.paint(data, page:packPage)
      } else if study != nil { try study?.replacePage(data, index: packPage, limit: binding.limit) }
      else { try model.replaceSheet(page: page, data: data) }
      message = ""
    } catch { message = error.localizedDescription }
  }

  private func copy(_ rect: SheetRect) {
    let copy = SheetClip(rect, in: bytes)
    do { try copy.copy(to: clipboardFile); clipboard = copy; message = "Copied indices." }
    catch { message = "Clipboard unavailable. Previous copy kept." }
  }

  private func apply(_ clip: SheetClip, at target: SheetRect? = nil, skipZero: Bool = false) {
    let rect = target ?? selection
    do {
      let result = try clip.pasted(into: bytes, at: rect, limit: binding.limit, transparent: skipZero)
      replace(result)
      selection = SheetRect(rect.x, rect.y, rect.x+clip.width-1, rect.y+clip.height-1)!
    } catch { message = error.localizedDescription }
  }

  private func undo() {
    if document != nil { document?.undo() }
    else if study != nil { study?.undo() } else { model.undo() }
    brush.compare = false
    message = ""
  }

  private func redo() {
    if document != nil { document?.redo() }
    else if study != nil { study?.redo() } else { model.redo() }
    brush.compare = false
    message = ""
  }

  private var colors: [[UInt32]] {
    if let document {
      return [(brush.compare ? document.saved : document.drawing).colors.map(StudioPose.rgba)]
    }
    if let artwork { return [artwork.drawing.colors.map(StudioPose.rgba)] }
    return (0...1).map { half in
      (0...binding.limit).map { n in
        let index = half == 1 && n > 0 && n < 8 ? n+8 : n
        return TabletPainting.rgba(binding.page.colors[index])
      }
    }
  }
  private var sheetColors: [[UInt32]] {
    guard let sprite else { return colors }
    return sprite.palettes + [colors[0]]
  }

  private var rawMap: StudioPixelMap {
    if let sprite {
      let rows = sprite.sheetRows(frame:playback.frame)
      return StudioPixelMap(width:128,height:32,
        paletteRows:(0..<4096).map { rows[$0 / 1024 * 16 + $0 % 128 / 8] })
    }
    let high = Set(binding.page.upper ?? [])
    return StudioPixelMap(width: 128, height: 32, paletteRows: high.isEmpty ? nil :
      (0..<4096).map { high.contains($0/1024*16 + $0%128/8) ? 1 : 0 })
  }
  private var currentPalette: [UInt32] {
    if let sprite, !playback.frames, (0..<64).contains(tile) {
      return sheetColors[sprite.sheetRows(frame:playback.frame)[tile]]
    }
    if let sprite, playback.frames, sprite.pose.frames.indices.contains(playback.frame),
       let cell = sprite.pose.frames[playback.frame].first(where: { $0.tile == tile && $0.sheet == sprite.sheet })
         ?? sprite.pose.frames[playback.frame].first(where: { $0.sheet == sprite.sheet }) {
      return sprite.palettes[cell.row]
    }
    return colors[binding.page.upper?.contains(tile) == true ? 1 : 0]
  }
  private var frameColors: [[UInt32]] { sprite?.palettes ?? colors }

  private func frameMap(_ n: Int) -> StudioPixelMap? {
    if let sprite { return sprite.map(frame: n, bytes: brush.compare ? base : bytes) }
    guard var map = grid.map(n) else { return nil }
    if let values = map.offsets, let high = rawMap.paletteRows {
      map = StudioPixelMap(width: map.width, height: map.height, offsets: values, paletteRows: values.map { high[$0] })
    }
    return map
  }
  private var previous: CGImage? {
    let range = playback.range(for: sprite, count: count)
    guard playback.frames, playback.onion, !brush.compare, range.count > 1, range.contains(playback.frame),
          let map = frameMap(playback.frame == range.lowerBound ? range.upperBound : playback.frame-1) else { return nil }
    return StudioPixelBoard.image(bytes, map: map, palettes: frameColors)
  }

  @ViewBuilder private var canvas: some View {
    if let map = playback.frames ? frameMap(playback.frame) : rawMap {
      StudioPixelBoard(brush: $brush, map: map, bytes: brush.compare ? base : bytes,
                       palettes: playback.frames ? frameColors : sheetColors,
                       writable: restriction == nil && !playback.playing,
                       selection: brush.tool == .select && !playback.frames ? selection : nil,
                       select: { selection = $0 }, underlay: previous,
                       label: playback.frames ? "Sprite pixel canvas" : "Sheet pixel canvas", commit: replace)
    } else {
      ContentUnavailableView("Frame has unresolved tiles", systemImage: "square.dashed",
        description: Text("Choose another frame or switch to the source sheet."))
    }
  }

  @ViewBuilder private var drawing: some View {
    if (raster.count/4096) > 1 {
      Picker("Artwork page", selection: $packPage) {
        ForEach(0..<(raster.count/4096), id: \.self) { i in
          Text("Page \(i+1)").tag(i)
        }
      }.pickerStyle(.segmented)
      Text(mode == .scratch ? "Scratch starts blank on every page." : "Save and export include all pages.")
        .font(.caption)
    }
    if let document {
      StudioInkEditor(document: document, ink: Int(brush.ink), rename: { value in
        self.document?.rename(value)
        message = ""
      }, endRename: { self.document?.endRename() }) { next in
        self.document?.update(next)
        brush.compare = false
        message = ""
      }.disabled(brush.compare)
      if !message.isEmpty { Text(message).font(.callout).accessibilityIdentifier("studio.message") }
    } else { projectDrawing }
  }

  private var projectDrawing: some View {
    VStack(alignment: .leading, spacing: 8) {
      if let artwork {
        Text(artwork.filename).font(.subheadline.weight(.semibold))
        Text(artwork.sharing).font(.caption).foregroundStyle(.secondary)
      } else if model.bindings.count > 1 {
        StudioChoices(title:"Source",values:Array(model.bindings.indices),selected:$page,label:label)
          .disabled(study != nil)
      } else {
        Text(label(page)).font(.subheadline.weight(.semibold))
      }
      Picker("Drawing", selection: Binding(get: { mode }, set: switchTo)) {
        Text("Source").tag(SheetStudy.Kind?.none)
        ForEach(SheetStudy.Kind.allCases, id: \.self) { item in
          Text(item == .scratch ? "Scratch" : item == .a ? "A" : "B").tag(Optional(item))
        }
      }.pickerStyle(.segmented)
      if let restriction {
        Button("Edit Variation A", systemImage: "pencil") { switchTo(.a) }
          .buttonStyle(.borderedProminent).frame(minHeight: 44)
        Label(artwork == nil ? restriction : "Choose A, B or Scratch to draw on a separate copy.",
              systemImage: "lock").font(.caption)
      } else {
        Label(mode == nil ? "Shared draft" : "\(mode!.rawValue) · Separate drawing",
              systemImage: mode == nil ? "square.stack" : "square.on.square").font(.caption)
      }
      if let sprite { Text(sprite.paletteNote).font(.caption) }
      if !context.isEmpty { Text(context).font(.caption.monospaced()).lineLimit(2) }
    }
  }

  private var canSendSheet: Bool {
    model.room.kind == "sheet" && !dirty && bytes != base && (study?.hasSaved ?? (restriction == nil))
  }
  private var canSendPNG: Bool {
    artwork != nil && mode != nil && study?.hasSaved == true && !dirty && raster != original && studioPage != nil
  }

  @ViewBuilder private var delivery: some View {
    if document == nil {
      VStack(alignment:.leading,spacing:4) {
        if !message.isEmpty { Text(message).font(.callout).accessibilityIdentifier("studio.message") }
        HStack {
          if canSendSheet {
            TabletMacReview(key:model.room,study:mode?.rawValue,fingerprint:binding.digest,pixels:bytes,message:$message)
          } else if canSendPNG, let artwork, let mode, let studioPage {
            StudioSpriteReview(artwork:artwork,page:studioPage,pixels:raster,study:mode.rawValue,message:$message)
          }
          if let studioPage {
            if canSendSheet || canSendPNG { Spacer(minLength:4) }
            StudioMacButton(page:studioPage,target:artwork == nil ? model.room : nil)
              .labelStyle(StudioMacLabel(compact:canSendSheet || canSendPNG))
          }
        }
        if canSendSheet || canSendPNG {
          if !sync { Text("Sync is paused. Turn it on in Mac & Sync.").font(.caption) }
          else if canSendPNG { Text("Sends a separate indexed PNG with its palette.").font(.caption) }
        }
      }.id("delivery")
    }
  }

  private var selectionTools: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text("Selection · \(selection.width) × \(selection.height)").font(.headline)
      LazyVGrid(columns: [GridItem(.adaptive(minimum: 96))], spacing: 6) {
        Button("Copy") { copy(selection) }
        Group {
          Button("Paste") { if let clipboard { apply(clipboard, skipZero: transparent) } }.disabled(clipboard == nil)
          Button("Fill area") { apply(SheetClip(ink: brush.ink, filling: selection)) }
          Button("Clear") { apply(SheetClip(ink: 0, filling: selection)) }
          Button("Flip H") { apply(SheetClip(selection, in: bytes).flipped(horizontal: true)) }
          Button("Flip V") { apply(SheetClip(selection, in: bytes).flipped(horizontal: false)) }
          Button("Rotate") { apply(SheetClip(selection, in: bytes).rotated()) }.disabled(selection.width != selection.height)
        }.disabled(restriction != nil)
      }.buttonStyle(.bordered).controlSize(.large)
      if sprite == nil, let custom = StudioFrameGrid.fromSelection(selection) {
        Button("Use selection as frame size", systemImage:"rectangle.on.rectangle") {
          let start = selection.y * 128 + selection.x
          playback.use(custom, at:start)
          playback.frames = true
        }.buttonStyle(.bordered).controlSize(.large)
      }
      if let clipboard {
        Toggle("Skip zero · \(clipboard.width) × \(clipboard.height)", isOn: $transparent)
      }
    }
  }

  @ViewBuilder private var preview: some View {
    let live = brush.compare ? base : (brush.stroke?.bytes ?? bytes)
    let map = playback.frames && sprite == nil ? rawMap : frameMap(playback.frame)
    if let map, let image = StudioPixelBoard.image(live, map: map, palettes: frameColors) {
      Image(decorative: image, scale: 1).interpolation(.none).resizable().scaledToFit()
        .frame(maxWidth: .infinity, minHeight: 72, maxHeight: 150)
        .background(.quaternary, in: RoundedRectangle(cornerRadius: 8))
        .accessibilityLabel("Draft preview")
    }
  }

  private func thumbnail(_ index: Int) -> CGImage? {
    guard let map = frameMap(index) else { return nil }
    let live = brush.compare ? base : (brush.stroke?.bytes ?? bytes)
    return StudioPixelBoard.image(live, map: map, palettes: frameColors)
  }

  private var timeline: some View {
    StudioTimeline(playback: $playback, pose: sprite, count: count, cursor:brush.cursor, thumbnail: thumbnail)
  }

  @ViewBuilder private var frameTools: some View {
    if sprite == nil, !brush.compare, let offset = grid.map(playback.frame)?.offsets?.first,
       let rect = SheetRect(offset%128, offset/128, offset%128+grid.width-1, offset/128+grid.height-1) {
      LazyVGrid(columns: [GridItem(.adaptive(minimum: 102))]) {
        Button("Copy frame") { copy(rect) }
        Group {
          Button("Paste frame") { if let clipboard { apply(clipboard, at: rect) } }
            .disabled(clipboard?.width != rect.width || clipboard?.height != rect.height)
          Button("Flip H") { apply(SheetClip(rect, in: bytes).flipped(horizontal: true), at: rect) }
          Button("Flip V") { apply(SheetClip(rect, in: bytes).flipped(horizontal: false), at: rect) }
          Button("Rotate") { apply(SheetClip(rect, in: bytes).rotated(), at: rect) }
            .disabled(rect.width != rect.height)
        }.disabled(restriction != nil)
      }.buttonStyle(.bordered).controlSize(.large).disabled(playback.playing)
    }
  }

  private var inspector: some View {
    ScrollViewReader { reader in
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          if canSendSheet || canSendPNG { delivery }
          if playback.frames { timeline.id("head"); frameTools }
          if brush.tool == .select && !playback.frames && !brush.compare {
            selectionTools.id("head").disabled(playback.playing)
          }
          drawing.id(!playback.frames && (brush.tool != .select || brush.compare) ? "head" : "drawing")
          if !canSendSheet && !canSendPNG { delivery }
          Divider()
          preview
          if !playback.frames { timeline }
        if let usage {
          NavigationLink { usage(tile) } label: {
            Label(String(format: "Find uses of tile $%02X", tile), systemImage: "list.magnifyingglass")
              .frame(minHeight: 44)
          }.disabled(dirty)
        }
        Text("Pinch to zoom. Drag two fingers to pan. Double-tap in Pan to zoom or fit. Pencil double-tap switches the eraser.")
          .font(.footnote).foregroundStyle(.secondary)
        if let document {
          StudioExport(pixels:raster,colors:document.drawing.colors,title:document.drawing.name)
        } else if let artwork {
          StudioExport(pixels:raster,colors:artwork.drawing.colors,title:artwork.entry.name)
        } else {
          Text((binding.page.owner ?? "Unverified") + " · " + model.room.version.prefix(8))
            .font(.caption.monospaced())
        }
        }.padding(14).frame(maxWidth: .infinity, alignment: .leading)
      }
      .scrollDismissesKeyboard(.immediately)
      .onChange(of: dirty) { _, changed in
        if !changed && (canSendSheet || canSendPNG) { reader.scrollTo("delivery",anchor:.top) }
      }
      .onChange(of: playback.frames) { _, _ in reader.scrollTo("head", anchor: .top) }
      .onChange(of: brush.tool == .select) { _, _ in reader.scrollTo("head", anchor: .top) }
    }
  }

  private var header: some View {
    HStack(spacing: 6) {
      Picker("View", selection: $playback.frames) {
        Text("Sheet").tag(false)
        Text(sprite == nil ? "Frame" : "Pose").tag(true)
      }.pickerStyle(.segmented).frame(minWidth: 140, maxWidth: 180)
      Spacer(minLength: 0)
      if brush.focused && playback.frames {
        Button(playback.playing ? "Pause" : "Play preview",
               systemImage: playback.playing ? "pause.fill" : "play.fill") {
          playback.playPause(in: playback.range(for: sprite, count: count))
        }.labelStyle(.iconOnly).buttonStyle(StudioButtonStyle())
      } else if !brush.focused {
        ViewThatFits {
          Text(String(format: "Tile $%02X · %d, %d", tile, brush.cursor%128, brush.cursor/128))
            .font(.caption.monospacedDigit()).fixedSize()
          EmptyView()
        }
      }
      Button(brush.focused ? "Show inspector" : "Focus canvas",
             systemImage: brush.focused ? "arrow.down.right.and.arrow.up.left" : "arrow.up.left.and.arrow.down.right") {
        brush.focused.toggle()
      }.labelStyle(.iconOnly).buttonStyle(StudioButtonStyle())
      Button(brush.compare ? "Show edits" : "Compare with source",
             systemImage: brush.compare ? "eye.slash" : "eye") {
        brush.compare.toggle()
      }.labelStyle(.iconOnly).buttonStyle(StudioButtonStyle())
        .accessibilityAddTraits(brush.compare ? .isSelected : [])
    }.padding(.horizontal, 10)
  }

  private var title: String {
    if let document { return document.drawing.name }
    return artwork?.entry.name ?? sprite?.title ?? String(format: "Sheet $%02X", binding.page.sheet)
  }

  private func leave() {
    if let closeSheet { closeSheet() } else { dismiss() }
  }

  private var editor: some View {
    VStack(spacing: 0) {
      if leaving {
        StudioExitBar(save: { if save() { leave() } }, discard: leave, cancel: { leaving = false })
      }
      if (leaving || brush.focused) && !message.isEmpty {
        Text(message).font(.callout).accessibilityIdentifier("studio.saveStatus")
      }
      header
      if brush.compare {
        Text(document == nil ? "Source preview · Editing paused" : "Last save · Editing paused").font(.caption).foregroundStyle(.secondary)
      }
      StudioLayout(focused: brush.focused) {
        canvas
      } tools: {
        StudioPixelTools(brush: $brush, palette: currentPalette, writable: restriction == nil && !playback.playing,
                         canSelect: !playback.frames)
      } inspector: { inspector }
    }
    .navigationTitle(title + (dirty ? " •" : ""))
    .navigationBarTitleDisplayMode(.inline)
    .navigationBarBackButtonHidden(needsClose)
    .interactiveDismissDisabled(needsClose)
    .toolbar {
      if let closeSheet {
        ToolbarItem(placement: .cancellationAction) {
          Button("Done") { if needsClose { leaving = true } else { closeSheet() } }
        }
      } else if needsClose {
        ToolbarItem(placement: .topBarLeading) {
          Button("Back", systemImage: "chevron.backward") { leaving = true }
        }
      }
      StudioHistory(dirty: dirty, canUndo: document?.canUndo ?? study?.canUndo ?? model.canUndo,
                    canRedo: document?.canRedo ?? study?.canRedo ?? model.canRedo,
                    undo: undo, redo: redo, save: { save() })
    }
    .onChange(of: dirty) { _, value in if !value { leaving = false } }
    .onChange(of: packPage) { _, _ in
      brush.stroke = nil
      playback.playing = false
      message = ""
    }
    .onChange(of: page) { _, _ in
      brush = StudioBrush()
      if restriction != nil { brush.choose(.pan) }
      message = ""
    }
    .onChange(of: playback.frames) { _, _ in
      brush.camera = StudioCamera()
      brush.choose(restriction == nil ? .brush : .pan)
      playback.playing = false
    }
    .onChange(of: playback.grid) { _, _ in
      brush.stroke = nil
      brush.camera = StudioCamera()
    }
    .onChange(of: brush.cursor) { _, offset in
      if !playback.frames, sprite == nil, !playback.playing, let n = grid.frame(containing: offset) {
        playback.frame = n
      }
    }
    .onChange(of: playback.frame) { _, _ in
      if playback.frames { brush.stroke = nil }
    }
    .task(id: "\(playback.playing)-\(playback.fps)-\(phase == .active)") {
      while playback.playing && phase == .active && !Task.isCancelled {
        do { try await Task.sleep(for: .milliseconds(1000 / playback.fps)) } catch { return }
        guard !Task.isCancelled else { return }
        playback.step(1, in: playback.range(for: sprite, count: count))
      }
    }
    .onDisappear { playback.playing = false; storePreview() }
    .onChange(of: phase) { _, next in
      if next != .active { playback.playing = false; brush.stroke = nil }
      if next == .background {
        storePreview()
        if needsClose { save() }
      }
    }
    .onAppear {
      clipboard = try? SheetClip.readClipboard(clipboardFile)
      guard !opened else { return }
      opened = true
      brush.cursor = selection.y * 128 + selection.x
      if sprite == nil {
        if let settings = UserDefaults.standard.data(forKey:previewKey),
           let saved = try? JSONDecoder().decode(StudioPlayback.Preview.self, from:settings) {
          playback.restore(saved, at:brush.cursor)
        } else { playback.frame = grid.frame(containing: brush.cursor) ?? 0 }
      }
      if (sprite != nil || artwork != nil || (model.room.kind == "sheet" && context.isEmpty)),
         let choice = StudioDrawingChoice.load(source: binding, version: model.room.version) {
        if let next = choice.kind { switchTo(next) }
        else if restriction != nil { brush.choose(.pan) }
      } else if restriction != nil {
        // The source stays locked. Reopen the existing independent drawing, or
        // start from the current pixels without saving until an edit is made.
        switchTo(.a)
      }
    }
  }

  var body: some View {
    if model.bindings.indices.contains(page) { editor }
    else { Text("Selected sheet unavailable. Reselect the source.") }
  }
}
