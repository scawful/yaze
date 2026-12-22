import SwiftUI
import Security

// Private app-container data, independent of Documents and Desktop Connection.
enum YazePencilStorage {
  static let directory = URL.applicationSupportDirectory
    .appendingPathComponent("YazePencil", isDirectory: true)

  static func prepare() throws {
    var url = directory
    try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
    var attributes = URLResourceValues()
    attributes.isExcludedFromBackup = true
    try url.setResourceValues(attributes)
  }
}

enum PencilResume {
  static func label(_ name: String) -> String {
    if name.isEmpty { return "Resume Mac project" }
    return name == "Oracle-of-Secrets" ? "Resume Oracle" : "Resume " + name
  }

  static func canJoin(expected: String, active: String, live: Bool) -> Bool {
    live && !active.isEmpty && active != "No project" && (expected.isEmpty || expected == active)
  }
}

struct YazePencilProject: Decodable {
  let project, editor, build, rom: String
  let unsaved, live: Bool
  struct Session: Decodable {
    let project, rom: String
    let active, unsaved: Bool
  }
  let sessions: [Session]?
  let sessionCount: Int
}


struct YazePencilViewport: Codable, Equatable {
  let x,y,width,height: CGFloat
}
struct YazePencilSession: Equatable { let id = UUID() }
struct YazePencilPairing: Codable, Equatable { let host, token: String; let cert: Data }
final class YazePencilTrust: NSObject, URLSessionTaskDelegate {
  let link: YazePencilPairing
  init(_ link: YazePencilPairing) { self.link = link }
  func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse, newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) { completionHandler(nil) }
  func urlSession(_ session: URLSession, didReceive challenge: URLAuthenticationChallenge, completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
    let space = challenge.protectionSpace
    guard space.authenticationMethod == NSURLAuthenticationMethodServerTrust, space.host == link.host,
          let trust = space.serverTrust, let cert = SecCertificateCreateWithData(nil, link.cert as CFData),
          SecTrustSetAnchorCertificates(trust, [cert] as CFArray) == errSecSuccess,
          SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess,
          SecTrustEvaluateWithError(trust,nil),
          let chain = SecTrustCopyCertificateChain(trust) as? [SecCertificate],
          let leaf = chain.first, SecCertificateCopyData(leaf) as Data == link.cert else {
      completionHandler(.cancelAuthenticationChallenge,nil); return
    }
    completionHandler(.useCredential,URLCredential(trust:trust))
  }
}

@MainActor final class YazePencilClient: ObservableObject {
  @Published var pair: YazePencilSession?
  @Published var practice = true
  @Published var live = false
  var offline = false
  var draft: Bool { !practice && !live && !offline }
  var area = 0x61
  var last: YazePencilMap?
  var local: YazePencilMap?
  func start(_ id: Int, practice: Bool) {
    area = id; self.practice = practice; last = nil; pair = YazePencilSession()
    atlas = nil
    atlasKey = nil
  }
  func call(_ path: String, body: Data?, pageID: Int? = nil, invitation: YazePencilPairing? = nil,
            timeout: TimeInterval? = nil) async throws -> Data {
    let world = path == "world" || path == "studio-pair"
    let link: YazePencilPairing
    if let invitation {
      guard path == "studio-pair", pageID == 97, body?.isEmpty == true else { throw YazePencilError.invalid }
      link = invitation
    } else {
      guard path != "studio-pair" else { throw YazePencilError.invalid }
      let url = world ? StudioPair.linkFile : YazePencilStorage.directory.appendingPathComponent("Mac.json")
      link = try JSONDecoder().decode(YazePencilPairing.self, from: Data(contentsOf: url))
    }
    guard let target = URL(string:"https://\(link.host):\(world ? 49719 : 49718)/v1/\(pageID ?? area)/\(path)"), target.host == link.host else { throw YazePencilError.unpaired }
    var r = URLRequest(url:target,cachePolicy:.reloadIgnoringLocalCacheData,timeoutInterval: timeout ?? (world ? 50 : 15))
    r.httpMethod = body == nil ? "GET" : "POST"
    r.httpBody = body
    if invitation != nil { r.setValue("0", forHTTPHeaderField: "Content-Length") }
    r.setValue("Bearer " + link.token,forHTTPHeaderField:"Authorization")
    r.setValue("application/json",forHTTPHeaderField:"Content-Type")
    let config = URLSessionConfiguration.ephemeral
    config.urlCache = nil; config.httpCookieStorage = nil
    let session = URLSession(configuration:config,delegate:YazePencilTrust(link),delegateQueue:nil)
    defer { session.invalidateAndCancel() }
    let (data,response) = try await session.data(for:r)
    try Task.checkCancellation()
    if world && invitation == nil {
      let current = try? JSONDecoder().decode(YazePencilPairing.self, from: Data(contentsOf: StudioPair.linkFile))
      guard current == link else { throw YazePencilError.stale }
    }
    guard let http = response as? HTTPURLResponse else { throw YazePencilError.invalid }
    if path == "project" && http.statusCode == 422 { throw YazePencilError.desktopUnavailable }
    if http.statusCode == 409 { throw YazePencilError.stale }
    guard http.statusCode == 200, data.count < 4194304 else { throw YazePencilError.unavailable }
    return data
  }
  func projectStatus() async throws -> YazePencilProject {
    let data = try await call("project", body: nil)
    return try JSONDecoder().decode(YazePencilProject.self, from: data)
  }

  var initialMatch = true
  func matchMac(_ host: YazePencilSession) async throws -> YazePencilMap {
    let data = try await call("view",body:nil)
    let m = try JSONDecoder().decode(YazePencilMap.self,from:data)
    guard host == pair, m.isValid, let view=m.viewport, view.width > 0, view.height > 0,
          (0..<192).contains(m.map), m.map/64 != 1 else { throw YazePencilError.invalid }
    area = m.map; last = m
    return m
  }
  private var atlasKey: String?
  private var atlas: Data?
  private func exchange(_ msg:[String:Any]) async throws -> YazePencilMap? {
    guard live, let host = pair else { throw YazePencilError.unpaired }
    var message = msg
    if let atlasKey { message["atlasKey"] = atlasKey }
    let data = try await call("live",body:try JSONSerialization.data(withJSONObject:message))
    guard host == pair, live else { throw YazePencilError.unpaired }
    if let state = try? JSONDecoder().decode([String:Bool].self,from:data),state["same"]==true {return nil}
    var result = try JSONDecoder().decode(YazePencilMap.self,from:data)
    if let key = result.atlasKey {
      if let art = result.atlas { atlasKey = key; atlas = art }
      else if key == atlasKey { result.atlas = atlas }
    }
    guard result.isValid, result.viewport != nil else {throw YazePencilError.invalid}
    return result
  }
  func poll(_ source:YazePencilMap) async throws -> YazePencilMap? {
    try await exchange(["op":"read","target":source.target,"revision":source.revision])
  }
  func navigate(_ source:YazePencilMap,x:CGFloat,y:CGFloat,width:CGFloat) async throws -> YazePencilMap {
    guard let m = try await exchange(["op":"navigate","target":source.target,"revision":source.revision,"x":Double(x),"y":Double(y),"width":Double(width)]) else { throw YazePencilError.invalid }
    return m
  }
  func select(_ source:YazePencilMap,map:Int,brush:Int?) async throws -> YazePencilMap {
    var msg:[String:Any] = ["op":"select","target":source.target,"revision":source.revision,"map":map]
    if let brush {msg["brush"]=brush}
    guard let m = try await exchange(msg) else { throw YazePencilError.invalid }
    return m
  }
  func offer() async throws {
    guard draft, let last else { throw YazePencilError.invalid }
    _ = try await call("review",body:JSONEncoder().encode(["target":last.target,"revision":last.revision]))
  }
  func tabletMap(_ host:YazePencilSession,change:YazePencilChange?) async throws -> YazePencilMap {
    guard host == pair else { throw YazePencilError.unpaired }
    let result: YazePencilMap
    guard !offline else { throw YazePencilError.invalid }
    if live {
      var msg:[String:Any] = ["op":"read"]
      if let change {
        msg = try JSONSerialization.jsonObject(with:JSONEncoder().encode(change)) as! [String:Any]
        msg["op"]="paint"
      }
      guard let m = try await exchange(msg) else {throw YazePencilError.invalid}
      result = m
    } else if practice {
      let base = local ?? sample((0..<1024).map { i in
        let x=i%32, y=i/32
        if y < 2 { return x%8 }
        if abs(16 + Int(sin(Double(y)/4)*5) - x) < 3 { return 2 }
        if (10...12).contains(y) { return 4 }
        return (x*11+y*3)%17 < 2 ? 1 : 0
      })
      if let change {
        guard let next = change.applying(to:base) else { throw YazePencilError.stale }
        result = sample(next)
      } else { result = base }
      local = result
    } else {
      let data = try await call("map",body:try change.map { try JSONEncoder().encode($0) })
      result = try JSONDecoder().decode(YazePencilMap.self,from:data)
    }
    guard host == pair, result.isValid else { throw YazePencilError.stale }
    last = result
    return result
  }
  private func sample(_ tiles:[Int]) -> YazePencilMap {
    let colors:[UInt32] = [0x80b965,0x39845b,0x378ab8,0x86d4df,0xd9b978,0xb56d57,0x815488,0xffce5f]
    let format = UIGraphicsImageRendererFormat(); format.scale = 1; format.opaque = true
    let png = UIGraphicsImageRenderer(size:CGSize(width:512,height:512),format:format).pngData { ctx in
      for (i,id) in tiles.enumerated() {
        let x = (i%32)*16, y = (i/32)*16
        let c = colors[id%8]
        UIColor(red:CGFloat(c>>16)/255, green:CGFloat((c>>8)&255)/255,blue:CGFloat(c&255)/255,alpha:1).setFill()
        ctx.fill(CGRect(x:x,y:y,width:16,height:16))
        UIColor.white.withAlphaComponent(0.24).setFill()
        ctx.fill(CGRect(x:x+2,y:y+4,width:id==2 ? 9:4,height:2))
        UIColor.black.withAlphaComponent(0.18).setFill()
        ctx.fill(CGRect(x:x+8,y:y+10,width:5,height:2))
      }
    }
    return YazePencilMap(target:"practice",revision:UUID().uuidString,map:0,brush:7,tiles:tiles,png:png)
  }
}

import CryptoKit

// Per-save, per-screen documents. A newer Mac snapshot never adopts an old draft.
struct TabletWorldPage: Codable {
  let base, pngHash, art: String
  let count: Int
  let tiles: [Int]

  struct Draft: Codable {
    let target, revision: String
    let tiles: [Int]
    let png: Data
    var needsSync: Bool? = nil
    var baseline: [Int]? = nil
    var sheetHash: String? = nil
  }

  static var root: URL { YazePencilStorage.directory.appendingPathComponent("Oracle") }
  static var installed: Bool {
    FileManager.default.fileExists(atPath: root.appendingPathComponent("ready").path)
  }

  static func digest(_ data: Data) -> String {
    SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
  }

  static func source(_ area: Int) throws -> TabletWorldPage {
    guard (0..<192).contains(area) else { throw YazePencilError.invalid }
    let page: Self
    do {
      page = try JSONDecoder().decode(Self.self, from: Data(contentsOf: root.appendingPathComponent("\(area).json")))
    } catch CocoaError.fileReadNoSuchFile where area == 0x61 && !installed {
      struct StudioPage: Decodable { let source: TabletWorldPage }
      let data = try Data(contentsOf: YazePencilStorage.directory.appendingPathComponent("Studio.json"))
      page = try JSONDecoder().decode(StudioPage.self, from: data).source
    }
    guard page.count == 4096, page.tiles.count == 1024,
          page.tiles.allSatisfy({ (0..<page.count).contains($0) }),
          page.base.count == 64, page.base.allSatisfy({ $0.isHexDigit }) else {
      throw YazePencilError.invalid
    }
    return page
  }

  func file(_ area: Int) -> URL {
    URL.applicationSupportDirectory.appendingPathComponent("Yaze/Overworld/\(base)/\(area).json")
  }

  func draft(_ area: Int) throws -> Draft? {
    let url = file(area)
    guard FileManager.default.fileExists(atPath: url.path) else { return nil }
    return try JSONDecoder().decode(Draft.self, from: Data(contentsOf: url))
  }

  func sheet(_ area: Int, hash: String) throws -> Data {
    guard hash.count == 64, hash.allSatisfy({ $0.isHexDigit }) else { throw YazePencilError.invalid }
    let url = hash == art ? Self.root.appendingPathComponent("\(area).png")
      : file(area).deletingLastPathComponent().appendingPathComponent(hash + ".png")
    let data = try Data(contentsOf: url)
    guard Self.digest(data) == hash else { throw YazePencilError.stale }
    return data
  }

  static func preview(_ area: Int) -> UIImage? {
    if let page = try? source(area), let data = try? Data(contentsOf: page.file(area)),
       let draft = try? JSONDecoder().decode(Draft.self, from: data),
       draft.target == "\(page.base)-\(area)" { return UIImage(data: draft.png) }
    return UIImage(contentsOfFile: YazePencilStorage.directory.appendingPathComponent("World4/\(area).png").path)
  }

  @MainActor static func edit(_ area: Int, change: YazePencilChange?) throws -> YazePencilMap {
    let page = try source(area)
    let id = "\(page.base)-\(area)"
    let file = page.file(area)
    var saved: Draft
    if FileManager.default.fileExists(atPath: file.path) {
      saved = try JSONDecoder().decode(Draft.self, from: Data(contentsOf: file))
    } else {
      let png = try Data(contentsOf: YazePencilStorage.directory.appendingPathComponent("World4/\(area).png"))
      guard digest(png) == page.pngHash else { throw YazePencilError.stale }
      saved = Draft(target: id, revision: page.pngHash, tiles: page.tiles, png: png)
    }
    let atlas = try page.sheet(area, hash: saved.sheetHash ?? page.art)
    guard let sheet = UIImage(data: atlas)?.cgImage,
          sheet.width == 128, sheet.height == 8192 else { throw YazePencilError.invalid }
    guard saved.target == id, saved.tiles.count == 1024,
          saved.tiles.allSatisfy({ (0..<page.count).contains($0) }) else { throw YazePencilError.stale }
    func model(_ d: Draft) -> YazePencilMap {
      YazePencilMap(target: id, revision: d.revision, map: area, brush: d.tiles[528],
                    tiles: d.tiles, png: d.png, atlas: atlas, tileCount: page.count)
    }
    guard let change else { return model(saved) }
    guard let next = change.applying(to: model(saved)), next.allSatisfy({ $0 < page.count }),
          let previous = UIImage(data: saved.png), previous.size == CGSize(width:512,height:512)
    else { throw YazePencilError.stale }
    let format = UIGraphicsImageRendererFormat()
    format.scale = 1
    let png = UIGraphicsImageRenderer(size: previous.size, format: format).pngData { context in
      context.cgContext.interpolationQuality = .none
      previous.draw(at: .zero)
      for cell in change.cells {
        let v = cell.after
        let source = CGRect(x: v%8*16, y: v/8*16, width: 16, height: 16)
        if let tile = sheet.cropping(to: source) {
          UIImage(cgImage: tile).draw(in: CGRect(x:cell.x*16,y:cell.y*16,width:16,height:16),
                                     blendMode: .copy, alpha: 1)
        }
      }
    }
    let updated = Draft(target: id, revision: UUID().uuidString, tiles: next, png: png, needsSync:true, baseline: saved.baseline, sheetHash: saved.sheetHash)
    try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
    try JSONEncoder().encode(updated).write(to: file, options: .atomic)
    return model(updated)
  }
}

struct TabletProperty: Codable, Equatable, Identifiable {
  let key, label: String
  let value, maximum: Int?
  let detail: String?
  var id: String { key }
}

struct TabletReviewDraft: Codable, Equatable {
  let page: Int
  let version: String
  let expected, proposed: [String:Int]
  var outcome = "queued"
  var owner: Int? = nil
  var reason: String? = nil

  var phase: Int? = nil
  var index: Int? = nil
  var spriteID: UUID? = nil

  var fileName: String {
    spriteID.map { "sprite-\($0.uuidString).json" } ?? "\(page).json"
  }

  func path() throws -> URL {
    try Self.url(page).deletingLastPathComponent().appendingPathComponent(fileName)
  }

  static func all(_ page: Int) throws -> [Self] {
    let folder = try url(page).deletingLastPathComponent()
    guard FileManager.default.fileExists(atPath:folder.path) else { return [] }
    let paths = try FileManager.default.contentsOfDirectory(at:folder,includingPropertiesForKeys:nil)
    return try paths.filter { $0.pathExtension == "json" }.sorted { $0.path < $1.path }.compactMap { file in
      guard let value = try? JSONDecoder().decode(Self.self,from:Data(contentsOf:file)),
            (0..<192).contains(value.page), value.fileName == file.lastPathComponent,
            try value.path().standardizedFileURL.path == file.standardizedFileURL.path else { return nil }
      return value
    }
  }

  var action: String {
    if expected.isEmpty { return "Add" }
    if proposed.isEmpty { return "Remove" }
    return expected["code"] == proposed["code"] ? "Move" : "Replace"
  }

  func preview(in area: WorldArea) -> WorldPin? {
    guard spriteID != nil, version == area.version, outcome == "queued" || outcome == "review",
          let phase, let index, let x = proposed["x"], let y = proposed["y"],
          let code = proposed["code"], (0..<256).contains(code),
          let target = area.location(parent:page,x:x,y:y) else { return nil }
    return WorldPin(kind:"Sprite",name:"Draft",code:code,page:target.page,
                    x:target.x*16,y:target.y*16,phase:phase,index:index,draftID:spriteID)
  }

  static func url(_ page: Int) throws -> URL {
    try TabletWorldPage.source(page).file(page).deletingLastPathComponent()
      .appendingPathComponent("Properties/\(page).json")
  }

  static func load(_ page: Int) throws -> Self? {
    let path = try url(page)
    guard FileManager.default.fileExists(atPath:path.path) else { return nil }
    let value = try JSONDecoder().decode(Self.self,from:Data(contentsOf:path))
    guard value.page == page else { throw YazePencilError.invalid }
    return value
  }

  func save() throws {
    let path = try self.path()
    try FileManager.default.createDirectory(at:path.deletingLastPathComponent(),withIntermediateDirectories:true)
    try JSONEncoder().encode(self).write(to:path,options:.atomic)
  }
}

extension YazePencilClient {
  func flushReviews(active: Int) async throws -> (issues: Int, staged: Int) {
    struct Response: Decodable { let area, staged: Int; let outcome: String; let owner: Int?; let reason: String? }
    struct Packet: Encodable {
      let anchor: String
      let propertyDraft, spriteDraft: TabletReviewDraft?
    }
    let source = try TabletWorldPage.source(active)
    var issues = 0, staged = 0
    for draft in try TabletReviewDraft.all(active) {
      try Task.checkCancellation()
      guard area == active else { throw CancellationError() }
      if draft.outcome != "queued" {
        if draft.outcome == "review" { staged += 1 } else { issues += 1 }
        continue
      }
      let sprite = draft.spriteID != nil
      var updated = draft
      do {
        let packet = Packet(anchor:source.base,propertyDraft:sprite ? nil : draft,spriteDraft:sprite ? draft : nil)
        let bytes = try await call("world",body:JSONEncoder().encode(packet),pageID:draft.page)
        let response = try JSONDecoder().decode(Response.self,from:bytes)
        guard response.area == draft.page, response.outcome == "rejected" ||
              (response.outcome == "review" && response.staged == (sprite ? 1 : draft.proposed.count)
               && response.owner != nil) else { throw YazePencilError.invalid }
        updated.outcome = response.outcome
        updated.owner = response.owner
        updated.reason = response.reason
      } catch YazePencilError.stale { updated.outcome = "stale" }
        catch YazePencilError.unavailable { issues += 1; continue }
      try Task.checkCancellation()
      let path = try draft.path()
      guard area == active, let bytes = try? Data(contentsOf:path),
            try JSONDecoder().decode(TabletReviewDraft.self,from:bytes) == draft else { continue }
      try updated.save()
      if updated.outcome == "review" { staged += 1 } else { issues += 1 }
    }
    return (issues,staged)
  }

}

struct WorldPin: Codable, Hashable {
  let kind, name: String
  let code, page, x, y: Int
  let phase: Int?
  var index: Int? = nil
  var draftID: UUID? = nil
  var cell: Int { y / 16 * 32 + x / 16 }
  var title: String {
    let identity = String(format: "%@ $%02X", kind, code)
    let row = index.flatMap { $0 >= 0 ? " · Row " + String($0) : nil } ?? ""
    return identity + row + (phase.map { " · Phase \($0)" } ?? "")
  }
}

struct WorldArea: Codable, Equatable {
  let version: String
  let parents: [Int]
  let pins: [WorldPin]
  var savedAt: Double? = nil
  var geometryOnly: Bool? = nil
  var properties: [String:[TabletProperty]]? = nil
  var spriteNames: [String]? = nil

  func location(parent: Int, x: Int, y: Int) -> (page:Int,x:Int,y:Int)? {
    guard (0..<64).contains(x), (0..<64).contains(y), parents.indices.contains(parent),
          parents[parent] == parent else { return nil }
    let page = parent + x/32 + 8*(y/32)
    guard parents.indices.contains(page), parents[page] == parent else { return nil }
    return (page,x%32,y%32)
  }

  func record(_ pin: WorldPin) -> [String:Int] {
    let parent = parents[pin.page]
    return ["code":pin.code, "x":32*(pin.page%8-parent%8)+pin.x/16,
            "y":32*(pin.page/8-parent/8)+pin.y/16]
  }

  func members(_ page: Int) -> [Int] {
    guard parents.indices.contains(page) else { return [] }
    return parents.indices.filter { parents[$0] == parents[page] }
  }

  func valid(for page: Int) -> Bool {
    guard parents.count == 192, parents.indices.contains(page),
          parents.allSatisfy({ parents.indices.contains($0) && parents[$0] == $0 })
    else { return false }
    for p in Set(parents) {
      let group = members(p)
      guard [[p], [p,p+1], [p,p+8], [p,p+1,p+8,p+9]].contains(group),
            group.allSatisfy({ $0/64 == p/64 && $0%8 >= p%8 }) else { return false }
    }
    let pages = members(page)
    return pins.allSatisfy { pages.contains($0.page) && (0..<512).contains($0.x)
      && (0..<512).contains($0.y) && (0...65535).contains($0.code) }
  }

  func shape(_ page: Int) -> String {
    let group = members(page)
    if group.count == 4 { return "Large" }
    if group.count == 2 { return group[1] == group[0]+1 ? "Wide" : "Tall" }
    return "Small"
  }
}

extension TabletWorldPage {
  func contextFile(_ page: Int) -> URL {
    file(page).deletingLastPathComponent().appendingPathComponent("Areas/\(page).json")
  }

  func cachedArea(_ page: Int) -> WorldArea? {
    let index = contextFile(page).deletingLastPathComponent().appendingPathComponent("layout.json")
    let layout = (try? Data(contentsOf:index)).flatMap { try? JSONDecoder().decode(WorldArea.self,from:$0) }
    let cached = (try? Data(contentsOf:contextFile(page))).flatMap { try? JSONDecoder().decode(WorldArea.self,from:$0) }
    if let cached, cached.valid(for:page), layout == nil || cached.version == layout?.version {
      return cached
    }
    if let layout, layout.valid(for:page) { return layout }
    return nil
  }

  func storeArea(_ value: WorldArea, for page: Int) throws {
    guard value.valid(for:page) else { throw YazePencilError.invalid }
    let bytes = try JSONEncoder().encode(value)
    try FileManager.default.createDirectory(at:contextFile(page).deletingLastPathComponent(),
                                            withIntermediateDirectories:true)
    let layout = WorldArea(version:value.version,parents:value.parents,pins:[],geometryOnly:true)
    let index = contextFile(page).deletingLastPathComponent().appendingPathComponent("layout.json")
    try JSONEncoder().encode(layout).write(to:index,options:.atomic)
    for id in value.members(page) {
      try bytes.write(to:contextFile(id), options:.atomic)
    }
  }
}

struct WorldSyncReply: Decodable {
  let context: WorldArea?
  let version: String
  let area, staged: Int
  let remote, merged: [Int]
  let art: String
  let atlas, image: Data?
}

extension TabletWorldPage {
  @MainActor func reconcile(_ reply: WorldSyncReply, current: YazePencilMap) throws -> Bool {
    let area = current.map
    let prior = try draft(area)
    let baseline = prior?.baseline ?? tiles
    let previousArt = prior?.sheetHash ?? art
    guard reply.area == area, reply.remote.count == 1024, reply.merged.count == 1024,
          baseline.count == 1024, current.tiles.count == 1024,
          current.target == "\(base)-\(area)", current.revision == (prior?.revision ?? pngHash),
          reply.remote.allSatisfy({ (0..<count).contains($0) }),
          reply.merged.allSatisfy({ (0..<count).contains($0) }) else { throw YazePencilError.stale }
    for i in baseline.indices {
      let local = current.tiles[i], incoming = reply.remote[i]
      guard local == baseline[i] || incoming == baseline[i] || incoming == local,
            reply.merged[i] == (local == baseline[i] ? incoming : local) else {
        throw YazePencilError.stale
      }
    }
    guard reply.remote != baseline || reply.art != previousArt else {
      if var prior, prior.needsSync != false {
        prior.needsSync = false
        try JSONEncoder().encode(prior).write(to:file(area), options:.atomic)
      }
      return false
    }
    let directory = file(area).deletingLastPathComponent()
    try FileManager.default.createDirectory(at:directory, withIntermediateDirectories:true)
    if reply.art != previousArt {
      guard current.tiles == baseline, let bytes = reply.atlas, Self.digest(bytes) == reply.art,
            let sheet = UIImage(data:bytes)?.cgImage, sheet.width == 128, sheet.height == 8192
      else { throw YazePencilError.stale }
      try bytes.write(to:directory.appendingPathComponent(reply.art + ".png"), options:.atomic)
    }
    let png = reply.image ?? current.png
    guard (reply.merged == current.tiles && previousArt == reply.art) || reply.image != nil,
          let pixels = UIImage(data:png)?.cgImage, pixels.width == 512, pixels.height == 512
    else { throw YazePencilError.invalid }
    let updated = Draft(target:current.target, revision:UUID().uuidString, tiles:reply.merged,
                        png:png, needsSync:false, baseline:reply.remote, sheetHash:reply.art)
    try JSONEncoder().encode(updated).write(to:file(area),options:.atomic)
    return true
  }
}

extension YazePencilClient {
  // Catch up edits to other pages after reconnecting, even if the user never
  // visits them again. A cancelled upload leaves the durable draft queued.
  func flushOtherPages(excluding active: Int) async throws -> Int {
    let owner = try TabletWorldPage.source(active)
    let folder = owner.file(active).deletingLastPathComponent()
    guard FileManager.default.fileExists(atPath: folder.path) else { return 0 }
    var conflicts = 0
    for file in try FileManager.default.contentsOfDirectory(at:folder, includingPropertiesForKeys:nil) {
      try Task.checkCancellation()
      guard file.pathExtension == "json", let id = Int(file.deletingPathExtension().lastPathComponent),
            id != active, (0..<192).contains(id) else { continue }
      let page = try TabletWorldPage.source(id)
      guard page.base == owner.base, let draft = try page.draft(id),
            draft.needsSync != false else { continue }
      do {
        let model = YazePencilMap(target:draft.target, revision:draft.revision, map:id,
                                  brush:0, tiles:draft.tiles, png:draft.png)
        let response = try await syncPage(model)
        try Task.checkCancellation()
        guard area == active else { throw CancellationError() }
        _ = try page.reconcile(response, current:model)
      } catch YazePencilError.stale { conflicts += 1 }
    }
    return conflicts
  }

  func refreshNeighbors(_ context: WorldArea, active: Int) async throws -> Int {
    var conflicts = 0
    for id in context.members(active) where id != active {
      try Task.checkCancellation()
      guard area == active else { throw CancellationError() }
      do {
        let model = try TabletWorldPage.edit(id, change:nil)
        let response = try await syncPage(model)
        try Task.checkCancellation()
        guard area == active else { throw CancellationError() }
        guard response.version == context.version else { throw YazePencilError.stale }
        _ = try TabletWorldPage.source(id).reconcile(response, current:model)
      } catch YazePencilError.stale { conflicts += 1 }
    }
    return conflicts
  }

  func syncPage(_ map: YazePencilMap, context: Bool = false) async throws -> WorldSyncReply {
    let page = try TabletWorldPage.source(map.map)
    let draft = try page.draft(map.map)
    guard offline, map.revision == (draft?.revision ?? page.pngHash) else {
      throw YazePencilError.stale
    }
    let packet: [String:Any] = ["areaContext":context, "anchor":page.base, "baseTiles":draft?.baseline ?? page.tiles,
      "tiles":map.tiles, "art":draft?.sheetHash ?? page.art]
    let bytes = try await call("world",body:JSONSerialization.data(withJSONObject:packet),pageID:map.map)
    return try JSONDecoder().decode(WorldSyncReply.self,from:bytes)
  }
}
