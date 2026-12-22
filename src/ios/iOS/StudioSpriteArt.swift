import Foundation
import CryptoKit

/// The preview and editing hit map use the same pose, flips, transparency and row.
/// Never infer the source of a tile from its OBJ number alone.
struct StudioPose {
  let title, version, digest: String
  let sheet, initialFrame, initialClip: Int
  let pose: SpriteStudioPacket.Pose
  let palettes: [[UInt32]]
  private let left, top, width, height: Int
  private let tileRows: [Int]
  let paletteNote: String

  static func rgba(_ value: Int) -> UInt32 {
    UInt32((value >> 16) | (value & 0xff00) | ((value & 255) << 16)) | 0xff000000
  }

  init?(entry: SpriteStudioPacket.Entry, version: String, frame: Int, clip: Int,
        sheet: Int, room: Int?, override: Int?, art: [TabletLibraryKey: SpriteStudioPacket.Art]) {
    guard let pose = entry.pose, pose.valid, pose.frames.indices.contains(frame),
          pose.frames[frame].contains(where: { $0.sheet == sheet }) else { return nil }
    let all = pose.frames.flatMap { $0 }
    var byRow = [[UInt32]](repeating: [], count: 8)
    var digest: String?
    var checked = Set<TabletLibraryKey>()
    var sources = Set<String>()
    var used = [Set<Int>](repeating: [], count: 64)
    for cell in all where cell.sheet == sheet {
      guard let key = SpriteStudioPacket.key(cell, room: room, row: override, version: version),
            let image = art[key], digest == nil || image.digest == digest else { return nil }
      if checked.insert(key).inserted, !image.valid { return nil }
      digest = image.digest
      used[cell.tile].insert(cell.row)
      if byRow[cell.row].isEmpty {
        let resolved = image.resolved(pose,cell:cell,room:room)
        byRow[cell.row] = resolved.colors.map(Self.rgba)
        sources.insert(resolved.half)
      }
    }
    guard let digest, let left = all.map(\.x).min(), let right = all.map(\.x).max(),
          let top = all.map(\.y).min(), let bottom = all.map(\.y).max() else { return nil }
    self.left = left
    self.top = top
    width = right - left + 8
    height = bottom - top + 8
    self.title = entry.name
    self.version = version
    self.sheet = sheet
    self.digest = digest
    self.pose = pose
    self.palettes = byRow
    self.tileRows = used.map { $0.count == 1 ? ($0.first ?? 8) : 8 }
    self.initialFrame = frame
    self.initialClip = clip
    self.paletteNote = room.map { String(format: "Room $%03X", $0) +
      (override.map { " · Preview row \($0)" } ?? " · Authored rows") } ?? (sources.count == 1 ? sources.first ?? "Index preview" : "Per-piece OBJ rows")
  }

  // Row 8 is the sheet's original preview. A tile outside the pose, or
  // reused through conflicting rows, has no single character palette.
  func sheetRows(frame: Int) -> [Int] {
    guard pose.frames.indices.contains(frame) else { return tileRows }
    var rows = tileRows
    var seen: [Int:Int] = [:]
    for cell in pose.frames[frame] where cell.sheet == sheet {
      if let row = seen[cell.tile], row != cell.row { rows[cell.tile] = 8 }
      else { rows[cell.tile] = cell.row }
      seen[cell.tile] = rows[cell.tile]
    }
    return rows
  }

  func matches(_ packet: TabletLibraryData) -> Bool {
    guard packet.version == version, packet.id == sheet, packet.variant == 0,
          let source = try? TabletSelectedSheet(packet: packet) else { return false }
    return source.window == "Global" && source.fingerprint == digest && source.limit == 7
  }

  func map(frame: Int, bytes: Data) -> StudioPixelMap? {
    guard pose.frames.indices.contains(frame), bytes.count == 4096 else { return nil }
    let cells = pose.frames[frame]
    // A single unmapped piece can occlude a known tile. Keep the frame preview-only
    // instead of painting through an unknown foreground.
    guard cells.allSatisfy({ $0.sheet == sheet }) else { return nil }
    var offsets = [Int](repeating: -1, count: width*height)
    var rows = [Int](repeating: 0, count: width*height)
    for c in cells {
      for v in 0..<8 {
        for u in 0..<8 {
          let i = (c.y-top+v)*width + c.x-left+u
          let offset = c.offset(u,v)
          // Top visible ink wins. Keep the frontmost transparent cell for new ink.
          if offsets[i] < 0 || (bytes[offsets[i]] == 0 && bytes[offset] != 0) {
            offsets[i] = offset
            rows[i] = c.row
          }
        }
      }
    }
    return StudioPixelMap(width: width, height: height, offsets: offsets, paletteRows: rows)
  }
}

/// A user-selected grid for art without an animation table. This is a viewing
/// convention only and is never exported as pose or timing metadata.
struct StudioFrameGrid: Hashable {
  let width, height, columns, count, x, y: Int
  private let stride: Int

  init?(sourceWidth: Int, sourceHeight: Int, frameWidth: Int, frameHeight: Int, x: Int = 0, y: Int = 0) {
    guard (1...256).contains(sourceWidth), (1...256).contains(sourceHeight),
          (1...sourceWidth).contains(frameWidth), (1...sourceHeight).contains(frameHeight),
          (0...sourceWidth-frameWidth).contains(x), (0...sourceHeight-frameHeight).contains(y) else { return nil }
    width = frameWidth
    height = frameHeight
    self.x = x
    self.y = y
    columns = (sourceWidth-x) / width
    count = columns * ((sourceHeight-y) / height)
    stride = sourceWidth
  }

  static let presets = [(8,8), (16,16), (16,24), (32,32)].map { width, height in
    StudioFrameGrid(sourceWidth:128, sourceHeight:32, frameWidth:width, frameHeight:height)!
  }

  // Align the grid with the selection. A pack may have margins or rows of
  // unused pixels. Never include a cropped tile in a writable frame.
  static func fromSelection(_ rect: SheetRect) -> Self? {
    guard rect.width >= 4, rect.height >= 4 else { return nil }
    return Self(sourceWidth:128, sourceHeight:32, frameWidth:rect.width, frameHeight:rect.height,
                x:rect.x % rect.width, y:rect.y % rect.height)
  }

  func frame(containing offset: Int) -> Int? {
    guard offset >= 0 else { return nil }
    let col = offset % stride - x, row = offset / stride - y
    guard col >= 0, row >= 0, col < columns * width, row / height < count / columns else { return nil }
    return row / height * columns + col / width
  }

  func map(_ n: Int) -> StudioPixelMap? {
    guard (0..<count).contains(n) else { return nil }
    let start = (y + (n / columns)*height)*stride + x + (n % columns)*width
    let indices = (0..<(width*height)).map { start + ($0/width)*stride + $0%width }
    return StudioPixelMap(width: width, height: height, offsets: indices)
  }
}

struct StudioPlayback {
  var frame = 0
  var clip = -1
  var playing = false
  var onion = false
  var fps = 6
  var grid = StudioFrameGrid.presets[1]
  var frames = false
  var loop: ClosedRange<Int>?

  mutating func use(_ next: StudioFrameGrid, at cursor: Int) {
    playing = false
    grid = next
    frame = next.frame(containing: cursor) ?? 0
    loop = nil
  }

  // Only view settings are stored. Never restore playback, inferred OAM,
  // cursor coordinates or a live connection from the previous session.
  struct Preview: Codable {
    let width, height, x, y, first, last, fps: Int
    let onion: Bool
  }

  var preview: Preview {
    let range = range(for:nil, count:grid.count)
    return Preview(width:grid.width, height:grid.height, x:grid.x, y:grid.y,
                   first:range.lowerBound, last:range.upperBound, fps:fps, onion:onion)
  }

  mutating func restore(_ saved: Preview, at cursor: Int) {
    guard saved.width >= 4, saved.height >= 4, (1...24).contains(saved.fps),
          let next = StudioFrameGrid(sourceWidth:128, sourceHeight:32, frameWidth:saved.width,
                                    frameHeight:saved.height, x:saved.x, y:saved.y),
          saved.first >= 0, saved.last >= saved.first, saved.last < next.count else { return }
    use(next, at:cursor)
    if saved.first > 0 || saved.last < next.count-1 { loop = saved.first...saved.last }
    fps = saved.fps
    onion = saved.onion
  }

  func range(for pose: StudioPose?, count: Int) -> ClosedRange<Int> {
    if let pose, pose.pose.clips.indices.contains(clip) {
      let sequence = pose.pose.clips[clip]
      return sequence.first...sequence.last
    }
    if pose == nil, let loop, loop.lowerBound >= 0, loop.upperBound < count { return loop }
    return 0...max(0, count-1)
  }

  mutating func playPause(in range: ClosedRange<Int>) {
    if !range.contains(frame) { frame = range.lowerBound }
    playing.toggle()
  }

  mutating func step(_ direction: Int, in range: ClosedRange<Int>) {
    guard range.contains(frame) else {
      frame = direction > 0 ? range.lowerBound : range.upperBound
      return
    }
    frame = direction > 0 ? (frame < range.upperBound ? frame+1 : range.lowerBound)
                          : (frame > range.lowerBound ? frame-1 : range.upperBound)
  }
}

#if os(iOS)
import SwiftUI

struct StudioTimeline: View {
  @Binding var playback: StudioPlayback
  let pose: StudioPose?
  let count: Int
  let cursor: Int
  let thumbnail: (Int) -> CGImage?

  private func strip(_ range: ClosedRange<Int>) -> some View {
    ScrollViewReader { reader in
      ScrollView(.horizontal) {
        LazyHStack(spacing: 6) {
          ForEach(0..<count, id: \.self) { n in
            let active = n == playback.frame
            Button {
              playback.playing = false
              if pose != nil && !range.contains(n) { playback.clip = -1 }
              playback.frame = n
            } label: {
              VStack(spacing: 2) {
                ZStack {
                  Color(uiColor: .tertiarySystemFill)
                  if let image = thumbnail(n) {
                    Image(decorative: image, scale: 1).resizable().interpolation(.none).scaledToFit()
                  } else { Image(systemName: "square.dashed") }
                }.frame(width: 46, height: 46).clipShape(RoundedRectangle(cornerRadius: 6))
                Text("\(n+1)").font(.caption2.monospacedDigit().weight(.medium))
              }
              .padding(3)
              .background(active ? Color.studioAccent.opacity(0.15) : .clear, in: RoundedRectangle(cornerRadius: 9))
              .overlay(RoundedRectangle(cornerRadius: 9).strokeBorder(active ? Color.studioAccent : .clear, lineWidth: 2))
              .opacity(active || range.contains(n) ? 1 : 0.5)
            }.buttonStyle(.plain).accessibilityLabel("Frame \(n+1)")
              .accessibilityAddTraits(active ? .isSelected : []).id(n)
          }
        }.padding(.vertical, 3)
      }
      .scrollIndicators(.hidden)
      .onChange(of: playback.frame, initial: true) { _, value in
        if !playback.playing { reader.scrollTo(value, anchor: .center) }
      }
    }
    .frame(height: 82)
  }

  var body: some View {
    let range = playback.range(for: pose, count: count)
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 2) {
        Button("Previous frame", systemImage: "backward.end.fill") {
          playback.playing = false
          playback.step(-1, in: range)
        }
        Button(playback.playing ? "Pause" : "Play preview",
               systemImage: playback.playing ? "pause.fill" : "play.fill") { playback.playPause(in: range) }
        Button("Next frame", systemImage: "forward.end.fill") {
          playback.playing = false
          playback.step(1, in: range)
        }
        Spacer(minLength: 2)
        Text("\(playback.frame+1) / \(count)").monospacedDigit().font(.callout)
      }.buttonStyle(StudioButtonStyle()).labelStyle(.iconOnly).disabled(range.lowerBound == range.upperBound)
      strip(range)
      if let pose {
        if !pose.pose.clips.isEmpty {
          StudioChoices(title:"Sequence",values:[-1]+Array(pose.pose.clips.indices),
                        selected:Binding(get:{ playback.clip },set:{ clip in
            playback.playing = false
            playback.clip = clip
            playback.frame = playback.range(for:pose,count:count).lowerBound
          })) { n in
            guard n >= 0 else { return "All frames" }
            let clip = pose.pose.clips[n]
            return "\(clip.state) · \(clip.facing)"
          }
        }
      } else {
        Picker("Frame size", selection: Binding(get: { playback.grid }, set: { playback.use($0, at:cursor) })) {
          ForEach(StudioFrameGrid.presets, id: \.self) { grid in
            Text(grid.width == grid.height ? "\(grid.width)" : "\(grid.width)×\(grid.height)").tag(grid)
          }
          if !StudioFrameGrid.presets.contains(playback.grid) {
            Text("Custom").tag(playback.grid)
          }
        }.pickerStyle(.segmented)
        Text("\(playback.grid.width) × \(playback.grid.height) px · Select an area in Sheet for a custom frame.")
          .font(.caption).foregroundStyle(.secondary)
        HStack {
          Button("Set start") {
            playback.playing = false
            playback.loop = playback.frame...max(playback.frame, range.upperBound)
          }
          Button("Set end") {
            playback.playing = false
            playback.loop = min(playback.frame, range.lowerBound)...playback.frame
          }
          Button("All") { playback.loop = nil }.disabled(playback.loop == nil)
        }.buttonStyle(.bordered).frame(minHeight: 44)
        Text("Loop \(range.lowerBound+1)–\(range.upperBound+1) · Preview only")
          .font(.caption).foregroundStyle(.secondary)
      }
      if count > 1 {
        Stepper("Preview \(playback.fps) fps", value: $playback.fps, in: 1...24)
        Toggle("Onion skin", isOn: $playback.onion)
      }
    }
  }
}
#endif
