import SwiftUI
import UIKit

/// Desktop-matched Overworld & Dungeon entity marker styles, sprite thumbnail
/// cache (strictly read-only from the local paired `sprites-0-0.json`), and
/// crisp tile-aligned canvas drawing + list row badges.
enum TabletEntityVisuals {
  struct Style {
    let fill: UIColor
    let border: UIColor
    let tint: Color
    let symbol: String
    let fallback: String
  }

  static func style(for kind: String) -> Style {
    switch kind {
    case "Sprite":
      return Style(fill: UIColor(red: 0.34, green: 0.33, blue: 0.80, alpha: 0.90),
                   border: UIColor(red: 0.84, green: 0.85, blue: 1.0, alpha: 1.0),
                   tint: Color(red: 0.42, green: 0.41, blue: 0.88),
                   symbol: "person.fill", fallback: "S")
    case "Item":
      return Style(fill: UIColor(red: 0.86, green: 0.57, blue: 0.14, alpha: 0.92),
                   border: UIColor(red: 1.0, green: 0.90, blue: 0.58, alpha: 1.0),
                   tint: Color(red: 0.89, green: 0.60, blue: 0.16),
                   symbol: "diamond.fill", fallback: "I")
    case "Hole":
      return Style(fill: UIColor(red: 0.20, green: 0.22, blue: 0.28, alpha: 0.92),
                   border: UIColor(red: 0.72, green: 0.76, blue: 0.84, alpha: 1.0),
                   tint: Color(red: 0.28, green: 0.30, blue: 0.38),
                   symbol: "circle.inset.filled", fallback: "H")
    case "Exit":
      return Style(fill: UIColor(red: 0.82, green: 0.31, blue: 0.46, alpha: 0.92),
                   border: UIColor(red: 1.0, green: 0.76, blue: 0.83, alpha: 1.0),
                   tint: Color(red: 0.86, green: 0.34, blue: 0.49),
                   symbol: "arrow.down.square.fill", fallback: "X")
    default:
      return Style(fill: UIColor(red: 0.13, green: 0.60, blue: 0.58, alpha: 0.92),
                   border: UIColor(red: 0.72, green: 0.96, blue: 0.93, alpha: 1.0),
                   tint: Color(red: 0.14, green: 0.63, blue: 0.61),
                   symbol: "door.left.hand.open", fallback: "E")
    }
  }

  /// Loads cached sprite thumbnails locally (zero network traffic).
  /// Prefers default (`subtype == -1`) entries, falling back to the first
  /// thumbnail or rendered frame-0 pose using already cached `spriteArt`.
  static func loadSpriteThumbnails(page: Int, version: String) -> [Int: UIImage] {
    guard version.count == 64, version.allSatisfy(\.isHexDigit) else { return [:] }
    let key = TabletLibraryKey(kind: "sprites", id: 0, variant: 0, version: version)
    let packet: SpriteStudioPacket?
    if let cached = try? loadSpritesPacket(page: page, key: key) {
      packet = cached
    } else {
      packet = nil
    }
    guard let entries = packet?.directory else { return [:] }
    var images: [Int: UIImage] = [:]
    let ordered = entries.sorted { ($0.subtype == -1 ? 0 : 1) < ($1.subtype == -1 ? 0 : 1) }
    for row in ordered where images[row.sprite] == nil {
      if let data = row.thumbnail, let img = UIImage(data: data) {
        images[row.sprite] = img
        continue
      }
      if let drawing = row.drawing,
         let cg = StudioPixelBoard.image(
           drawing.indices,
           map: .portrait(drawing.indices),
           palettes: [drawing.colors.map(StudioPose.rgba)]) {
        images[row.sprite] = UIImage(cgImage: cg)
      }
    }
    return images
  }

  private static func loadSpritesPacket(page: Int,
                                        key: TabletLibraryKey) throws -> SpriteStudioPacket? {
    let base = try TabletWorldPage.source(page).file(page).deletingLastPathComponent()
      .appendingPathComponent("Library")
    let candidates = [
      base.appendingPathComponent(key.version).appendingPathComponent(key.filename),
      base.appendingPathComponent(key.filename),
    ]
    for url in candidates where FileManager.default.fileExists(atPath: url.path) {
      let data = try Data(contentsOf: url)
      let decoded = try JSONDecoder().decode(SpriteStudioPacket.self, from: data)
      if decoded.matches(key) {
        return decoded
      }
    }
    return nil
  }

  /// Draws a crisp desktop-style 16×16 tile-aligned bordered square marker on
  /// UIKit canvases (`PencilGrid`).
  static func drawMarker(in context: CGContext, at center: CGPoint, tileSide: CGFloat,
                         kind: String, code: Int, name: String, thumbnail: UIImage?,
                         showLabel: Bool, proposed: Bool = false, bounds: CGRect) {
    let markerSize = max(18, min(32, tileSide))
    let box = CGRect(x: center.x - markerSize / 2, y: center.y - markerSize / 2,
                     width: markerSize, height: markerSize)
    guard bounds.intersects(box.insetBy(dx: -80, dy: -28)) else { return }
    let s = style(for: kind)
    let corner = min(5, markerSize * 0.22)
    let shape = UIBezierPath(roundedRect: box, cornerRadius: corner)

    context.saveGState()
    // Outer contrast halo so icons pop over busy grass, rock, or dark water.
    context.setStrokeColor(UIColor.black.withAlphaComponent(0.88).cgColor)
    context.setLineWidth(proposed ? 5.0 : 3.2)
    context.addPath(shape.cgPath)
    context.strokePath()

    context.setFillColor(s.fill.cgColor)
    context.addPath(shape.cgPath)
    context.fillPath()

    context.setStrokeColor((proposed ? UIColor.systemMint : s.border).cgColor)
    context.setLineWidth(proposed ? 2.4 : 1.4)
    context.addPath(shape.cgPath)
    context.strokePath()

    if let thumbnail, kind == "Sprite" {
      context.saveGState()
      context.addPath(UIBezierPath(roundedRect: box.insetBy(dx: 1.5, dy: 1.5),
                                   cornerRadius: max(1, corner - 1)).cgPath)
      context.clip()
      context.interpolationQuality = .none
      let inset = box.insetBy(dx: 1.5, dy: 1.5)
      let aspect = thumbnail.size.width / max(1, thumbnail.size.height)
      let drawRect: CGRect
      if aspect >= 1 {
        let h = inset.width / aspect
        drawRect = CGRect(x: inset.minX, y: inset.midY - h / 2, width: inset.width, height: h)
      } else {
        let w = inset.height * aspect
        drawRect = CGRect(x: inset.midX - w / 2, y: inset.minY, width: w, height: inset.height)
      }
      thumbnail.draw(in: drawRect)
      context.restoreGState()
    } else if kind == "Hole" {
      let inner = box.insetBy(dx: markerSize * 0.24, dy: markerSize * 0.24)
      context.setFillColor(UIColor.black.withAlphaComponent(0.92).cgColor)
      context.fillEllipse(in: inner)
      context.setStrokeColor(s.border.withAlphaComponent(0.75).cgColor)
      context.setLineWidth(1.0)
      context.strokeEllipse(in: inner)
    } else if kind == "Item" {
      let r = markerSize * 0.28
      let diamond = UIBezierPath()
      diamond.move(to: CGPoint(x: box.midX, y: box.midY - r))
      diamond.addLine(to: CGPoint(x: box.midX + r, y: box.midY))
      diamond.addLine(to: CGPoint(x: box.midX, y: box.midY + r))
      diamond.addLine(to: CGPoint(x: box.midX - r, y: box.midY))
      diamond.close()
      context.setFillColor(UIColor(red: 1.0, green: 0.96, blue: 0.72, alpha: 1).cgColor)
      context.addPath(diamond.cgPath)
      context.fillPath()
    } else if let icon = UIImage(systemName: s.symbol)?
      .withTintColor(.white, renderingMode: .alwaysOriginal) {
      let iconBox = box.insetBy(dx: markerSize * 0.18, dy: markerSize * 0.18)
      icon.draw(in: iconBox)
    } else {
      let attrs: [NSAttributedString.Key: Any] = [
        .foregroundColor: UIColor.white,
        .font: UIFont.boldSystemFont(ofSize: max(10, markerSize * 0.55)),
      ]
      let text = s.fallback as NSString
      let sz = text.size(withAttributes: attrs)
      text.draw(at: CGPoint(x: box.midX - sz.width / 2, y: box.midY - sz.height / 2),
                withAttributes: attrs)
    }

    if showLabel {
      let shortName = name.trimmingCharacters(in: .whitespacesAndNewlines)
      let labelText = shortName.isEmpty
        ? String(format: "$%02X", code)
        : String(format: "$%02X %@", code, String(shortName.prefix(16)))
      let attrs: [NSAttributedString.Key: Any] = [
        .foregroundColor: UIColor.white,
        .font: UIFont.systemFont(ofSize: 10, weight: .semibold),
      ]
      let ns = labelText as NSString
      let textSize = ns.size(withAttributes: attrs)
      let pillW = textSize.width + 8
      let pillH = textSize.height + 3
      let pillX = max(2, min(bounds.width - pillW - 2, box.midX - pillW / 2))
      let pillY = box.maxY + 2 + pillH <= bounds.height ? box.maxY + 2 : max(2, box.minY - pillH - 2)
      let pill = CGRect(x: pillX, y: pillY, width: pillW, height: pillH)
      let pillPath = UIBezierPath(roundedRect: pill, cornerRadius: 4)
      context.setFillColor(UIColor.black.withAlphaComponent(0.78).cgColor)
      context.addPath(pillPath.cgPath)
      context.fillPath()
      context.setStrokeColor(s.border.withAlphaComponent(0.55).cgColor)
      context.setLineWidth(0.75)
      context.addPath(pillPath.cgPath)
      context.strokePath()
      ns.draw(at: CGPoint(x: pill.minX + 4, y: pill.minY + 1.5), withAttributes: attrs)
    }
    context.restoreGState()
  }
}

/// Crisp list-row badge matching the canvas marker for Entities & Sprites lists.
struct TabletEntityBadge: View {
  let kind: String
  var thumbnail: UIImage? = nil
  var size: CGFloat = 32

  var body: some View {
    let s = TabletEntityVisuals.style(for: kind)
    ZStack {
      RoundedRectangle(cornerRadius: 7)
        .fill(s.tint)
      if let thumbnail, kind == "Sprite" {
        Image(uiImage: thumbnail)
          .resizable()
          .interpolation(.none)
          .scaledToFit()
          .padding(2)
      } else {
        Image(systemName: s.symbol)
          .font(.system(size: size * 0.48, weight: .semibold))
          .foregroundStyle(.white)
      }
    }
    .frame(width: size, height: size)
    .overlay(RoundedRectangle(cornerRadius: 7).strokeBorder(Color(s.border), lineWidth: 1))
    .accessibilityHidden(true)
  }
}
