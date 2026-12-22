import Foundation
import CoreGraphics

/// A displayed pixel can be a flipped or repeated reference to a sheet byte.
/// An unmapped pixel is a hole, never an implicit write to index zero.
struct StudioPixelMap {
  let width, height: Int
  let offsets: [Int]?
  let paletteRows: [Int]?

  init(width: Int, height: Int, offsets: [Int]? = nil, paletteRows: [Int]? = nil) {
    self.width = width
    self.height = height
    self.offsets = offsets
    self.paletteRows = paletteRows
  }

  // A portrait pack often uses only the first 16 columns. Trim empty
  // margins for thumbnails, retaining every nontransparent pixel and the
  // original sheet offsets. Never crop the source, editor or export.
  static func portrait(_ indices: Data) -> Self {
    let full = Self(width:128, height:indices.count / 128)
    var left = 128, right = -1, top = full.height, bottom = -1
    for (i, ink) in indices.enumerated() where ink != 0 {
      left = min(left,i%128)
      right = max(right,i%128)
      top = min(top,i/128)
      bottom = max(bottom,i/128)
    }
    guard left <= right, top <= bottom else { return full }
    let offsets = (top...bottom).flatMap { y in (left...right).map { y * 128 + $0 } }
    return Self(width:right-left+1,height:bottom-top+1,offsets:offsets)
  }

  func cell(_ point: CGPoint) -> Int? {
    guard point.x >= 0, point.y >= 0, point.x < CGFloat(width), point.y < CGFloat(height) else { return nil }
    return Int(point.y) * width + Int(point.x)
  }

  func offset(_ cell: Int, in data: Data) -> Int? {
    guard (0..<(width * height)).contains(cell) else { return nil }
    let index: Int
    if let offsets {
      guard offsets.indices.contains(cell) else { return nil }
      index = offsets[cell]
    } else { index = cell }
    return data.indices.contains(index) ? index : nil
  }
}

enum StudioPixelTool: String, CaseIterable, Identifiable {
  case brush = "Draw", erase = "Erase", sample = "Pick", bucket = "Fill"
  case line = "Line", select = "Select", pan = "Pan"
  var id: Self { self }
  var icon: String {
    switch self {
    case .brush: return "pencil.tip"
    case .erase: return "eraser"
    case .sample: return "eyedropper"
    case .bucket: return "paintbrush.fill"
    case .line: return "line.diagonal"
    case .select: return "rectangle.dashed"
    case .pan: return "hand.draw"
    }
  }
  var writes: Bool { self == .brush || self == .erase || self == .bucket || self == .line }
}

struct StudioStroke {
  let map: StudioPixelMap
  let original: Data
  let tool: StudioPixelTool
  let ink: UInt8
  let diameter: Int
  let start: Int
  private var prior: Int?
  private(set) var bytes: Data

  init?(map: StudioPixelMap, bytes: Data, tool: StudioPixelTool, ink: UInt8, limit: Int,
        diameter: Int, at point: CGPoint) {
    guard tool.writes, Int(ink) <= limit, (1...4).contains(diameter),
          let cell = map.cell(point), map.offset(cell, in: bytes) != nil else { return nil }
    self.map = map
    self.original = bytes
    self.bytes = bytes
    self.tool = tool
    self.ink = tool == .erase ? 0 : ink
    self.diameter = diameter
    start = cell
    if tool == .bucket { flood(cell) }
    else { move(to: point) }
  }

  private mutating func flood(_ cell: Int) {
    guard let source = map.offset(cell, in: original), original[source] != ink else { return }
    let old = original[source]
    var visited = Set<Int>()
    var stack = [cell]
    while let n = stack.popLast() {
      guard visited.insert(n).inserted, let i = map.offset(n, in: original), original[i] == old else { continue }
      bytes[i] = ink
      if n % map.width > 0 { stack.append(n-1) }
      if n % map.width + 1 < map.width { stack.append(n+1) }
      if n >= map.width { stack.append(n-map.width) }
      if n + map.width < map.width * map.height { stack.append(n+map.width) }
    }
  }

  private mutating func dab(_ x: Int, _ y: Int) {
    let inset = (diameter-1)/2
    for row in (y-inset)..<(y-inset+diameter) where (0..<map.height).contains(row) {
      for col in (x-inset)..<(x-inset+diameter) where (0..<map.width).contains(col) {
        if let i = map.offset(row * map.width + col, in: original) { bytes[i] = ink }
      }
    }
  }

  mutating func move(to point: CGPoint) {
    guard tool != .bucket else { return }
    guard let cell = map.cell(point) else { prior = nil; return }
    if tool == .line { bytes = original; prior = start }
    let from = prior ?? cell
    let x = from % map.width, y = from / map.width
    let dx = cell % map.width - x, dy = cell / map.width - y
    let count = max(1, abs(dx), abs(dy))
    for i in 0...count {
      dab(x + Int((Double(dx*i)/Double(count)).rounded()), y + Int((Double(dy*i)/Double(count)).rounded()))
    }
    prior = cell
  }
}

#if os(iOS)
import SwiftUI

struct StudioBrush {
  var tool: StudioPixelTool = .brush
  var ink: UInt8 = 1
  var diameter = 1
  var grid = true
  var stroke: StudioStroke?
  var camera = StudioCamera()
  var focused = false
  var compare = false
  var cursor = 0

  mutating func choose(_ newTool: StudioPixelTool) {
    stroke = nil
    compare = false
    tool = newTool
  }
  mutating func chooseInk(_ index: Int) {
    ink = UInt8(index)
    choose(tool == .bucket || tool == .line || tool == .select ? tool : .brush)
  }
}

/// A single off-document stroke drives the canvas and live preview. Only the final,
/// changed raster is offered to the owning document's normal edit and undo path.
struct StudioPixelBoard: View {
  @Binding var brush: StudioBrush
  let map: StudioPixelMap
  let bytes: Data
  let palettes: [[UInt32]]
  let writable: Bool
  var selection: SheetRect? = nil
  var select: ((SheetRect) -> Void)? = nil
  var underlay: CGImage? = nil
  var label = "Pixel canvas"
  let commit: (Data) -> Void
  @AppStorage("Yaze.Studio.pencilOnly") private var pencilOnly = false
  @Environment(\.scenePhase) private var phase

  static func image(_ bytes: Data, map: StudioPixelMap, palettes: [[UInt32]]) -> CGImage? {
    guard !palettes.isEmpty, map.paletteRows == nil || map.paletteRows?.count == map.width * map.height else { return nil }
    var pixels = [UInt32](repeating: 0, count: map.width * map.height)
    for cell in pixels.indices {
      guard let i = map.offset(cell, in: bytes) else { continue }
      let value = Int(bytes[i])
      let row = map.paletteRows?[cell] ?? 0
      if value != 0, palettes.indices.contains(row), palettes[row].indices.contains(value) {
        pixels[cell] = palettes[row][value]
      }
    }
    return studioImage(pixels, map.width, map.height)
  }

  private func touch(_ touch: StudioTouch) {
    if touch.phase == .cancelled {
      brush.stroke = nil
      return
    }
    if let cell = map.cell(touch.location), let i = map.offset(cell, in: bytes) {
      brush.cursor = i
      if brush.tool == .sample, touch.phase == .ended {
        brush.chooseInk(Int(bytes[i]))
        UISelectionFeedbackGenerator().selectionChanged()
      } else if brush.tool == .select, let start = map.cell(touch.startLocation),
                let rect = SheetRect(start % map.width, start / map.width, cell % map.width, cell / map.width) {
        select?(rect)
      }
    }
    guard writable, !brush.compare, brush.tool.writes else { return }
    if touch.phase == .began {
      brush.stroke = StudioStroke(map: map, bytes: bytes, tool: brush.tool, ink: brush.ink,
                                  limit: (palettes.map(\.count).max() ?? 0) - 1, diameter: brush.diameter, at: touch.location)
    } else { brush.stroke?.move(to: touch.location) }
    if touch.phase == .ended {
      let result = brush.stroke
      brush.stroke = nil
      if let result, result.original == bytes, result.bytes != bytes { commit(result.bytes) }
    }
  }

  var body: some View {
    let image = Self.image(brush.stroke?.bytes ?? bytes, map: map, palettes: palettes)
    StudioViewport(camera: $brush.camera, size: CGSize(width: map.width, height: map.height), label: label,
                   panOnly: brush.tool == .pan || brush.compare || (!writable && brush.tool.writes),
                   pencilOnly: pencilOnly && UIDevice.current.userInterfaceIdiom == .pad,
                   pencilTap: { if writable { brush.choose(brush.tool == .erase ? .brush : .erase) } },
                   touch: touch) { context, projection in
      let step = projection.step, bounds = projection.bounds, visible = projection.visible
      context.fill(Path(bounds), with: .color(Color(uiColor: .tertiarySystemFill)))
      let check = step * (step < 5 ? 4 : 1)
      var checks = Path()
      for row in Int(visible.minY/check)...Int(visible.maxY/check) {
        for col in Int(visible.minX/check)...Int(visible.maxX/check) where (row+col).isMultiple(of: 2) {
          checks.addRect(CGRect(x: CGFloat(col)*check, y: CGFloat(row)*check, width: check, height: check))
        }
      }
      context.fill(checks, with: .color(.secondary.opacity(0.13)), style: FillStyle(antialiased: false))
      if let underlay {
        context.opacity = 0.27
        context.draw(Image(decorative: underlay, scale: 1).interpolation(.none), in: bounds)
        context.opacity = 1
      }
      if let image { context.draw(Image(decorative: image, scale: 1).interpolation(.none), in: bounds) }
      if brush.grid {
        var divisions = Path(), pixels = Path()
        for x in 0...map.width {
          let a = CGPoint(x: CGFloat(x)*step, y: 0), b = CGPoint(x: a.x, y: bounds.height)
          if x % 8 == 0 { divisions.move(to: a); divisions.addLine(to: b) }
          else if step >= 9 { pixels.move(to: a); pixels.addLine(to: b) }
        }
        for y in 0...map.height {
          let a = CGPoint(x: 0, y: CGFloat(y)*step), b = CGPoint(x: bounds.width, y: a.y)
          if y % 8 == 0 { divisions.move(to: a); divisions.addLine(to: b) }
          else if step >= 9 { pixels.move(to: a); pixels.addLine(to: b) }
        }
        context.stroke(pixels, with: .color(.black.opacity(0.24)), lineWidth: 0.6)
        context.stroke(divisions, with: .color(.white.opacity(0.55)), lineWidth: 1)
      }
      if let selection {
        let rect = CGRect(x: CGFloat(selection.x)*step, y: CGFloat(selection.y)*step,
                          width: CGFloat(selection.width)*step, height: CGFloat(selection.height)*step)
        context.stroke(Path(rect), with: .color(.black), lineWidth: 4)
        context.stroke(Path(rect), with: .color(.mint), style: StrokeStyle(lineWidth: 2, dash: [6, 3]))
      }
    }.onChange(of: phase) { _, value in if value != .active { brush.stroke = nil } }
     .onDisappear { brush.stroke = nil }
  }
}

struct StudioSwatches: View {
  let palette: [UInt32]
  let selected: Int
  let choose: (Int) -> Void

  var body: some View {
    ScrollViewReader { reader in
      StudioToolStrip(spacing: 0) {
        ForEach(palette.indices, id: \.self) { n in
          let word = palette[n]
          let color = Color(red: Double(word & 255)/255, green: Double((word >> 8) & 255)/255,
                            blue: Double((word >> 16) & 255)/255)
          Button { choose(n) } label: {
            RoundedRectangle(cornerRadius: 8)
              .fill(n == 0 ? Color.secondary.opacity(0.15) : color)
              .frame(width: 36, height: 36)
              .overlay { if n == 0 { Image(systemName: "eraser") } }
              .overlay {
                if selected == n {
                  Image(systemName: "checkmark.circle.fill").symbolRenderingMode(.palette)
                    .foregroundStyle(.white, .black).accessibilityHidden(true)
                }
              }
              .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(.secondary.opacity(0.5)))
          }
          .id(n)
          .accessibilityLabel(n == 0 ? "Transparent" : "Ink \(n)")
          .accessibilityValue(n == 0 ? "" : String(format:"#%02X%02X%02X",word & 255,(word >> 8) & 255,(word >> 16) & 255))
          .accessibilityAddTraits(selected == n ? .isSelected : [])
        }
      }
      .onChange(of: selected) { _, ink in reader.scrollTo(ink) }
    }
  }
}

struct StudioPixelTools: View {
  @Binding var brush: StudioBrush
  let palette: [UInt32]
  let writable: Bool
  var canSelect = false
  @AppStorage("Yaze.Studio.pencilOnly") private var pencilOnly = false

  @State private var adjusting = false

  private var drawingTools: some View {
    HStack(spacing: 0) {
      ForEach(StudioPixelTool.allCases) { tool in
        if tool != .select || canSelect {
          Button { brush.choose(tool) } label: {
            Image(systemName: tool.icon).frame(width: 40, height: 40)
              .background(brush.tool == tool && !brush.compare ? Color.studioAccent.opacity(0.18) : .clear,
                          in: RoundedRectangle(cornerRadius: 10))
          }
          .accessibilityLabel(tool.rawValue)
          .accessibilityAddTraits(brush.tool == tool && !brush.compare ? .isSelected : [])
          .disabled(tool.writes && !writable)
        }
      }
    }
  }

  private var canvasTools: some View {
    HStack(spacing: 2) {
      StudioZoomTools(camera: $brush.camera, focused: $brush.focused, grid: $brush.grid, canFocus: false)
      Divider().frame(height: 24)
      Button {
        brush.diameter = brush.diameter % 4 + 1
      } label: {
        Text("\(brush.diameter) px").font(.callout.monospacedDigit())
      }.accessibilityLabel("Brush width").accessibilityValue("\(brush.diameter) pixels")
        .accessibilityHint("Cycles through one to four pixels")
        .accessibilityAdjustableAction { direction in
          brush.diameter = max(1, min(4, brush.diameter + (direction == .increment ? 1 : -1)))
        }
      if UIDevice.current.userInterfaceIdiom == .pad {
        Button(pencilOnly ? "Draw with finger or Pencil" : "Draw with Pencil only",
               systemImage: pencilOnly ? "applepencil" : "hand.draw") { pencilOnly.toggle() }
          .foregroundStyle(pencilOnly ? Color.studioAccent : .secondary)
          .accessibilityAddTraits(pencilOnly ? .isSelected : [])
          .labelStyle(.iconOnly)
      }
    }
  }

  var body: some View {
    VStack(spacing: 0) {
      if !brush.compare {
        StudioSwatches(palette:palette, selected:Int(brush.ink)) { brush.chooseInk($0) }
      }
      ViewThatFits(in: .horizontal) {
        HStack(spacing: 8) {
          drawingTools
          Divider().frame(height: 24)
          canvasTools
        }.padding(.horizontal, 6).fixedSize()
        HStack(spacing: 0) {
          ScrollView(.horizontal) {
            if adjusting { canvasTools } else { drawingTools }
          }.scrollIndicators(.hidden).fixedSize(horizontal: false, vertical: true)
          Divider().frame(height: 24)
          Button(adjusting ? "Drawing tools" : "Canvas controls",
                 systemImage: adjusting ? "pencil.tip" : "slider.horizontal.3") {
            adjusting.toggle()
          }.labelStyle(.iconOnly).foregroundStyle(Color.studioAccent)
            .accessibilityIdentifier("studio.tools")
        }.padding(.horizontal, 5)
      }.buttonStyle(StudioButtonStyle())
    }
    .onChange(of: brush.compare) { _, next in adjusting = next }
  }
}
#endif
