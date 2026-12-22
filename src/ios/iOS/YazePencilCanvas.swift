import SwiftUI
import UIKit
import ImageIO
import UniformTypeIdentifiers

struct YazePencilMap: Codable {
  let target: String
  let revision: String
  let map: Int
  let brush: Int
  let tiles: [Int]
  let png: Data
  var viewport: YazePencilViewport? = nil
  var ink: Data? = nil
  var atlas: Data? = nil
  var atlasKey: String? = nil
  var tileCount: Int? = nil

  var isValid: Bool {
    !target.isEmpty && !revision.isEmpty && (0...255).contains(map) &&
      (0...65535).contains(brush) && tiles.count == 1024 &&
      tiles.allSatisfy { (0...65535).contains($0) } &&
      png.starts(with: [137, 80, 78, 71, 13, 10, 26, 10])
  }
}

struct YazePencilChange: Codable {
  struct Cell: Codable {
    let x, y, before, after: Int
    var index: Int { y * 32 + x }
    var reverse: Cell { Cell(x: x, y: y, before: after, after: before) }
  }
  let target, revision: String
  let cells: [Cell]

  static func connected(_ tiles: [Int], at start: Int) -> Set<Int> {
    guard tiles.count == 1024, tiles.indices.contains(start) else { return [] }
    var found: Set<Int> = [start]
    var pending = [start]
    while let i = pending.popLast() {
      for next in [i-1,i+1,i-32,i+32] where tiles.indices.contains(next) {
        guard abs(next%32 - i%32) <= 1, tiles[next] == tiles[start] else { continue }
        if found.insert(next).inserted { pending.append(next) }
      }
    }
    return found
  }

  func applying(to source: YazePencilMap) -> [Int]? {
    guard target == source.target, revision == source.revision,
          (1...1024).contains(cells.count), source.tiles.count == 1024 else { return nil }
    var result = source.tiles
    var seen = Set<Int>()
    for cell in cells {
      guard (0..<32).contains(cell.x), (0..<32).contains(cell.y),
            (0...65535).contains(cell.after), cell.before != cell.after,
            seen.insert(cell.index).inserted, result[cell.index] == cell.before else { return nil }
      result[cell.index] = cell.after
    }
    return result
  }
}

enum YazePencilError: Error {
  case unpaired, stale, unavailable, invalid, desktopUnavailable
}

// MARK: - Pencil remote

private struct PencilFrame {
  let map: YazePencilMap
  let image: UIImage
  let atlas: CGImage?
  var allTiles: [Int] {
    if let atlas, let count = map.tileCount, count > 0 {
      return Array(0..<min(count,atlas.height/16*8))
    }
    return Array(Set(map.tiles + [map.brush])).sorted()
  }

  init(_ map: YazePencilMap) throws {
    guard let source = CGImageSourceCreateWithData(map.png as CFData, nil),
          CGImageSourceGetCount(source) == 1,
          let metadata = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
          metadata[kCGImagePropertyPixelWidth] as? Int == 512,
          metadata[kCGImagePropertyPixelHeight] as? Int == 512,
          let pixels = CGImageSourceCreateImageAtIndex(source, 0, nil) else {
      throw YazePencilError.invalid
    }
    if let data = map.atlas, let art = UIImage(data:data)?.cgImage, art.width==128 && art.height<=8192 {
      atlas=art
    } else {atlas=nil}
    self.map = map
    self.image = UIImage(cgImage: pixels)
  }

  func tile(_ id: Int) -> UIImage? {
    if let atlas,id >= 0,id < atlas.height/16*8,let pixels = atlas.cropping(to:CGRect(x:id%8*16,y:id/8*16,width:16,height:16)){
      return UIImage(cgImage:pixels)
    }
    if id == map.brush, let ink = map.ink { return UIImage(data:ink) }
    guard let index = map.tiles.firstIndex(of: id),
          let pixels = image.cgImage?.cropping(to: CGRect(
            x: (index % 32) * 16, y: (index / 32) * 16, width: 16, height: 16))
    else { return nil }
    return UIImage(cgImage: pixels)
  }
}

private enum TipMode: String, CaseIterable {
  case pan = "Pan", brush = "Brush", sample = "Sample", select = "Select"
}

struct PencilStamp: Codable {
  var valid: Bool {
    (1...32).contains(width) && (1...32).contains(height) && tiles.count == width*height &&
      tiles.allSatisfy { (0..<4096).contains($0) }
  }
  let width, height: Int
  let tiles: [Int]
  init(_ a: Int, _ b: Int, tiles source: [Int]) {
    let left = min(a % 32, b % 32), top = min(a / 32, b / 32)
    width = abs(a % 32 - b % 32) + 1
    height = abs(a / 32 - b / 32) + 1
    var ids = [Int]()
    for y in top..<(top + height) {
      for x in left..<(left + width) { ids.append(source[y * 32 + x]) }
    }
    tiles = ids
  }
  func placement(_ anchor: Int) -> [Int: Int]? {
    guard (0..<1024).contains(anchor), anchor % 32 + width <= 32,
          anchor / 32 + height <= 32 else { return nil }
    var cells = [Int: Int]()
    for (n, id) in tiles.enumerated() {
      cells[anchor + n % width + n / width * 32] = id
    }
    return cells
  }
}

private struct SavedTerrainStamp: Codable, Identifiable {
  let id: UUID
  let name, art: String
  let page: Int
  let block: PencilStamp

  static func location(_ map: YazePencilMap) throws -> URL {
    try TabletWorldPage.source(map.map).file(map.map).deletingLastPathComponent()
      .appendingPathComponent("Terrain/stamps.json")
  }

  static func load(_ map: YazePencilMap) throws -> [Self] {
    let file = try location(map)
    guard FileManager.default.fileExists(atPath:file.path) else { return [] }
    let saved = try JSONDecoder().decode([Self].self,from:Data(contentsOf:file))
    guard saved.allSatisfy({ $0.block.valid && (0..<192).contains($0.page) })
    else { throw YazePencilError.invalid }
    return saved
  }

  static func write(_ stamps: [Self], map: YazePencilMap) throws {
    let file = try location(map)
    try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
    try JSONEncoder().encode(stamps).write(to:file,options:.atomic)
  }
}

private struct TabletMetadataCopy {
  let page: Int
  let values: [String:NSNumber]
}

private struct SpriteSelection: Identifiable {
  let id = UUID()
  let draft: TabletReviewDraft
}

private struct TabletSpritePanel: View {
  let area: WorldArea
  let source: TabletReviewDraft
  let saved: () -> Void
  @Environment(\.dismiss) private var dismiss
  @State private var x = 0
  @State private var y = 0
  @State private var code = ""
  @State private var phase = 0
  @State private var removing = false
  @State private var query = ""
  @State private var choosingSprite = false
  @State private var initialized = false
  private func spriteLabel(_ id: Int) -> String {
    guard let names = area.spriteNames, names.indices.contains(id), !names[id].isEmpty
    else { return String(format:"$%02X",id) }
    return String(format:"$%02X · %@",id,names[id])
  }

  private var catalog: some View {
    List {
      ForEach((0..<256).filter { query.isEmpty || spriteLabel($0).localizedCaseInsensitiveContains(query) },id:\.self) { id in
        Button {
          code = String(format:"%02X",id)
          choosingSprite = false
        } label: {
          HStack {
            Text(spriteLabel(id))
            Spacer()
            if value == id { Image(systemName:"checkmark") }
          }
        }
      }
    }
    .navigationTitle("Choose sprite")
    .searchable(text:$query,prompt:"Name or $ID")
  }
  @State private var failure = false
  @State private var images: [Int:UIImage] = [:]

  private var pages: [Int] { area.members(source.page) }
  private var width: Int { pages.contains(source.page+1) ? 64 : 32 }
  private var height: Int { pages.contains(source.page+8) ? 64 : 32 }
  private var value: Int? {
    guard let n = Int(code,radix:16), (0..<256).contains(n) else { return nil }
    return n
  }
  private var proposed: [String:Int] {
    removing ? [:] : ["code":value ?? -1,"x":x,"y":y]
  }

  private func queue() {
    guard let id = source.spriteID, let index = source.index, source.version == area.version,
          removing || value != nil, proposed != source.expected else { return }
    let draft = TabletReviewDraft(page:source.page,version:source.version,expected:source.expected,
                                  proposed:proposed,phase:phase,index:index,spriteID:id)
    do {
      try draft.save()
      saved()
      dismiss()
    } catch { failure = true }
  }

  private var preview: some View {
    GeometryReader { proxy in
      let step = min(proxy.size.width / CGFloat(width),proxy.size.height / CGFloat(height))
      Canvas { context, _ in
        for page in pages {
          let box = CGRect(x:CGFloat(page%8-source.page%8)*32*step,
                           y:CGFloat(page/8-source.page/8)*32*step,width:32*step,height:32*step)
          if let image = images[page] {
            context.draw(Image(uiImage:image).interpolation(.none),in:box)
          }
          context.stroke(Path(box),with:.color(.white.opacity(0.5)))
        }
        for pin in area.pins where pin.kind == "Sprite" && pin.phase == phase {
          let record = area.record(pin)
          let px = (CGFloat(record["x"] ?? 0)+0.5)*step
          let py = (CGFloat(record["y"] ?? 0)+0.5)*step
          let original = pin.index == source.index
          let r = CGRect(x:px-5,y:py-5,width:10,height:10)
          context.fill(Path(ellipseIn:r),with:.color(original ? .orange : .indigo))
          context.stroke(Path(ellipseIn:r),with:.color(.white),lineWidth:1)
        }
        if !removing {
          let cursor = CGRect(x:CGFloat(x)*step,y:CGFloat(y)*step,width:step,height:step)
          context.stroke(Path(cursor),with:.color(.black),lineWidth:5)
          context.stroke(Path(cursor),with:.color(.mint),lineWidth:3)
        }
      }
      .contentShape(Rectangle())
      .gesture(DragGesture(minimumDistance:0).onChanged { gesture in
        guard !removing, step > 0 else { return }
        x = min(width-1,max(0,Int(gesture.location.x/step)))
        y = min(height-1,max(0,Int(gesture.location.y/step)))
      })
    }
    .aspectRatio(CGFloat(width)/CGFloat(height),contentMode:.fit)
    .frame(maxHeight:360)
  }

  var body: some View {
    NavigationStack {
      Form {
        Section {
          preview
          if let point = area.location(parent:source.page,x:x,y:y) {
            Text(String(format:"Page $%02X · Tile %d, %d",point.page,point.x,point.y))
              .font(.caption.monospacedDigit())
          }
        } footer: {
          Text("Tap or drag to position the mint square. Orange marks the original tile. Other sprites in this phase are indigo.")
        }
        Section {
          if source.expected.isEmpty {
            Picker("Phase",selection:$phase) {
              ForEach(0..<3,id:\.self) { Text("Phase \($0)").tag($0) }
            }
          } else {
            LabeledContent("Original",value:String(format:"$%02X · Phase %d · Row %d",source.expected["code"] ?? 0,phase,source.index ?? 0))
            Toggle("Propose removal",isOn:$removing).tint(.red)
          }
          if !removing {
            Button { choosingSprite = true } label: {
              Label(value.map(spriteLabel) ?? "Choose sprite",systemImage:"list.bullet")
            }
            HStack {
              Text("Sprite ID")
              Spacer()
              Text("$")
              TextField("Hex",text:$code).autocorrectionDisabled()
                .textInputAutocapitalization(.characters).font(.body.monospaced())
                .frame(width:60).textFieldStyle(.roundedBorder)
                .foregroundStyle(value == nil ? Color.red : .primary)
            }
            Stepper("Area column  \(x)",value:$x,in:0...(width-1))
            Stepper("Area row  \(y)",value:$y,in:0...(height-1))
          }
          if failure { Text("Couldn’t save this draft. Existing edits were kept.").foregroundStyle(.red) }
        } footer: { Text("Each proposal is checked against the saved Mac area. Drafts stay on iPad until sync is enabled.") }
      }
      .navigationDestination(isPresented:$choosingSprite) { catalog }
      .navigationTitle(source.expected.isEmpty ? "Add sprite" : "Edit sprite")
      .toolbar {
        ToolbarItem(placement:.cancellationAction) { Button("Cancel") { dismiss() } }
        ToolbarItem(placement:.confirmationAction) {
          Button("Queue draft",action:queue)
            .disabled((!removing && value == nil) || proposed == source.expected || source.version != area.version)
        }
      }
      .task(id:source.spriteID) {
        guard !initialized else { return }
        initialized = true
        phase = source.phase ?? 0
        removing = source.proposed.isEmpty
        let record = removing ? source.expected : source.proposed
        code = String(format:"%02X",record["code"] ?? 0)
        x = record["x"] ?? 0
        y = record["y"] ?? 0
        for page in pages { images[page] = TabletWorldPage.preview(page) }
      }
    }
  }
}

private struct TabletPropertiesPanel: View {
  @Binding var clipboard: TabletMetadataCopy?
  let page: Int
  let area: WorldArea?
  let queued: () -> Void
  @Environment(\.dismiss) private var dismiss
  @State private var draft: TabletReviewDraft?
  @State private var fields: [String:String] = [:]
  @State private var error = false
  @State private var resetting = false
  private var rows: [TabletProperty] { area?.properties?[String(page)] ?? [] }
  private var editable: [TabletProperty] { rows.filter { $0.maximum != nil } }

  private func number(_ row: TabletProperty) -> Int? {
    guard let text = fields[row.key], let max = row.maximum,
          let n = Int(text.trimmingCharacters(in:.whitespaces),radix:16), (0...max).contains(n)
    else { return nil }
    return n
  }

  private func reset(_ values: [String:Int]) {
    for row in editable {
      fields[row.key] = String(format:"%02X",values[row.key] ?? row.value ?? 0)
    }
  }

  private var changes: [TabletProperty] { editable.filter { number($0) != $0.value } }

  private func paste(_ source: TabletMetadataCopy, palettes: Bool) {
    let changes = YazeIOSBridge.tabletMetadata(source.values,source:source.page,target:page,palettes:palettes)
    for row in editable {
      if let n = changes[row.key] { fields[row.key] = String(format:"%02X",n.intValue) }
    }
  }

  @ViewBuilder private var clipboardActions: some View {
    Button("Copy appearance") {
      var values = [String:NSNumber]()
      for row in editable {
        if let n = number(row) { values[row.key] = NSNumber(value:n) }
      }
      clipboard = TabletMetadataCopy(page:page,values:values)
    }.disabled(editable.contains { number($0) == nil })
    if let clipboard {
      Button(String(format:"Paste graphics from $%02X",clipboard.page)) { paste(clipboard,palettes:false) }
      Button(String(format:"Paste palettes from $%02X",clipboard.page)) { paste(clipboard,palettes:true) }
    }
  }

  private func queue() {
    guard let area, !changes.isEmpty else { return }
    var expected = [String:Int](), proposed = [String:Int]()
    for row in changes {
      guard let n = number(row), let base = row.value else { return }
      expected[row.key] = base
      proposed[row.key] = n
    }
    do {
      try TabletReviewDraft(page:page,version:area.version,expected:expected,proposed:proposed).save()
      queued()
      dismiss()
    } catch { self.error = true }
  }

  @ViewBuilder private func control(_ row: TabletProperty) -> some View {
    let current = number(row)
    HStack {
      VStack(alignment:.leading) {
        Text(row.label)
        Text(String(format:"Saved $%02X",row.value ?? 0)).font(.caption).foregroundStyle(.secondary)
      }
      Spacer()
      if row.key == "area_specific_bg_color", let n = current {
        Color(red:Double(n&31)/31,green:Double((n>>5)&31)/31,blue:Double((n>>10)&31)/31)
          .frame(width:26,height:26).clipShape(RoundedRectangle(cornerRadius:5))
      }
      Text("$")
      TextField("Hex",text:Binding(get:{ fields[row.key] ?? "" },set:{ fields[row.key] = $0 }))
        .textInputAutocapitalization(.characters).autocorrectionDisabled()
        .font(.body.monospaced()).frame(width:62).textFieldStyle(.roundedBorder)
        .foregroundStyle(current == nil ? Color.red : Color.primary)
        .accessibilityLabel(row.label)
      Stepper(row.label,value:Binding(get:{ current ?? row.value ?? 0 },
        set:{ fields[row.key] = String(format:"%02X",$0) }),in:0...(row.maximum ?? 0)).labelsHidden()
    }
  }

  var body: some View {
    NavigationStack {
      Form {
        if error { Text("Couldn’t read or save this draft. Existing data was kept.").foregroundStyle(.red) }
        if let area, !rows.isEmpty {
          Section {
            LabeledContent("Area",value:String(format:"%@ · $%02X",area.shape(page),area.parents[page]))
            if let target = rows.first(where: { $0.key == "owner" })?.detail {
              LabeledContent("Edit target",value:target)
            }
            if let draft {
              if draft.version != area.version || draft.outcome == "stale" {
                Text("Mac save changed. Compare the draft with the saved values before queuing it again.")
              } else if draft.outcome == "review" {
                Text(String(format:"Checked by Yaze · awaiting Mac review for $%02X",draft.owner ?? page))
              } else if draft.outcome == "rejected" {
                Text(draft.reason ?? "Yaze rejected this combination. Revise the values and queue again.").foregroundStyle(.orange)
              } else { Text("Saved on iPad · waiting to sync") }
            }
          } footer: {
            Text("Hex values. Yaze checks the owning map on the Mac. Shared settings may affect siblings. The canvas shows saved artwork until changes are applied on Mac.")
          }
          Section("Appearance") {
            ForEach(editable) { row in control(row) }
          }
          Section("References · read only") {
            ForEach(rows.filter { $0.detail != nil && $0.key != "owner" }) { row in
              LabeledContent(row.label,value:row.detail ?? "").font(.callout.monospacedDigit())
            }
          }
          Section {
            clipboardActions
            Button("Restore saved values") { reset([:]) }
            if draft != nil {
              Button("Remove iPad draft",role:.destructive) { resetting = true }
                .confirmationDialog("Remove this local draft? Previously sent Mac reviews remain.",isPresented:$resetting) {
                  Button("Remove iPad draft",role:.destructive) {
                    do {
                      try FileManager.default.removeItem(at:TabletReviewDraft.url(page))
                      draft = nil
                      reset([:])
                    } catch { self.error = true }
                  }
                }
            }
          }.disabled(error)
        } else {
          Text("Refresh the saved area with the updated Mac helper to cache map properties for offline editing.")
        }
      }
      .navigationTitle(String(format:"Map properties · $%02X",page))
      .toolbar {
        ToolbarItem(placement:.cancellationAction) { Button("Close") { dismiss() } }
        ToolbarItem(placement:.confirmationAction) {
          Button("Queue draft",action:queue)
            .disabled(error || changes.isEmpty || editable.contains { number($0) == nil })
        }
      }
      .onAppear {
        do { draft = try TabletReviewDraft.load(page); reset(draft?.proposed ?? [:]) }
        catch { self.error = true }
      }
    }
  }
}

private struct TerrainLibrary: View {
  let frame: PencilFrame
  let selection: PencilStamp?
  let choose: (PencilStamp) -> Void
  @Environment(\.dismiss) private var dismiss
  @State private var title = ""
  @State private var entries: [SavedTerrainStamp] = []
  @State private var art = ""
  @State private var failure = false

  private func save(_ next: [SavedTerrainStamp]) {
    do {
      try SavedTerrainStamp.write(next,map:frame.map)
      entries = next
      title = ""
    } catch { failure = true }
  }

  private func preview(_ stamp: PencilStamp) -> some View {
    Canvas { context, size in
      let side = min(size.width / CGFloat(stamp.width),size.height / CGFloat(stamp.height))
      for (i, tile) in stamp.tiles.enumerated() {
        if let image = frame.tile(tile) {
          let box = CGRect(x:CGFloat(i%stamp.width)*side,y:CGFloat(i/stamp.width)*side,
                           width:side,height:side)
          context.draw(Image(uiImage:image).interpolation(.none),in:box)
        }
      }
    }.frame(width:72,height:72)
  }

  var body: some View {
    NavigationStack {
      List {
        if failure {
          Text("Couldn’t open or save this collection. Existing stamps were kept.")
        } else if let selection {
          Section("Save selection") {
            HStack {
              preview(selection)
              TextField("Stamp name",text:$title)
              Button("Save") {
                let entry = SavedTerrainStamp(id:UUID(),name:title.trimmingCharacters(in:.whitespacesAndNewlines),
                                               art:art,page:frame.map.map,block:selection)
                save([entry] + entries)
              }.disabled(art.isEmpty || title.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
            }
          }
        }
        Section {
          ForEach(entries) { entry in
            Button {
              choose(entry.block)
              dismiss()
            } label: {
              HStack {
                if entry.art == art { preview(entry.block) }
                VStack(alignment:.leading) {
                  Text(entry.name)
                  Text(String(format:"%d × %d · Page $%02X",entry.block.width,entry.block.height,entry.page))
                  if entry.art != art { Text("Different Tile16 artwork").font(.caption) }
                }
              }
            }.disabled(entry.art != art || failure)
          }.onDelete { indices in
            var next = entries
            next.remove(atOffsets:indices)
            if !failure { save(next) }
          }
        } header: { Text("On this iPad") }
          footer: { Text("Use Select to copy a rectangle. Reuse it on pages with matching Tile16 artwork. Choose Brush to paint.") }
      }
      .navigationTitle("Terrain stamps")
      .toolbar { Button("Done") { dismiss() } }
      .onAppear {
        guard let data = frame.map.atlas else { failure = true; return }
        art = TabletWorldPage.digest(data)
        do { entries = try SavedTerrainStamp.load(frame.map) } catch { failure = true }
      }
    }
  }
}

private enum PencilNavigation: Equatable {
  case desktop(YazePencilViewport)
  case fit, closer, farther, reveal(Int)
}

private struct PencilSurface: UIViewRepresentable {
  let frame: PencilFrame
  let world: Bool
  let live: Bool
  let offline: Bool
  let region: WorldArea?
  let pins: [WorldPin]
  let proposals: [WorldPin]
  let inspect: ([WorldPin]) -> Void
  let neighborRevision: Int
  let canNavigate: Bool
  let moving: (Bool) -> Void
  let moved: (CGPoint, CGFloat) -> Void
  let switchMap: (Int) -> Void
  let pendingMap: Int?
  let brush: Int
  let pending: YazePencilChange?
  let mode: TipMode
  let stamp: PencilStamp?
  let selected: (Int, Int) -> Void
  var sampling: Bool { mode == .sample }
  let cursor: Int?
  let enabled: Bool
  let navigation: PencilNavigation
  let serial: Int
  let sampled: (Int) -> Void
  let stroke: (Set<Int>) -> Void
  let drawing: (Bool) -> Void

  var extraImages: [UIImage] = []
  var extraLabels: [String] = []
  var spriteThumbs: [Int: UIImage] = [:]

  func makeUIView(context: Context) -> PencilGrid { PencilGrid(frame: .zero) }
  func updateUIView(_ uiView: PencilGrid, context: Context) { uiView.configure(self) }
  static func dismantleUIView(_ uiView: PencilGrid, coordinator: ()) {
    uiView.endMovement()
    uiView.stop()
  }
}

/// Only an actual Pencil touch starts a stroke. Direct touch recognizers
/// always move the viewport. Pencil Pan uses the same gesture recognizer.
private final class PencilGrid: UIView, UIGestureRecognizerDelegate {
  private var surface: PencilSurface?
  private var ink: UIImage?
  private var hoverCell: Int?
  private var anchor: Int?
  private var lastViewSent = 0.0
  private weak var panGesture: UIPanGestureRecognizer?
  @objc private func hover(_ gesture: UIHoverGestureRecognizer) {
    let next = gesture.state == .changed || gesture.state == .began
      ? cell(gesture.location(in: self)) : nil
    if next != hoverCell { hoverCell = next; setNeedsDisplay() }
  }
  private let neighbors = NSCache<NSNumber,UIImage>()
  private var world: Bool { surface?.world == true }
  private var map: Int { surface?.frame.map.map ?? 0 }
  private var extraCount: Int { surface?.extraImages.count ?? 0 }
  private func row(_ id:Int) -> CGFloat { CGFloat(extraCount > 0 ? id/4 : id%64/8) }
  private func col(_ id:Int) -> CGFloat {
    if extraCount > 0 { return CGFloat(id%4) }
    return CGFloat(id%8) + (id >= 128 ? 8.0625 : 0)
  }
  private var visibleMaps: [Int] {
    if extraCount > 0 { return Array(0..<extraCount) }
    return map/64 == 1 ? Array(64..<128) : Array(0..<64) + Array(128..<192)
  }
  private var gestures = Set<ObjectIdentifier>()
  private var delayedView: YazePencilViewport?

  private func worldCenter() -> CGPoint {
    let x = (col(map) + 0.5 - offset.x / side) * 512
    let y = (CGFloat(map % 64 / 8) + 0.5 - offset.y / side) * 512
    let right: CGFloat = map / 64 == 1 ? 4096 : 8224
    return CGPoint(x: min(right, max(0, x)), y: min(4096, max(0, y)))
  }

  private func sendView(final: Bool = true) {
    guard let surface, surface.live, surface.canNavigate, (!final || gestures.isEmpty),
          side > 0, bounds.width > 0, pencil == nil else { return }
    let now = CACurrentMediaTime()
    guard final || now - lastViewSent >= 0.085 else { return }
    lastViewSent = now
    surface.moved(worldCenter(), bounds.width * 512 / side)
  }

  private func beginMovement(_ recognizer: UIGestureRecognizer) -> Bool {
    guard surface?.live == true else { return true }
    let key = ObjectIdentifier(recognizer)
    if recognizer.state == .began, surface?.canNavigate == true, pencil == nil {
      if gestures.isEmpty { surface?.moving(true) }
      gestures.insert(key)
    }
    return gestures.contains(key)
  }

  private func finishMovement(_ recognizer: UIGestureRecognizer) {
    guard [.ended, .failed, .cancelled].contains(recognizer.state),
          gestures.remove(ObjectIdentifier(recognizer)) != nil, gestures.isEmpty else { return }
    surface?.moving(false)
    if recognizer.state == .ended { sendView() }
    else if let previous = surface?.frame.map.viewport {
      applyDesktop(previous)
      constrain()
    }
  }

  func endMovement() {
    guard !gestures.isEmpty else { return }
    gestures.removeAll()
    let callback = surface?.moving
    DispatchQueue.main.async { callback?(false) }
  }

  private func applyDesktop(_ view: YazePencilViewport) {
    guard bounds.width > 0, bounds.height > 0 else { delayedView = view; return }
    delayedView = nil
    // Keeping width invariant prevents zoom drift across different aspect ratios.
    let pixelsPerUnit = surface?.live == true ? bounds.width / view.width :
      min(bounds.width / view.width, bounds.height / view.height)
    zoom = pixelsPerUnit * 512 / min(bounds.width, bounds.height)
    offset = CGPoint(x:(col(map)+0.5-view.x/512)*side,
                     y:(CGFloat(map%64/8)+0.5-view.y/512)*side)
  }
  private func position(_ id: Int) -> CGRect {
    CGRect(x: origin.x + (col(id) - col(map))*side,
           y: origin.y + (row(id) - row(map))*side,
           width: side, height: side)
  }

  private func marker(_ pin: WorldPin) -> CGPoint {
    let r = position(pin.page)
    return CGPoint(x:r.minX + (CGFloat(pin.x)+8)*side/512,
                   y:r.minY + (CGFloat(pin.y)+8)*side/512)
  }

  private func fitArea() {
    if extraCount > 0, min(bounds.width,bounds.height) > 0 {
      let rows = CGFloat((extraCount+3)/4)
      zoom = 0.96 * min(bounds.width/4,bounds.height/rows) / min(bounds.width,bounds.height)
      offset = CGPoint(x:(col(map)-1.5)*side,y:(row(map)-(rows-1)/2)*side)
      return
    }
    guard let pages = surface?.region?.members(map), let first = pages.first,
          let last = pages.last, min(bounds.width,bounds.height) > 0 else {
      zoom = world ? 0.52 : 1
      offset = .zero
      return
    }
    let width = CGFloat(last%8 - first%8 + 1)
    let height = CGFloat(last/8 - first/8 + 1)
    zoom = 0.94 * min(bounds.width/width,bounds.height/height) / min(bounds.width,bounds.height)
    offset = CGPoint(x:(CGFloat(map%8-first%8) - (width-1)/2)*side,
                     y:(CGFloat(map/8-first/8) - (height-1)/2)*side)
  }

  @objc private func selectArea(_ gesture: UITapGestureRecognizer) {
    guard world, pencil == nil, side > 0, gestures.isEmpty, surface?.canNavigate == true else { return }
    let location = gesture.location(in:self)

    if let surface, surface.mode == .pan, side >= 180 {
      let matches = (surface.pins + surface.proposals).filter {
        let center = marker($0)
        return hypot(center.x-location.x,center.y-location.y) <= 20
      }
      if !matches.isEmpty { surface.inspect(matches); return }
    }
    for id in visibleMaps where id != map && position(id).contains(location) {
      surface?.switchMap(id)
      return
    }
  }

  private var priorSize = CGSize.zero
  private var zoom: CGFloat = 1
  private var offset = CGPoint.zero
  private var pencil: UITouch?
  private var marks = Set<Int>()
  private var last: Int?
  private var side: CGFloat { min(bounds.width, bounds.height) * zoom }
  private var origin: CGPoint {
    CGPoint(x: bounds.midX - side / 2 + offset.x, y: bounds.midY - side / 2 + offset.y)
  }

  override init(frame: CGRect) {
    super.init(frame: frame)
    backgroundColor = .secondarySystemBackground
    isMultipleTouchEnabled = true
    clipsToBounds = true
    neighbors.countLimit = 136
    let tap = UITapGestureRecognizer(target: self, action: #selector(selectArea(_:)))
    tap.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
    addGestureRecognizer(tap)
    let pan = UIPanGestureRecognizer(target: self, action: #selector(moveMap(_:)))
    let pinch = UIPinchGestureRecognizer(target: self, action: #selector(zoomMap(_:)))
    panGesture = pan
    addGestureRecognizer(UIHoverGestureRecognizer(target:self, action:#selector(hover(_:))))
    tap.require(toFail: pan)
    tap.require(toFail: pinch)
    for recognizer in [pan as UIGestureRecognizer, pinch] {
      recognizer.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
      recognizer.delegate = self
      recognizer.cancelsTouchesInView = false
      addGestureRecognizer(recognizer)
    }
  }

  required init?(coder: NSCoder) { fatalError("Use init(frame:)") }

  func configure(_ next: PencilSurface) {
    let prior = surface
    if next.mode != prior?.mode {
      stop()
      var types = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
      if next.mode == .pan { types.append(NSNumber(value: UITouch.TouchType.pencil.rawValue)) }
      panGesture?.allowedTouchTypes = types
    }
    let changed = prior?.frame.map.target != next.frame.map.target ||
      prior?.frame.map.map != next.frame.map.map
    if changed || prior?.frame.map.revision != next.frame.map.revision ||
         prior?.brush != next.brush || prior?.sampling != next.sampling ||
         !next.enabled || prior?.serial != next.serial { stop() }
    if changed && next.world, let previous = prior?.frame.map.map,
       (previous/64 == 1) == (next.frame.map.map/64 == 1) {
      let rect = position(next.frame.map.map)
      offset = CGPoint(x:rect.midX-bounds.midX, y:rect.midY-bounds.midY)
    } else if changed { zoom = next.world ? 0.52 : 1; offset = .zero }
    if prior?.neighborRevision != next.neighborRevision { neighbors.removeAllObjects() }
    surface = next
    ink = next.frame.tile(next.brush)
    if prior?.serial != next.serial {
      var publish = prior != nil && next.live
      switch next.navigation {
      case .desktop(let view): publish = false; applyDesktop(view)
      case .fit: fitArea()
      case .closer: scale(by: 1.5, around: CGPoint(x: bounds.midX, y: bounds.midY))
      case .farther: scale(by: 1 / 1.5, around: CGPoint(x: bounds.midX, y: bounds.midY))
      case .reveal(let index):
        offset = CGPoint(x: (15.5 - CGFloat(index % 32)) * side / 32,
                         y: (15.5 - CGFloat(index / 32)) * side / 32)
      }
      if publish {
        let serial = next.serial
        DispatchQueue.main.async { [weak self] in
          guard let self, self.surface?.serial == serial, self.window != nil else { return }
          self.sendView()
        }
      }
    }
    constrain()
  }

  override func layoutSubviews() {
    super.layoutSubviews()
    if priorSize != bounds.size {
      stop()
      endMovement()
      priorSize = bounds.size
      if extraCount > 0 { fitArea() }
      else if let view = delayedView { applyDesktop(view) }
      else if surface?.live == true, let view = surface?.frame.map.viewport {
        applyDesktop(view)
      }
      constrain()
    }
  }

  private func constrain() {
    if world && side > 0 {
      if surface?.live == true {
        let center = worldCenter()
        offset.x = (col(map) + 0.5 - center.x / 512) * side
        offset.y = (CGFloat(map % 64 / 8) + 0.5 - center.y / 512) * side
        setNeedsDisplay()
        return
      }
      let cols: CGFloat = extraCount > 0 ? 4 : (map/64 == 1 ? 8 : 16.0625)
      let rows: CGFloat = extraCount > 0 ? CGFloat((extraCount+3)/4) : 8
      let column = col(map), row = self.row(map)
      let padX = max(0,(cols*side - bounds.width)/2) + min(bounds.width/4,side)
      let padY = max(0,(rows*side - bounds.height)/2) + min(bounds.height/4,side)
      let centerX = (column-(cols-1)/2)*side, centerY = (row-(rows-1)/2)*side
      offset.x = min(centerX+padX,max(centerX-padX,offset.x))
      offset.y = min(centerY+padY,max(centerY-padY,offset.y))
      setNeedsDisplay()
      return
    }
    let x = max(0, (side - bounds.width) / 2), y = max(0, (side - bounds.height) / 2)
    offset.x = min(x, max(-x, offset.x))
    offset.y = min(y, max(-y, offset.y))
    setNeedsDisplay()
  }

  private func scale(by factor: CGFloat, around point: CGPoint) {
    let old = zoom
    zoom = max(world ? 0.05 : 1, min(12, zoom * factor))
    let ratio = zoom / old
    offset.x = offset.x * ratio + (point.x - bounds.midX) * (1 - ratio)
    offset.y = offset.y * ratio + (point.y - bounds.midY) * (1 - ratio)
    constrain()
  }

  @objc private func moveMap(_ gesture: UIPanGestureRecognizer) {
    let move = gesture.translation(in: self)
    gesture.setTranslation(.zero, in: self)
    guard pencil == nil, beginMovement(gesture) else { return }
    defer { if gesture.state == .changed { sendView(final: false) }; finishMovement(gesture) }
    offset.x += move.x
    offset.y += move.y
    constrain()
  }

  @objc private func zoomMap(_ gesture: UIPinchGestureRecognizer) {
    defer { gesture.scale = 1 }
    guard pencil == nil, beginMovement(gesture) else { return }
    defer { if gesture.state == .changed { sendView(final: false) }; finishMovement(gesture) }
    scale(by: gesture.scale, around: gesture.location(in: self))
  }

  func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                         shouldRecognizeSimultaneouslyWith other: UIGestureRecognizer) -> Bool {
    other.view === self
  }

  private func cell(_ point: CGPoint) -> Int? {
    guard side > 0, bounds.contains(point) else { return nil }
    let x = (point.x - origin.x) / side, y = (point.y - origin.y) / side
    guard x >= 0, y >= 0, x < 1, y < 1 else { return nil }
    return Int(y * 32) * 32 + Int(x * 32)
  }

  private func rect(_ i: Int) -> CGRect {
    let pitch = side / 32
    return CGRect(x: origin.x + CGFloat(i % 32) * pitch,
                  y: origin.y + CGFloat(i / 32) * pitch, width: pitch, height: pitch)
  }

  private var reportedLocalDraw = false
  override func draw(_ rect: CGRect) {
    guard let surface, let context = UIGraphicsGetCurrentContext() else { return }
    context.interpolationQuality = .none
    if world {

      neighbors.setObject(surface.frame.image, forKey: NSNumber(value:map))
      for id in visibleMaps where id != map {
        let r = position(id)
        guard bounds.intersects(r) else {continue}
        if extraCount > 0 {
          surface.extraImages[id].draw(in:r)
          context.setStrokeColor(UIColor.white.withAlphaComponent(0.45).cgColor)
          context.stroke(r.insetBy(dx:0.5,dy:0.5),width:1)
          if side > 68, surface.extraLabels.indices.contains(id) {
            (surface.extraLabels[id] as NSString).draw(at:CGPoint(x:r.minX+4,y:r.minY+4),
              withAttributes:[.foregroundColor:UIColor.white,.backgroundColor:UIColor.black.withAlphaComponent(0.6),
                               .font:UIFont.monospacedSystemFont(ofSize:12,weight:.medium)])
          }
          continue
        }
        let key = NSNumber(value:id)
        if let image = neighbors.object(forKey:key) {
          image.draw(in:r)
        } else if let image = surface.offline ? TabletWorldPage.preview(id) :
          UIImage(contentsOfFile:YazePencilStorage.directory.appendingPathComponent("World4/\(id).png").path) {
          neighbors.setObject(image,forKey:key)
          image.draw(in:r)
        } else {
          UIColor.secondarySystemFill.setFill()
          context.fill(r.insetBy(dx:1,dy:1))
          (String(format:"$%02X",id) as NSString).draw(at:CGPoint(x:r.midX-18,y:r.midY-10),withAttributes:[.foregroundColor:UIColor.secondaryLabel])
        }
      }
    }
    let pageRect = CGRect(origin: origin, size: CGSize(width: side, height: side))
    if extraCount > 0 { surface.extraImages[map].draw(in:pageRect) }
    else { surface.frame.image.draw(in: pageRect) }
    if surface.offline, !reportedLocalDraw, window != nil, bounds.intersects(pageRect),
       surface.frame.atlas != nil, surface.frame.map.tiles.count == 1024 {
      reportedLocalDraw = true
      let version = Bundle.main.object(forInfoDictionaryKey: "CFBundleVersion") as? String ?? ""
      let receipt = "Build " + version + " drew local page with Tile16 atlas"
      try? Data(receipt.utf8).write(to:URL.cachesDirectory.appendingPathComponent("YazeWorldDraw.txt"),options:.atomic)
    }
    if world {
      if let next = surface.pendingMap {
        UIColor.systemOrange.withAlphaComponent(0.3).setFill()
        context.fill(position(next))
      }
      if let area = surface.region {
        for parent in Set(visibleMaps.map { area.parents[$0] }) {
          let group = area.members(parent)
          guard let last = group.last else { continue }
          let box = position(parent).union(position(last))
          guard bounds.intersects(box) else { continue }
          let active = parent == area.parents[map]
          context.setStrokeColor((active ? UIColor.systemMint : UIColor.white.withAlphaComponent(0.45)).cgColor)
          context.stroke(box.insetBy(dx:1,dy:1),width:active ? 3 : 1)
        }
        if area.members(map).count > 1 {
          context.saveGState()
          context.setLineDash(phase:0,lengths:[4,6])
          context.setStrokeColor(UIColor.white.withAlphaComponent(0.6).cgColor)
          context.stroke(pageRect.insetBy(dx:3,dy:3),width:1)
          context.restoreGState()
        }
      } else if !surface.offline {
        context.setStrokeColor(UIColor.systemTeal.cgColor)
        context.stroke(position(map).insetBy(dx:1,dy:1),width:2)
      }
      for pin in surface.proposals where side >= 180 {
        let pt = marker(pin)
        TabletEntityVisuals.drawMarker(
          in: context, at: pt, tileSide: side / 32,
          kind: pin.kind, code: pin.code, name: pin.name,
          thumbnail: surface.spriteThumbs[pin.code],
          showLabel: side >= 340, proposed: true, bounds: bounds)
      }
      for pin in surface.pins where side >= 180 {
        let pt = marker(pin)
        TabletEntityVisuals.drawMarker(
          in: context, at: pt, tileSide: side / 32,
          kind: pin.kind, code: pin.code, name: pin.name,
          thumbnail: surface.spriteThumbs[pin.code],
          showLabel: side >= 340, proposed: false, bounds: bounds)
      }
    }
    func preview(_ i: Int, image: UIImage?) {
      let target = self.rect(i)
      if let image { image.draw(in: target) }
      else { UIColor.systemOrange.withAlphaComponent(0.6).setFill(); context.fill(target) }
      context.setStrokeColor(UIColor.white.cgColor)
      context.stroke(target.insetBy(dx: 0.5, dy: 0.5), width: 1)
    }
    func outline(_ rect: CGRect, color: UIColor) {
      context.setStrokeColor(UIColor.black.cgColor)
      context.stroke(rect, width: 4)
      context.setStrokeColor(color.cgColor)
      context.stroke(rect, width: 2)
    }
    if let a = anchor, let b = last, surface.mode == .select {
      let box = self.rect(a).union(self.rect(b))
      UIColor.systemTeal.withAlphaComponent(0.25).setFill()
      context.fill(box)
      outline(box, color: .systemTeal)
    } else if surface.mode == .brush, let stamp = surface.stamp,
              let index = last ?? hoverCell, gestures.isEmpty {
      if let cells = stamp.placement(index) {
        context.saveGState()
        context.setAlpha(0.75)
        for (i, tile) in cells { preview(i, image: surface.frame.tile(tile)) }
        context.restoreGState()
      } else { outline(self.rect(index), color: .systemRed) }
    } else {
      for i in marks { preview(i, image: ink) }
    }
    if let index = hoverCell, pencil == nil, gestures.isEmpty {
      let box = self.rect(index)
      if surface.mode == .brush && surface.stamp == nil && surface.enabled {
        ink?.draw(in: box, blendMode: .normal, alpha: 0.65)
      }
      outline(box, color: .systemYellow)
      let title = String(format:" $%03X  (%d,%d) ", surface.frame.map.tiles[index], index % 32, index / 32)
      let x = max(2, min(bounds.width - 132, box.midX - 66))
      (title as NSString).draw(at: CGPoint(x:x, y:box.minY > 28 ? box.minY - 24 : box.maxY + 3),
        withAttributes:[.font:UIFont.monospacedSystemFont(ofSize:13, weight:.bold),
          .foregroundColor:UIColor.white, .backgroundColor:UIColor.black.withAlphaComponent(0.85)])
    }
    if let pending = surface.pending {
      for cell in pending.cells {
        preview(cell.index, image: surface.frame.tile(cell.after))
      }
    }
    if let cursor = surface.cursor {
      let target = self.rect(cursor)
      context.setStrokeColor(UIColor.black.cgColor)
      context.stroke(target, width: 5)
      context.setStrokeColor(UIColor.systemYellow.cgColor)
      context.stroke(target, width: 3)
    }
  }

  private func trace(_ touch: UITouch) {
    guard let index = cell(touch.preciseLocation(in: self)) else { last = nil; return }
    if surface?.mode == .select || surface?.stamp != nil {
      last = index
      marks = [index]
      setNeedsDisplay()
      return
    }
    let prior = last ?? index
    let dx = index % 32 - prior % 32, dy = index / 32 - prior / 32
    let steps = max(1, max(abs(dx), abs(dy)))
    for n in 1...steps {
      let ratio = Double(n) / Double(steps)
      let x = prior % 32 + Int((Double(dx) * ratio).rounded())
      let y = prior / 32 + Int((Double(dy) * ratio).rounded())
      marks.insert(y * 32 + x)
    }
    last = index
    setNeedsDisplay()
  }

  override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
    guard pencil == nil, gestures.isEmpty, let surface, surface.enabled,
          let tip = touches.first(where: { $0.type == .pencil }),
          let index = cell(tip.preciseLocation(in: self)) else { return }
    if surface.sampling { surface.sampled(index); return }
    guard surface.mode != .pan else { return }
    anchor = index
    pencil = tip
    surface.drawing(true)
    trace(tip)
  }

  override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
    guard let pencil, touches.contains(pencil) else { return }
    for point in event?.coalescedTouches(for: pencil) ?? [pencil] { trace(point) }
  }

  override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
    guard let pencil, touches.contains(pencil) else { return }
    trace(pencil)
    let cells = marks, a = anchor, b = last
    stop()
    if surface?.mode == .select {
      if let a, let b { surface?.selected(a, b) }
    } else if surface?.stamp == nil || b != nil { surface?.stroke(cells) }
  }

  override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
    if let pencil, touches.contains(pencil) { stop() }
  }

  func stop() {
    guard pencil != nil else { return }
    pencil = nil
    anchor = nil
    marks.removeAll()
    last = nil
    setNeedsDisplay()
    let notify = surface?.drawing
    DispatchQueue.main.async { notify?(false) }
  }
}

struct YazePencilCanvas: View {

  @State private var projectStatus = false
  @ObservedObject var apiClient: YazePencilClient
  var restoreLocal = false
  @Environment(\.dismiss) private var dismiss
  @Environment(\.scenePhase) private var scenePhase
  @AppStorage("Yaze.PencilRemote.leftControls") private var leftControls = true
  @State private var activePair: YazePencilSession?
  @State private var frame: PencilFrame?
  @State private var region: WorldArea?
  @State private var neighborRevision = 0
  @State private var refreshedArea = ""
  @State private var inspecting = false
  @State private var stampsOpen = false
  @State private var propertiesOpen = false
  @State private var clipboard: TabletMetadataCopy?
  @State private var hits: [WorldPin] = []
  @State private var hiddenKinds = Set<String>()
  @State private var phase = -1
  @State private var search = ""
  @AppStorage("Yaze.World.showPins") private var showPins = true

  @State private var spriteSelection: SpriteSelection?
  @State private var spriteDrafts: [TabletReviewDraft] = []
  @State private var spriteError = false
  @State private var spriteThumbs: [Int: UIImage] = [:]
  @State private var spriteThumbsVersion = ""

  private func reloadSprites(_ page: Int) {
    do {
      let parent = region?.parents[page]
      spriteDrafts = try TabletReviewDraft.all(page).filter { $0.spriteID != nil && $0.page == parent }
      spriteError = false
    } catch { spriteDrafts = []; spriteError = true }
  }

  private func editSprite(_ pin: WorldPin?) {
    guard let region, let page = frame?.map.map else { return }
    let parent = region.parents[page]
    if let pin {
      guard let phase = pin.phase, let index = pin.index else { return }
      if let prior = spriteDrafts.first(where: {
        $0.version == region.version && $0.index == index && $0.phase == phase && $0.index != -1
      }) {
        spriteSelection = SpriteSelection(draft:prior)
        return
      }
      let old = region.record(pin)
      spriteSelection = SpriteSelection(draft:TabletReviewDraft(page:parent,version:region.version,
        expected:old,proposed:old,phase:phase,index:index,spriteID:UUID()))
    } else {
      let x = (page%8-parent%8)*32 + cursor%32
      let y = (page/8-parent/8)*32 + cursor/32
      spriteSelection = SpriteSelection(draft:TabletReviewDraft(page:parent,version:region.version,
        expected:[:],proposed:["x":x,"y":y,"code":0],phase:max(0,phase),index:-1,spriteID:UUID()))
    }
  }

  @ViewBuilder private var spriteSection: some View {
    if let region, region.geometryOnly != true {
      Section {
        Button("Add sprite") { editSprite(nil) }
        if spriteError { Text("Couldn’t load local sprite drafts.").foregroundStyle(.red) }
        ForEach(spriteDrafts.filter { draft in hits.isEmpty || hits.contains { $0.draftID == draft.spriteID } },id:\.spriteID) { draft in
          let record = draft.proposed.isEmpty ? draft.expected : draft.proposed
          let stale = draft.version != region.version || draft.outcome == "stale"
          Button {
            spriteSelection = SpriteSelection(draft:draft)
          } label: {
            VStack(alignment:.leading) {
              Text(String(format:"%@ $%02X · Phase %d · (%d, %d)",draft.action,record["code"] ?? 0,
                          draft.phase ?? 0,record["x"] ?? 0,record["y"] ?? 0))
              Text(stale ? "Mac save changed. Start again from the saved record." :
                    draft.reason ?? (draft.outcome == "review" ? "Awaiting Mac review" : "Queued on iPad"))
                .font(.caption).foregroundStyle(.secondary)
            }
          }.disabled(stale)
          .swipeActions(allowsFullSwipe:false) {
            Button("Discard local",role:.destructive) {
              do {
                try FileManager.default.removeItem(at:draft.path())
                spriteDrafts.removeAll { $0.spriteID == draft.spriteID }
              } catch { spriteError = true }
            }
          }
        }
      } header: { Text("Sprite drafts") }
        footer: { Text("Mint rings show proposed positions. Each draft is reviewed separately. Discarding locally keeps earlier Mac reviews.") }
    }
  }

  private var proposedPins: [WorldPin] {
    guard let region, showPins, !hiddenKinds.contains("Sprite") else { return [] }
    return spriteDrafts.compactMap { $0.preview(in:region) }.filter { phase < 0 || $0.phase == phase }
  }

  private var visiblePins: [WorldPin] {
    (region?.pins ?? []).filter {
      !hiddenKinds.contains($0.kind) && (phase < 0 || $0.phase == nil || $0.phase == phase)
    }
  }

  private func inspect(_ pins: [WorldPin]) {
    mode = .pan
    armed = false
    hits = pins
    search = ""
    inspecting = true
  }

  private func locatePin(_ pin: WorldPin) {
    inspecting = false
    if pin.page != frame?.map.map {
      revealAfterLoad = (pin.page, pin.cell)
      switchMap(pin.page)
    } else { locate(pin.cell) }
  }

  private var entityBrowser: some View {
    NavigationStack {
      List {
        Section {
          Toggle("Show markers on map", isOn:$showPins)
          Picker("Sprite phase", selection:$phase) {
            Text("All").tag(-1)
            ForEach(0..<3, id:\.self) { Text("Phase \($0)").tag($0) }
          }.pickerStyle(.segmented)
          Menu {
            Button("Show all") { hiddenKinds.removeAll() }
            ForEach(["Sprite","Item","Entrance","Hole","Exit"], id:\.self) { kind in
              Button {
                if !hiddenKinds.insert(kind).inserted { hiddenKinds.remove(kind) }
              } label: {
                Label(kind, systemImage:hiddenKinds.contains(kind) ? "circle" : "checkmark.circle.fill")
              }
            }
          } label: { Label("Entity types", systemImage:"line.3.horizontal.decrease.circle") }
        } footer: {
          Text("From the last synced Mac save. Tap a row to locate it. Names may use default game labels.")
        }
        if region == nil || region?.geometryOnly == true {
          Text("Sync with the updated Mac helper to load area boundaries and entities.")
        } else {
          spriteSection
          if !hits.isEmpty { Button("Show entire area") { hits = [] } }
          let rows = visiblePins.filter { pin in
            (hits.isEmpty || hits.contains(pin)) &&
              (search.isEmpty || (pin.title + " " + pin.name).localizedCaseInsensitiveContains(search))
          }
          Section("\(rows.count) records") {
            ForEach(Array(rows.enumerated()), id:\.offset) { _, pin in
              HStack(spacing:10) {
                Button { locatePin(pin) } label: {
                  HStack(spacing:10) {
                    TabletEntityBadge(kind:pin.kind, thumbnail:spriteThumbs[pin.code], size:32)
                    VStack(alignment:.leading) {
                      Text(pin.title + "  " + pin.name)
                      Text(String(format:"Page $%02X · Tile %d, %d",pin.page,pin.x/16,pin.y/16))
                        .font(.caption).foregroundStyle(.secondary)
                    }
                  }
                }
                Spacer()
                if pin.kind == "Sprite", pin.index != nil {
                  Button("Edit") { editSprite(pin) }.frame(minWidth:44,minHeight:44)
                }
              }.buttonStyle(.borderless)
            }
          }
        }
      }
      .searchable(text:$search, prompt:"Name, type or $ID")
      .navigationTitle("Entities")
      .fullScreenCover(item:$spriteSelection) { item in
        if let region, let page = frame?.map.map {
          TabletSpritePanel(area:region,source:item.draft) {
            reloadSprites(page)
            status = "Sprite draft saved on iPad"
            syncAttempt += 1
          }
        }
      }
      .toolbar { Button("Done") { inspecting = false } }
    }
  }

  @State private var fitAfterLoad = false
  @State private var revealAfterLoad: (Int, Int)?
  private func locate(_ index: Int) {
    cursor = index
    cursorMode = true
    navigate(.reveal(index))
  }

  @State private var library: TabletDomain?
  @State private var worldSources: [TabletWorldSource] = []
  @State private var worldToolsOpen = false
  @State private var palettePage: Int?
  @State private var libraryIntent: TabletLibraryIntent = .browse

  private var worldToolsPanel: some View {
      TabletWorldMenu(sources:worldSources,cell:cursor,brush:brush,initialIndex:surfaceIndex,phase:phase < 0 ? nil : phase,
        editors:[.palette:{ context in
          let target = context.source.target
          guard let host = worldSources.first?.target.page, let version = region?.version else {
            return AnyView(Text("Refresh the paired world before choosing a palette."))
          }
          return AnyView(TabletPaletteBrowser(client:apiClient,area:host,
            enabled:syncEnabled,query:target.kind == .playable ? .playable(target.page) : .bound(target.key,version:version,sourceHash:target.source_sha256)))
        }]) { page in
        worldToolsOpen = false
        if page != frame?.map.map {
          switchMap(page)
          fitAfterLoad = true
        }
      }
    }

  private func openLibrary(_ domain: TabletDomain, _ intent: TabletLibraryIntent = .browse) {
    if let frame, restoreLocal { TabletResume.record(frame.map.map,intent.title(domain)) }
    libraryIntent = intent
    library = domain
  }

  @ViewBuilder private var workspaceActions: some View {
    Section("Overworld") {
      Button("Overlays",systemImage:"square.3.layers.3d") { surfaceKind = .overlays }
      Button("Minish",systemImage:"leaf") { surfaceKind = .minish }

      if let frame {
        Button("World tools",systemImage:"globe.americas") {
          do {
            surfaceIndex = 0
            worldSources = try TabletWorldSource.installed(for:frame.map,area:region)
            worldToolsOpen = true
          } catch { status = "Refresh the area and source bindings. Drafts retained." }
        }.disabled(!inputReady || drawing || region == nil)
        Button("Map palette",systemImage:"paintpalette") { palettePage = frame.map.map }
          .disabled(!syncEnabled || !(0..<192).contains(frame.map.map))
        Button("Graphics shelf",systemImage:"square.grid.3x3") {
          graphicsShelf = true
          if shelfMode == .hidden { shelfMode = .auto }
        }
        Button("Sprites library",systemImage:"figure.walk") { openLibrary(.room,.sprites) }
        Menu("Shelf layout") {
          ForEach(ShelfMode.allCases, id: \.self) { option in
            Button {
              shelfMode = option
            } label: {
              Label(option.rawValue, systemImage: shelfMode == option ? "checkmark" : "rectangle")
            }
          }
        }
      }
      Button("Map properties",systemImage:"slider.horizontal.3") { propertiesOpen = true }
      Button("Sprites and entities",systemImage:"person.2") { inspect([]) }
      Button("Terrain stamps",systemImage:"square.on.square") { stampsOpen = true }
    }
    Section("Editors") {
      Button("Dungeon",systemImage:"square.grid.2x2") { openLibrary(.room) }
      Button("Graphics",systemImage:"square.grid.3x3") { openLibrary(.sheet) }
      Button("Sprites",systemImage:"figure.walk") { openLibrary(.room,.sprites) }
      Button("Map squares",systemImage:"square.grid.3x3.fill") { openLibrary(.room,.squares) }


      Button("Room palette",systemImage:"paintpalette") { openLibrary(.room,.palette) }
      Button("Dialogue",systemImage:"text.bubble") { openLibrary(.room,.dialogue) }
      Button("Plan Art",systemImage:"pencil.and.outline") { openLibrary(.room,.plan) }
    }
    Section {
      Button("Project status",systemImage:"folder") { projectStatus = true }
      Button("Changes and sync",systemImage:"arrow.triangle.2.circlepath") { syncDetails = true }
    }
  }
  @State private var queuedExtra:TabletExtraKind?
  @State private var navigateWorld = false
  @State private var syncMessage = "On iPad"
  @State private var syncIcon = "ipad"
  @State private var syncAttempt = 0
  @State private var syncDetails = false
  private struct SyncReceipt {
    let map: Int
    let revision: String
    let version: String
    let cells: Int
    let checked: Date
    var drafts: Int?
  }
  @State private var syncReceipt: SyncReceipt?

  private func syncPanel(_ map: YazePencilMap) -> some View {
    let receipt = syncReceipt.flatMap { $0.map == map.map ? $0 : nil }
    return ScrollView {
      VStack(alignment:.leading,spacing:14) {
        Toggle("Sync with Mac",isOn:$syncEnabled).font(.headline)
        Label(syncEnabled ? syncMessage : "Editing locally",systemImage:syncEnabled ? syncIcon : "ipad")
        Divider()
        Label("Mac to iPad",systemImage:"arrow.down.circle").font(.headline)
        if let time = region?.savedAt, region?.geometryOnly == false {
          Text("Saved " + Date(timeIntervalSince1970:time).formatted(date:.abbreviated,time:.shortened))
        }
        if let receipt {
          Text("Checked " + receipt.checked.formatted(date:.omitted,time:.standard) + " · " + String(receipt.version.prefix(8)))
            .font(.caption.monospacedDigit())
        }
        Text("Only saved Mac changes appear here.").foregroundStyle(.secondary)
        Divider()
        Label("iPad to Mac",systemImage:"arrow.up.circle").font(.headline)
        if let receipt, receipt.revision == map.revision {
          Text(receipt.cells == 0 ? "No tile changes on this page at last check." :
            "\(receipt.cells) tile edits sent for Mac review on this page.")
          if let drafts = receipt.drafts, drafts > 0 {
            Text("Map and sprite drafts sent for review · \(drafts)")
          }
        } else {
          Text("This page has not been checked since it opened or changed.")
        }
        Text("Review drafts on the Mac before applying them.").foregroundStyle(.secondary)
        Button {
          syncDetails = false
          refreshedArea = ""
          syncMessage = "Waiting for an idle canvas"
          syncIcon = "arrow.triangle.2.circlepath"
          syncAttempt += 1
        } label: {
          Label("Sync now",systemImage:"arrow.triangle.2.circlepath").frame(maxWidth:.infinity)
        }.buttonStyle(.borderedProminent).disabled(!syncEnabled)
      }.padding()
    }.frame(maxWidth:.infinity,maxHeight:.infinity)
  }
  @AppStorage("Yaze.World.sync") private var syncEnabled = true
  @State private var past: [[YazePencilChange.Cell]] = []
  @State private var future: [[YazePencilChange.Cell]] = []
  @State private var replay = 0
  @State private var inverse: YazePencilChange?
  @State private var pending: YazePencilChange?
  @State private var request: Task<Void, Never>?
  @State private var generation = UUID()
  @State private var status = "Open a map to begin."
  @State private var drawing = false
  @State private var moving = false
  @State private var debounce: Task<Void, Never>?
  @State private var interaction = UUID()
  @State private var brush = 0
  @State private var sampleNext = false
  @State private var choosingTile = false
  @State private var armed = false
  @State private var mode: TipMode = .pan
  @State private var stamp: PencilStamp?
  @State private var queuedView: (CGPoint, CGFloat)?
  @State private var pendingBrush: Int?
  @State private var pendingMap: Int?
  @State private var navigation = PencilNavigation.fit
  @State private var serial = 0
  @State private var cursorMode = false
  @State private var cursor = 16 * 32 + 16

  @State private var localSession = YazePencilSession()
  private var pair: YazePencilSession? {
    apiClient.offline ? localSession : apiClient.pair
  }

  private var destination: String {
    if apiClient.offline { return "Oracle · On iPad" }
    if apiClient.live { return "Live · Save in Yaze" }
    if apiClient.practice { return "Practice · Local only" }
    return apiClient.draft ? "Mac draft · Review in Yaze" : "Mac · Save in Yaze"
  }

  private var ready: Bool {
    frame != nil && activePair != nil && pair == activePair &&
      request == nil && (apiClient.offline || scenePhase == .active)
  }

  private var inputReady: Bool { ready && !moving && debounce == nil }

  private var canRevert: Bool {
    guard let inverse, let current = frame?.map else { return false }
    return inverse.target == current.target && inverse.revision == current.revision &&
      inverse.applying(to: current) != nil
  }

  private func halt(_ message: String) {
    debounce?.cancel()
    debounce = nil
    queuedView = nil
    stamp = nil
    mode = .pan
    pendingBrush = nil
    pendingMap = nil
    moving = false
    generation = UUID()
    request?.cancel()
    request = nil
    inverse = nil
    past = []; future = []; replay = 0
    pending = nil
    frame = nil
    armed = false
    choosingTile = false
    activePair = nil
    sampleNext = false
    drawing = false
    cursorMode = false
    navigate(.fit)
    status = message
  }

  private func navigate(_ action: PencilNavigation) {
    navigation = action
    serial += 1
  }

  private enum LiveAction {
    case select(Int, Int?)
  }

  private func acceptLive(_ result: YazePencilMap, forceView: Bool = false) throws {
    guard result.isValid, (0..<192).contains(result.map),
          let view = result.viewport, view.x.isFinite, view.y.isFinite,
          view.width.isFinite, view.height.isFinite, view.width > 0, view.height > 0
    else { throw YazePencilError.invalid }
    let prior = frame?.map
    let switched = prior?.target != result.target || prior?.map != result.map
    let changed = switched || prior?.tiles != result.tiles ||
      prior?.atlasKey != result.atlasKey || prior?.brush != result.brush
    guard forceView || changed || prior?.revision != result.revision || prior?.viewport != view || prior?.brush != result.brush ||
          prior?.png != result.png || prior?.ink != result.ink else { return }
    let next = try PencilFrame(result)
    if changed {
      inverse = nil
      armed = false
      sampleNext = false
      if switched { cursorMode = false; mode = .pan; stamp = nil }
      if prior?.brush != result.brush || prior?.atlasKey != result.atlasKey { stamp = nil }
      if mode == .brush { mode = .pan }
    }
    apiClient.area = result.map
    brush = result.brush
    frame = next
    if !moving && (switched || forceView || prior?.viewport != view) { navigate(.desktop(view)) }
  }

  private func trackMac() async {
    guard apiClient.live else { return }
    while !Task.isCancelled {
      do { try await Task.sleep(for: .milliseconds(160)) } catch { return }
      guard apiClient.live else { return }
      guard inputReady, !drawing, !choosingTile, let source = frame?.map else { continue }
      let id = generation
      let touch = interaction
      do {
        let result = try await apiClient.poll(source)
        guard !Task.isCancelled, apiClient.live, id == generation, interaction == touch,
              inputReady, !drawing, !choosingTile, let result else { continue }
        try acceptLive(result)
        if source.map != result.map || source.target != result.target ||
             source.tiles != result.tiles || source.brush != result.brush {
          status = "Mac updated. Choose Brush to paint."
        }
      } catch {
        guard !Task.isCancelled, id == generation, touch == interaction, inputReady,
              !drawing, !choosingTile else { continue }
        halt("Mac sync paused. Check the Mac and refresh before painting.")
      }
    }
  }

  private func setMoving(_ active: Bool) {
    moving = active
    if active { interaction = UUID() }
  }

  // One in-flight camera command. Coalesce intermediate points and always
  // use the revision returned by the previous command for the next one.
  private func queueView(_ center: CGPoint, _ width: CGFloat) {
    guard apiClient.live, ready, !drawing, !choosingTile, let host = pair,
          let source = frame?.map, width.isFinite, width > 0 else { return }
    interaction = UUID()
    queuedView = (center, width)
    guard debounce == nil else { return }
    let id = generation
    debounce = Task { @MainActor in
      var confirmed = source
      do {
        while let (point, span) = queuedView {
          queuedView = nil
          let result = try await apiClient.navigate(confirmed, x: point.x, y: point.y, width: span)
          guard !Task.isCancelled, generation == id, pair == host, ready else { return }
          guard result.target == source.target, result.tiles == source.tiles,
                result.brush == source.brush else { throw YazePencilError.stale }
          confirmed = result
        }
        try acceptLive(confirmed, forceView: !moving)
        debounce = nil
      } catch {
        guard !Task.isCancelled, generation == id else { return }
        halt("Mac view changed. Refresh to rejoin.")
      }
    }
  }

  private func synchronize(_ action: LiveAction) {
    guard apiClient.live, inputReady, !drawing, let source = frame?.map,
          let host = pair else { return }
    let id = UUID()
    generation = id
    request = Task { @MainActor in
      do {
        let wasBrushing = mode == .brush
        let result: YazePencilMap
        switch action {
        case let .select(map, tile):
          result = try await apiClient.select(source, map: map, brush: tile)
          guard result.map == map, tile == nil || tile == result.brush else {
            throw YazePencilError.stale
          }
        }
        guard !Task.isCancelled, id == generation else { return }
        guard apiClient.live, pair == host, scenePhase == .active else {
          throw YazePencilError.unpaired
        }
        switch action {
        case let .select(_, tile):
          try acceptLive(result)
          pendingBrush = nil
          pendingMap = nil
          armed = tile != nil && wasBrushing
          mode = armed ? .brush : .pan
          sampleNext = false
          UISelectionFeedbackGenerator().selectionChanged()
          status = tile == nil ? "Map selected on Mac." : String(format:"Tile $%03X selected on Mac.", result.brush)
        }
        request = nil
      } catch {
        guard id == generation else { return }
        halt("Mac selection or view changed. Refresh before painting.")
      }
    }
  }

  private func chooseBrush(_ id: Int) {
    guard inputReady, !drawing, let map = frame?.map else { return }
    stamp = nil
    if apiClient.live {
      pendingBrush = id
      status = String(format: "Selecting $%03X…", id)
      synchronize(.select(map.map, id))
      return
    }
    brush = id
    sampleNext = false
    armed = mode == .brush
    if mode == .sample { mode = .pan }
    status = "Tile selected."
  }

  private func matchMac() {
    guard let host = pair, !drawing, request == nil, apiClient.draft else { return }
    armed = false; sampleNext = false; cursorMode = false
    let id = UUID()
    generation = id; activePair = host
    status = "Matching Mac canvas…"
    request = Task { @MainActor in
      do {
        let m = try await apiClient.matchMac(host)
        guard id == generation, !Task.isCancelled, let v = m.viewport else {return}
        frame = try PencilFrame(m)
        brush = m.brush; inverse = nil; pending = nil
        navigate(.desktop(v))
        status = "Matched Mac view. Choose a tile to paint."
        request = nil
      } catch {
        guard id == generation else {return}
        request = nil
        if frame == nil { refresh() }
        else { status = "Couldn’t locate the Mac canvas. View unchanged." }
      }
    }
  }
  private func refresh() {
    halt("Loading map…")
    if apiClient.offline {
      activePair = localSession
      send(localSession, change:nil, reverting:false)
      return
    }
    guard let pair, scenePhase == .active else {
      status = "Go back and reconnect to the Mac or open Practice."
      return
    }
    activePair = pair
    send(pair, change: nil, reverting: false)
  }

  private func paint(_ indices: Set<Int>) {
    guard inputReady, armed, !choosingTile, let map = frame?.map, let pair else { return }
    var values = Dictionary(uniqueKeysWithValues: indices.map { ($0, brush) })
    if let stamp {
      guard indices.count == 1, let first = indices.first, let cells = stamp.placement(first) else {
        status = "Keep the whole stamp inside this map."
        return
      }
      values = cells
    }
    let cells = values.keys.sorted().compactMap { index -> YazePencilChange.Cell? in
      guard let value = values[index], map.tiles.indices.contains(index), map.tiles[index] != value else { return nil }
      return .init(x: index % 32, y: index / 32, before: map.tiles[index], after: value)
    }
    guard !cells.isEmpty else { status = "These tiles already match the brush."; return }
    send(pair, change: YazePencilChange(target: map.target, revision: map.revision, cells: cells),
         reverting: false)
  }

  private func send(_ host: YazePencilSession, change: YazePencilChange?, reverting: Bool) {
    guard request == nil, pair == host, activePair == host else { return }
    let source = frame?.map
    let expected = source.flatMap { change?.applying(to: $0) }
    if change != nil && expected == nil {
      halt("The selection changed. Refresh the map.")
      return
    }
    inverse = nil
    pending = change
    sampleNext = false
    status = change == nil ? "Loading map…" : "Updating map…"
    let id = UUID()
    generation = id
    request = Task { @MainActor in
      do {
        let result: YazePencilMap
        if apiClient.offline {
          try Task.checkCancellation()
          result = try TabletWorldPage.edit(apiClient.area, change:change)
          apiClient.last = result
          UserDefaults.standard.set(apiClient.area, forKey:"Yaze.PencilRemote.area")
        } else {
          result = try await apiClient.tabletMap(host, change:change)
        }
        guard id == generation, !Task.isCancelled else { return }
        guard pair == host, apiClient.offline || scenePhase == .active else { throw YazePencilError.unpaired }
        guard result.isValid else { throw YazePencilError.invalid }
        if let change, let source {
          guard result.target == change.target, result.map == source.map,
                result.revision != change.revision, let expected, result.tiles == expected else {
            throw YazePencilError.stale
          }
          if apiClient.live {
            let painting = armed
            try acceptLive(result)
            armed = painting
            mode = painting ? .brush : .pan
          } else {
            frame = try PencilFrame(result)
          }
          if !reverting {
            inverse = YazePencilChange(target: result.target, revision: result.revision,
                                   cells: change.cells.map(\.reverse))
          }
          if apiClient.offline {
            if replay < 0 { _ = past.popLast() }
            if replay > 0 { _ = future.popLast() }
            if replay == 0 { future = [] }
            if replay < 0 { future.append(change.cells.map(\.reverse)) }
            else { past.append(change.cells.map(\.reverse)) }
            if past.count > 64 { past.removeFirst() }
            replay = 0
            status = "Saved on this iPad"
            syncMessage = "Saved locally"; syncIcon = "ipad"; syncAttempt += 1
          } else if apiClient.live {
            status = reverting ? "Stroke reverted on Mac." : "Stroke applied on Mac."
          } else if apiClient.practice {
            status = reverting ? "Practice stroke reverted." : "Practice stroke applied."
          } else if apiClient.draft {
            status = reverting ? "Draft stroke reverted." : "Draft updated. Review in Yaze."
          } else {
            status = reverting ? "Stroke reverted on Mac." : "Stroke applied on Mac."
          }
          UISelectionFeedbackGenerator().selectionChanged()
        } else {
          let previousMap = frame?.map
          let sameArea = apiClient.offline && region != nil &&
            previousMap != nil &&
            region?.parents[result.map] == region?.parents[previousMap!.map]
          if apiClient.live { try acceptLive(result, forceView: true) }
          else { frame = try PencilFrame(result); if !sameArea { brush = result.brush } }
          if apiClient.offline {
            if restoreLocal { TabletResume.record(result.map, "Overworld") }
            past = []; future = []; replay = 0
            if !sameArea || previousMap?.atlas != result.atlas { stamp = nil }
            region = try TabletWorldPage.source(result.map).cachedArea(result.map)
            reloadSprites(result.map)
            neighborRevision += 1
            syncMessage = "On iPad · checking Mac save"
            syncIcon = "ipad"
            if fitAfterLoad { navigate(.fit); fitAfterLoad = false }
            if let (page, cell) = revealAfterLoad, page == result.map { locate(cell) }
            revealAfterLoad = nil
          }
          status = sameArea ? String(format:"Page $%02X · camera & tool kept", result.map)
            : (apiClient.offline ? "Pan · Choose Brush to paint" : "Pan with Pencil or fingers. Choose Brush to paint.")
        }
        pending = nil
        request = nil
      } catch {
        guard id == generation else { return }
        if !apiClient.live, change == nil, let source, source.map != apiClient.area {
          revealAfterLoad = nil
          fitAfterLoad = false
          apiClient.area = source.map
          request = nil
          status = "Map unavailable. The previous map remains selected."
          return
        }
        if apiClient.offline {
          halt("Couldn’t verify this iPad page. Reopen it before painting.")
        } else if apiClient.practice {
          halt("Practice map unavailable. Refresh to start again.")
        } else if case YazePencilError.stale = error {
          halt("The Mac map changed. Refresh and check it before painting.")
        } else if change != nil {
          halt("Stroke unconfirmed. Refresh and inspect the Mac map before painting again.")
        } else {
          halt("Map unavailable. Check the paired Mac session and refresh.")
        }
      }
    }
  }

  private func sample(_ index: Int) {
    guard ready, let map = frame?.map, map.tiles.indices.contains(index) else { return }
    chooseBrush(map.tiles[index])
    if apiClient.live { return }
    status = String(format: "Sampled tile %03X at %d, %d.", brush, index % 32, index / 32)
    UISelectionFeedbackGenerator().selectionChanged()
  }

  private func tool(_ symbol: String, _ label: String, selected: Bool = false,
                    action: @escaping () -> Void) -> some View {
    Button(action: action) {
      Image(systemName: symbol).font(.title2)
        .frame(width: 44, height: 44)
        .background(selected ? Color.accentColor : Color(uiColor: .secondarySystemFill),
                    in: RoundedRectangle(cornerRadius: 14))
        .foregroundStyle(selected ? Color.white : Color.primary)
    }
    .accessibilityLabel(label)
    .accessibilityAddTraits(selected ? .isSelected : [])
    .help(label)
  }

  @ViewBuilder private var tools: some View {
    tool("plus.magnifyingglass", "Zoom in") { navigate(.closer) }
    tool("minus.magnifyingglass", "Zoom out") { navigate(.farther) }
    tool("arrow.down.right.and.arrow.up.left", "Fit whole map") { navigate(.fit) }
    if apiClient.offline {
      tool("slider.horizontal.3", "Map properties") { propertiesOpen = true }
      tool("square.grid.3x3.fill", "Terrain stamps", selected:stamp != nil) { stampsOpen = true }
      tool("person.2.fill", "Entities", selected:showPins) { inspect([]) }
      tool("arrow.uturn.backward", "Undo") { replayLocal(-1) }.disabled(past.isEmpty)
      tool("arrow.uturn.forward", "Redo") { replayLocal(1) }.disabled(future.isEmpty)
    } else {
    tool("arrow.uturn.backward", "Revert stroke") {
      if canRevert, inputReady, let pair, let inverse { send(pair, change: inverse, reverting: true) }
    }
    .disabled(!canRevert || !inputReady)
    .opacity(canRevert ? 1 : 0.38)
    .accessibilityHint("Applies the exact reverse of your last confirmed stroke.")
    }
    tool("scope", "Tile controls", selected: cursorMode) {
      sampleNext = false
      cursorMode.toggle()
      if cursorMode { navigate(.reveal(cursor)) }
      status = cursorMode ? "Move the marker, then Sample or Paint tile." : (armed ? "Ready to paint." : "Painting locked.")
    }
  }

  private func move(_ dx: Int, _ dy: Int) {
    let x = min(31, max(0, cursor % 32 + dx))
    let y = min(31, max(0, cursor / 32 + dy))
    cursor = y * 32 + x
    navigate(.reveal(cursor))
  }

  @State private var fillCells = Set<Int>()
  @State private var fillRevision = ""
  @State private var fillTarget = ""
  @State private var confirmFill = false

  private var tileControls: some View {
    ViewThatFits(in:.horizontal) {
      HStack(spacing:4) { cursorArrows; cursorActions }.fixedSize()
      VStack(spacing:2) { HStack(spacing:2) { cursorArrows }; HStack(spacing:4) { cursorActions } }
    }.disabled(!inputReady || drawing)
  }

  @ViewBuilder private var cursorArrows: some View {
        tool("arrow.left", "Move left") { move(-1, 0) }
        tool("arrow.up", "Move up") { move(0, -1) }
        tool("arrow.down", "Move down") { move(0, 1) }
        tool("arrow.right", "Move right") { move(1, 0) }
        if let map = frame?.map {
          Text(String(format: "%d, %d · %03X", cursor % 32, cursor / 32, map.tiles[cursor]))
            .monospacedDigit().accessibilityLabel("Column \(cursor % 32), row \(cursor / 32), tile \(map.tiles[cursor])")
        }
  }

  @ViewBuilder private var cursorActions: some View {
        Button("Sample") { sample(cursor) }.buttonStyle(.bordered).controlSize(.large)
        Button("Paint") { paint([cursor]) }.buttonStyle(.borderedProminent).controlSize(.large)
          .disabled(!armed || sampleNext)
        if apiClient.offline, let map = frame?.map {
          Button("Fill") {
            fillCells = YazePencilChange.connected(map.tiles,at:cursor)
            fillRevision = map.revision
            fillTarget = map.target
            confirmFill = true
          }
          .buttonStyle(.bordered).controlSize(.large)
          .disabled(!armed || stamp != nil || map.tiles[cursor] == brush)
          .alert("Fill \(fillCells.count) connected tiles on this page?",isPresented:$confirmFill) {
            Button("Cancel",role:.cancel) {}
            Button("Fill") {
              guard frame?.map.target == fillTarget, frame?.map.revision == fillRevision, stamp == nil else { return }
              paint(fillCells)
            }
          } message: { Text("Stops at the dashed page boundary. Undo reverses the whole fill.") }
        }
  }

  private func replayLocal(_ direction: Int) {
    guard inputReady, !drawing, let pair, let source = frame?.map,
          let cells = direction < 0 ? past.last : future.last else { return }
    replay = direction
    send(pair, change: YazePencilChange(target:source.target, revision:source.revision,
                                        cells:cells), reverting:true)
  }

  @MainActor private func syncWhenIdle() async {
    guard apiClient.offline, syncEnabled else { return }
    while !Task.isCancelled {
      do {
        try await Task.sleep(for: .seconds(2))
        guard inputReady, !drawing, !choosingTile, !inspecting, !confirmFill, !stampsOpen, !propertiesOpen, !worldToolsOpen, palettePage == nil, library == nil, surfaceKind == nil, !inspectingSheet, !navigateWorld,
              let source = frame?.map else { continue }
        let reply: WorldSyncReply
        do {
          reply = try await apiClient.syncPage(source, context:true)
        } catch YazePencilError.stale {
          _ = try? await apiClient.flushReviews(active:source.map)
          _ = try await apiClient.flushOtherPages(excluding:source.map)
          throw YazePencilError.stale
        }
        guard !Task.isCancelled, frame?.map.revision == source.revision,
              source.map == frame?.map.map, inputReady, !drawing,
              !choosingTile, !inspecting, !confirmFill, !stampsOpen, !propertiesOpen, !worldToolsOpen, palettePage == nil, library == nil, surfaceKind == nil, !inspectingSheet, !navigateWorld else { continue }
        let page = try TabletWorldPage.source(source.map)
        if try page.reconcile(reply, current:source) {
          let updated = try TabletWorldPage.edit(source.map, change:nil)
          frame = try PencilFrame(updated)
          apiClient.last = updated
          past = []; future = []; stamp = nil
          mode = .pan; armed = false
          status = "Updated from the Mac save"
        }
        if let context = reply.context, context.version == reply.version, context != region {
          try page.storeArea(context, for:source.map)
          region = context
          reloadSprites(source.map)
        }
        syncReceipt = SyncReceipt(map:source.map, revision:frame?.map.revision ?? source.revision,
                                  version:reply.version, cells:reply.staged, checked:Date())
        syncIcon = reply.staged > 0 ? "tray.full" : "checkmark.icloud"
        syncMessage = reply.staged > 0 ? "Awaiting Mac review" : "Page matches last Mac save"
        var conflicts = 0
        if let context = reply.context, context == region {
          let key = context.version + "-"+String(context.parents[source.map])
          if refreshedArea != key {
            conflicts = try await apiClient.refreshNeighbors(context, active:source.map)
            try Task.checkCancellation()
            neighborRevision += 1
            if conflicts == 0 { refreshedArea = key }
          }
        } else {
          syncMessage += " · Area metadata unavailable"
        }
        conflicts += try await apiClient.flushOtherPages(excluding:source.map)
        try Task.checkCancellation()
        let reviews: (issues:Int, staged:Int)
        do { reviews = try await apiClient.flushReviews(active:source.map) }
        catch { reviews = (1,0) }
        try Task.checkCancellation()
        reloadSprites(source.map)
        syncReceipt?.drafts = reviews.staged
        if reviews.staged > 0 {
          syncIcon = "tray.full"
          syncMessage = "Awaiting Mac review · \(reviews.staged) drafts"
        }
        if library == nil, reply.context != nil,
           (try? apiClient.cachedLibrary(.catalog,page:source.map).version) != reply.version {
          // Keep the searchable index current without blocking draft delivery.
          _ = try? await apiClient.fetchLibrary(.catalog,page:source.map)
          try Task.checkCancellation()
        }
        if reviews.issues > 0 {
          syncIcon = "exclamationmark.triangle"
          syncMessage = "Map or sprite drafts need review (\(reviews.issues))"
        } else if conflicts > 0 {
          syncIcon = "exclamationmark.triangle"
          syncMessage = "Other pages need review (\(conflicts))"
        }
      } catch is CancellationError { return }
      catch {
        guard !Task.isCancelled else { return }
        if case YazePencilError.stale = error {
          syncMessage = "Conflict · kept both"
          syncIcon = "exclamationmark.triangle"
        } else {
          syncMessage = "On iPad · offline"
          syncIcon = "icloud.slash"
        }
      }
      do { try await Task.sleep(for:.seconds(28)) } catch { return }
    }
  }

  private func exportLocal(_ map: YazePencilMap) {
    do {
      let page = try TabletWorldPage.source(map.map)
      guard map.target == "\(page.base)-\(map.map)" else { throw YazePencilError.stale }
      let baseline = try page.draft(map.map)?.baseline ?? page.tiles
      guard baseline.count == 1024 else { throw YazePencilError.invalid }
      let cells = map.tiles.indices.filter { baseline[$0] != map.tiles[$0] }.map { i in
        ["x":i%32, "y":i/32, "expected":baseline[i], "proposed":map.tiles[i]]
      }
      guard !cells.isEmpty else { status = "No local changes on this page"; return }
      let name = "ipad-" + String(map.revision.prefix(12))
      let packet: [String:Any] = ["schema":"yaze.overworld_live_proposal.v1", "id":name,
        "title":"Oracle iPad edits", "author":"Yaze iOS", "why":"Review local tile changes",
        "map_id":map.map, "cells":cells]
      let folder = URL.documentsDirectory.appendingPathComponent("Yaze Proposals")
      try FileManager.default.createDirectory(at:folder,withIntermediateDirectories:true)
      try JSONSerialization.data(withJSONObject:packet).write(to:folder.appendingPathComponent(name + ".json"),options:.atomic)
      status = "Files → Yaze Proposals"
    } catch { status = "Export failed. Local edits retained." }
  }

  private func switchMap(_ next: Int) {
    guard inputReady, !drawing, apiClient.offline || apiClient.draft || apiClient.live, let pair, let current = frame else { return }
    guard (apiClient.offline || (next/64 == 1) == (current.map.map/64 == 1)) && next != current.map.map else { return }
    let sameArea = apiClient.offline && region != nil &&
      region?.parents[next] == region?.parents[current.map.map]
    cursorMode = false
    if !sameArea {
      armed = false
      mode = .pan; stamp = nil; sampleNext = false
    } else if mode == .select {
      mode = .pan; armed = false; sampleNext = false
    }
    if apiClient.live { pendingMap = next; synchronize(.select(next, nil)); return }
    apiClient.area = next
    send(pair, change:nil, reverting:false)
  }

  private enum ShelfMode: String, CaseIterable {
    case auto = "Auto"
    case side = "Side"
    case bottom = "Bottom"
    case hidden = "Hidden"
  }

  @State private var fullSet = false
  @AppStorage("Yaze.Tablet.graphicsShelf") private var graphicsShelf = false
  @AppStorage("Yaze.Tablet.shelfMode") private var shelfModeRaw = ShelfMode.auto.rawValue
  @State private var inspectingSheet = false

  private var shelfMode: ShelfMode {
    get { ShelfMode(rawValue: shelfModeRaw) ?? .auto }
    nonmutating set { shelfModeRaw = newValue.rawValue }
  }

  private func effectiveShelf(for frame: PencilFrame, width: CGFloat) -> ShelfMode {
    let chosen = shelfMode
    if chosen == .hidden { return .hidden }
    if width < 670 { return .bottom }
    if chosen == .auto {
      return region?.shape(frame.map.map) == "Wide" ? .bottom : .side
    }
    return chosen
  }

  @ViewBuilder private func areaSwitcherPill(_ frame: PencilFrame) -> some View {
    if apiClient.offline, let region {
      let members = region.members(frame.map.map)
      if members.count > 1, let first = members.first {
        let shape = region.shape(frame.map.map)
        let label = shape == "Wide" ? "Wide 2×1" : shape == "Tall" ? "Tall 1×2" : "Large 2×2"
        HStack(spacing: 4) {
          Text(label).font(.caption2.weight(.semibold)).foregroundStyle(.secondary)
            .lineLimit(1).fixedSize(horizontal: true, vertical: false)
            .padding(.trailing, 2)
          ForEach(members, id: \.self) { id in
            let dx = id % 8 - first % 8
            let dy = id / 8 - first / 8
            let corner = shape == "Wide" ? (dx == 0 ? "W" : "E")
              : shape == "Tall" ? (dy == 0 ? "N" : "S")
              : (dy == 0 ? (dx == 0 ? "NW" : "NE") : (dx == 0 ? "SW" : "SE"))
            let active = id == frame.map.map
            Button {
              if !active { switchMap(id) }
            } label: {
              Text(String(format: "%@ $%02X", corner, id))
                .font(.caption.monospacedDigit().weight(active ? .bold : .medium))
                .lineLimit(1).fixedSize(horizontal: true, vertical: false)
                .padding(.horizontal, 8)
                .frame(minHeight: 32)
                .background(active ? Color.accentColor : Color(uiColor: .tertiarySystemFill),
                            in: Capsule())
                .foregroundStyle(active ? Color.white : Color.primary)
            }
            .buttonStyle(.plain)
            .accessibilityLabel(String(format: "Switch to %@ page $%02X", corner, id))
            .accessibilityAddTraits(active ? .isSelected : [])
          }
          Button { navigate(.fit) } label: {
            Image(systemName: "arrow.down.right.and.arrow.up.left")
              .font(.caption.weight(.semibold))
              .frame(width: 32, height: 32)
              .background(Color(uiColor: .tertiarySystemFill), in: Circle())
          }
          .buttonStyle(.plain)
          .accessibilityLabel("Fit whole area")
        }
        .padding(.horizontal, 8).padding(.vertical, 4)
        .background(.regularMaterial, in: Capsule())
        .padding(8)
        .disabled(!inputReady || drawing)
      }
    }
  }

  private func openGraphicsShelf(for frame: PencilFrame, width: CGFloat) {
    if effectiveShelf(for: frame, width: width) == .hidden {
      shelfMode = .auto
      graphicsShelf = true
    } else {
      graphicsShelf.toggle()
    }
  }

  @ViewBuilder private func shelf(_ frame:PencilFrame,compact:Bool) -> some View {
    if apiClient.offline {
      VStack(spacing:5) {
        HStack(spacing:6) {
          Picker("Sidebar",selection:$graphicsShelf) {
            Text("Tile16").tag(false)
            Text("Graphics").tag(true)
          }.pickerStyle(.segmented).frame(maxWidth:220)
          if compact {
            Button { palettePage = frame.map.map } label: {
              Label("Palette", systemImage: "paintpalette").labelStyle(.iconOnly)
                .frame(width: 36, height: 32)
            }
            .buttonStyle(.bordered)
            .disabled(!syncEnabled || !(0..<192).contains(frame.map.map))
          }
        }.padding(.horizontal, 4)
        if graphicsShelf {
          if let slots = TabletMapSlots(page:frame.map.map,region:region) {
            TabletMapGraphics(client:apiClient,slots:slots,enabled:syncEnabled,
              compact:compact,inspectingSheet:$inspectingSheet,
              openPalette: { palettePage = frame.map.map })
              .id("\(slots.page)-\(slots.version)")
          } else if compact {
            HStack(spacing: 12) {
              Button("Load map graphics") { syncDetails = true }.buttonStyle(.bordered).frame(minHeight:44)
              Button("Graphics library") { openLibrary(.sheet) }.buttonStyle(.bordered).frame(minHeight:44)
            }
          } else {
            VStack(spacing: 8) {
              Button("Load map graphics") { syncDetails = true }.buttonStyle(.bordered).frame(maxWidth:.infinity, minHeight:44)
              Button("Graphics library") { openLibrary(.sheet) }.buttonStyle(.bordered).frame(maxWidth:.infinity, minHeight:44)
            }.padding(.horizontal, 8)
          }
        } else { tileShelf(frame,compact:compact) }
      }.frame(width:compact ? nil : graphicsShelf ? 256 : 184,
              height:compact ? (graphicsShelf ? 176 : 144) : nil)
    } else { tileShelf(frame,compact:compact) }
  }

  private func tileShelf(_ frame: PencilFrame, compact: Bool) -> some View {
    let ids = fullSet && !compact ? frame.allTiles : Array(Set(frame.map.tiles + [frame.map.brush])).sorted()
    return VStack(alignment: .leading,spacing:6) {
      HStack {
        if frame.atlas != nil && !compact {
          Button(fullSet ? "All Tile16" : "Map tiles") { fullSet.toggle() }.buttonStyle(.bordered)
        } else { Text("Tile16").font(.headline) }
        Text("\(ids.count)").foregroundStyle(.secondary)
      }
      if apiClient.offline && !compact {
        Text(status).font(.caption).foregroundStyle(.secondary).lineLimit(2)
      }
      ScrollView(.vertical) {
        LazyVGrid(columns:[GridItem(.adaptive(minimum:46),spacing:4)],spacing:4) {
          ForEach(ids,id:\.self) { id in
            Button {
              chooseBrush(id)
            } label: {
              if let image = frame.tile(id) {
                Image(uiImage:image).interpolation(.none).resizable()
                  .frame(width:40,height:40).padding(3)
                  .overlay(RoundedRectangle(cornerRadius:5).stroke(id == pendingBrush ? Color.orange : (id == brush ? Color.teal : .clear),lineWidth:3))
              }
            }.buttonStyle(.plain).accessibilityLabel(String(format:"Tile %03X",id))
          }
        }.padding(3)
      }
    }.frame(width:compact ? nil : 184,height:compact ? 104 : nil)
      .disabled(!inputReady || drawing)
  }

  private func board(_ current: PencilFrame) -> some View {
    PencilSurface(frame: current, world: apiClient.offline || apiClient.draft || apiClient.live,
                  live: apiClient.live, offline: apiClient.offline,
                  region:region, pins:showPins ? visiblePins : [], proposals:proposedPins, inspect:inspect,
                  neighborRevision:neighborRevision, canNavigate: ready && !choosingTile && !drawing,
                  moving: setMoving, moved: queueView, switchMap: switchMap, pendingMap: pendingMap,
                  brush: brush, pending: pending, mode: mode, stamp: stamp,
                  selected: { a, b in
                    let block = PencilStamp(a, b, tiles: current.map.tiles)
                    stamp = block
                    mode = .pan
                    armed = false
                    UISelectionFeedbackGenerator().selectionChanged()
                    status = "Selection ready. Choose Brush to stamp."
                  },
                  cursor: cursorMode ? cursor : nil, enabled: inputReady && (armed || mode == .sample || mode == .select) && !choosingTile,
                  navigation: navigation, serial: serial,
                  sampled: sample, stroke: paint, drawing: { active in
                    if active { interaction = UUID() }
                    drawing = active
                  },
                  spriteThumbs: spriteThumbs)
      .accessibilityElement()
      .accessibilityLabel("Overworld map, 32 columns by 32 rows")
      .accessibilityHint("Use Tile controls for single tile editing without a Pencil.")
  }

  private var compactTools: some View {
    HStack(spacing:3) {
      tool("arrow.down.right.and.arrow.up.left", "Fit whole map") { navigate(.fit) }
      if apiClient.offline {
        tool("arrow.uturn.backward", "Undo") { replayLocal(-1) }.disabled(past.isEmpty)
        tool("arrow.uturn.forward", "Redo") { replayLocal(1) }.disabled(future.isEmpty)
      }
      Menu {
        Button("Zoom in") { navigate(.closer) }
        Button("Zoom out") { navigate(.farther) }
        Button("Tile controls") {
          mode = .pan; armed = false; cursorMode.toggle()
          if cursorMode { navigate(.reveal(cursor)) }
        }
        if apiClient.offline {
          if let frame {
        Button("World tools",systemImage:"globe.americas") {
          do {
            surfaceIndex = 0
            worldSources = try TabletWorldSource.installed(for:frame.map,area:region)
            worldToolsOpen = true
          } catch { status = "Refresh the area and source bindings. Drafts retained." }
        }.disabled(!inputReady || drawing || region == nil)
        Button("Map palette",systemImage:"paintpalette") { palettePage = frame.map.map }
          .disabled(!syncEnabled || !(0..<192).contains(frame.map.map))
        Button("Graphics shelf",systemImage:"square.grid.3x3") {
          graphicsShelf = true
          if shelfMode == .hidden { shelfMode = .auto }
        }
        Button("Sprites library",systemImage:"figure.walk") { openLibrary(.room,.sprites) }
        Menu("Shelf layout") {
          ForEach(ShelfMode.allCases, id: \.self) { option in
            Button {
              shelfMode = option
            } label: {
              Label(option.rawValue, systemImage: shelfMode == option ? "checkmark" : "rectangle")
            }
          }
        }
      }
      Button("Map properties") { propertiesOpen = true }
          Button("Terrain stamps") { stampsOpen = true }
          Button("Entities") { inspect([]) }
        } else {
          Button("Revert stroke") {
            if canRevert, let pair, let inverse { send(pair,change:inverse,reverting:true) }
          }.disabled(!canRevert)
        }
      } label: { Image(systemName:"wrench.and.screwdriver").frame(width:44,height:44) }
    }
  }

  private var rail: some View {
    ViewThatFits(in:.vertical) {
      VStack(spacing:5) { tools }.fixedSize()
      compactTools
    }
    .padding(4).background(.regularMaterial,in:RoundedRectangle(cornerRadius:17))
    .padding(6).disabled(!inputReady || drawing)
  }

  private func tilePicker(_ frame: PencilFrame) -> some View {
    NavigationStack {
      ScrollView {
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 76))], spacing: 12) {
          ForEach(frame.allTiles, id: \.self) { tile in
            Button {
              chooseBrush(tile)
              choosingTile = false
            } label: {
              VStack(spacing: 4) {
                if let image = frame.tile(tile) {
                  Image(uiImage: image).interpolation(.none).resizable()
                    .frame(width: 52, height: 52)
                }
                Text(String(format: "%03X", tile)).monospacedDigit()
              }
              .padding(6)
              .overlay(RoundedRectangle(cornerRadius: 10)
                .stroke(tile == brush ? Color.accentColor : Color.clear, lineWidth: 3))
            }
            .accessibilityLabel(String(format: "Paint with tile %03X", tile))
            .accessibilityAddTraits(tile == brush ? .isSelected : [])
          }
        }
        .padding()
      }
      .navigationTitle("Tile16")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) { Button("Back") { choosingTile = false } }
      }
    }
  }

  private var modeBinding: Binding<TipMode> {
    Binding(get: { mode }, set: { next in
      mode = next
      armed = next == .brush
      sampleNext = next == .sample
      if next == .select || next == .sample { stamp = nil }
      UISelectionFeedbackGenerator().selectionChanged()
      switch next {
      case .pan: status = "Drag with Pencil or fingers."
      case .brush: status = stamp == nil ? "Pencil paints. Fingers pan." : "Tap to stamp the selection."
      case .sample: status = "Touch a tile to pick it up."
      case .select: status = "Drag a rectangle with Pencil to copy tiles."
      }
    })
  }

  private var modePicker: some View {
    Picker("Pencil",selection:modeBinding) {
      ForEach(TipMode.allCases, id: \.self) { Text($0.rawValue).tag($0) }
    }.pickerStyle(.segmented).frame(minWidth:260, maxWidth:370)
      .disabled(!inputReady || drawing)
  }

  @State private var surfaceIndex = 0
  @State private var surfaceKind: TabletExtraKind?

  private func destinations(_ frame:PencilFrame) -> some View {
    let page = frame.map.map
    return HStack(spacing:6) {
      Button { navigateWorld = true } label: {
        Label(String(format:"Map $%02X",page),systemImage:"map").frame(minHeight:44)
      }
      TabletWorldButtons(selected:page / 64 == 1 ? 1 : 0, backgrounds: { surfaceKind = .overlays }) { bank in
        switchMap(bank * 64 + page % 64)
        fitAfterLoad = true
      }
      Menu { workspaceActions } label: {
        Label("Editors",systemImage:"square.grid.2x2").labelStyle(.iconOnly).frame(width:44,height:44)
      }
    }.font(.subheadline.weight(.medium)).fixedSize(horizontal:true,vertical:false)
      .disabled(!inputReady || drawing)
  }

  private func toolbar(_ frame: PencilFrame, compact: Bool) -> some View {
    let id = pendingBrush ?? brush
    return HStack(spacing:compact ? 2 : 8) {
      Button { dismiss() } label: {
        Image(systemName:restoreLocal ? "folder" : "chevron.left").frame(width:44,height:44)
      }.accessibilityLabel("Project and Mac options").disabled(request != nil || drawing || debounce != nil)
      if apiClient.offline {
        ScrollView(.horizontal,showsIndicators:false) { destinations(frame) }
      }
      if let stamp {
        Button { self.stamp = nil; mode = .pan; armed = false; status = "Selection cleared." } label: {
          if compact { Image(systemName:"xmark.circle").frame(width:44,height:44).accessibilityLabel("Clear stamp") }
          else { Label("\(stamp.width)×\(stamp.height)",systemImage:"xmark.circle").frame(minHeight:44) }
        }.disabled(!inputReady || drawing)
      } else {
        Button { choosingTile = true } label: {
          HStack(spacing:5) {
            if let image = frame.tile(id) {
              Image(uiImage:image).interpolation(.none).resizable().frame(width:32,height:32)
            }
            if !compact && !apiClient.offline { Text(String(format:"Tile16 $%03X",id)).font(.callout.monospacedDigit()) }
          }.frame(minWidth:44,minHeight:44).accessibilityLabel(String(format:"Tile16 $%03X",id))
        }.disabled(!inputReady || drawing)
      }
      if compact {
        Menu {
          Picker("Pencil",selection:modeBinding) {
            ForEach(TipMode.allCases,id:\.self) { Text($0.rawValue).tag($0) }
          }
        } label: {
          Image(systemName: mode == .pan ? "hand.draw" : mode == .brush ? "paintbrush" :
                 mode == .sample ? "eyedropper" : "rectangle.dashed")
            .frame(width:44,height:44).accessibilityLabel("Pencil · " + mode.rawValue)
        }.disabled(!inputReady || drawing)
      } else { modePicker }
      if !apiClient.offline {
      Spacer(minLength:0)
      if !compact {
        VStack(alignment:.leading,spacing:1) {
          Text(String(format:"%@  ·  $%02X", apiClient.live ? "Live" : destination, pendingMap ?? frame.map.map)).bold()
          Text(moving || debounce != nil ? (apiClient.offline ? "Panning…" : "Moving Mac view…") : status).lineLimit(1)
        }.font(.caption).frame(width:230,alignment:.leading)
      } else {
        ViewThatFits(in:.horizontal) {
          Text(String(format:"%@ · $%02X",mode.rawValue,pendingMap ?? frame.map.map))
            .font(.caption.monospacedDigit()).fixedSize()
          EmptyView()
        }
      }
      }
      if apiClient.offline {
        Button {
          graphicsShelf = true
          if shelfMode == .hidden { shelfMode = .auto }
        } label: {
          Image(systemName: graphicsShelf && shelfMode != .hidden ? "square.grid.3x3.fill" : "square.grid.3x3")
            .frame(width:44,height:44)
        }
        .accessibilityLabel("Graphics shelf")
        .disabled(!inputReady || drawing)
        Button { palettePage = frame.map.map } label: {
          Image(systemName:"paintpalette").frame(width:44,height:44)
        }
        .accessibilityLabel("Map palette")
        .disabled(!syncEnabled || !(0..<192).contains(frame.map.map))
        Menu {
          ForEach(ShelfMode.allCases, id: \.self) { option in
            Button {
              shelfMode = option
            } label: {
              Label(option == .auto ? "Auto (Wide → Bottom)" : option.rawValue,
                    systemImage: shelfMode == option ? "checkmark" :
                      (option == .side ? "sidebar.left" : option == .bottom ? "rectangle.bottomthird.inset.filled" : option == .hidden ? "eye.slash" : "sparkles.rectangle.stack"))
            }
          }
          Divider()
          Button("Open Graphics library", systemImage: "square.grid.3x3") { openLibrary(.sheet) }
          Button("Open Sprites library", systemImage: "figure.walk") { openLibrary(.room, .sprites) }
        } label: {
          Image(systemName: shelfMode == .hidden ? "rectangle.badge.plus" :
            shelfMode == .bottom ? "rectangle.bottomthird.inset.filled" : "sidebar.left")
            .frame(width:44,height:44)
        }
        .accessibilityLabel("Shelf layout")
        .disabled(!inputReady || drawing)
        Button { syncDetails = true } label: {
          Image(systemName:syncEnabled ? syncIcon : "ipad").frame(width:44,height:44)
        }
        .accessibilityLabel(syncEnabled ? "Mac sync, " + syncMessage : "Mac sync paused")
        .fullScreenCover(isPresented:$syncDetails) {
          NavigationStack {
            syncPanel(frame.map)
              .navigationTitle("Map sync")
              .navigationBarTitleDisplayMode(.inline)
              .toolbar {
                ToolbarItem(placement:.cancellationAction) { Button("Done") { syncDetails = false } }
                ToolbarItem(placement:.primaryAction) {
                  NavigationLink { StudioMac(page:frame.map.map) } label: {
                    Label("Mac & Sync",systemImage:"desktopcomputer")
                  }
                }
              }
          }
        }
      }
      if !compact { Circle().fill(request != nil || debounce != nil || moving ? Color.orange : Color.teal)
        .frame(width:10,height:10)
        .accessibilityLabel(request != nil || debounce != nil || moving ? "Updating" : "Ready") }
      Menu {
        if apiClient.offline {
          Button("Export page for Mac review") { exportLocal(frame.map) }
        } else { Button("Refresh map", action: refresh) }
        Button("Swap sides") { leftControls.toggle() }
        if apiClient.draft { Button("Match Mac",action:matchMac) }
        Button("Back to Yaze") { dismiss() }
      } label: { Image(systemName:"ellipsis.circle").frame(width:44,height:44) }
      .disabled(!inputReady || drawing)
    }.padding(.horizontal,6)
  }

  var body: some View {
    VStack(spacing: 2) {
        if let frame {
          ViewThatFits(in: .horizontal) {
            toolbar(frame,compact:false).frame(minWidth:apiClient.offline ? 940 : 880).frame(height:48)
            toolbar(frame,compact:true).frame(height:44)
          }
          GeometryReader { geometry in
            let layout = effectiveShelf(for: frame, width: geometry.size.width)
            if geometry.size.width >= 670 {
              switch layout {
              case .side, .auto:
                HStack(spacing: 8) {
                  if !leftControls { shelf(frame,compact:false) }
                  board(frame)
                    .overlay(alignment:leftControls ? .topLeading : .topTrailing) { rail }
                    .overlay(alignment:.bottomLeading) { areaSwitcherPill(frame) }
                  if leftControls { shelf(frame,compact:false) }
                }
              case .bottom:
                VStack(spacing: 6) {
                  board(frame)
                    .overlay(alignment:leftControls ? .topLeading : .topTrailing) { rail }
                    .overlay(alignment:.bottomLeading) { areaSwitcherPill(frame) }
                  shelf(frame,compact:true)
                }
              case .hidden:
                board(frame)
                  .overlay(alignment:leftControls ? .topLeading : .topTrailing) { rail }
                  .overlay(alignment:.bottomLeading) { areaSwitcherPill(frame) }
                  .overlay(alignment:.bottomTrailing) {
                    Button {
                      shelfMode = .auto
                    } label: {
                      Label("Show shelf", systemImage: "sidebar.squares.left")
                        .font(.caption.weight(.semibold))
                        .padding(.horizontal, 12).frame(minHeight: 38)
                        .background(.regularMaterial, in: Capsule())
                    }
                    .padding(10)
                    .accessibilityLabel("Show Tile16 and Graphics shelf")
                  }
              }
            } else {
              VStack(spacing: 8) {
                board(frame)
                  .overlay(alignment:.bottomLeading) { areaSwitcherPill(frame) }
                if layout != .hidden { shelf(frame,compact:true) }
                ViewThatFits(in:.horizontal) {
                  HStack(spacing:4) { tools }.fixedSize()
                  compactTools
                }.disabled(!inputReady || drawing)
              }
            }
          }
          if cursorMode { tileControls }
        } else if request != nil {
          Spacer()
          ProgressView()
          Spacer()
        } else {
          ContentUnavailableView {
            Label("Map paused", systemImage: "pause.circle")
          } description: {
            Text(status)
          } actions: {
            if pair != nil {
              Button("Refresh map", action: refresh).buttonStyle(.borderedProminent).controlSize(.large)
            }
          }
        }
        if frame == nil {
          Button("Back to Yaze") { dismiss() }.frame(minHeight:44)
        }
    }
    .fullScreenCover(isPresented:Binding(get:{ palettePage != nil },set:{ if !$0 { palettePage = nil } })) {
      if let page = palettePage {
        NavigationStack {
          TabletPaletteBrowser(client:apiClient,area:apiClient.area,enabled:syncEnabled,query:.playable(page))
            .toolbar { Button("Done") { palettePage = nil } }
        }
      }
    }
    .fullScreenCover(isPresented:$projectStatus) {
      if let frame { TabletProjectStatus(area:frame.map.map) }
    }
    .fullScreenCover(item:$library,onDismiss:{
      if restoreLocal, let frame { TabletResume.record(frame.map.map,"Overworld") }
    }) { domain in
      if let frame {
        TabletProjectLibrary(client:apiClient,page:frame.map.map,domain:domain,intent:libraryIntent)
      }
    }
    .fullScreenCover(isPresented:$worldToolsOpen) { worldToolsPanel }
    .fullScreenCover(item:$surfaceKind) { kind in
      if let frame {
        TabletExtraMaps(kind:kind,host:frame.map.map,version:region?.version)
      }
    }
    .fullScreenCover(isPresented:$propertiesOpen) {
      if let frame {
        TabletPropertiesPanel(clipboard:$clipboard,page:frame.map.map,area:region) {
          status = "Property draft saved on iPad"
          syncAttempt += 1
        }
      }
    }
    .fullScreenCover(isPresented:$stampsOpen) {
      if let frame {
        TerrainLibrary(frame:frame,selection:stamp) { block in
          stamp = block
          mode = .pan
          armed = false
          status = "Stamp ready. Choose Brush to paint."
        }
      }
    }
    .fullScreenCover(isPresented:$inspecting) { entityBrowser }
    .fullScreenCover(isPresented: $navigateWorld,onDismiss:{ surfaceKind = queuedExtra; queuedExtra = nil }) {
      if let frame {
        NavigationStack {
          WorldNavigator(area:frame.map.map, region:region, extra:{ kind in
            queuedExtra = kind
            navigateWorld = false
          }) { page in
            navigateWorld = false
            if page != frame.map.map {
              switchMap(page)
              fitAfterLoad = true
            }
          }.padding(18).navigationTitle("Overworld")
            .toolbar { Button("Cancel") { navigateWorld = false } }
        }
      }
    }
    .fullScreenCover(isPresented: $choosingTile) {
      if let frame {
        if let atlas = frame.atlas {
          PencilTileWorkbench(atlas:UIImage(cgImage:atlas), count:frame.allTiles.count,
            selected:brush, used:Set(frame.map.tiles), choose:chooseBrush)
        } else { tilePicker(frame) }
      }
    }
    .onAppear {
      if !apiClient.live && apiClient.initialMatch && apiClient.draft {
        apiClient.initialMatch = false
        matchMac()
      } else if frame == nil { refresh() }
    }
    .task(id: "\(syncEnabled)-\(frame?.map.map ?? -1)-\(syncAttempt)") { await syncWhenIdle() }
    .task(id: "\(frame?.map.map ?? -1)-\(region?.version ?? "")") {
      guard apiClient.offline, let page = frame?.map.map,
            let version = region?.version, !version.isEmpty,
            version != spriteThumbsVersion else { return }
      let loaded = await Task.detached(priority: .utility) {
        TabletEntityVisuals.loadSpriteThumbnails(page: page, version: version)
      }.value
      guard !Task.isCancelled else { return }
      spriteThumbs = loaded
      spriteThumbsVersion = version
    }
    .task(id: apiClient.live) { await trackMac() }
    .onChange(of: apiClient.live) { _, _ in halt("Mode changed. Refresh before painting.") }
    .onDisappear {
      // A full-screen tool temporarily hides the canvas. Preserve the session
      // until its owner leaves, including its pending stamp and undo stack.
      if !apiClient.offline && !choosingTile && !navigateWorld && !inspecting && !stampsOpen &&
          !propertiesOpen && !worldToolsOpen && library == nil && surfaceKind == nil &&
          !projectStatus && palettePage == nil && !inspectingSheet {
        halt("Remote closed.")
      }
    }
    .onChange(of: apiClient.practice) { _, _ in halt("Mode changed. Refresh before painting.") }
    .onChange(of: apiClient.draft) { _, _ in halt("Mode changed. Refresh before painting.") }
    .onChange(of: pair) { _, _ in halt("Pairing changed. Refresh before painting.") }
    .onChange(of: scenePhase) { _, phase in
      if apiClient.offline {
        if phase != .active {
          mode = .pan; armed = false; sampleNext = false
        } else if frame == nil && request == nil { refresh() }
      } else if phase != .active { halt("Editing paused.") }
    }
  }
}

// Saved map sources in VRAM order. The animated sheet replaces the first
// 0x800 pixels of BG slot 7, matching OverworldMap::CopyAnimatedSheetIntoSlot7.
struct TabletMapSlots {
  let ids:[Int]
  let animation:Int?
  let page:Int
  let version:String

  init?(page:Int,region:WorldArea?) {
    guard (0..<192).contains(page), let region, region.geometryOnly != true,
          region.valid(for:page), region.version.count == 64,
          region.version.allSatisfy(\.isHexDigit),
          let rows = region.properties?[String(page)],
          let text = rows.first(where:{ $0.key == "static_graphics" })?.detail,
          let animated = rows.first(where:{ $0.key == "animated_gfx" })?.value,
          (0...255).contains(animated) else { return nil }
    let tokens = text.split(whereSeparator: { $0.isWhitespace })
    guard tokens.count == 16, tokens.allSatisfy({ $0.count == 3 && $0.first == "$" }) else { return nil }
    let parsed = tokens.compactMap { UInt8($0.dropFirst(),radix:16) }
    guard parsed.count == 16 else { return nil }
    ids = parsed.map(Int.init)
    self.page = page
    version = region.version
    animation = animated == 0 ? nil : animated
  }

  func key(_ id:Int) -> TabletLibraryKey? {
    guard (1...254).contains(id) else { return nil }
    return .init(kind:"sheet",id:id,variant:id >= 0xDF ? page / 64 : 0,version:version)
  }

  func source(slot:Int,tile:Int) -> TabletLibraryKey? {
    guard ids.indices.contains(slot),(0..<64).contains(tile) else { return nil }
    if slot == 7, tile < 32, let animation { return key(animation) }
    return key(ids[slot])
  }
}

private struct TabletMapGraphics: View {
  let client:YazePencilClient
  let slots:TabletMapSlots
  let enabled:Bool
  let compact:Bool
  @Binding var inspectingSheet:Bool
  var openPalette: (() -> Void)? = nil
  @State private var images = [Int:UIImage]()
  @State private var loading = false
  @State private var failed = false
  @State private var attempt = 0
  @State private var selection:Selection?
  private struct Selection:Identifiable {
    let key:TabletLibraryKey
    let tile:Int
    var id:String { key.filename + "-\(tile)" }
  }

  @MainActor private func load() async {
    loading = true
    failed = false
    defer { loading = false }
    var seen = Set<Int>()
    var requests = [TabletLibraryKey]()
    for id in slots.ids + [slots.animation].compactMap({ $0 }) {
      guard let key = slots.key(id), seen.insert(id).inserted else { continue }
      if let packet = try? client.cachedLibrary(key,page:slots.page),
         packet.sheetChecked == true,let data = packet.image,let image = UIImage(data:data) {
        images[id] = image
      } else { requests.append(key) }
    }
    guard enabled else { failed = !requests.isEmpty; return }
    for key in requests {
      guard !Task.isCancelled, client.area == slots.page, client.offline else { return }
      do {
        let packet = try await client.fetchLibrary(key,page:slots.page)
        try Task.checkCancellation()
        guard packet.sheetChecked == true, let bytes = packet.image,
              let image = UIImage(data:bytes) else { failed = true; continue }
        images[key.id] = image
      } catch is CancellationError { return }
      catch {
        if Task.isCancelled { return }
        failed = true
        if error is URLError || (error as? YazePencilError) == .stale { return }
      }
    }
  }

  @ViewBuilder private func strip(_ id:Int) -> some View {
    if let image = images[id] {
      Image(uiImage:image).resizable().interpolation(.none).aspectRatio(4,contentMode:.fit)
    } else {
      Rectangle().fill(.quaternary).aspectRatio(4,contentMode:.fit)
        .overlay { Text(slots.key(id) == nil ? "Unresolved" : loading ? "…" : "Unavailable").font(.caption2) }
    }
  }

  private func select(_ slot:Int,_ tile:Int) {
    guard let key = slots.source(slot:slot,tile:tile), images[key.id] != nil else { return }
    selection = Selection(key:key,tile:tile)
    inspectingSheet = true
  }

  private func row(_ slot:Int) -> some View {
    let id = slots.ids[slot]
    let name = String(format:slot < 8 ? "BG %d" : "OBJ %d",slot % 8)
    return VStack(spacing:2) {
      HStack {
        Text(name)
        Spacer()
        if slot == 7,let animation = slots.animation {
          Text(String(format:"Anim $%02X /",animation))
        }
        Text(String(format:"$%02X",id))
      }.font(.caption.monospacedDigit()).foregroundStyle(.secondary)
      strip(id)
        .overlay(alignment:.top) {
          if slot == 7,let animation = slots.animation {
            strip(animation).background(Color(uiColor:.systemBackground))
              .mask(alignment:.top) { GeometryReader { g in Rectangle().frame(height:g.size.height/2) } }
          }
        }
        .contentShape(Rectangle())
        .onTapGesture { point in
          let side = CGFloat(256)/16
          let x = min(15,max(0,Int(point.x/side)))
          let y = min(3,max(0,Int(point.y/side)))
          select(slot,y*16+x)
        }
        .accessibilityElement(children:.ignore)
        .accessibilityLabel(name + String(format:", sheet $%02X",id))
        .accessibilityAddTraits(.isButton)
        .accessibilityAction { select(slot,slot == 7 ? 32 : 0) }
    }.frame(width:256)
  }

  var body: some View {
    VStack(spacing:4) {
      HStack(spacing:6) {
        Text("Sheet slots · Gray").font(.caption)
        Spacer()
        if let openPalette {
          Button("Palette", systemImage: "paintpalette", action: openPalette)
            .font(.caption.weight(.semibold))
            .labelStyle(.iconOnly)
            .accessibilityLabel("Map palette")
            .disabled(!enabled)
        }
        if loading { ProgressView().controlSize(.small) }
        else if failed && enabled { Button("Retry") { attempt += 1 } }
        else if !enabled { Text("Offline").font(.caption) }
      }.frame(width:256)
      ScrollView(compact ? .horizontal : .vertical) {
        if compact {
          LazyHStack(spacing:12) { ForEach(0..<16,id:\.self) { row($0) } }
        } else {
          LazyVStack(spacing:9) { ForEach(0..<16,id:\.self) { row($0) } }
        }
      }
    }
    .task(id:"\(enabled)-\(attempt)") { await load() }
    .fullScreenCover(item:$selection,onDismiss:{ inspectingSheet = false }) { item in
      NavigationStack {
        TabletLibraryPreview(client:client,page:slots.page,enabled:enabled,key:item.key,tile:item.tile,
                             closeSheet: { selection = nil })
          .environment(\.studioPage, slots.page)
      }
    }
  }
}

enum TabletExtraKind:String,Identifiable {
  case overlays = "Overlays", minish = "Minish"
  var id:String { rawValue }
}

struct TabletExtraPack:Decodable {
  let version,anchor:String
  let overlays:[Page]
  let minishPreview:Data
  let nestAtlas:Data?
  struct Page:Decodable {
    let source:Int
    let aliases,hosts:[Int]
    let preview:Int
    let tiles:[Int]
    let atlas:Data
    // Keep 911 draft filenames and paired receipts stable across preview changes.
    var legacyAtlas:Data? = nil
    var identityAtlas:Data { legacyAtlas ?? atlas }
    var title:String {
      if source == 0xC0 && legacyAtlas != nil { return "$C0 · Shrine of Wisdom nest" }
      let ids = ([source]+aliases.filter { $0 != source }).map { String(format:"$%02X",$0) }.joined(separator:" / ")
      return source == 0x96 ? ids + " · Biggoron" : ids
    }
  }
  func pages(_ kind:TabletExtraKind) -> [Page] {
    if kind == .overlays { return overlays }
    return (192...207).map {
      if $0 == 0xC0, let nestAtlas {
        return Page(source:$0,aliases:[$0],hosts:[],preview:0,
                    tiles:Array(repeating:0xC82,count:1024),atlas:nestAtlas,legacyAtlas:minishPreview)
      }
      return Page(source:$0,aliases:[$0],hosts:[],preview:0x93,tiles:Array(repeating:0,count:1024),atlas:minishPreview)
    }
  }
}

// A local edit never calls terrain sync. Alias IDs share one source document.
struct TabletExtraDraft: Codable {
  let identity:String
  var tiles:[Int]
  var past = [[YazePencilChange.Cell]]()
  var future = [[YazePencilChange.Cell]]()

  mutating func stroke(_ indices:Set<Int>,tile:Int) {
    guard (0..<4096).contains(tile) else { return }
    let cells = indices.sorted().compactMap { i -> YazePencilChange.Cell? in
      guard tiles.indices.contains(i),tiles[i] != tile else { return nil }
      return .init(x:i%32,y:i/32,before:tiles[i],after:tile)
    }
    guard !cells.isEmpty else { return }
    for c in cells { tiles[c.index] = c.after }
    past.append(cells)
    if past.count > 100 { past.removeFirst() }
    future.removeAll()
  }
  mutating func replay(undo:Bool) {
    guard let cells = undo ? past.last : future.last,
          cells.allSatisfy({ tiles.indices.contains($0.index) && tiles[$0.index] == (undo ? $0.after : $0.before) }) else { return }
    for c in cells { tiles[c.index] = undo ? c.before : c.after }
    if undo { future.append(past.removeLast()) } else { past.append(future.removeLast()) }
  }
  func store(_ file:URL,baseline:Data?) throws -> Data {
    let manager = FileManager.default
    try manager.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
    let current = manager.fileExists(atPath:file.path) ? try Data(contentsOf:file) : nil
    guard current == baseline else { throw YazePencilError.stale }
    let data = try JSONEncoder().encode(self)
    try data.write(to:file,options:.atomic)
    return data
  }
}

struct TabletExtraMaps:View {
  let kind:TabletExtraKind
  let host:Int
  let version:String?
  @Environment(\.dismiss) private var dismiss
  @State private var pages = [TabletExtraPack.Page]()
  @State private var index = 0
  @State private var drawing = false
  @State private var message = "Loading…"
  @State private var revision = ""
  @State private var anchor = ""

  var body:some View {
    NavigationStack {
      if pages.indices.contains(index) {
        let item = pages[index]
        TabletExtraEditor(pages:pages,index:$index,anchor:anchor,revision:revision,kind:kind,host:host,drawing:$drawing)
          .toolbar {
            ToolbarItem(placement:.principal) {
              Menu {
                Picker(kind.rawValue,selection:$index) {
                  ForEach(pages.indices,id:\.self) { i in Text(pages[i].title).tag(i) }
                }
              } label: { Label(kind.rawValue + " " + item.title,systemImage:"chevron.down") }
                .disabled(drawing)
            }
            ToolbarItem(placement:.confirmationAction) { Button("Done") { dismiss() }.disabled(drawing) }
          }
      } else {
        Text(message).padding().toolbar { Button("Done") { dismiss() } }
      }
    }.interactiveDismissDisabled(drawing)
      .task {
        guard let data = NSDataAsset(name:"WorldSurfaces")?.data,
              let pack = try? JSONDecoder().decode(TabletExtraPack.self,from:data),
              let local = try? TabletWorldPage.source(host), local.base == pack.anchor else {
          message = "No map snapshot for this project."; return
        }
        revision = pack.version
        anchor = pack.anchor
        pages = pack.pages(kind)
        index = pages.firstIndex { $0.hosts.contains(host) } ?? 0
      }
      .safeAreaInset(edge:.bottom) {
        if !revision.isEmpty && version != revision { Text("Offline snapshot · " + revision.prefix(8)).font(.caption) }
      }
  }
}

private struct TabletSurfaceTransfer: Codable, Transferable {
  let identity: String
  let host: Int
  let aliases: [Int]
  let tiles: [Int]

  static var transferRepresentation: some TransferRepresentation {
    CodableRepresentation(contentType: .json)
      .suggestedFileName { "Yaze-" + String(format:"%02X", $0.aliases.first ?? 0) + ".json" }
  }
}

private struct TabletExtraEditor:View {
  let pages:[TabletExtraPack.Page]
  @Binding var index:Int
  let anchor,revision:String
  let kind:TabletExtraKind
  let host:Int
  private var page:TabletExtraPack.Page { pages[index] }
  private var identity:String { identities[index] }
  @State private var identities = [String]()
  @State private var images = [UIImage]()
  @State private var layer = 0
  @State private var previewHost = 0
  @State private var saving = false
  @State private var receipt = ""
  @Binding var drawing:Bool
  @State private var draft:TabletExtraDraft?
  @State private var baseline:Data?
  @State private var frame:PencilFrame?
  @State private var mode = TipMode.pan
  @State private var brush = 0
  @State private var all = false
  @State private var issue = ""
  @State private var serial = 0

  private var file:URL { location(identity) }
  private func location(_ identity:String) -> URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/SurfaceDrafts")
      .appendingPathComponent(TabletWorldPage.digest(Data(identity.utf8)) + ".json")
  }

  private func render(_ value:TabletExtraDraft, at slot:Int) throws -> PencilFrame {
    let page = pages[slot], identity = identities[slot]
    guard value.identity == identity,value.tiles.count == 1024,
          value.tiles.allSatisfy({ (0..<4096).contains($0) }),
          let atlas = UIImage(data:page.atlas)?.cgImage,atlas.width == 128,atlas.height == 8192 else {
      throw YazePencilError.invalid
    }
    var images = [Int:UIImage]()
    for tile in Set(value.tiles) {
      guard let pixels = atlas.cropping(to:CGRect(x:tile%8*16,y:tile/8*16,width:16,height:16)) else { throw YazePencilError.invalid }
      images[tile] = UIImage(cgImage:pixels)
    }
    let format = UIGraphicsImageRendererFormat()
    format.scale = 1
    let png = UIGraphicsImageRenderer(size:CGSize(width:512,height:512),format:format).pngData { context in
      context.cgContext.interpolationQuality = .none
      for (i,tile) in value.tiles.enumerated() {
        images[tile]?.draw(in:CGRect(x:i%32*16,y:i/32*16,width:16,height:16))
      }
    }
    return try PencilFrame(.init(target:identity,revision:UUID().uuidString,map:slot,brush:brush,
      tiles:value.tiles,png:png,atlas:page.atlas,tileCount:4096))
  }

  private func apply(_ action:(inout TabletExtraDraft)->Void) {
    guard var next = draft else { return }
    action(&next)
    do {
      let nextFrame = try render(next,at:index)
      baseline = try next.store(file,baseline:baseline)
      draft = next
      frame = nextFrame
      images[index] = nextFrame.image
      composite()
      receipt = ""
      issue = ""
    } catch { issue = "Couldn’t save. Reopen this page to check the draft." }
  }

  private func palette(_ frame:PencilFrame) -> some View {
    let ids = all ? frame.allTiles : Array(Set(frame.map.tiles+[brush])).sorted()
    return VStack {
      Button(all ? "Used tiles" : "All Tile16") { all.toggle() }.buttonStyle(.bordered)
      ScrollView {
        LazyVGrid(columns:[GridItem(.adaptive(minimum:44),spacing:2)],spacing:2) {
          ForEach(ids,id:\.self) { id in
            Button { brush = id; mode = .brush } label: {
              if let image = frame.tile(id) {
                Image(uiImage:image).interpolation(.none).resizable().frame(width:44,height:44)
                  .overlay(Rectangle().strokeBorder(brush == id ? Color.mint : Color.clear,lineWidth:3))
              }
            }.buttonStyle(.plain).accessibilityLabel(String(format:"Tile $%03X",id))
          }
        }
      }
    }.disabled(drawing)
  }

  private func composite() {
    guard let frame, images.indices.contains(index) else { return }
    images[index] = frame.image
    guard layer != 0, page.hosts.contains(previewHost),
          let map = TabletWorldPage.preview(previewHost) else { return }
    let format = UIGraphicsImageRendererFormat()
    format.scale = 1
    let rect = CGRect(x:0,y:0,width:512,height:512)
    images[index] = UIGraphicsImageRenderer(size:rect.size,format:format).image { context in
      context.cgContext.interpolationQuality = .none
      let above = layer == 1
      (above ? map : frame.image).draw(in:rect)
      (above ? frame.image : map).draw(in:rect,blendMode:.normal,alpha:0.65)
    }
  }

  private func openPage(_ slot:Int) throws -> (TabletExtraDraft,Data?,PencilFrame) {
    let key = identities[slot], url = location(key)
    let bytes = FileManager.default.fileExists(atPath:url.path) ? try Data(contentsOf:url) : nil
    let value = try bytes.map { try JSONDecoder().decode(TabletExtraDraft.self,from:$0) }
      ?? TabletExtraDraft(identity:key,tiles:pages[slot].tiles)
    return (value,bytes,try render(value,at:slot))
  }

  private func selectPage() {
    do {
      if images.isEmpty {
        identities = pages.map { [anchor,revision,kind.rawValue,String($0.source),TabletWorldPage.digest($0.identityAtlas)].joined(separator:"-") }
        images = pages.indices.map { (try? openPage($0).2.image) ?? UIImage() }
      }
      let (value,bytes,image) = try openPage(index)
      previewHost = page.hosts.contains(host) ? host : page.preview
      if page.hosts.isEmpty { layer = 0 }
      brush = value.tiles.first(where:{ $0 != 0 }) ?? 0
      all = Set(value.tiles).count < 8
      draft = value
      baseline = bytes
      frame = image
      receipt = ""
      issue = ""
      composite()
    } catch {
      frame = nil
      draft = nil
      issue = "Unable to open this page. The saved draft is unchanged."
    }
  }

  private func save(_ value:TabletExtraDraft) {
    let transfer = TabletSurfaceTransfer(identity:identity,host:host,aliases:page.aliases,tiles:value.tiles)
    let key = identity
    saving = true; drawing = true
    receipt = "Saving…"
    Task { @MainActor in
      defer { saving = false; drawing = false }
      do {
        struct Packet:Encodable { let anchor:String; let surfaceV1:TabletSurfaceTransfer; let previous:String }
        struct Reply:Decodable { let identity:String; let tiles:[Int]; let status:String; let revision:String }
        let storage = "TabletSurface." + TabletWorldPage.digest(Data(key.utf8))
        let packet = Packet(anchor:anchor,surfaceV1:transfer,previous:UserDefaults.standard.string(forKey:storage) ?? "")
        let bytes = try await YazePencilClient().call("world",body:JSONEncoder().encode(packet),pageID:host)
        let result = try JSONDecoder().decode(Reply.self,from:bytes)
        guard result.identity == key, result.tiles == value.tiles else { throw YazePencilError.invalid }
        UserDefaults.standard.set(result.revision,forKey:storage)
        receipt = result.status
      } catch YazePencilError.stale { receipt = "Mac changed · local draft kept" }
      catch { receipt = "Mac unavailable · local draft kept" }
    }
  }

  private func grid(_ f:PencilFrame) -> some View {
    PencilSurface(frame:f,world:true,live:false,offline:false,region:nil,pins:[],proposals:[],
      inspect:{_ in},neighborRevision:0,canNavigate:!drawing && !saving,moving:{_ in},moved:{_,_ in},
      switchMap:{ index = $0 },pendingMap:nil,brush:brush,pending:nil,mode:mode,stamp:nil,selected:{_,_ in},
      cursor:nil,enabled:mode != .pan && !saving,navigation:.fit,serial:serial,
      sampled:{ brush = f.map.tiles[$0]; mode = .brush },
      stroke:{ cells in apply { $0.stroke(cells,tile:brush) } },drawing:{ drawing = $0 },
      extraImages:images,extraLabels:pages.map { String(format:"$%02X",$0.source) })
  }

  var body:some View {
    VStack(spacing:6) {
      if let frame,let draft {
        HStack {
          Picker("Tool",selection:$mode) {
            Text("Pan").tag(TipMode.pan)
            Text("Brush").tag(TipMode.brush)
            Text("Sample").tag(TipMode.sample)
          }.pickerStyle(.segmented).frame(maxWidth:320)
          Button("Undo",systemImage:"arrow.uturn.backward") { apply { $0.replay(undo:true) } }.disabled(draft.past.isEmpty)
          Button("Redo",systemImage:"arrow.uturn.forward") { apply { $0.replay(undo:false) } }.disabled(draft.future.isEmpty)
          Button("Fit",systemImage:"arrow.up.left.and.arrow.down.right") { serial += 1 }
        }.labelStyle(.iconOnly).buttonStyle(.bordered).disabled(drawing)
        GeometryReader { g in
          if g.size.width >= 580 {
            HStack { grid(frame); palette(frame).frame(width:194) }
          } else {
            VStack { grid(frame); palette(frame).frame(height:154) }
          }
        }
        HStack {
          Text(String(format:"Tile $%03X",brush))
          if !page.hosts.isEmpty {
            Picker("Layer",selection:$layer) {
              Text("BG").tag(0)
              Text("Above").tag(1)
              Text("Below").tag(2)
            }.pickerStyle(.segmented).frame(maxWidth:230)
            Menu(String(format:"Host $%02X",previewHost)) {
              ForEach(page.hosts,id:\.self) { id in
                Button(String(format:"Map $%02X",id)) { previewHost = id }
              }
            }
          }
          Spacer()
          Text(receipt).font(.caption)
          Button("Save to Mac",systemImage:"desktopcomputer") { save(draft) }
            .buttonStyle(.borderedProminent).disabled(baseline == nil)
          ShareLink(item:TabletSurfaceTransfer(identity:identity,host:host,aliases:page.aliases,tiles:draft.tiles),
                    preview:SharePreview(page.title)) { Image(systemName:"square.and.arrow.up") }
            .disabled(baseline == nil).accessibilityLabel("Export copy")
        }.disabled(drawing || saving)
      }
      if !issue.isEmpty { Text(issue).foregroundStyle(.orange) }
    }.padding(.horizontal,10)
      .disabled(saving)
      .onAppear { selectPage() }
      .onChange(of:index) { old,_ in
        if images.indices.contains(old), let frame { images[old] = frame.image }
        selectPage()
      }
      .onChange(of:layer) { _,_ in composite() }
      .onChange(of:previewHost) { _,_ in composite() }
  }
}
