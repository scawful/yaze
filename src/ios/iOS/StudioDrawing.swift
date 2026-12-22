import Foundation
import CryptoKit
import zlib

/// A local drawing is a 128 × 32 sheet with a private 16-color palette.
/// Keep it independent of project revisions, shared drafts and Mac receipts.
struct StudioDrawing: Codable, Identifiable, Equatable {
  var id = UUID()
  var name: String
  var pixels = Data(repeating:0,count:4096)
  var colors = [0x000000,0x172434,0x314261,0x546896,0x76abc2,0x75ddd0,0xf7f0d9,0xe1b465,
                0x9a423e,0xe86952,0xf7a982,0x593558,0x995780,0xd692ae,0x426955,0x91bd76]
  var valid: Bool {
    [4096,8192,12288].contains(pixels.count) && pixels.allSatisfy { $0 < 16 } &&
      colors.count == 16 && colors.allSatisfy { (0...0xffffff).contains($0) } &&
      !name.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty && name.count <= 72
  }

  static var folder: URL { URL.applicationSupportDirectory.appendingPathComponent("Yaze/Drawings") }

  func file(in folder: URL) -> URL { folder.appendingPathComponent(id.uuidString + ".json") }

  static func load(_ path: URL) throws -> Self {
    let result = try JSONDecoder().decode(Self.self,from:Data(contentsOf:path))
    guard result.valid, result.file(in:path.deletingLastPathComponent()).lastPathComponent == path.lastPathComponent
    else { throw CocoaError(.fileReadCorruptFile) }
    return result
  }

  struct Document {
    private(set) var drawing: StudioDrawing
    private(set) var saved: StudioDrawing
    private let file: URL
    private var past = [StudioDrawing]()
    private var future = [StudioDrawing]()
    private var renaming = false
    var dirty: Bool { saved != drawing }
    var canUndo: Bool { !past.isEmpty }
    var canRedo: Bool { !future.isEmpty }

    init(_ value: StudioDrawing, folder: URL = StudioDrawing.folder, create: Bool = false) throws {
      guard value.valid else { throw CocoaError(.fileReadCorruptFile) }
      file = value.file(in:folder)
      if create {
        try FileManager.default.createDirectory(at:folder,withIntermediateDirectories:true)
        try JSONEncoder().encode(value).write(to:file,options:.withoutOverwriting)
      }
      let fresh = try StudioDrawing.load(file)
      drawing = fresh
      saved = fresh
    }

    mutating func update(_ next: StudioDrawing) {
      guard next.id == drawing.id, next.valid, next.pixels.count == drawing.pixels.count,
            next != drawing else { return }
      past.append(drawing)
      if past.count > 64 { past.removeFirst() }
      future.removeAll()
      renaming = false
      drawing = next
    }

    mutating func paint(_ pixels: Data, page: Int) throws {
      guard pixels.count == 4096, (0..<(drawing.pixels.count/4096)).contains(page),
            pixels.allSatisfy({ $0 < 16 }) else { throw StudioPNG.Problem.palette }
      var next = drawing
      next.pixels.replaceSubrange(page*4096..<(page+1)*4096, with:pixels)
      update(next)
    }

    // Save and Back must see the current name even with the keyboard still open.
    // Keep a text editing session together in the same history as pixels and inks.
    mutating func rename(_ name: String) {
      let title = String(name.trimmingCharacters(in: .whitespacesAndNewlines).prefix(72))
      guard !title.isEmpty, title != drawing.name else { return }
      if renaming {
        drawing.name = title
      } else {
        var next = drawing
        next.name = title
        update(next)
        renaming = true
      }
    }

    mutating func endRename() { renaming = false }

    mutating func undo() {
      renaming = false
      if let old = past.popLast() { future.append(drawing); drawing = old }
    }
    mutating func redo() {
      renaming = false
      if let next = future.popLast() { past.append(drawing); drawing = next }
    }

    mutating func save() throws {
      renaming = false
      guard try StudioDrawing.load(file) == saved else { throw CocoaError(.fileWriteFileExists) }
      try JSONEncoder().encode(drawing).write(to:file,options:.atomic)
      saved = drawing
    }
  }
}

/// Read and write palette indices directly. ImageIO can expand or merge equal
/// colors, losing the exact SNES ink numbers. Limit decompression to three 128 × 32 pages and a palette strip.
enum StudioPNG {
  enum Problem: LocalizedError {
    case format, palette, data
    var errorDescription: String? {
      switch self {
      case .format: return "Choose a non-interlaced indexed PNG up to 128 × 32, or a 128-wide pack with up to three pages and an optional palette strip."
      case .palette: return "Use ink numbers 0–15. Only ink 0 can be transparent. Check the palette strip."
      case .data: return "This file is damaged or too large. Try exporting a fresh indexed PNG."
      }
    }
  }
  private static let signature = Data([137,80,78,71,13,10,26,10])
  private static let strip = Data((0..<1024).map { UInt8($0%128/8) })

  private static func number(_ value: Int) -> Data {
    withUnsafeBytes(of:UInt32(value).bigEndian) { Data($0) }
  }
  private static func checksum(_ bytes: Data) -> Int {
    bytes.withUnsafeBytes { Int(crc32(0,$0.bindMemory(to:UInt8.self).baseAddress,uInt(bytes.count))) }
  }

  static func export(_ indices: Data, colors: [Int], swatches: Bool) throws -> Data {
    guard [4096, 8192, 12288].contains(indices.count), indices.allSatisfy({ $0 < 16 }), colors.count == 16,
          colors.allSatisfy({ (0...0xffffff).contains($0) }) else { throw Problem.palette }
    var result = signature
    func chunk(_ type: String, _ data: Data) {
      let block = Data(type.utf8) + data
      result.append(number(data.count))
      result.append(block)
      result.append(number(checksum(block)))
    }
    let height = indices.count / 128 + (swatches ? 8 : 0)
    chunk("IHDR",number(128)+number(height)+Data([8,3,0,0,0]))
    var palette = Data()
    for value in colors { palette.append(number(value).suffix(3)) }
    chunk("PLTE",palette)
    chunk("tRNS",Data([0]))
    let pixels = swatches ? indices + strip : indices
    var scanlines = Data()
    for row in 0..<height {
      scanlines.append(0)
      scanlines.append(pixels[row*128..<(row+1)*128])
    }
    var length = compressBound(uLong(scanlines.count))
    var compressed = [UInt8](repeating:0,count:Int(length))
    let status = scanlines.withUnsafeBytes {
      compress2(&compressed,&length,$0.bindMemory(to:UInt8.self).baseAddress,uLong($0.count),6)
    }
    guard status == Z_OK else { throw Problem.data }
    chunk("IDAT",Data(compressed.prefix(Int(length))))
    chunk("IEND",Data())
    return result
  }

  static func read(_ data: Data, name: String) throws -> StudioDrawing {
    guard data.count <= 512*1024, data.starts(with:signature) else { throw Problem.data }
    let bytes = [UInt8](data)
    func read32(_ offset: Int) -> Int {
      bytes[offset..<(offset+4)].reduce(0) { $0*256+Int($1) }
    }
    var cursor = 8, width = 0, height = 0, depth = 0
    var palette = [Int](), compressed = Data()
    var finished = false
    while cursor + 12 <= bytes.count && !finished {
      let count = read32(cursor), start = cursor+8, end = start+count
      guard end+4 <= bytes.count, checksum(Data(bytes[(cursor+4)..<end])) == read32(end) else { throw Problem.data }
      let type = String(decoding:bytes[(cursor+4)..<start],as:UTF8.self)
      let payload = bytes[start..<end]
      switch type {
      case "IHDR":
        guard cursor == 8, count == 13 else { throw Problem.data }
        width = read32(start); height = read32(start+4); depth = Int(bytes[start+8])
        guard (1...128).contains(width), (1...32).contains(height) || (width == 128 && [40,64,72,96,104].contains(height)),
              [1,2,4,8].contains(depth), payload.suffix(4).elementsEqual([3,0,0,0]) else { throw Problem.format }
      case "PLTE":
        guard palette.isEmpty, (3...768).contains(count), count%3 == 0 else { throw Problem.palette }
        for i in stride(from:start,to:min(end,start+48),by:3) {
          palette.append(Int(bytes[i])*65536+Int(bytes[i+1])*256+Int(bytes[i+2]))
        }
      case "tRNS":
        guard payload.first == 0, payload.dropFirst().allSatisfy({ $0 == 255 }) else { throw Problem.palette }
      case "IDAT": compressed.append(contentsOf:payload)
      case "IEND": finished = count == 0
      case "acTL": throw Problem.format
      default: guard bytes[cursor+4] & 32 != 0 else { throw Problem.format }
      }
      cursor = end+4
    }
    guard width > 0, finished, cursor == data.count, !palette.isEmpty, !compressed.isEmpty else { throw Problem.data }
    let stride = (width*depth + 7)/8
    var raw = [UInt8](repeating:0,count:(stride+1)*height)
    var length = uLong(raw.count)
    let status = compressed.withUnsafeBytes {
      uncompress(&raw,&length,$0.bindMemory(to:UInt8.self).baseAddress,uLong($0.count))
    }
    guard status == Z_OK, length == raw.count else { throw Problem.data }
    var pixels = Data(repeating:0,count:128*height)
    for y in 0..<height {
      let row = y*(stride+1)
      for x in 0..<stride {
        let i = row+1+x
        let a = x > 0 ? Int(raw[i-1]) : 0
        let b = y > 0 ? Int(raw[i-stride-1]) : 0
        let c = x > 0 && y > 0 ? Int(raw[i-stride-2]) : 0
        let add: Int
        switch raw[row] {
        case 0: add = 0
        case 1: add = a
        case 2: add = b
        case 3: add = (a+b)/2
        case 4:
          let da = abs(b-c), db = abs(a-c), dc = abs(a+b-2*c)
          add = da <= db && da <= dc ? a : db <= dc ? b : c
        default: throw Problem.data
        }
        raw[i] &+= UInt8(add)
      }
      for x in 0..<width {
        let shift = 8-depth-(x*depth%8)
        let value = (Int(raw[row+1+x*depth/8]) >> shift) & ((1<<depth)-1)
        guard palette.indices.contains(value) else { throw Problem.palette }
        pixels[y*128+x] = UInt8(value)
      }
    }
    let hasStrip = height > 32 && height % 32 == 8
    if hasStrip && pixels.suffix(1024) != strip { throw Problem.palette }
    let lengthInPixels = max(4096, pixels.count - (hasStrip ? 1024 : 0))
    var result = StudioDrawing(name:String(name.prefix(72)),pixels:Data(repeating:0,count:lengthInPixels))
    if result.name.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty { result.name = "Imported sheet" }
    result.colors.replaceSubrange(0..<palette.count,with:palette)
    result.pixels.replaceSubrange(0..<min(lengthInPixels,pixels.count),with:pixels.prefix(lengthInPixels))
    return result
  }
}

#if os(iOS)
import SwiftUI
import UniformTypeIdentifiers
import CoreTransferable

struct StudioPNGFile: Transferable {
  let bytes: Data
  let name: String
  static var transferRepresentation: some TransferRepresentation {
    DataRepresentation(exportedContentType:.png) { $0.bytes }
      .suggestedFileName { $0.name + ".png" }
  }
}

struct StudioExport: View {
  let pixels: Data
  let colors: [Int]
  let title: String
  @State private var strip = true

  var body: some View {
    VStack(alignment:.leading, spacing:6) {
      Toggle("Include palette strip",isOn:$strip)
      if let bytes = try? StudioPNG.export(pixels,colors:colors,swatches:strip) {
        let file = StudioPNGFile(bytes:bytes,name:title.replacingOccurrences(of:"/",with:"-"))
        ShareLink(item:file,preview:SharePreview(title)) {
          Label(strip ? "Share Yaze PNG" : "Share indexed PNG",systemImage:"square.and.arrow.up")
            .frame(minHeight:44)
        }
      }
    }
  }
}

struct StudioInkEditor: View {
  let document: StudioDrawing.Document
  let ink: Int
  let rename: (String) -> Void
  let endRename: () -> Void
  let update: (StudioDrawing) -> Void
  @State private var pending: Int?
  @State private var name = ""
  @FocusState private var naming: Bool

  private var value: Int { pending ?? document.drawing.colors[ink] }

  private func channel(_ label: String, _ bit: Int) -> some View {
    HStack {
      Text(label).font(.caption.monospaced())
      Slider(value:Binding(get:{ Double((value >> bit) & 255) },set:{ next in
        pending = (value & ~(255 << bit)) | Int(next) << bit
      }),in:0...255,step:1)
        .accessibilityLabel(label)
      Text(String((value >> bit) & 255)).font(.caption.monospacedDigit()).frame(width:30)
    }
  }

  var body: some View {
    VStack(alignment:.leading,spacing:8) {
      TextField("Drawing name", text: Binding(get: { name }, set: { next in
        name = String(next.prefix(72))
        rename(name)
      })).textFieldStyle(.roundedBorder)
        .submitLabel(.done).focused($naming)
        .onSubmit { naming = false }
        .onChange(of:naming) { _, active in
          if !active {
            name = document.drawing.name
            endRename()
          }
        }
      if ink != 0 {
        DisclosureGroup("Edit ink \(ink)") {
          HStack {
            RoundedRectangle(cornerRadius:6).fill(inkColor(value))
              .frame(width:55,height:38)
            Text(String(format:"#%06X",value)).monospaced()
          }
          channel("R",16)
          channel("G",8)
          channel("B",0)
          HStack {
            Button("Use color") {
              var next = document.drawing
              next.colors[ink] = value
              update(next)
              pending = nil
            }.disabled(value == document.drawing.colors[ink])
            Button("Reset") { pending = nil }.disabled(pending == nil)
          }.buttonStyle(.bordered)
        }
      } else {
        Text("Ink 0 erases pixels.").font(.caption)
      }
    }
    .onAppear { name = document.drawing.name }
    .onChange(of:document.drawing.name) { _, value in
      if name.trimmingCharacters(in:.whitespacesAndNewlines) != value { name = value }
    }
    .onChange(of:ink) { _, _ in pending = nil }
    .onChange(of:document.drawing.colors) { _, _ in pending = nil }
  }

  private func inkColor(_ rgb: Int) -> Color {
    Color(red:Double(rgb >> 16)/255,green:Double(rgb >> 8 & 255)/255,blue:Double(rgb & 255)/255)
  }
}

extension StudioDrawing {
  /// Enumerate once. Home needs only the latest few thumbnails.
  static func files() throws -> [URL] {
    guard FileManager.default.fileExists(atPath:folder.path) else { return [] }
    let files = try FileManager.default.contentsOfDirectory(at:folder,includingPropertiesForKeys:[.contentModificationDateKey])
    return files.filter { $0.pathExtension == "json" }.sorted {
      let a = try? $0.resourceValues(forKeys:[.contentModificationDateKey]).contentModificationDate
      let b = try? $1.resourceValues(forKeys:[.contentModificationDateKey]).contentModificationDate
      return (a ?? .distantPast) > (b ?? .distantPast)
    }
  }

  var thumbnail: CGImage? {
    StudioPixelBoard.image(pixels,map:StudioPixelMap(width:128,height:pixels.count/128),
                           palettes:[colors.map(StudioPose.rgba)])
  }
}

struct StudioGallery: View {
  enum Start { case browse, drawing(UUID), create, sketch(Data), importPNG }
  var start: Start = .browse
  @State private var opened = false
  @State private var drawings = [StudioDrawing]()
  @State private var selected: UUID?
  @State private var importing = false
  @State private var message = ""

  private func reload() {
    do {
      let files = try StudioDrawing.files()
      drawings = files.compactMap { try? StudioDrawing.load($0) }
      message = files.count == drawings.count ? "" : "Some files could not be read. They have been kept."
    } catch { message = "Couldn’t read the drawings folder." }
  }

  private func blank(sketch: Data? = nil) {
    var n = drawings.count+1
    while drawings.contains(where:{ $0.name == "Drawing \(n)" }) { n += 1 }
    var value = StudioDrawing(name:"Drawing \(n)")
    if let sketch { value.pixels = sketch }
    create(value)
    if selected == value.id, let sketch, UserDefaults.standard.data(forKey:HomeDrawing.storage) == sketch {
      UserDefaults.standard.removeObject(forKey:HomeDrawing.storage)
    }
  }

  private func create(_ drawing: StudioDrawing) {
    do {
      let document = try StudioDrawing.Document(drawing,create:true)
      drawings.insert(document.drawing,at:0)
      selected = drawing.id
    } catch { message = "Unable to create the drawing. Check available space." }
  }

  private func loadPNG(_ file: URL) {
    let granted = file.startAccessingSecurityScopedResource()
    defer { if granted { file.stopAccessingSecurityScopedResource() } }
    do {
      let handle = try FileHandle(forReadingFrom:file)
      defer { try? handle.close() }
      let data = try handle.read(upToCount:512*1024+1) ?? Data()
      create(try StudioPNG.read(data,name:file.deletingPathExtension().lastPathComponent))
    } catch { message = error.localizedDescription }
  }

  var body: some View {
    List {
      Section {
        Button("New sprite sheet",systemImage:"plus.square",action:{ blank() }).frame(minHeight:44)
        Button("Import indexed PNG",systemImage:"square.and.arrow.down") { importing = true }.frame(minHeight:44)
      } footer: {
        Text("Draw with 16 inks on 128 × 32 pages. Import up to three stacked pages. Ink 0 is transparent.")
      }
      if !message.isEmpty { Text(message).foregroundStyle(.secondary) }
      ForEach(drawings) { drawing in
        Button { selected = drawing.id } label: {
          VStack(alignment:.leading,spacing:8) {
            Text(drawing.name).font(.headline)
            if let image = drawing.thumbnail {
              Image(decorative:image,scale:1).resizable().interpolation(.none).scaledToFit()
                .frame(maxHeight:120).background(.quaternary)
            }
          }
        }.buttonStyle(.plain)
      }
    }
    .navigationTitle("My drawings").navigationBarTitleDisplayMode(.inline)
    .fileImporter(isPresented:$importing,allowedContentTypes:[.png]) { result in
      if case let .success(url) = result { loadPNG(url) }
      else if case let .failure(error) = result { message = error.localizedDescription }
    }
    .navigationDestination(item:$selected) { id in
      if let item = drawings.first(where:{ $0.id == id }) {
        StudioLocalSheet(item:item).id(id)
      }
    }
    .onAppear {
      reload()
      guard !opened else { return }
      opened = true
      switch start {
      case .browse: break
      case .create: blank()
      case .sketch(let data): blank(sketch:data)
      case .importPNG: importing = true
      case .drawing(let id):
        if drawings.contains(where:{ $0.id == id }) { selected = id }
        else { message = "Drawing unavailable. Choose another file." }
      }
    }
    .onChange(of:selected) { _, value in if value == nil { reload() } }
  }
}

private struct StudioLocalSheet: View {
  let item: StudioDrawing
  @State private var model: TabletPainting?
  @State private var document: StudioDrawing.Document?
  @State private var failed = false

  var body: some View {
    Group {
      if let source = Binding($model), let document {
        TabletSheetStudio(model:source,document:document)
      } else if failed {
        ContentUnavailableView("Unable to open drawing",systemImage:"exclamationmark.triangle")
      } else { ProgressView() }
    }.task {
      guard model == nil else { return }
      do {
        let fresh = try StudioDrawing.Document(item)
        let drawing = fresh.drawing
        let token = TabletWorldPage.digest(Data(drawing.id.uuidString.utf8))
        model = try TabletPainting(spriteArt:drawing.pixels,digest:token,version:token,
                                   colors:drawing.colors,folder:StudioDrawing.folder)
        document = fresh
      } catch { failed = true }
    }
  }
}
#endif
