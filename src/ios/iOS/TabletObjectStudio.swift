import Foundation
import CryptoKit
import SwiftUI

// A revision's sheet raster is shared by every occurrence and palette row.
// Room overrides remain scoped to their original room and entrance.
struct TabletPainting {
  static var folder:URL { URL.applicationSupportDirectory.appendingPathComponent("Yaze/ObjectArt") }
  typealias Cell = TabletLibraryData.Art.Cell
  typealias Page = TabletLibraryData.Art.Page
  typealias Sheets = [String:Data]
  struct Draft: Codable {
    var sheets: Sheets = [:]
    var ideas: [Idea] = []
  }
  struct Idea: Codable, Identifiable {
    var id: UUID
    var room, entrance, index, x, y: Int
    var note: String
    var png: Data
    var targetKind = "dungeonRoom"
    var sourceKind = "roomObject"
    var sourceRoom, sourceEntrance, sourceOccurrence: Int?
    var sourceRevision = ""
    var sourceSheets = [String]()
  }
  struct Binding {
    let page: Page
    let key: String
    let limit: Int
    let digest: String
    func color(_ ink:Int, tile:Int) -> Int {
      ink > 0 && ink < 8 && page.upper?.contains(tile) == true ? ink + 8 : ink
    }
  }
  struct Hit {
    let cell: Cell
    let binding: Binding
    let offset: Int
  }
  let room: TabletLibraryKey
  let occurrence: Int
  let cells: [Cell]
  let bindings: [Binding]
  let left, top, width, height: Int
  let original: Sheets
  private let file: URL
  private var baseline: Data?
  private(set) var draft: Draft
  private(set) var pixels: Sheets
  private(set) var saved: Sheets
  private var history: [Sheets] = []
  private var future: [Sheets] = []
  private var before: Sheets?
  private var last: (Int,Int)?
  var dirty: Bool { pixels != saved }
  var canUndo: Bool { !history.isEmpty }
  var canRedo: Bool { !future.isEmpty }
  var changed: [String] {
    Set(cells.map { bindings[$0.page].key }).filter { pixels[$0] != original[$0] }.sorted()
  }

  init(data:TabletLibraryData, key:TabletLibraryKey, object:TabletLibraryData.Object, folder:URL) throws {
    guard !data.artwork(for:object,key:key).isEmpty, let art=data.art,
          let assembly=art.assembly, assembly.count == data.objects?.count,
          assembly.indices.contains(object.index), let sources=art.sheets,
          !assembly[object.index].isEmpty else { throw CocoaError(.fileReadCorruptFile) }
    room=key
    occurrence=object.index
    let records=assembly[object.index]
    var map=[Binding](), raw=Sheets()
    for page in art.pages {
      guard let index=page.backing, sources.indices.contains(index), page.colors.count == 16,
            (0...255).contains(page.sheet), (0..<8).contains(page.row) else {
        throw CocoaError(.fileReadCorruptFile)
      }
      let source=sources[index]
      let hash=SHA256.hash(data:source.indices).map { String(format:"%02x",$0) }.joined()
      guard source.indices.count == 4096, [3,7,15].contains(source.limit),
            source.indices.allSatisfy({ $0 <= source.limit }), hash == source.fingerprint
      else { throw CocoaError(.fileReadCorruptFile) }
      let scope=page.window == "Room override" ? "room-\(key.id)-\(key.variant)" : page.window
      let identifier="\(scope)-\(page.sheet)-\(hash)"
      map.append(Binding(page:page,key:identifier,limit:source.limit,digest:hash))
      raw[identifier]=source.indices
    }
    // Last write owns the entire Tile8, including its transparent pixels.
    var owners=[Int:Cell]()
    for c in records {
      guard map.indices.contains(c.page), (0..<64).contains(c.x), (0..<64).contains(c.y),
            (0..<64).contains(c.tile), (0..<4).contains(c.flip), (0...2).contains(c.layer)
      else { throw CocoaError(.fileReadCorruptFile) }
      owners[(c.layer == 1 ? 4096 : 0) + c.y*64+c.x]=c
    }
    let ordered=owners.keys.sorted().compactMap { owners[$0] }
    cells=ordered
    bindings=map
    left=ordered.map(\.x).min()!
    top=ordered.map(\.y).min()!
    width=(ordered.map(\.x).max()! - left + 1)*8
    height=(ordered.map(\.y).max()! - top + 1)*8
    original=raw
    file=folder.appendingPathComponent(key.version+".json")
    draft=Draft(); pixels=raw; saved=raw
    try restoreSheets()
  }

  init(sheet packet: TabletLibraryData, folder: URL) throws {
    let selected = try TabletSelectedSheet(packet: packet)
    room = .init(kind:"sheet", id:packet.id, variant:packet.variant, version:packet.version)
    occurrence = -1
    cells = []
    bindings = [Binding(page:packet.art!.pages[0], key:selected.key,
                        limit:selected.limit, digest:selected.fingerprint)]
    left=0; top=0; width=128; height=32
    original=[selected.key:selected.indices]
    file=folder.appendingPathComponent(packet.version+".json")
    draft=Draft(); pixels=original; saved=original
    try restoreSheets()
  }

  // Indexed PNGs never enter a ROM sheet window. This binding provides the
  // same canvas and selection tools, and permits detached studies only.
  init(spriteArt: Data, digest: String, version: String, colors: [Int], folder: URL) throws {
    guard [4096, 8192, 12288].contains(spriteArt.count), spriteArt.allSatisfy({ $0 < 16 }),
          colors.count == 16, colors.allSatisfy({ (0...0xffffff).contains($0) }),
          [digest,version].allSatisfy({ $0.count == 64 && $0.allSatisfy(\.isHexDigit) })
    else { throw SheetFailure.ambiguous }
    room = .init(kind:"spriteDrawing", id:-1, variant:0, version:version)
    occurrence = -1
    cells = []
    let key = "npc-" + digest
    let page = Page(reserved:true,clearance:nil,owner:"Indexed artwork",backing:0,upper:nil,
                    slot:0,sheet:-1,row:0,frame:nil,window:"Sprite artwork",
                    colors:colors,image:Data())
    bindings = [Binding(page:page,key:key,limit:15,digest:digest)]
    left=0; top=0; width=128; height=spriteArt.count / 128
    original=[key:spriteArt]
    file=folder.appendingPathComponent(version+".json")
    draft=Draft(); pixels=original; saved=original
  }

  private mutating func restoreSheets() throws {
    let raw=original, map=bindings
    baseline=try Self.read(file)
    draft=try baseline.map { try JSONDecoder().decode(Draft.self,from:$0) } ?? Draft()
    var loaded=raw
    for b in map {
      if let saved=draft.sheets[b.key] {
        guard saved.count == 4096, saved.allSatisfy({ $0 <= b.limit }) else {
          throw CocoaError(.fileReadCorruptFile)
        }
        loaded[b.key]=saved
      }
    }
    pixels=loaded
    saved=loaded
  }

  private static func read(_ url:URL) throws -> Data? {
    do { return try Data(contentsOf:url) }
    catch CocoaError.fileReadNoSuchFile { return nil }
  }

  func hit(_ x:Int,_ y:Int) -> Hit? {
    guard x>=0, y>=0, x<width, y<height else { return nil }
    var fallback: Hit?
    for cell in cells where cell.x == left+x/8 && cell.y == top+y/8 {
      let b=bindings[cell.page]
      let hit=Hit(cell:cell,binding:b,offset:cell.offset(x%8,y%8))
      if (before ?? pixels)[b.key]![hit.offset] != 0 { return hit }
      if fallback == nil { fallback=hit }
    }
    return fallback
  }

  func uses(_ hit:Hit) -> Int {
    cells.filter { bindings[$0.page].key == hit.binding.key && $0.tile == hit.cell.tile }.count
  }

  mutating func draw(_ x:Int,_ y:Int,ink:Int) {
    guard (0..<width).contains(x), (0..<height).contains(y) else { last=nil; return }
    if before == nil { before=pixels }
    let (a,b)=last ?? (x,y)
    let steps=max(1,max(abs(x-a),abs(y-b)))
    for n in 1...steps {
      guard let h=hit(a+(x-a)*n/steps,b+(y-b)*n/steps),
            (0...h.binding.limit).contains(ink) else { continue }
      pixels[h.binding.key]![h.offset]=UInt8(ink)
    }
    last=(x,y)
  }
  mutating func editSheet(page: Int, selection: SheetRect, clip: SheetClip, transparent: Bool) throws {
    let update = try sheetUpdate(page: page, selection: selection, clip: clip, transparent: transparent)
    endStroke()
    before = pixels
    pixels[bindings[page].key] = update
    endStroke()
  }
  mutating func breakStroke() { last = nil }
  mutating func cancelStroke() {
    if let before { pixels = before }
    before = nil
    last = nil
  }
  mutating func endStroke() {
    if let before, before != pixels {
      history.append(before)
      if history.count>64 { history.removeFirst() }
      future.removeAll()
    }
    before=nil
    last=nil
  }
  mutating func undo() {
    endStroke()
    if let prior=history.popLast() { future.append(pixels); pixels=prior }
  }
  mutating func redo() {
    if let next=future.popLast() { history.append(pixels); pixels=next }
  }

  // Atomically commit all touched sheets together, or keep the edit in memory.
  mutating func save(idea:Idea? = nil) throws {
    guard room.kind != "spriteDrawing" else { throw SheetFailure.protectedSource }
    endStroke()
    guard try Self.read(file) == baseline else { throw CocoaError(.fileWriteFileExists) }
    var next=draft
    if var idea {
      idea.sourceRoom=room.id; idea.sourceEntrance=room.variant; idea.sourceOccurrence=occurrence
      idea.sourceRevision=room.version
      idea.sourceSheets=Set(cells.map { bindings[$0.page].key }).sorted()
      if let at=next.ideas.firstIndex(where:{ $0.id==idea.id }) { next.ideas[at]=idea }
      else { next.ideas.append(idea) }
    } else {
      for (key,raster) in pixels where raster != saved[key] {
        next.sheets[key] = raster == original[key] ? nil : raster
      }
    }
    let bytes=try JSONEncoder().encode(next)
    try FileManager.default.createDirectory(at:file.deletingLastPathComponent(),withIntermediateDirectories:true)
    try bytes.write(to:file,options:.atomic)
    baseline=bytes
    draft=next
    if idea == nil { saved=pixels }
  }

  static func rgba(_ word:Int) -> UInt32 {
    func expand(_ v:Int) -> UInt32 { UInt32(((v&31)<<3) | ((v&31)>>2)) }
    return expand(word) | (expand(word>>5)<<8) | (expand(word>>10)<<16) | 0xff000000
  }

  func raster(rows:[Int:[Int]] = [:]) -> [UInt32] {
    var image=[UInt32](repeating:0,count:width*height)
    for cell in cells.reversed() {
      let b=bindings[cell.page], data=pixels[b.key]!
      let colors=(0...b.limit).map { Self.rgba((rows[b.page.row] ?? b.page.colors)[b.color($0,tile:cell.tile)]) }
      for y in 0..<8 {
        let start=((cell.y-top)*8+y)*width+(cell.x-left)*8
        for x in 0..<8 {
          let value=Int(data[cell.offset(x,y)])
          if value != 0 { image[start+x]=colors[value] }
        }
      }
    }
    return image
  }
}

extension TabletPainting {
  struct Change: Codable {
    let page, tile, sheet: Int
    let window, fingerprint: String
    let after: Data
  }

  struct Proposal: Codable {
    let room: TabletLibraryKey
    let occurrence: Int
    let changes: [Change]
  }

  // Only send tiles used by this placement. Other offline work stays local.
  func proposal() -> Proposal {
    var changes=[Change](), seen=Set<String>()
    for cell in cells {
      let b=bindings[cell.page]
      guard seen.insert("\(b.key):\(cell.tile)").inserted else { continue }
      let offsets=(0..<64).map { (cell.tile/16*8+$0/8)*128 + cell.tile%16*8 + $0%8 }
      let bytes=saved[b.key]!, base=original[b.key]!
      if offsets.contains(where:{ bytes[$0] != base[$0] }) {
        changes.append(Change(page:cell.page,tile:cell.tile,sheet:b.page.sheet,
                              window:b.page.window,fingerprint:b.digest,
                              after:Data(offsets.map { bytes[$0] })))
      }
    }
    return Proposal(room:room,occurrence:occurrence,changes:changes)
  }
}

// MARK: - Canvas
func studioImage(_ pixels:[UInt32], _ width:Int,_ height:Int) -> CGImage? {
  let bytes=pixels.withUnsafeBytes { Data($0) }
  guard let provider=CGDataProvider(data:bytes as CFData) else { return nil }
  return CGImage(width:width,height:height,bitsPerComponent:8,bitsPerPixel:32,
    bytesPerRow:width*4,space:CGColorSpaceCreateDeviceRGB(),
    bitmapInfo:CGBitmapInfo(rawValue:CGImageAlphaInfo.last.rawValue),
    provider:provider,decode:nil,shouldInterpolate:false,intent:.defaultIntent)
}

extension TabletPainting {
  var image:CGImage? { studioImage(raster(),width,height) }
  func sheetImage(_ b:Binding, assembled:Bool=false, source bytes:Data?=nil) -> CGImage? {
    guard let source=bytes ?? pixels[b.key], source.count == 4096,
          bytes == nil || source.allSatisfy({ Int($0) <= b.limit }) else { return nil }
    let result=source.enumerated().map { i, value -> UInt32 in
      let tile=i/1024*16 + i%128/8
      if assembled && b.page.frame == nil && ((b.page.slot==6 && tile>=48) || (b.page.slot==7 && tile<16)) { return 0 }
      return value == 0 ? 0 : Self.rgba(b.page.colors[b.color(Int(value),tile:tile)])
    }
    return studioImage(result,128,32)
  }
}

// Resolve only final tilemap entries that reproduce the saved native image.
struct StudioRoom {
  static func priorityFile(_ key: TabletLibraryKey) -> URL {
    TabletPainting.folder.appendingPathComponent("Priority/\(key.version)-\(key.id)-\(key.variant).json")
  }

  struct Layer {
    let cell:TabletPainting.Cell
    let key:String
    let colors:[Int]
    let high:Bool
  }
  struct Pair {
    let upper,lower:Layer?
    let index:Int
    var priorityKey:String { String(index) }
  }
  let original:[UInt32]
  let mode:Int
  var pairs=[Pair]()
  var skipped=0

  init?(_ data:TabletLibraryData,_ model:TabletPainting) {
    guard let art=data.art, let words=art.finalWords, words.count==16384,
          let mode=art.merge, let png=data.image, let cg=UIImage(data:png)?.cgImage,
          cg.width==512,cg.height==512 else { return nil }
    self.mode=mode
    var rgba=[UInt32](repeating:0,count:512*512)
    let ok=rgba.withUnsafeMutableBytes { raw -> Bool in
      guard let context=CGContext(data:raw.baseAddress,width:512,height:512,bitsPerComponent:8,
        bytesPerRow:2048,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue)
      else { return false }
      context.draw(cg,in:CGRect(x:0,y:0,width:512,height:512))
      return true
    }
    guard ok else { return nil }
    original=rgba
    func layer(_ word:Int,_ i:Int,_ n:Int) -> Layer? {
      let char=word&511, animated=(432..<464).contains(char)
      guard word&512==0,let p=model.bindings.firstIndex(where:{
        $0.page.slot==char/64 && $0.page.row==(word>>10)&7 && ($0.page.frame != nil)==animated
      }) else { return nil }
      let b=model.bindings[p]
      let tile=animated ? (b.page.frame ?? 0)*16 + char%16 : char%64
      let cell=TabletPainting.Cell(x:i%64,y:i/64,page:p,tile:tile,flip:word>>14,layer:n)
      return Layer(cell:cell,key:b.key,colors:(0...b.limit).map { b.page.colors[b.color($0,tile:tile)] },
                   high:word&8192 != 0)
    }
    for i in 0..<4096 {
      let a=Int(words[i*4])+256*Int(words[i*4+1])
      let b=Int(words[i*4+2])+256*Int(words[i*4+3])
      let pair=Pair(upper:layer(a,i,0),lower:layer(b,i,1),index:i)
      guard (a==65535 || pair.upper != nil) && (b==65535 || pair.lower != nil) else { skipped+=1;continue }
      var match=true
      visit(pair,model.original,nil) { pos,color in
        if rgba[pos] != color { match=false }
      }
      if match { pairs.append(pair) } else { skipped+=1 }
    }
  }

  func visit(_ pair:Pair,_ sheets:TabletPainting.Sheets,_ priorities:[String:Bool]?,
             _ write:(Int,UInt32)->Void) {
    let upper=pair.upper,lower=pair.lower
    let u=upper.flatMap { sheets[$0.key] },l=lower.flatMap { sheets[$0.key] }
    let aHigh=priorities?["0-\(pair.index)"] ?? upper?.high ?? false
    let bHigh=priorities?["1-\(pair.index)"] ?? lower?.high ?? false
    let first=mode&1 != 0 || (aHigh==bHigh ? mode&2==0 : aHigh)
    for y in 0..<8 {
      for x in 0..<8 {
        func color(_ layer:Layer?,_ bytes:Data?) -> Int? {
          guard let layer, let bytes else { return nil }
          let value=Int(bytes[layer.cell.offset(x,y)])
          return value==0 ? nil : layer.colors[value]
        }
        let a=color(upper,u),b=color(lower,l)
        var word=(first ? a ?? b : b ?? a) ?? 0
        if mode&8 != 0, let b, a != nil || mode&36==36 {
          word=0
          for shift in [0,5,10] {
            let m=((a ?? 0)>>shift)&31,s=(b>>shift)&31
            var value=mode&128 != 0 ? max(0,m-s) : m+s
            if mode&64 != 0 { value >>= 1 }
            word |= min(31,value)<<shift
          }
        }
        write((pair.index/64*8+y)*512+pair.index%64*8+x,TabletPainting.rgba(word))
      }
    }
  }

  func render(_ model:TabletPainting,_ priorities:[String:Bool]) -> CGImage? {
    var image=original
    let changed=Set(model.pixels.keys.filter { model.pixels[$0] != model.original[$0] })
    for pair in pairs {
      guard !priorities.isEmpty || pair.upper.map({changed.contains($0.key)})==true ||
              pair.lower.map({changed.contains($0.key)})==true else { continue }
      visit(pair,model.pixels,priorities) { image[$0]=$1 }
    }
    return studioImage(image,512,512)
  }

  func target(_ hit:TabletPainting.Hit) -> (String,Bool)? {
    let c=hit.cell,i=c.y*64+c.x
    guard let pair=pairs.first(where:{$0.index==i}),
          let layer=c.layer==1 ? pair.lower : pair.upper,
          layer.cell.page==c.page,layer.cell.tile==c.tile,layer.cell.flip==c.flip else { return nil }
    return ("\(c.layer==1 ? 1:0)-\(i)",layer.high)
  }
}

private struct ObjectSurface: View {
  @Binding var model: TabletPainting
  @Binding var selected: TabletPainting.Hit?
  @Binding var ink: Int
  @Binding var tool: String
  @Binding var camera: StudioCamera
  @Binding var grid: Bool
  @AppStorage("Yaze.Studio.pencilOnly") private var pencilOnly = false

  private func touch(_ value: StudioTouch) {
    if value.phase == .cancelled { model.cancelStroke(); return }
    let x = Int(floor(value.location.x)), y = Int(floor(value.location.y))
    if let hit = model.hit(x,y) {
      if tool == "Paint" {
        selected = hit
        model.draw(x,y,ink:ink)
      } else if tool == "Pick", value.phase == .ended {
        selected = hit
        ink = Int(model.pixels[hit.binding.key]![hit.offset])
      }
    } else { model.breakStroke() }
    if value.phase == .ended { model.endStroke() }
  }

  var body: some View {
    let image = model.image
    StudioViewport(camera:$camera, size:CGSize(width:model.width,height:model.height), label:"Object pixel canvas",
                   panOnly:tool == "Pan",pencilOnly:pencilOnly && tool == "Paint",
                   pencilTap:{ tool = tool == "Paint" ? "Pick" : "Paint" },touch:touch) { context, view in
      let step = view.step
      context.fill(Path(view.bounds),with:.color(Color(uiColor:.systemBackground)))
      if let image { context.draw(Image(decorative:image,scale:1).interpolation(.none),in:view.bounds) }
      if grid && step >= 4 {
        var lines = Path()
        for i in 0...model.width {
          let x = CGFloat(i)*step
          lines.move(to:CGPoint(x:x,y:0)); lines.addLine(to:CGPoint(x:x,y:view.bounds.height))
        }
        for i in 0...model.height {
          let y = CGFloat(i)*step
          lines.move(to:CGPoint(x:0,y:y)); lines.addLine(to:CGPoint(x:view.bounds.width,y:y))
        }
        context.stroke(lines,with:.color(.secondary.opacity(0.4)),lineWidth:0.5)
      }
      if let selected {
        for cell in model.cells where cell.tile == selected.cell.tile &&
            model.bindings[cell.page].key == selected.binding.key {
          let rect = CGRect(x:CGFloat(cell.x-model.left)*8*step,
                            y:CGFloat(cell.y-model.top)*8*step,width:8*step,height:8*step)
          context.stroke(Path(rect),with:.color(.cyan),lineWidth:1.5)
        }
      }
    }
  }
}

struct TabletObjectStudio: View {
  let client:YazePencilClient
  let area:Int
  let enabled:Bool
  let key:TabletLibraryKey
  let room:TabletLibraryData
  let object:TabletLibraryData.Object
  var close:(() -> Void)? = nil
  @State private var model:TabletPainting?
  @State private var error:String?

  var body: some View {
    Group {
      if let value=Binding($model) {
        StudioEditor(client:client,area:area,enabled:enabled,room:room,object:object,model:value,close:close)
      } else if let error {
        ContentUnavailableView("Artwork unavailable",systemImage:"exclamationmark.triangle",
          description:Text(error))
      } else { ProgressView() }
    }.toolbar {
      if model == nil, let close {
        ToolbarItem(placement:.topBarLeading) { Button("Done",action:close) }
      }
    }.task {
      guard model == nil else { return }
      do {
        model=try TabletPainting(data:room,key:key,object:object,
          folder:TabletPainting.folder)
      } catch { self.error="Reopen the room from the current library. Saved artwork has been kept." }
    }
  }
}

private struct StudioEditor: View {
  let client:YazePencilClient
  let area:Int
  let enabled:Bool
  let room:TabletLibraryData
  let object:TabletLibraryData.Object
  @Binding var model:TabletPainting
  let close:(() -> Void)?
  @Environment(\.dismiss) private var dismiss
  @Environment(\.scenePhase) private var phase
  @State private var camera = StudioCamera()
  @State private var grid = true
  @State private var focused = false
  @State private var selected:TabletPainting.Hit?
  @State private var ink=1
  @State private var tool="Pick"
  @State private var message=""
  @State private var staging=false
  @State private var planning=false
  @State private var discard=false

  @discardableResult private func save() -> Bool {
    do {
      try model.save()
      message="Saved to this device. Mac project unchanged."
      discard = false
      return true
    } catch {
      message="Save failed. Check storage or reopen after another edit. Your changes are still here."
      return false
    }
  }

  private func stage() async {
    struct Request: Encodable { let anchor:String; let objectArtV2:TabletPainting.Proposal }
    struct Receipt: Decodable {
      let area, staged: Int
      let outcome: String
      let reviewOnly: Int?
      let receipt: String?
      let room: TabletLibraryKey?
      let occurrence: Int?
    }
    guard enabled,!staging,client.offline,client.area == area,!model.dirty else { return }
    staging=true
    defer { staging=false }
    do {
      let request=Request(anchor:try TabletWorldPage.source(area).base,objectArtV2:model.proposal())
      let body=try JSONEncoder().encode(request)
      guard body.count<=32768 else { message="Too many changed tiles for one review. Your local sheets are saved."; return }
      let result=try await client.call("world",body:body,pageID:area)
      let receipt=try JSONDecoder().decode(Receipt.self,from:result)
      guard receipt.area == area, receipt.outcome == "review", receipt.staged > 0,
            try TabletWorldPage.source(area).base == request.anchor else { throw YazePencilError.invalid }
      if let id = receipt.receipt {
        guard receipt.room == model.room, receipt.occurrence == model.occurrence,
              id.count == 64, id.allSatisfy(\.isHexDigit) else { throw YazePencilError.invalid }
        let title = String(format:"Object art · $%03X · #%d",model.room.id,model.occurrence)
        do { try StudioDelivery(id:id,title:title,date:Date(),objectArt:true).record(area:area) }
        catch { message="Mac received the tiles. Couldn’t save the local receipt."; return }
        message = "Mac received the tiles · \(id.prefix(10)) · Review only"
        return
      }
      // Earlier helpers acknowledge delivery without a persistent receipt.
      message=(receipt.reviewOnly ?? 0)>0
        ? "Staged for review only. Reserved or source-owned sheets need their Mac owner."
        : "Staged for Mac review. The project has not changed."
    } catch YazePencilError.stale { message="The Mac source changed. Saved local artwork kept." }
    catch { message="Could not confirm Mac review. Your local sheets are saved." }
  }

  private func palette(_ h:TabletPainting.Hit) -> some View {
    let b=h.binding
    return VStack(alignment:.leading,spacing:8) {
      Text(String(format:"Sheet $%02X · Tile $%02X · Row %d",b.page.sheet,h.cell.tile,b.page.row))
        .font(.subheadline.bold())
      Text("\(model.uses(h)) copies here · \(b.page.window == "Global" ? "ROM table" : b.page.window)")
        .font(.caption).foregroundStyle(.secondary)
      if let sheet=model.sheetImage(b) {
        Image(decorative:sheet,scale:1).resizable().interpolation(.none)
          .aspectRatio(4,contentMode:.fit).background(.quaternary)
          .overlay {
            GeometryReader { proxy in
              let unit=proxy.size.width/16
              Rectangle().strokeBorder(.cyan,lineWidth:2).frame(width:unit,height:unit)
                .position(x:(CGFloat(h.cell.tile%16)+0.5)*unit,y:(CGFloat(h.cell.tile/16)+0.5)*unit)
            }
          }
      }
    }
  }

  @State private var scene:StudioRoom?
  @State private var priorities=[String:Bool]()
  @State private var compare=false
  @State private var largeRoom=false
  @State private var priorityError=false
  private var priorityFile:URL { StudioRoom.priorityFile(model.room) }

  private func setPriority(_ id:String,_ value:Bool?) {
    var draft=priorities
    draft[id]=value
    do {
      try FileManager.default.createDirectory(at:priorityFile.deletingLastPathComponent(),withIntermediateDirectories:true)
      try JSONEncoder().encode(draft).write(to:priorityFile,options:.atomic)
      priorities=draft
    } catch { message="Priority could not be saved." }
  }

  @ViewBuilder private func contextView(_ scene:StudioRoom) -> some View {
    VStack(spacing:5) {
      if let image=compare ? studioImage(scene.original,512,512) : scene.render(model,priorities) {
        Image(decorative:image,scale:1).resizable().interpolation(.none).aspectRatio(1,contentMode:.fit)
          .overlay {
            GeometryReader { proxy in
              let s=proxy.size.width/512
              Rectangle().strokeBorder(.cyan,lineWidth:1)
                .frame(width:CGFloat(model.width)*s,height:CGFloat(model.height)*s)
                .offset(x:CGFloat(model.left*8)*s,y:CGFloat(model.top*8)*s)
            }
          }
          .onTapGesture { largeRoom.toggle() }
      }
      HStack {
        Text(compare ? "Mac snapshot" : "Live room").font(.headline)
        Button(compare ? "Show edits" : "Compare") { compare.toggle() }
        Button("Resize",systemImage:"arrow.up.left.and.arrow.down.right") { largeRoom.toggle() }.labelStyle(.iconOnly)
      }
      if scene.skipped>0 { Text("\(scene.skipped) tiles kept from the snapshot.").font(.caption) }
    }
  }

  @ViewBuilder private func priority(_ scene:StudioRoom,_ hit:TabletPainting.Hit) -> some View {
    if let (id,high)=scene.target(hit) {
      Text("Priority · (\(hit.cell.x), \(hit.cell.y))").font(.headline)
      Picker("Tile priority",selection:Binding(get:{ priorities[id].map { $0 ? 1 : 0 } ?? -1 },
          set:{ setPriority(id,$0 == -1 ? nil : $0==1) })) {
        Text(high ? "Auto ↑" : "Auto ↓").tag(-1)
        Text("Low").tag(0)
        Text("High").tag(1)
      }.pickerStyle(.segmented).disabled(priorityError)
      Text(priorityError ? "Could not read saved priorities." :
        "Local tilemap draft only. Sheet pixels are unaffected." +
          (scene.mode&9 != 0 ? " This layer mode can override priority." : "")).font(.caption)
    } else {
      Text("No matching visible tilemap entry for priority.").font(.caption)
    }
  }

  private var objectTools: some View {
    VStack(spacing:0) {
      if let hit = selected ?? model.hit(0,0) {
        let b = hit.binding
        let inks = (0...b.limit).map { TabletPainting.rgba(b.page.colors[b.color($0,tile:hit.cell.tile)]) }
        StudioSwatches(palette:inks,selected:ink) { value in ink = value; tool = "Paint" }
      }
      HStack(spacing:4) {
        Picker("Canvas tool",selection:$tool) {
          ForEach(["Pick","Paint","Pan"],id:\.self) { Text($0) }
        }.pickerStyle(.segmented).frame(minWidth:154,maxWidth:240)
        ViewThatFits(in:.horizontal) {
          StudioZoomTools(camera:$camera,focused:$focused,grid:$grid).fixedSize()
          StudioZoomTools(camera:$camera,focused:$focused,grid:$grid,scales:false)
        }
      }.padding(.horizontal,8)
    }
  }

  private var controls: some View {
    ScrollView {
      VStack(alignment:.leading,spacing:12) {
        if !message.isEmpty { Text(message).font(.callout).accessibilityIdentifier("studio.message") }
        if !model.dirty && !model.proposal().changes.isEmpty {
          HStack {
            Button(staging ? "Sending…" : "Send tiles for review",systemImage:"desktopcomputer") {
              Task { await stage() }
            }.frame(minHeight:44).disabled(!enabled || staging)
            Spacer()
            StudioMacButton(page:area,target:model.room).labelStyle(.iconOnly).frame(width:44)
          }
          if !enabled { Text("Sync is paused in Mac & Sync.").font(.caption) }
        }
        if let h=selected ?? model.hit(0,0) {
          NavigationLink {
            TabletSheetStudio(model:$model,initialPage:h.cell.page,initialTile:h.cell.tile)
          } label: { Label("Edit this sheet", systemImage:"square.grid.3x3").frame(minHeight:44) }
            .buttonStyle(.bordered).disabled(staging)
          palette(h)
          if let scene {
            if !largeRoom { contextView(scene) }
            priority(scene,h)
          }
        }
        else { Text("Pick a tile on the object to show its sheet and inks.") }
        Button("Plan an idea",systemImage:"square.on.square") { planning=true }.buttonStyle(.bordered)
      }.padding(4)
    }
  }

  private func leave() {
    if let close { close() } else { dismiss() }
  }

  var body: some View {
    VStack(spacing:0) {
      if discard {
        StudioExitBar(save:{ if save() { leave() } },discard:leave,cancel:{ discard = false })
      }
      StudioLayout(focused:focused) {
        if largeRoom, let scene { contextView(scene) }
        else { ObjectSurface(model:$model,selected:$selected,ink:$ink,tool:$tool,camera:$camera,grid:$grid) }
      } tools: {
        if largeRoom {
          Button("Back to pixels",systemImage:"pencil.tip") { largeRoom = false }.frame(minHeight:44)
        } else {
          objectTools
        }
      } inspector: { controls.padding(8) }
    }
      .navigationTitle(object.name).navigationBarTitleDisplayMode(.inline)
      .navigationBarBackButtonHidden(model.dirty)
      .interactiveDismissDisabled(model.dirty)
      .toolbar {
        if model.dirty || close != nil {
          ToolbarItem(placement:.topBarLeading) {
            Button("Back",systemImage:"chevron.backward") {
              if model.dirty { discard = true } else { leave() }
            }
          }
        }
        StudioHistory(dirty:model.dirty && !staging,canUndo:model.canUndo,canRedo:model.canRedo,
                      undo:{ model.undo(); message="" },redo:{ model.redo(); message="" },save:{ save() })
      }
      .navigationDestination(isPresented:$planning) { StudioIdea(model:$model,room:room,object:object) }
      .onChange(of:phase) { _, phase in if phase != .active { model.cancelStroke() } }
      .onAppear {
        if scene==nil { scene=StudioRoom(room,model) }
        if FileManager.default.fileExists(atPath:priorityFile.path) {
          do { priorities=try JSONDecoder().decode([String:Bool].self,from:Data(contentsOf:priorityFile)) }
          catch { priorityError=true }
        }
        if selected==nil, let c=model.cells.first { selected=model.hit((c.x-model.left)*8,(c.y-model.top)*8) }
      }
      .onChange(of:model.dirty) { _,dirty in if dirty { message="" } else { discard=false } }
  }
}

private struct StudioIdea:View {
  @Binding var model:TabletPainting
  let room:TabletLibraryData
  let object:TabletLibraryData.Object
  @Environment(\.dismiss) private var dismiss
  @State private var id=UUID()
  @State private var x=0
  @State private var y=0
  @State private var note=""
  @State private var status=""
  @State private var snapshot:Data?
  private var ideas:[TabletPainting.Idea] {
    model.draft.ideas.filter { $0.room==room.id && $0.entrance==room.variant && $0.index==object.index }
  }

  var body:some View {
    Group {
      ScrollView {
        VStack(alignment:.leading,spacing:12) {
          Text("Dungeon idea · Room " + String(format:"$%03X",room.id)).font(.headline)
          Text("Tap a location to overlay a copy. The original stays in the saved room.").font(.caption)
          if let bytes=room.image,let base=UIImage(data:bytes),let png=snapshot,let crop=UIImage(data:png) {
            Image(uiImage:base).resizable().interpolation(.none).aspectRatio(1,contentMode:.fit)
              .overlay {
                GeometryReader { geo in
                  let scale=geo.size.width/512
                  Image(uiImage:crop).resizable().interpolation(.none)
                    .frame(width:CGFloat(model.width)*scale,height:CGFloat(model.height)*scale)
                    .overlay(Rectangle().stroke(.cyan,lineWidth:1))
                    .offset(x:CGFloat(x*8)*scale,y:CGFloat(y*8)*scale)
                  Color.clear.contentShape(Rectangle()).onTapGesture { point in
                    x=min(64-model.width/8,max(0,Int(point.x/(scale*8))))
                    y=min(64-model.height/8,max(0,Int(point.y/(scale*8))))
                  }
                }
              }
            ShareLink(item:Image(uiImage:crop),preview:SharePreview(object.name,image:Image(uiImage:crop))) {
              Label("Share artwork",systemImage:"square.and.arrow.up")
            }
          }
          Stepper("Tile X \(x)",value:$x,in:0...(64-model.width/8))
          Stepper("Tile Y \(y)",value:$y,in:0...(64-model.height/8))
          TextField("Idea or placement notes",text:$note,axis:.vertical).textFieldStyle(.roundedBorder)
          Text("Saved on this device only. Leaves sheets and the project layout unchanged.").font(.caption)
          Text(status)
          ForEach(ideas) { item in
            Button {
              id=item.id; x=item.x; y=item.y; note=item.note; snapshot=item.png; status=""
            } label: {
              HStack {
                if let image=UIImage(data:item.png) {
                  Image(uiImage:image).resizable().interpolation(.none).scaledToFit().frame(width:48,height:48)
                }
                Text("(\(item.x), \(item.y))  \(item.note.isEmpty ? object.name : item.note)")
              }
            }
          }
        }.padding()
      }.navigationTitle("Plan an idea").navigationBarTitleDisplayMode(.inline)
        .toolbar {
          ToolbarItem(placement:.primaryAction) {
            Button("Save idea") {
              guard let snapshot else { return }
              do {
                try model.save(idea:.init(id:id,room:room.id,entrance:room.variant,index:object.index,
                                         x:x,y:y,note:note,png:snapshot))
                status="Saved locally"
              } catch { status="Could not save this idea. Reopen the current sheet draft." }
            }
          }
        }
        .onAppear { guard snapshot == nil else { return }; x=model.left; y=model.top; snapshot=model.image.flatMap { UIImage(cgImage:$0).pngData() } }
    }
  }
}

struct TabletUse:Identifiable {
  let key:TabletLibraryKey
  let object:TabletLibraryData.Object
  let detail:String
  var id:String { "\(key.filename)-\(object.index)" }

  static func find(_ room:TabletLibraryData,sheet:TabletLibraryData,tile:Int?) -> [Self] {
    guard room.version==sheet.version, let art=room.art, let objects=room.objects,
          art.placements.count==objects.count else { return [] }
    let key=TabletLibraryKey(kind:"room",id:room.id,variant:room.variant,version:room.version)
    return objects.compactMap { object in
      guard art.placements.indices.contains(object.index) else { return nil }
      var details=Set<String>()
      for use in art.placements[object.index] {
        guard art.pages.indices.contains(use.page),tile.map(use.tiles.contains) ?? true else { continue }
        let page=art.pages[use.page]
        guard page.sheet==sheet.id else { continue }
        let expected=["lw":"Light World","dw":"Dark World","special":"Special","dungeon":"Dungeon","minish":"Minish","global":"Global"][sheet.window ?? ""]
        let digest=page.backing.flatMap { i in art.sheets.flatMap { $0.indices.contains(i) ? $0[i].fingerprint : nil } }
        let source:String
        if page.window != expected { source="Different source · "+page.window }
        else if let digest,let selected=sheet.sheetDigest { source=digest==selected ? "Matching pixels" : "Different pixels" }
        else { source="Sheet number only" }
        details.insert("\(source) · Slot \(page.slot) · Row \(page.row)")
      }
      return details.isEmpty ? nil : Self(key:key,object:object,detail:details.sorted().joined(separator:"\n"))
    }
  }
}

struct TabletWhereUsed:View {
  let client:YazePencilClient
  let area:Int
  let enabled:Bool
  let sheet:TabletLibraryData
  let tile:Int
  @State private var tileOnly=true
  @State private var results=[TabletUse]()
  @State private var scanned=0
  @State private var missing=0
  @State private var fetch=false
  @State private var generation=0
  @State private var busy=false
  @State private var problem=""

  private func scan(_ download:Bool) async {
    guard let list=try? client.cachedLibrary(.catalog,page:area),list.version==sheet.version else {
      problem="Refresh the project library before checking uses."; return
    }
    var keys=(list.rooms ?? []).map { TabletLibraryKey(kind:"room",id:$0.id,variant:-1,version:sheet.version) }
    let saved=client.downloaded(page:area,version:sheet.version)
    for name in saved.sorted() where name.hasPrefix("room-") && !name.contains("--1") {
      let parts=name.dropLast(5).split(separator:"-")
      if parts.count==3,let room=Int(parts[1]),let entrance=Int(parts[2]) {
        keys.append(TabletLibraryKey(kind:"room",id:room,variant:entrance,version:sheet.version))
      }
    }
    results=[];scanned=0;missing=0;busy=true;problem=""
    defer { if !Task.isCancelled { busy=false } }
    for k in keys {
      if Task.isCancelled { return }
      var data=try? client.cachedLibrary(k,page:area)
      if data?.art == nil && download && enabled {
        do { data=try await client.fetchLibrary(k,page:area) }
        catch YazePencilError.stale { problem="The Mac revision changed. Refresh the library."; return }
        catch is URLError { problem="The Mac connection was interrupted."; return }
        catch YazePencilError.unavailable { problem="Could not download more rooms."; return }
        catch { data=nil }
      }
      if Task.isCancelled { return }
      if let data,data.art != nil {
        results.append(contentsOf:TabletUse.find(data,sheet:sheet,tile:tileOnly ? tile:nil))
        scanned += 1
      } else { missing += 1 }
      await Task.yield()
    }
  }

  var body:some View {
    List {
      Section {
        Picker("Scope",selection:$tileOnly) {
          Text(String(format:"Tile $%02X",tile)).tag(true)
          Text("Whole sheet").tag(false)
        }.pickerStyle(.segmented).disabled(busy)
        Text("\(results.count) placements · \(scanned) room views checked · \(missing) unavailable")
        Text("Checks saved object draws, including downloaded entrance variants. Different sources are listed separately.").font(.caption)
        if !problem.isEmpty { Text(problem) }
        if busy {
          ProgressView()
          if fetch { Button("Stop downloading") { fetch=false; generation += 1 } }
        } else if enabled && missing>0 {
          Button("Download missing default rooms and check again") { fetch=true; generation += 1 }
        }
      }
      ForEach(results) { use in
        NavigationLink {
          TabletLibraryPreview(client:client,page:area,enabled:enabled,key:use.key,focus:use.object.index)
        } label: {
          VStack(alignment:.leading) {
            Text(String(format:"$%03X · %@ · #%d",use.key.id,use.object.name,use.object.index))
            if use.key.variant>=0 { Text(String(format:"Entrance $%02X",use.key.variant)) }
            Text(use.detail).font(.caption).foregroundStyle(.secondary)
          }
        }
      }
    }.navigationTitle(String(format:"Sheet $%02X · Where used",sheet.id))
      .task(id:"\(generation)-\(tileOnly)") {
        await scan(fetch)
        if !Task.isCancelled { fetch=false }
      }
  }
}
