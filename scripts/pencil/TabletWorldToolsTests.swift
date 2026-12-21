import Foundation

@main struct TabletWorldToolsTests {
  static let hash = String(repeating:"a",count:64)
  static func target(_ page:Int) -> TabletWorldTarget {
    .init(kind:.playable,page:page,source:page,background:false,weather:false,
          key:"playable-\(page)-\(page)-normal",source_sha256:hash)
  }
  static func make(_ t: TabletWorldTarget, revision:String = "rev", table:Bool = true) -> TabletWorldSource {
    .init(project:hash,revision:revision,target:t,parent:t.page,
      world:t.kind == .minish ? .minish : .light,phase:0,count:4,
      tiles:Array(repeating:0,count:1024),collision:table ? [1,2,3,4] : nil,markers:[],
      sheets:[1],palette:0,atlas:nil)
  }
  static func reject(_ body:() throws -> Void) {
    do { try body(); fatalError("invalid operation accepted") } catch {}
  }
  @MainActor static func main() throws {
    let root = URL(fileURLWithPath:CommandLine.arguments[1])
    var targets = [0,64,128,148,160,191].map(target)
    let lines = CommandLine.arguments.count > 2 ?
      try String(contentsOfFile:CommandLine.arguments[2],encoding:.utf8).split(separator:"\n").dropFirst().map(String.init) :
      ["relocated-148-148-normal 148 148 false false","legacy-5-148-normal-background 5 148 true false",
       "minish-192-192-normal 192 192 false false","minish-207-207-normal 207 207 false false"]
    for line in lines {
      let row = line.split(whereSeparator: \.isWhitespace).map(String.init)
      let kind = TabletWorldTarget.Kind(rawValue:String(row[0].split(separator:"-")[0]))!
      for flip in [true,false] {
        let t = TabletWorldTarget(kind:kind,page:Int(row[1])!,source:Int(row[2])!,
          background:Bool(row[3])! != flip,weather:Bool(row[4])!,key:row[0],source_sha256:hash)
        precondition(t.valid != flip)
        if !flip { targets.append(t) }
      }
    }
    precondition(!target(192).valid)
    #if WORLD_ADAPTER_TEST
    let folder = TabletWorldPage.root
    try FileManager.default.createDirectory(at:folder,withIntermediateDirectories:true)
    let page = TabletWorldPage(base:hash,pngHash:hash,art:hash,count:4096,tiles:Array(repeating:0,count:1024))
    try JSONEncoder().encode(page).write(to:folder.appendingPathComponent("5.json"))
    let map = YazePencilMap(target:hash+"-5",revision:"rev",map:5,brush:0,tiles:page.tiles,
                            png:Data([137,80,78,71,13,10,26,10]))
    let item = WorldPin(kind:"Item",name:"test",code:1,page:5,x:11,y:32,phase:nil)
    let actor = WorldPin(kind:"Sprite",name:"test",code:1,page:5,x:1,y:2,phase:0)
    let area = WorldArea(version:"v",parents:Array(0..<192),pins:[item,actor])
    let basic = try TabletWorldSource.installed(for:map,area:area)
    precondition(basic.count == 1 && basic[0].markers.count == 1 && basic[0].markers[0].x == 11)
    reject { _ = try TabletWorldSource.installed(for:map,area:nil) }
    let manifest = folder.appendingPathComponent("world-targets.json")
    let custom = targets.filter { $0.kind != .playable }.map { make($0) }
    try JSONEncoder().encode(custom).write(to:manifest)
    let resolved = try TabletWorldSource.installed(for:map,area:area)
    precondition(resolved == basic + custom.filter { $0.target.page == 5 || $0.target.kind == .minish })
    try JSONEncoder().encode(custom + custom).write(to:manifest)
    reject { _ = try TabletWorldSource.installed(for:map,area:area) }
    try JSONEncoder().encode([make(target(5),revision:"old")]).write(to:manifest)
    reject { _ = try TabletWorldSource.installed(for:map,area:area) }
    print("PASS page adapter, host filtering, actor exclusion, duplicate and stale manifest refusal")
    #endif
    var files = Set<URL>()
    for t in targets {
      let source = make(t)
      let store = TabletWorldDraft.Store(root:root,source:source)
      precondition(files.insert(store.file).inserted)
      let initial = try store.open()
      var draft = initial
      try draft.record(.assign(0,1))
      try draft.record(.compose(990,[3,2,1,3]))
      try draft.record(.collision(1023,5))
      let state = try draft.current()
      precondition(state.tiles[0] == 1 && state.tiles[1023] == 3 && state.collision[1023] == 5)
      reject { try draft.record(.compose(991,[1,2,3,1])) }
      reject { try draft.record(.assign(0,4)) }
      reject { try draft.record(.collision(-1,0)) }
      let item = TabletWorldMarker(kind:.item,code:3,x:9,y:10,arrival:nil)
      if t.kind == .playable {
        for kind in TabletWorldMarker.Kind.allCases {
          let pin = TabletWorldMarker(kind:kind,code:1,x:5,y:6,arrival:kind == .item ? nil : target(7))
          try draft.record(.marker(0,pin))
        }
        try draft.record(.marker(0,nil))
        reject { try draft.record(.marker(0,.init(kind:.warp,code:0,x:0,y:0,arrival:nil))) }
      } else { reject { try draft.record(.marker(0,item)) } }
      let id = UUID()
      let underlying = try draft.current()
      try draft.record(.idea(id,4,2))
      try draft.record(.idea(id,9,2))
      let moved = try draft.current()
      precondition(moved.tiles == underlying.tiles && moved.ideas.count == 1 && moved.ideas[0].cell == 9)
      let saved = draft
      while !draft.past.isEmpty { draft.undo() }
      let reset = try draft.current()
      precondition(reset.tiles == source.tiles && reset.markers.isEmpty && reset.collision.isEmpty)
      try store.save(draft,replacing:initial)
      var reopened = try store.open()
      while !reopened.future.isEmpty { reopened.redo() }
      precondition(reopened == saved)
      reject { try store.save(reopened,replacing:initial) }
      reject { _ = try TabletWorldDraft.Store(root:root,source:make(t,revision:"changed")).open() }
      let changed = TabletWorldTarget(kind:t.kind,page:t.page,source:t.source,background:t.background,
        weather:t.weather,key:t.key,source_sha256:String(repeating:"b",count:64))
      reject { _ = try TabletWorldDraft.Store(root:root,source:make(changed)).open() }
      let untouched = try store.open()
      precondition(untouched == draft)
      var missing = TabletWorldDraft(source:make(t,table:false))
      reject { try missing.record(.collision(0,1)) }
    }
    print("PASS \(targets.count) distinct targets, \(lines.count) layer mismatches, reversible terrain and pins, stale writer and source rejection")
  }
}
