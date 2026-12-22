import SwiftUI

/// Match the last inspected drawing across a push/pop. The source fingerprint
/// includes the palette and roster path for PNG artwork.
struct StudioDrawingChoice {
  let kind: SheetStudy.Kind?

  private static func key(_ source: TabletPainting.Binding, _ version: String) -> String {
    "Yaze.Studio.Drawing.\(version).\(source.key)"
  }
  static func store(_ kind: SheetStudy.Kind?, source: TabletPainting.Binding, version: String) {
    UserDefaults.standard.set(kind?.rawValue ?? "Source", forKey:key(source,version))
  }
  static func load(source: TabletPainting.Binding, version: String) -> Self? {
    guard let text = UserDefaults.standard.string(forKey:key(source,version)) else { return nil }
    return Self(kind: SheetStudy.Kind(rawValue:text))
  }

  static func preview(_ model: TabletPainting) throws -> (Data, String) {
    let source = try TabletSelectedSheet(model:model,page:0)
    let choice = load(source:model.bindings[0],version:model.room.version)
    let kind = choice == nil && !source.writable ? SheetStudy.Kind.a : choice?.kind
    if let kind {
      let drawing = try SheetStudy(kind, source:source, folder:TabletPainting.folder.appendingPathComponent("Studies"))
      if drawing.raster != source.indices || kind == .scratch { return (drawing.raster, kind.rawValue) }
    }
    return (source.indices, model.original[source.key] == source.indices ? "Source" : "Shared draft")
  }
}

struct StudioNPC {
  let entry: SpriteStudioPacket.Entry
  let drawing: SpriteStudioPacket.Drawing
  let version: String
  let shared: Int

  var filename: String { String(entry.asset.split(separator:"/").last ?? "") }
  var sharing: String {
    shared > 1 ? "This pack is shared by \(shared) characters. Variations stay with the entire pack."
               : "16 indexed colors · Ink 0 is transparent"
  }

  func open() throws -> TabletPainting {
    guard drawing.valid(asset:entry.asset) else { throw YazePencilError.stale }
    return try TabletPainting(spriteArt:drawing.indices,digest:drawing.digest,version:version,
                              colors:drawing.colors,folder:TabletPainting.folder)
  }
}

struct StudioNPCDestination: View {
  let artwork: StudioNPC
  @State private var painting: TabletPainting?
  @State private var failed = false

  var body: some View {
    Group {
      if let model = Binding($painting) {
        TabletSheetStudio(model:model,artwork:artwork)
      } else if failed {
        ContentUnavailableView("Artwork unavailable", systemImage:"square.dashed",
          description:Text("Refresh the sprite directory and reopen this drawing."))
      } else { ProgressView() }
    }.task {
      guard painting == nil else { return }
      do { painting = try artwork.open() } catch { failed = true }
    }
  }
}

struct StudioSpriteSubmission: Encodable {
  let sprite, subtype: Int
  let version, digest, study: String
  let pixels: Data

  private struct Request: Encodable {
    let anchor: String
    let spriteStudy: StudioSpriteSubmission
  }
  private struct Reply: Decodable {
    let version, digest, receipt: String
    let area, staged: Int
  }

  @MainActor func send(page: Int, name: String) async throws -> StudioDelivery {
    let anchor = try TabletWorldPage.source(page).base
    let request = Request(anchor: anchor, spriteStudy: self)
    let response = try await YazePencilClient().call("world", body: JSONEncoder().encode(request), pageID: page)
    let reply = try JSONDecoder().decode(Reply.self, from: response)
    guard reply.version == version, reply.digest == digest, reply.area == page, reply.staged == 1,
          try TabletWorldPage.source(page).base == anchor, reply.receipt.count == 64,
          reply.receipt.allSatisfy(\.isHexDigit) else { throw YazePencilError.invalid }
    return StudioDelivery(id: reply.receipt, title: "PNG · \(name) · \(study)", date: Date(), spriteArt: true)
  }
}

struct StudioSpriteReview: View {
  let artwork: StudioNPC
  let page: Int
  let pixels: Data
  let study: String
  @Binding var message: String
  @AppStorage("Yaze.World.sync") private var enabled = true
  @State private var sending = false

  private func send() async {
    guard enabled, !sending else { return }
    sending = true
    defer { sending = false }
    do {
      let draft = StudioSpriteSubmission(sprite: artwork.entry.sprite, subtype: artwork.entry.subtype,
        version: artwork.version, digest: artwork.drawing.digest, study: study, pixels: pixels)
      let delivery = try await draft.send(page: page, name: artwork.entry.name)
      do {
        try delivery.record(area: page)
        message = "Mac received the indexed PNG in sync/sprite-review/\(delivery.id.prefix(10))…"
      } catch { message = "Mac received the PNG. Couldn’t save a local receipt." }
    } catch YazePencilError.stale {
      message = "The project or artwork changed. Refresh Sprites. Your drawing is still saved."
    } catch { message = "Delivery unconfirmed. Check the Mac helper. Your drawing is still saved." }
  }

  var body: some View {
    Button(sending ? "Sending…" : "Send PNG to Mac",systemImage:"desktopcomputer") {
      Task { await send() }
    }.disabled(!enabled || sending).frame(minHeight:44)
  }
}
