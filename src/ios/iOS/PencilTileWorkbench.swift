import CryptoKit
import SwiftUI
import UIKit

// A recipe for future Mac review. Rendered art cannot tell us Tile8 IDs,
// priority, palette assignments, or whether a destination is safe to allocate.
// A Mac importer must resolve the source again and confirm an actual slot.
struct PencilTile16Draft: Codable, Identifiable {
  struct Piece: Codable, Equatable {
    let sourceTile16: Int
    let sourceCorner: Int
    var flipX = false
    var flipY = false
  }

  let version: Int
  let id: UUID
  let atlasDigest: Data
  let tileCount: Int
  let copiedFrom: Int
  // Destination order matches Yaze's Tile16 workbench: TL, TR, BL, BR.
  var pieces: [Piece]
  var previewPNG: Data
  var modified: Date

  fileprivate func matches(_ atlas: WorkbenchAtlas) -> Bool {
    version == 1 && tileCount == atlas.count && atlasDigest == atlas.digest &&
      atlas.contains(copiedFrom) && pieces.count == 4 &&
      pieces.allSatisfy { atlas.contains($0.sourceTile16) && (0..<4).contains($0.sourceCorner) }
  }
}

private func tileLabel(_ id: Int) -> String { String(format: "$%03X", id) }
private let cornerNames = ["Top left", "Top right", "Bottom left", "Bottom right"]

private struct WorkbenchAtlas {
  let pixels: CGImage
  let count: Int
  let digest: Data

  init?(image: UIImage, count: Int) {
    guard let pixels = image.cgImage, image.imageOrientation == .up,
          pixels.width == 128, (16...8192).contains(pixels.height),
          pixels.height % 16 == 0, count > 0,
          let bytes = pixels.dataProvider?.data else { return nil }
    self.pixels = pixels
    self.count = min(count, pixels.height / 16 * 8)
    self.digest = Data(SHA256.hash(data: bytes as Data))
  }

  func contains(_ id: Int) -> Bool { (0..<count).contains(id) }

  func image(_ id: Int, corner: Int? = nil) -> UIImage? {
    guard contains(id) else { return nil }
    var x = id % 8 * 16
    var y = id / 8 * 16
    if let corner {
      guard (0..<4).contains(corner) else { return nil }
      x += corner % 2 * 8
      y += corner / 2 * 8
    }
    let size = corner == nil ? 16 : 8
    guard let crop = pixels.cropping(to: CGRect(x: x, y: y, width: size, height: size)) else {
      return nil
    }
    return UIImage(cgImage: crop)
  }

  // Render exactly 16×16 pixels, with each flip about the center of its
  // destination quadrant. No scaling or interpolation of source pixels.
  @MainActor
  func preview(_ pieces: [PencilTile16Draft.Piece]) throws -> Data {
    let parts = pieces.compactMap { image($0.sourceTile16, corner: $0.sourceCorner) }
    guard parts.count == 4, pieces.count == 4 else { throw ShelfError.invalidSource }
    let format = UIGraphicsImageRendererFormat()
    format.scale = 1
    let renderer = UIGraphicsImageRenderer(size: CGSize(width: 16, height: 16), format: format)
    return renderer.pngData { rendering in
      let context = rendering.cgContext
      context.interpolationQuality = .none
      for (i, part) in parts.enumerated() {
        context.saveGState()
        context.translateBy(x: CGFloat(i % 2 * 8 + 4), y: CGFloat(i / 2 * 8 + 4))
        context.scaleBy(x: pieces[i].flipX ? -1 : 1, y: pieces[i].flipY ? -1 : 1)
        part.draw(in: CGRect(x: -4, y: -4, width: 8, height: 8))
        context.restoreGState()
      }
    }
  }
}

private enum ShelfError: Error { case invalidSource, changedDraft }

private enum TileDraftShelf {
  static let directory = URL.applicationSupportDirectory
    .appendingPathComponent("YazePencil", isDirectory: true)
    .appendingPathComponent("Tile16Drafts", isDirectory: true)

  static func read() throws -> [PencilTile16Draft] {
    let files = FileManager.default
    guard files.fileExists(atPath: directory.path) else { return [] }
    let urls = try files.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)
    return urls.compactMap { url -> PencilTile16Draft? in
      guard url.pathExtension == "json", let uuid = UUID(uuidString: url.deletingPathExtension().lastPathComponent),
            let data = try? Data(contentsOf: url),
            let draft = try? JSONDecoder().decode(PencilTile16Draft.self, from: data),
            draft.id == uuid, draft.version == 1, draft.pieces.count == 4 else { return nil }
      return draft
    }.sorted { $0.modified > $1.modified }
  }

  static func save(_ draft: PencilTile16Draft, replacing previous: PencilTile16Draft?) throws {
    var root = directory
    try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    var values = URLResourceValues()
    values.isExcludedFromBackup = true
    try root.setResourceValues(values)
    let url = root.appendingPathComponent(draft.id.uuidString + ".json")
    if let previous {
      let stored = try JSONDecoder().decode(PencilTile16Draft.self, from: Data(contentsOf: url))
      guard stored.id == previous.id, stored.modified == previous.modified,
            stored.pieces == previous.pieces, stored.atlasDigest == draft.atlasDigest else {
        throw ShelfError.changedDraft
      }
    } else if FileManager.default.fileExists(atPath: url.path) {
      throw ShelfError.changedDraft
    }
    try JSONEncoder().encode(draft).write(to: url, options: [.atomic, .completeFileProtection])
  }
}

private struct TilePixels: View {
  let image: UIImage?
  let side: CGFloat

  var body: some View {
    Group {
      if let image {
        Image(uiImage: image).interpolation(.none).resizable()
      } else {
        Image(systemName: "questionmark.square.dashed").foregroundStyle(.secondary)
      }
    }
    .frame(width: side, height: side)
    .accessibilityHidden(true)
  }
}

// Only actual atlas IDs can leave this view via choose. New Tile16 never
// calls the brush callback and never infers a free ID from map-local usage.
struct PencilTileWorkbench: View {
  private let atlas: WorkbenchAtlas?
  private let used: Set<Int>
  private let choose: (Int) -> Void
  @Environment(\.dismiss) private var dismiss
  @State private var current: Int
  @State private var drafts: [PencilTile16Draft] = []
  @State private var editing: PencilTile16Draft?
  @State private var problem: String?

  init(atlas: UIImage, count: Int, selected: Int, used: Set<Int>,
       choose: @escaping (Int) -> Void) {
    let source = WorkbenchAtlas(image: atlas, count: count)
    self.atlas = source
    self.used = used
    self.choose = choose
    _current = State(initialValue: source?.contains(selected) == true ? selected : 0)
  }

  var body: some View {
    NavigationStack {
      Group {
        if let atlas {
          VStack(spacing: 10) {
            AtlasBrowser(atlas: atlas, used: used, selection: $current)
            Divider()
            selectionBar(atlas)
          }
        } else {
          ContentUnavailableView("Tile16 atlas unavailable", systemImage: "square.grid.2x2",
            description: Text("Refresh the map in Pencil Remote and reopen Tile16."))
        }
      }
      .navigationTitle("Tile16")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) { Button("Back") { dismiss() } }
        ToolbarItem(placement: .primaryAction) {
          if let atlas {
            NavigationLink {
              draftList(atlas)
            } label: {
              Label("Drafts (\(drafts.count))", systemImage: "tray")
                .labelStyle(.titleAndIcon)
            }
          }
        }
      }
      .onAppear { reloadDrafts() }
      .alert("Tile16 drafts", isPresented: Binding(
        get: { problem != nil }, set: { if !$0 { problem = nil } }
      )) { Button("OK") {} } message: { Text(problem ?? "") }
    }
    // Keep presentation attached to the stack when Drafts is pushed.
    .fullScreenCover(item: $editing, onDismiss: reloadDrafts) { draft in
      if let atlas {
        TileComposer(atlas: atlas, used: used, draft: draft, saved: remember)
      }
    }
  }

  private func selectionBar(_ atlas: WorkbenchAtlas) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack {
        TilePixels(image: atlas.image(current), side: 48)
        VStack(alignment: .leading) {
          Text("Tile16 \(tileLabel(current))").font(.headline.monospacedDigit())
          Text(used.contains(current) ? "On this map" : "Not on this map")
            .font(.subheadline).foregroundStyle(.secondary)
        }
      }
      ViewThatFits(in: .horizontal) {
        HStack { actions(atlas) }
        VStack(alignment: .leading) { actions(atlas) }
      }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
    .padding(.horizontal).padding(.bottom, 8)
  }

  @ViewBuilder private func actions(_ atlas: WorkbenchAtlas) -> some View {
    Button {
      guard atlas.contains(current) else { return }
      choose(current)
      dismiss()
    } label: {
      Label("Choose \(tileLabel(current))", systemImage: "paintbrush")
        .fixedSize(horizontal: true, vertical: false)
    }
    .buttonStyle(.borderedProminent).controlSize(.large)
    Button {
      do {
        let pieces = (0..<4).map { PencilTile16Draft.Piece(sourceTile16: current, sourceCorner: $0) }
        let draft = PencilTile16Draft(version: 1, id: UUID(), atlasDigest: atlas.digest,
          tileCount: atlas.count, copiedFrom: current, pieces: pieces,
          previewPNG: try atlas.preview(pieces), modified: Date())
        try TileDraftShelf.save(draft, replacing: nil)
        remember(draft)
        editing = draft
      } catch {
        problem = "Couldn’t create a private draft on this iPad. Check storage and try again."
      }
    } label: {
      Label("New Tile16", systemImage: "plus").fixedSize(horizontal: true, vertical: false)
    }
    .buttonStyle(.bordered).controlSize(.large)
    .accessibilityHint("Copies the selected tile into an iPad draft without assigning an ID.")
  }

  private func remember(_ draft: PencilTile16Draft) {
    drafts.removeAll { $0.id == draft.id }
    drafts.insert(draft, at: 0)
  }

  private func reloadDrafts() {
    do { drafts = try TileDraftShelf.read() }
    catch { problem = "Couldn’t read local drafts. Unlock the iPad and reopen Tile16." }
  }

  private func draftList(_ atlas: WorkbenchAtlas) -> some View {
    List {
      Section {
        ForEach(drafts) { draft in
          let editable = draft.matches(atlas)
          Button { editing = draft } label: {
            HStack(spacing: 14) {
              TilePixels(image: UIImage(data: draft.previewPNG), side: 64)
              VStack(alignment: .leading) {
                Text("From \(tileLabel(draft.copiedFrom))").font(.headline)
                Text(draft.modified.formatted(date: .abbreviated, time: .standard))
                  .font(.subheadline).foregroundStyle(.secondary)
                Text(editable ? "Resume draft" : "Different atlas · Preview only")
                  .font(.footnote)
              }
            }
          }.disabled(!editable)
        }
      } footer: {
        Text("Drafts stay on this iPad. Open the same atlas to edit a draft. Yaze on Mac must confirm a destination before a tile can be used.")
      }
    }
    .overlay {
      if drafts.isEmpty {
        ContentUnavailableView("No drafts", systemImage: "tray",
          description: Text("Select an existing tile and tap New Tile16."))
      }
    }
    .navigationTitle("Local drafts")
  }
}

private struct AtlasBrowser: View {
  enum Usage: String, CaseIterable {
    case all = "All tiles"
    case here = "On this map"
    case other = "Other tiles"
  }

  let atlas: WorkbenchAtlas
  let used: Set<Int>
  @Binding var selection: Int
  @State private var usage = Usage.all
  @State private var query = ""
  @FocusState private var enteringID: Bool

  private var term: String {
    var result = query.trimmingCharacters(in: .whitespacesAndNewlines).uppercased()
    if result.hasPrefix("0X") { result.removeFirst(2) }
    else if result.hasPrefix("$") { result.removeFirst() }
    return result
  }

  private var matches: [Int] {
    let text = term
    guard text.count <= 3, text.allSatisfy(\.isHexDigit) else { return [] }
    return (0..<atlas.count).filter { id in
      if usage == .here && !used.contains(id) { return false }
      if usage == .other && used.contains(id) { return false }
      return text.isEmpty || String(format: "%03X", id).hasPrefix(text) ||
        String(id, radix: 16, uppercase: true) == text
    }
  }

  private func focus(_ ids: [Int], proxy: ScrollViewProxy) {
    guard let first = ids.first else { return }
    if let exact = Int(term, radix: 16), ids.contains(exact) {
      selection = exact
    } else if !ids.contains(selection) {
      selection = first
    }
    proxy.scrollTo(selection, anchor: .center)
  }

  var body: some View {
    let ids = matches
    ScrollViewReader { proxy in
      VStack(spacing: 8) {
        ViewThatFits(in: .horizontal) {
          HStack(spacing: 8) { usageButtons }
          usagePicker
        }
        .padding(.horizontal)
        HStack {
          Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
          TextField("Hex ID · 3C5, $3C5 or 0x3C5", text: $query)
            .accessibilityLabel("Search Tile16 by hexadecimal ID")
            .autocorrectionDisabled().textInputAutocapitalization(.characters)
            .focused($enteringID).submitLabel(.go)
            .onSubmit { focus(ids, proxy: proxy) }
          if !query.isEmpty {
            Button { query = "" } label: {
              Image(systemName: "xmark.circle.fill").frame(width: 44, height: 44)
            }.accessibilityLabel("Clear search")
          }
          Text("\(ids.count)").monospacedDigit().foregroundStyle(.secondary)
            .accessibilityLabel("\(ids.count) matching tiles")
        }
        .padding(.horizontal, 12).frame(minHeight: 46)
        .background(Color(uiColor: .secondarySystemFill), in: RoundedRectangle(cornerRadius: 12))
        .padding(.horizontal)
        if ids.isEmpty {
          ContentUnavailableView {
            Label("No matching tiles", systemImage: "magnifyingglass")
          } description: {
            Text("Enter up to three hex digits or change the map filter.")
          } actions: {
            Button("Show all tiles") { usage = .all; query = ""; enteringID = false }
          }
        } else {
          grid(ids)
            .onAppear { proxy.scrollTo(selection, anchor: .center) }
        }
      }
      .onChange(of: usage) { _, _ in focus(ids, proxy: proxy) }
      .onChange(of: query) { _, _ in focus(ids, proxy: proxy) }
    }
  }

  private var usagePicker: some View {
    Picker("Map usage", selection: $usage) {
      ForEach(Usage.allCases, id: \.self) { mode in Text(mode.rawValue).tag(mode) }
    }
    .pickerStyle(.menu)
    .frame(minHeight: 44)
    .accessibilityLabel("Filter by use on this map")
  }

  @ViewBuilder private var usageButtons: some View {
    ForEach(Usage.allCases, id: \.self) { mode in
      Button {
        usage = mode
      } label: {
        Text(mode.rawValue).fixedSize().padding(.horizontal, 12).frame(minHeight: 44)
          .background(usage == mode ? Color.accentColor : Color(uiColor: .secondarySystemFill),
                      in: RoundedRectangle(cornerRadius: 12))
          .foregroundStyle(usage == mode ? Color.white : Color.primary)
      }
      .buttonStyle(.plain)
      .accessibilityAddTraits(usage == mode ? .isSelected : [])
    }
  }

  // Keep the native eight-column order. Narrow split views can scroll across
  // the atlas instead of shrinking individual controls below 44 points.
  private func grid(_ ids: [Int]) -> some View {
    GeometryReader { proxy in
      let width = max(48, min(88, floor((proxy.size.width - 44) / 8)))
      let columns = Array(repeating: GridItem(.fixed(width), spacing: 4), count: 8)
      ScrollView([.horizontal, .vertical]) {
        LazyVGrid(columns: columns, spacing: 6) {
          ForEach(ids, id: \.self) { id in
            cell(id, width: width).id(id)
          }
        }
        .frame(width: 8 * width + 28)
        .padding(8)
        .frame(minWidth: proxy.size.width)
      }
      .scrollDismissesKeyboard(.immediately)
    }
  }

  private func cell(_ id: Int, width: CGFloat) -> some View {
    let highlighted = id == selection
    let present = used.contains(id)
    return Button {
      selection = id
      enteringID = false
    } label: {
      VStack(spacing: 4) {
        TilePixels(image: atlas.image(id), side: width - 8)
        HStack(spacing: 3) {
          if present {
            Image(systemName: "circle.fill").font(.system(size: 6)).foregroundStyle(.teal)
          }
          Text(String(format: "%03X", id))
            .font(.caption.monospaced()).lineLimit(1).minimumScaleFactor(0.65)
        }
      }
      .frame(width: width).padding(.vertical, 5)
      .background(Color(uiColor: .secondarySystemBackground), in: RoundedRectangle(cornerRadius: 7))
      .overlay(RoundedRectangle(cornerRadius: 7)
        .strokeBorder(highlighted ? Color.accentColor : Color.clear, lineWidth: 3))
      .overlay(alignment: .topTrailing) {
        if highlighted {
          Image(systemName: "checkmark.circle.fill")
            .symbolRenderingMode(.palette).foregroundStyle(.white, Color.accentColor)
        }
      }
      .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .accessibilityLabel("Tile \(tileLabel(id))")
    .accessibilityValue(present ? "On this map" : "Not on this map")
    .accessibilityAddTraits(highlighted ? .isSelected : [])
  }
}

private struct TileComposer: View {
  typealias Piece = PencilTile16Draft.Piece

  let atlas: WorkbenchAtlas
  let used: Set<Int>
  let saved: (PencilTile16Draft) -> Void
  @Environment(\.dismiss) private var dismiss
  @Environment(\.dynamicTypeSize) private var typeSize
  @State private var draft: PencilTile16Draft
  @State private var destination = 0
  @State private var source: Int
  @State private var pickingSource = false
  @State private var undo: [[Piece]] = []
  @State private var redo: [[Piece]] = []
  @State private var problem: String?

  init(atlas: WorkbenchAtlas, used: Set<Int>, draft: PencilTile16Draft,
       saved: @escaping (PencilTile16Draft) -> Void) {
    self.atlas = atlas
    self.used = used
    self.saved = saved
    _draft = State(initialValue: draft)
    _source = State(initialValue: draft.pieces[0].sourceTile16)
  }

  var body: some View {
    NavigationStack {
      GeometryReader { geometry in
        let wide = geometry.size.width >= 860 && !typeSize.isAccessibilitySize
        HStack(alignment: .top, spacing: 0) {
          ScrollView {
            controls(inlineAtlas: wide, stacked: geometry.size.width < 360 || typeSize.isAccessibilitySize)
              .frame(maxWidth: 480).padding(.horizontal, 16).padding(.bottom)
              .frame(maxWidth: .infinity)
          }
          .frame(maxWidth: wide ? 390 : .infinity)
          if wide {
            Divider()
            VStack {
              Text("Source tile \(tileLabel(source))").font(.headline)
              AtlasBrowser(atlas: atlas, used: used, selection: $source)
            }
          }
        }
      }
      .navigationTitle("Tile16 draft")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } }
        ToolbarItemGroup(placement: .topBarLeading) {
          Button("Undo", systemImage: "arrow.uturn.backward") { step(back: true) }
            .disabled(undo.isEmpty)
          Button("Redo", systemImage: "arrow.uturn.forward") { step(back: false) }
            .disabled(redo.isEmpty)
        }
      }
      .fullScreenCover(isPresented: $pickingSource) {
        DonorPicker(atlas: atlas, used: used, source: source) { source = $0 }
      }
      .alert("Draft unchanged", isPresented: Binding(
        get: { problem != nil }, set: { if !$0 { problem = nil } }
      )) { Button("OK") {} } message: { Text(problem ?? "") }
    }
  }

  private func controls(inlineAtlas: Bool, stacked: Bool) -> some View {
    let layout = stacked ? AnyLayout(VStackLayout(spacing: 12)) :
      AnyLayout(HStackLayout(alignment: .top, spacing: 18))
    let piece = draft.pieces[destination]
    return VStack(alignment: .leading, spacing: 14) {
      Label("Saved on this iPad", systemImage: "checkmark.circle")
        .font(.subheadline.weight(.medium))
      Text("Select a draft corner, then tap an 8×8 source corner to replace it.")
        .font(.callout)
      layout {
        corners(donor: false)
        corners(donor: true)
      }
      .frame(maxWidth: .infinity)
      if !inlineAtlas {
        Button {
          pickingSource = true
        } label: {
          Label("Change source tile", systemImage: "square.grid.3x3")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.bordered).controlSize(.large)
      }
      Text("\(cornerNames[destination]) ← \(tileLabel(piece.sourceTile16)) · \(cornerNames[piece.sourceCorner])")
        .font(.subheadline.weight(.medium))
      ViewThatFits(in: .horizontal) {
        HStack { flipButtons }
        VStack(alignment: .leading) { flipButtons }
      }
      Divider()
      HStack(alignment: .center, spacing: 14) {
        TilePixels(image: UIImage(data: draft.previewPNG), side: 96)
          .accessibilityHidden(false)
          .accessibilityLabel("Assembled 16 by 16 preview")
        VStack(alignment: .leading, spacing: 4) {
          Text("Preview").font(.headline)
          Text("From \(tileLabel(draft.copiedFrom))").font(.subheadline)
          Menu {
            Button("Mirror entire tile horizontally") { mirror(horizontal: true) }
            Button("Mirror entire tile vertically") { mirror(horizontal: false) }
          } label: {
            Label("Mirror tile", systemImage: "rectangle.split.2x1")
              .frame(minHeight: 44)
          }
        }
      }
      Text("Local draft only. The Mac must check the source art and confirm a destination ID before use.")
        .font(.footnote).foregroundStyle(.secondary)
    }
  }

  private func corners(donor: Bool) -> some View {
    VStack(spacing: 6) {
      Text(donor ? "Source \(tileLabel(source))" : "Draft").font(.headline)
      VStack(spacing: 2) {
        ForEach(0..<2, id: \.self) { row in
          HStack(spacing: 2) {
            ForEach(0..<2, id: \.self) { column in
              quadrant(row * 2 + column, donor: donor)
            }
          }
        }
      }
    }
  }

  private func quadrant(_ index: Int, donor: Bool) -> some View {
    let piece = donor ? Piece(sourceTile16: source, sourceCorner: index) : draft.pieces[index]
    let active = !donor && destination == index
    return Button {
      if donor { edit { $0[destination] = piece } }
      else { destination = index }
    } label: {
      TilePixels(image: atlas.image(piece.sourceTile16, corner: piece.sourceCorner), side: 68)
        .scaleEffect(x: piece.flipX ? -1 : 1, y: piece.flipY ? -1 : 1)
        .overlay(Rectangle().strokeBorder(active ? Color.accentColor : Color.secondary.opacity(0.4),
                                          lineWidth: active ? 4 : 1))
        .overlay(alignment: .topLeading) {
          if active {
            Image(systemName: "checkmark.circle.fill")
              .symbolRenderingMode(.palette).foregroundStyle(.white, Color.accentColor)
          }
        }
        .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .accessibilityLabel(donor ? "Copy \(cornerNames[index]) into \(cornerNames[destination])" :
                          "Edit \(cornerNames[index])")
    .accessibilityValue("Tile \(tileLabel(piece.sourceTile16)), \(cornerNames[piece.sourceCorner])")
    .accessibilityAddTraits(active ? .isSelected : [])
  }

  @ViewBuilder private var flipButtons: some View {
    flipButton(horizontal: true)
    flipButton(horizontal: false)
  }

  private func flipButton(horizontal: Bool) -> some View {
    let part = draft.pieces[destination]
    let flipped = horizontal ? part.flipX : part.flipY
    return Button {
      edit { parts in
        if horizontal { parts[destination].flipX.toggle() }
        else { parts[destination].flipY.toggle() }
      }
    } label: {
      Label(horizontal ? "Flip X" : "Flip Y", systemImage: horizontal ? "arrow.left.and.right" : "arrow.up.and.down")
        .fixedSize().frame(minHeight: 44).padding(.horizontal, 12)
        .background(flipped ? Color.accentColor : Color(uiColor: .secondarySystemFill),
                    in: RoundedRectangle(cornerRadius: 10))
        .foregroundStyle(flipped ? Color.white : Color.primary)
    }
    .buttonStyle(.plain)
    .accessibilityLabel(horizontal ? "Flip corner horizontally" : "Flip corner vertically")
    .accessibilityValue(flipped ? "Flipped" : "Original")
    .accessibilityAddTraits(flipped ? .isSelected : [])
  }

  private func mirror(horizontal: Bool) {
    edit { parts in
      let source = parts
      for index in 0..<4 {
        parts[index] = source[index ^ (horizontal ? 1 : 2)]
        if horizontal { parts[index].flipX.toggle() }
        else { parts[index].flipY.toggle() }
      }
    }
  }

  private func edit(_ update: (inout [Piece]) -> Void) {
    let original = draft.pieces
    var next = original
    update(&next)
    guard original != next, commit(next) else { return }
    if undo.count >= 100 { undo.removeFirst() }
    undo.append(original)
    redo.removeAll()
  }

  private func step(back: Bool) {
    let current = draft.pieces
    guard let next = back ? undo.last : redo.last, commit(next) else { return }
    if back {
      undo.removeLast()
      redo.append(current)
    } else {
      redo.removeLast()
      undo.append(current)
    }
  }

  private func commit(_ pieces: [Piece]) -> Bool {
    do {
      var next = draft
      next.pieces = pieces
      next.modified = Date()
      next.previewPNG = try atlas.preview(pieces)
      try TileDraftShelf.save(next, replacing: draft)
      draft = next
      saved(next)
      return true
    } catch ShelfError.changedDraft {
      problem = "The saved draft changed elsewhere. Close this editor and reopen the draft."
    } catch {
      problem = "Couldn’t save this change. Check iPad storage and try again."
    }
    return false
  }
}

private struct DonorPicker: View {
  let atlas: WorkbenchAtlas
  let used: Set<Int>
  let choose: (Int) -> Void
  @Environment(\.dismiss) private var dismiss
  @State private var current: Int

  init(atlas: WorkbenchAtlas, used: Set<Int>, source: Int, choose: @escaping (Int) -> Void) {
    self.atlas = atlas
    self.used = used
    self.choose = choose
    _current = State(initialValue: source)
  }

  var body: some View {
    NavigationStack {
      AtlasBrowser(atlas: atlas, used: used, selection: $current)
        .navigationTitle("Source tile")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
          ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
          ToolbarItem(placement: .confirmationAction) {
            Button("Use \(tileLabel(current))") {
              choose(current)
              dismiss()
            }
          }
        }
    }
  }
}
