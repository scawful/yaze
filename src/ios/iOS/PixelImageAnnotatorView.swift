import SwiftUI
import UIKit
import PencilKit

enum AnnotatorTool: String, CaseIterable, Identifiable {
  case inspect = "Pan"
  case marker = "Pin"
  case rect = "Box"
  case ellipse = "Ellipse"
  case arrow = "Arrow"
  case pencil = "Pencil"

  var id: String { rawValue }

  var systemImage: String {
    switch self {
    case .inspect: return "hand.draw"
    case .marker: return "mappin.and.ellipse"
    case .rect: return "rectangle"
    case .ellipse: return "circle"
    case .arrow: return "arrow.up.right"
    case .pencil: return "pencil.tip"
    }
  }
}

enum AnnotatorGridSnap: Int, CaseIterable, Identifiable {
  case off = 0
  case px8 = 8
  case px16 = 16

  var id: Int { rawValue }

  var shortLabel: String {
    switch self {
    case .off: return "Free"
    case .px8: return "8px"
    case .px16: return "16px"
    }
  }

  var accessibilityName: String {
    switch self {
    case .off: return "Grid snap off"
    case .px8: return "Snap to 8 pixel grid"
    case .px16: return "Snap to 16 pixel grid"
    }
  }

  var next: AnnotatorGridSnap {
    switch self {
    case .off: return .px8
    case .px8: return .px16
    case .px16: return .off
    }
  }

  func snapStep(in space: CanvasCoordinateSpace) -> Double? {
    guard rawValue > 0 else { return nil }
    switch space.kind {
    case .room:
      // Room space uses 8px tile units (0..64), so 8px = 1 tile, 16px = 2 tiles.
      return Double(rawValue) / 8.0
    case .map, .sheet:
      return Double(rawValue)
    }
  }

  func snapped(_ point: CanvasPoint, in space: CanvasCoordinateSpace) -> CanvasPoint {
    guard let step = snapStep(in: space), step > 0 else {
      return space.clamp(point)
    }
    let sx = (point.x / step).rounded() * step
    let sy = (point.y / step).rounded() * step
    return space.clamp(CanvasPoint(x: sx, y: sy))
  }
}

/// Interactive nearest-neighbor zoom/pan viewer (`0.5x..16x`, double-tap fit/2x)
/// with vector shape rendering (`marker`, `rect`, `ellipse`, `arrow`, `path`)
/// and PencilKit freehand drawing simplified into `CanvasShape` polylines.
struct PixelImageAnnotatorView: View {
  let image: UIImage
  let coordinateSpace: CanvasCoordinateSpace
  let existingAnnotations: [CanvasAnnotation]
  @Binding var draftShapes: [CanvasShape]
  var selectedAnnotationId: String? = nil
  var onSelectAnnotation: ((CanvasAnnotation) -> Void)? = nil

  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @ScaledMetric(relativeTo: .body) private var toolbarSpacing: CGFloat = 6
  @ScaledMetric(relativeTo: .body) private var canvasCornerRadius: CGFloat = 12
  @ScaledMetric(relativeTo: .body) private var minCanvasHeight: CGFloat = 260

  @State private var selectedTool: AnnotatorTool = .inspect
  @State private var gridSnap: AnnotatorGridSnap = .px8
  @State private var pencilOnlyDrawing: Bool = UIDevice.current.userInterfaceIdiom == .pad
  @State private var currentZoomMultiplier: CGFloat = 1.0
  @State private var lastSnappedPoint: CanvasPoint? = nil
  @State private var fitRequestedToken: Int = 0

  var body: some View {
    VStack(spacing: toolbarSpacing) {
      toolbarRow

      ZStack(alignment: .bottomTrailing) {
        AnnotatorScrollCanvasRepresentable(
          image: image,
          coordinateSpace: coordinateSpace,
          existingAnnotations: existingAnnotations,
          draftShapes: $draftShapes,
          selectedTool: selectedTool,
          gridSnap: gridSnap,
          pencilOnlyDrawing: pencilOnlyDrawing,
          reduceMotion: reduceMotion,
          selectedAnnotationId: selectedAnnotationId,
          fitRequestedToken: fitRequestedToken,
          onZoomChanged: { zoom in
            currentZoomMultiplier = zoom
          },
          onPointUpdated: { point in
            lastSnappedPoint = point
          },
          onSelectAnnotation: onSelectAnnotation
        )
        .background(Color.black.opacity(0.94))
        .clipShape(RoundedRectangle(cornerRadius: canvasCornerRadius))
        .overlay(
          RoundedRectangle(cornerRadius: canvasCornerRadius)
            .stroke(Color.secondary.opacity(0.25), lineWidth: 1)
        )

        HStack(spacing: toolbarSpacing) {
          if let pt = lastSnappedPoint {
            Text(formattedCoordinate(pt))
              .font(.caption2.monospacedDigit().weight(.medium))
              .padding(.horizontal, 8)
              .padding(.vertical, 5)
              .background(.ultraThinMaterial)
              .clipShape(Capsule())
              .accessibilityLabel("Last point \(formattedCoordinate(pt))")
          }

          Text(String(format: "%.1fx", currentZoomMultiplier))
            .font(.caption2.monospacedDigit().weight(.semibold))
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(.ultraThinMaterial)
            .clipShape(Capsule())
            .accessibilityLabel(String(format: "Zoom %.1f times", currentZoomMultiplier))

          Button {
            CompanionHaptics.selectionTick()
            fitRequestedToken += 1
          } label: {
            Image(systemName: "arrow.up.left.and.arrow.down.right")
              .font(.caption.weight(.semibold))
              .padding(8)
              .background(.ultraThinMaterial)
              .clipShape(Circle())
              .frame(minWidth: 44, minHeight: 44)
              .contentShape(Rectangle())
          }
          .buttonStyle(.plain)
          .accessibilityLabel("Fit image to view")
          .accessibilityHint("Resets zoom to 100 percent fit")
        }
        .padding(8)
      }
      .frame(minHeight: minCanvasHeight)

      footerHint
    }
  }

  private func formattedCoordinate(_ pt: CanvasPoint) -> String {
    switch coordinateSpace.kind {
    case .room:
      return String(format: "T %.1f, %.1f", pt.x, pt.y)
    case .map, .sheet:
      return String(format: "X %.0f, Y %.0f", pt.x.rounded(), pt.y.rounded())
    }
  }

  private var toolbarRow: some View {
    ScrollView(.horizontal, showsIndicators: false) {
      HStack(spacing: toolbarSpacing) {
        ForEach(AnnotatorTool.allCases) { tool in
          let active = selectedTool == tool
          Button {
            if selectedTool != tool {
              CompanionHaptics.selectionTick()
            }
            selectedTool = tool
          } label: {
            Label(tool.rawValue, systemImage: tool.systemImage)
              .font(.caption.weight(active ? .semibold : .regular))
              .padding(.horizontal, 10)
              .padding(.vertical, 6)
              .background(active ? Color.accentColor : Color.secondary.opacity(0.14))
              .foregroundStyle(active ? Color.white : Color.primary)
              .clipShape(Capsule())
              .frame(minWidth: 44, minHeight: 44)
              .contentShape(Rectangle())
          }
          .buttonStyle(.plain)
          .accessibilityLabel("\(tool.rawValue) tool")
          .accessibilityAddTraits(active ? .isSelected : [])
        }

        Divider().frame(height: 20)

        Button {
          CompanionHaptics.selectionTick()
          gridSnap = gridSnap.next
        } label: {
          Label("Snap \(gridSnap.shortLabel)", systemImage: "grid")
            .font(.caption.monospacedDigit().weight(gridSnap == .off ? .regular : .semibold))
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(gridSnap == .off ? Color.secondary.opacity(0.14) : Color.accentColor.opacity(0.2))
            .foregroundStyle(gridSnap == .off ? Color.primary : Color.accentColor)
            .clipShape(Capsule())
            .frame(minWidth: 44, minHeight: 44)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(gridSnap.accessibilityName)
        .accessibilityHint("Cycles grid snap between Free, 8 pixel, and 16 pixel")

        if selectedTool == .pencil {
          Divider().frame(height: 20)
          Toggle(isOn: $pencilOnlyDrawing) {
            Label(pencilOnlyDrawing ? "Pencil Only" : "Finger + Pencil", systemImage: "applepencil")
              .font(.caption)
          }
          .toggleStyle(.button)
          .tint(.purple)
          .frame(minHeight: 44)
          .accessibilityHint("Switches between Apple Pencil only and finger plus Pencil input")
        }

        if !draftShapes.isEmpty {
          Divider().frame(height: 20)
          Button {
            CompanionHaptics.selectionTick()
            _ = draftShapes.popLast()
          } label: {
            Label("Undo", systemImage: "arrow.uturn.backward")
              .font(.caption)
              .frame(minWidth: 44, minHeight: 44)
          }
          .buttonStyle(.bordered)
          .accessibilityLabel("Undo last shape")

          Button(role: .destructive) {
            CompanionHaptics.notify(.warning)
            draftShapes.removeAll()
          } label: {
            Label("Clear (\(draftShapes.count))", systemImage: "trash")
              .font(.caption.monospacedDigit())
              .frame(minWidth: 44, minHeight: 44)
          }
          .buttonStyle(.bordered)
          .accessibilityLabel("Clear all \(draftShapes.count) draft shapes")
        }
      }
      .padding(.horizontal, 2)
    }
  }

  private var footerHint: some View {
    HStack {
      Text(coordinateSpace.kind.unitLabel)
        .font(.caption2)
        .foregroundStyle(.secondary)
      Spacer()
      Text(hintText)
        .font(.caption2)
        .foregroundStyle(.secondary)
    }
  }

  private var hintText: String {
    switch selectedTool {
    case .inspect: return "Pinch 0.5x–16x · Double-tap fit/2x · Tap mark"
    case .marker: return "Tap image to place pin"
    case .rect: return "Drag to draw box"
    case .ellipse: return "Drag to draw ellipse"
    case .arrow: return "Drag tail → head"
    case .pencil:
      return pencilOnlyDrawing
        ? "Apple Pencil draws · Finger pans/zooms"
        : "Drag to draw freehand · Simplified to path"
    }
  }
}

// MARK: - UIKit UIScrollView + PKCanvasView + Vector Overlay

private struct AnnotatorScrollCanvasRepresentable: UIViewRepresentable {
  let image: UIImage
  let coordinateSpace: CanvasCoordinateSpace
  let existingAnnotations: [CanvasAnnotation]
  @Binding var draftShapes: [CanvasShape]
  let selectedTool: AnnotatorTool
  let gridSnap: AnnotatorGridSnap
  let pencilOnlyDrawing: Bool
  let reduceMotion: Bool
  let selectedAnnotationId: String?
  let fitRequestedToken: Int
  let onZoomChanged: (CGFloat) -> Void
  let onPointUpdated: (CanvasPoint) -> Void
  let onSelectAnnotation: ((CanvasAnnotation) -> Void)?

  func makeCoordinator() -> Coordinator {
    Coordinator(self)
  }

  func makeUIView(context: Context) -> AnnotatorCanvasContainerView {
    let container = AnnotatorCanvasContainerView()
    container.scrollView.delegate = context.coordinator
    container.pkCanvasView.delegate = context.coordinator
    container.coordinator = context.coordinator
    context.coordinator.containerView = container
    container.configureGestures(target: context.coordinator)
    container.setImage(image)
    return container
  }

  func updateUIView(_ uiView: AnnotatorCanvasContainerView, context: Context) {
    context.coordinator.parent = self
    let imageChanged = uiView.currentImage !== image
    if imageChanged {
      uiView.setImage(image)
    }
    uiView.overlayView.gameCoordinateSpace = coordinateSpace
    uiView.overlayView.existingAnnotations = existingAnnotations
    uiView.overlayView.draftShapes = draftShapes
    uiView.overlayView.selectedAnnotationId = selectedAnnotationId
    uiView.overlayView.zoomScale = uiView.scrollView.zoomScale
    uiView.overlayView.setNeedsDisplay()

    uiView.updateToolMode(selectedTool, pencilOnly: pencilOnlyDrawing)

    if context.coordinator.lastFitToken != fitRequestedToken {
      context.coordinator.lastFitToken = fitRequestedToken
      let animate = !reduceMotion
      DispatchQueue.main.async {
        uiView.resetZoomToFit(animated: animate)
      }
    }
  }

  final class Coordinator: NSObject, UIScrollViewDelegate, PKCanvasViewDelegate, UIGestureRecognizerDelegate {
    var parent: AnnotatorScrollCanvasRepresentable
    weak var containerView: AnnotatorCanvasContainerView?
    var lastFitToken: Int = 0
    private var isExtractingStroke = false
    private var activeDragStart: CGPoint?
    private var lastSnappedDragPoint: CanvasPoint?
    private var wasAtZoomFitDetent = true

    init(_ parent: AnnotatorScrollCanvasRepresentable) {
      self.parent = parent
    }

    func viewForZooming(in scrollView: UIScrollView) -> UIView? {
      containerView?.contentCanvasView
    }

    func scrollViewDidZoom(_ scrollView: UIScrollView) {
      guard let containerView else { return }
      containerView.centerContentIfNeeded()
      containerView.overlayView.zoomScale = scrollView.zoomScale
      containerView.overlayView.setNeedsDisplay()
      let fitScale = max(containerView.fitZoomScale, 0.0001)
      let ratio = scrollView.zoomScale / fitScale
      let nearFitDetent = abs(ratio - 1.0) < 0.04
      if nearFitDetent && !wasAtZoomFitDetent && scrollView.isZooming {
        CompanionHaptics.selectionTick()
      }
      wasAtZoomFitDetent = nearFitDetent
      parent.onZoomChanged(ratio)
    }

    @objc func handleDoubleTap(_ gesture: UITapGestureRecognizer) {
      guard let container = containerView else { return }
      let scroll = container.scrollView
      let fit = container.fitZoomScale
      let animate = !parent.reduceMotion
      CompanionHaptics.selectionTick()
      if abs(scroll.zoomScale - fit) < fit * 0.15 {
        let targetScale = min(scroll.maximumZoomScale, fit * 2.0)
        let point = gesture.location(in: container.contentCanvasView)
        let width = scroll.bounds.width / targetScale
        let height = scroll.bounds.height / targetScale
        let zoomRect = CGRect(
          x: point.x - width / 2.0,
          y: point.y - height / 2.0,
          width: width,
          height: height
        )
        scroll.zoom(to: zoomRect, animated: animate)
      } else {
        container.resetZoomToFit(animated: animate)
      }
    }

    @objc func handleSingleTap(_ gesture: UITapGestureRecognizer) {
      guard let container = containerView else { return }
      let pointInCanvas = gesture.location(in: container.contentCanvasView)
      let bounds = container.contentCanvasView.bounds
      guard bounds.width > 0, bounds.height > 0 else { return }

      if parent.selectedTool == .marker {
        let rawPt = parent.coordinateSpace.viewPointToGamePoint(pointInCanvas, imageFrame: bounds, clamp: true)
        let snappedPt = parent.gridSnap.snapped(rawPt, in: parent.coordinateSpace)
        parent.draftShapes.append(CanvasShape(type: .marker, points: [snappedPt]))
        parent.onPointUpdated(snappedPt)
        CompanionHaptics.lightImpact()
        return
      }

      if parent.selectedTool == .inspect {
        let gamePt = parent.coordinateSpace.viewPointToGamePoint(pointInCanvas, imageFrame: bounds, clamp: false)
        if let hit = hitTestAnnotation(at: gamePt) {
          CompanionHaptics.selectionTick()
          parent.onSelectAnnotation?(hit)
        }
      }
    }

    @objc func handleShapeDrag(_ gesture: UIPanGestureRecognizer) {
      guard let container = containerView else { return }
      let tool = parent.selectedTool
      guard tool == .rect || tool == .ellipse || tool == .arrow else { return }
      let bounds = container.contentCanvasView.bounds
      guard bounds.width > 0, bounds.height > 0 else { return }

      let location = gesture.location(in: container.contentCanvasView)
      switch gesture.state {
      case .began:
        activeDragStart = location
        lastSnappedDragPoint = nil
        updatePreviewShape(tool: tool, from: location, to: location, in: bounds)
      case .changed:
        guard let start = activeDragStart else { return }
        updatePreviewShape(tool: tool, from: start, to: location, in: bounds)
      case .ended:
        guard let start = activeDragStart else { return }
        let raw0 = parent.coordinateSpace.viewPointToGamePoint(start, imageFrame: bounds, clamp: true)
        let raw1 = parent.coordinateSpace.viewPointToGamePoint(location, imageFrame: bounds, clamp: true)
        let p0 = parent.gridSnap.snapped(raw0, in: parent.coordinateSpace)
        let p1 = parent.gridSnap.snapped(raw1, in: parent.coordinateSpace)
        let shapeType: CanvasShapeType = tool == .rect ? .rect : (tool == .ellipse ? .ellipse : .arrow)
        if p0.distance(to: p1) > 0.05 {
          parent.draftShapes.append(CanvasShape(type: shapeType, points: [p0, p1]))
          parent.onPointUpdated(p1)
          CompanionHaptics.lightImpact()
        }
        activeDragStart = nil
        lastSnappedDragPoint = nil
        container.overlayView.activePreviewShape = nil
        container.overlayView.setNeedsDisplay()
      case .cancelled, .failed:
        activeDragStart = nil
        lastSnappedDragPoint = nil
        container.overlayView.activePreviewShape = nil
        container.overlayView.setNeedsDisplay()
      default:
        break
      }
    }

    private func updatePreviewShape(tool: AnnotatorTool, from start: CGPoint, to end: CGPoint, in bounds: CGRect) {
      guard let container = containerView else { return }
      let raw0 = parent.coordinateSpace.viewPointToGamePoint(start, imageFrame: bounds, clamp: true)
      let raw1 = parent.coordinateSpace.viewPointToGamePoint(end, imageFrame: bounds, clamp: true)
      let p0 = parent.gridSnap.snapped(raw0, in: parent.coordinateSpace)
      let p1 = parent.gridSnap.snapped(raw1, in: parent.coordinateSpace)
      if parent.gridSnap != .off, let prev = lastSnappedDragPoint, prev != p1 {
        CompanionHaptics.selectionTick()
      }
      lastSnappedDragPoint = p1
      parent.onPointUpdated(p1)
      let shapeType: CanvasShapeType = tool == .rect ? .rect : (tool == .ellipse ? .ellipse : .arrow)
      container.overlayView.activePreviewShape = CanvasShape(type: shapeType, points: [p0, p1])
      container.overlayView.setNeedsDisplay()
    }

    func canvasViewDrawingDidChange(_ canvasView: PKCanvasView) {
      guard !isExtractingStroke, !canvasView.drawing.strokes.isEmpty else { return }
      guard let container = containerView else { return }
      let bounds = container.contentCanvasView.bounds
      guard bounds.width > 0, bounds.height > 0 else { return }

      isExtractingStroke = true
      defer {
        canvasView.drawing = PKDrawing()
        isExtractingStroke = false
      }

      for stroke in canvasView.drawing.strokes {
        let count = stroke.path.count
        guard count > 0 else { continue }
        var gamePoints: [CanvasPoint] = []
        gamePoints.reserveCapacity(count)
        for idx in 0..<count {
          let viewPt = stroke.path[idx].location
          gamePoints.append(parent.coordinateSpace.viewPointToGamePoint(viewPt, imageFrame: bounds, clamp: true))
        }
        var simplified = CanvasStrokeSimplifier.simplify(
          points: gamePoints,
          epsilon: parent.coordinateSpace.defaultSimplifyEpsilon
        )
        if simplified.count == 1, let only = simplified.first {
          let delta = max(0.25, parent.coordinateSpace.defaultSimplifyEpsilon)
          let second = parent.coordinateSpace.clamp(CanvasPoint(x: only.x + delta, y: only.y))
          simplified = [only, second]
        }
        if simplified.count >= 2 {
          parent.draftShapes.append(CanvasShape(type: .path, points: simplified))
          if let last = simplified.last {
            parent.onPointUpdated(last)
          }
          CompanionHaptics.lightImpact()
        }
      }
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer) -> Bool {
      false
    }

    private func hitTestAnnotation(at point: CanvasPoint) -> CanvasAnnotation? {
      let tolerance = max(2.5, min(parent.coordinateSpace.width, parent.coordinateSpace.height) * 0.04)
      for annotation in parent.existingAnnotations {
        for shape in annotation.shapes {
          switch shape.type {
          case .marker:
            if let p = shape.points.first, p.distance(to: point) <= tolerance {
              return annotation
            }
          case .rect, .ellipse:
            if shape.points.count >= 2 {
              let a = shape.points[0]
              let b = shape.points[1]
              let minX = min(a.x, b.x) - tolerance * 0.5
              let maxX = max(a.x, b.x) + tolerance * 0.5
              let minY = min(a.y, b.y) - tolerance * 0.5
              let maxY = max(a.y, b.y) + tolerance * 0.5
              if point.x >= minX && point.x <= maxX && point.y >= minY && point.y <= maxY {
                return annotation
              }
            }
          case .arrow, .path:
            for p in shape.points where p.distance(to: point) <= tolerance {
              return annotation
            }
          }
        }
      }
      return nil
    }
  }
}

private final class AnnotatorCanvasContainerView: UIView {
  let scrollView = UIScrollView()
  let contentCanvasView = UIView()
  let imageView = UIImageView()
  let overlayView = VectorShapesOverlayView()
  let pkCanvasView = PKCanvasView()

  weak var coordinator: AnnotatorScrollCanvasRepresentable.Coordinator?
  private(set) var currentImage: UIImage?
  private(set) var fitZoomScale: CGFloat = 1.0
  private var didInitialFit = false

  private var shapeDragGesture: UIPanGestureRecognizer?
  private var singleTapGesture: UITapGestureRecognizer?
  private var doubleTapGesture: UITapGestureRecognizer?

  override init(frame: CGRect) {
    super.init(frame: frame)
    setupHierarchy()
  }

  required init?(coder: NSCoder) {
    super.init(coder: coder)
    setupHierarchy()
  }

  private func setupHierarchy() {
    scrollView.translatesAutoresizingMaskIntoConstraints = false
    scrollView.bouncesZoom = true
    scrollView.showsHorizontalScrollIndicator = false
    scrollView.showsVerticalScrollIndicator = false
    scrollView.backgroundColor = .clear
    addSubview(scrollView)

    NSLayoutConstraint.activate([
      scrollView.topAnchor.constraint(equalTo: topAnchor),
      scrollView.leadingAnchor.constraint(equalTo: leadingAnchor),
      scrollView.trailingAnchor.constraint(equalTo: trailingAnchor),
      scrollView.bottomAnchor.constraint(equalTo: bottomAnchor)
    ])

    imageView.contentMode = .scaleToFill
    imageView.layer.magnificationFilter = .nearest
    imageView.layer.minificationFilter = .nearest
    contentCanvasView.addSubview(imageView)

    overlayView.backgroundColor = .clear
    overlayView.isOpaque = false
    overlayView.isUserInteractionEnabled = false
    contentCanvasView.addSubview(overlayView)

    pkCanvasView.backgroundColor = .clear
    pkCanvasView.isOpaque = false
    pkCanvasView.tool = PKInkingTool(.pen, color: .systemYellow, width: 3.0)
    pkCanvasView.isUserInteractionEnabled = false
    contentCanvasView.addSubview(pkCanvasView)

    scrollView.addSubview(contentCanvasView)
  }

  func configureGestures(target: AnnotatorScrollCanvasRepresentable.Coordinator) {
    let doubleTap = UITapGestureRecognizer(target: target, action: #selector(AnnotatorScrollCanvasRepresentable.Coordinator.handleDoubleTap(_:)))
    doubleTap.numberOfTapsRequired = 2
    scrollView.addGestureRecognizer(doubleTap)
    doubleTapGesture = doubleTap

    let singleTap = UITapGestureRecognizer(target: target, action: #selector(AnnotatorScrollCanvasRepresentable.Coordinator.handleSingleTap(_:)))
    singleTap.numberOfTapsRequired = 1
    singleTap.require(toFail: doubleTap)
    contentCanvasView.addGestureRecognizer(singleTap)
    singleTapGesture = singleTap

    let drag = UIPanGestureRecognizer(target: target, action: #selector(AnnotatorScrollCanvasRepresentable.Coordinator.handleShapeDrag(_:)))
    drag.maximumNumberOfTouches = 1
    contentCanvasView.addGestureRecognizer(drag)
    shapeDragGesture = drag
  }

  func setImage(_ image: UIImage) {
    currentImage = image
    didInitialFit = false
    let size = CGSize(width: max(image.size.width, 1), height: max(image.size.height, 1))
    contentCanvasView.frame = CGRect(origin: .zero, size: size)
    imageView.frame = contentCanvasView.bounds
    overlayView.frame = contentCanvasView.bounds
    pkCanvasView.frame = contentCanvasView.bounds
    imageView.image = image
    imageView.layer.magnificationFilter = .nearest
    imageView.layer.minificationFilter = .nearest
    scrollView.contentSize = size
    setNeedsLayout()
  }

  override func layoutSubviews() {
    super.layoutSubviews()
    updateZoomBounds()
    if !didInitialFit && bounds.width > 1 && bounds.height > 1 {
      didInitialFit = true
      resetZoomToFit(animated: false)
    } else {
      centerContentIfNeeded()
    }
  }

  private func updateZoomBounds() {
    let canvasSize = contentCanvasView.bounds.size
    guard canvasSize.width > 0, canvasSize.height > 0, bounds.width > 0, bounds.height > 0 else { return }
    let fit = min(bounds.width / canvasSize.width, bounds.height / canvasSize.height)
    fitZoomScale = max(fit, 0.05)
    scrollView.minimumZoomScale = fitZoomScale * 0.5
    scrollView.maximumZoomScale = max(16.0, fitZoomScale * 16.0)
  }

  func resetZoomToFit(animated: Bool) {
    updateZoomBounds()
    scrollView.setZoomScale(fitZoomScale, animated: animated)
    centerContentIfNeeded()
  }

  func centerContentIfNeeded() {
    let boundsSize = scrollView.bounds.size
    let contentSize = scrollView.contentSize
    let offsetX = max((boundsSize.width - contentSize.width) * 0.5, 0)
    let offsetY = max((boundsSize.height - contentSize.height) * 0.5, 0)
    scrollView.contentInset = UIEdgeInsets(top: offsetY, left: offsetX, bottom: offsetY, right: offsetX)
  }

  func updateToolMode(_ tool: AnnotatorTool, pencilOnly: Bool) {
    let isPencil = tool == .pencil
    let isDragShape = tool == .rect || tool == .ellipse || tool == .arrow

    pkCanvasView.isUserInteractionEnabled = isPencil
    pkCanvasView.drawingPolicy = pencilOnly ? .pencilOnly : .anyInput
    let penWidth = max(1.5, 3.0 / max(scrollView.zoomScale, 0.25))
    pkCanvasView.tool = PKInkingTool(.pen, color: .systemYellow, width: penWidth)

    shapeDragGesture?.isEnabled = isDragShape
    singleTapGesture?.isEnabled = (tool == .inspect || tool == .marker)

    // Allow finger scrolling unless finger-drawing freehand or dragging a geometric shape.
    scrollView.panGestureRecognizer.isEnabled = !(isDragShape || (isPencil && !pencilOnly))
  }
}

private final class VectorShapesOverlayView: UIView {
  var gameCoordinateSpace: CanvasCoordinateSpace = .room
  var existingAnnotations: [CanvasAnnotation] = []
  var draftShapes: [CanvasShape] = []
  var activePreviewShape: CanvasShape?
  var selectedAnnotationId: String?
  var zoomScale: CGFloat = 1.0

  override func draw(_ rect: CGRect) {
    guard let ctx = UIGraphicsGetCurrentContext(), bounds.width > 0, bounds.height > 0 else { return }
    let baseStroke = max(0.75, 2.0 / max(zoomScale, 0.25))

    for annotation in existingAnnotations {
      let color = colorForPriority(annotation.priority)
      let isSelected = annotation.id == selectedAnnotationId
      for shape in annotation.shapes {
        drawShape(
          shape,
          color: color,
          lineWidth: isSelected ? baseStroke * 1.8 : baseStroke,
          fillAlpha: isSelected ? 0.25 : 0.12,
          in: ctx
        )
      }
    }

    for shape in draftShapes {
      drawShape(shape, color: .systemYellow, lineWidth: baseStroke * 1.4, fillAlpha: 0.18, in: ctx)
    }

    if let preview = activePreviewShape {
      drawShape(preview, color: .systemCyan, lineWidth: baseStroke * 1.4, fillAlpha: 0.20, in: ctx)
    }
  }

  private func colorForPriority(_ priority: CanvasAnnotationPriority) -> UIColor {
    switch priority {
    case .blocker: return .systemRed
    case .bug: return .systemOrange
    case .note: return .systemCyan
    }
  }

  private func drawShape(
    _ shape: CanvasShape,
    color: UIColor,
    lineWidth: CGFloat,
    fillAlpha: CGFloat,
    in ctx: CGContext
  ) {
    let viewPoints = shape.points.map { gameCoordinateSpace.gamePointToViewPoint($0, imageFrame: bounds) }
    ctx.saveGState()
    ctx.setStrokeColor(color.cgColor)
    ctx.setFillColor(color.withAlphaComponent(fillAlpha).cgColor)
    ctx.setLineWidth(lineWidth)
    ctx.setLineCap(.round)
    ctx.setLineJoin(.round)

    switch shape.type {
    case .marker:
      if let pt = viewPoints.first {
        let radius = max(2.5, 6.0 / max(zoomScale, 0.25))
        let circle = CGRect(x: pt.x - radius, y: pt.y - radius, width: radius * 2, height: radius * 2)
        ctx.setFillColor(color.withAlphaComponent(0.85).cgColor)
        ctx.fillEllipse(in: circle)
        ctx.setStrokeColor(UIColor.white.cgColor)
        ctx.strokeEllipse(in: circle)
      }
    case .rect:
      if viewPoints.count >= 2 {
        let rect = rectBetween(viewPoints[0], viewPoints[1])
        ctx.fill(rect)
        ctx.stroke(rect)
      }
    case .ellipse:
      if viewPoints.count >= 2 {
        let rect = rectBetween(viewPoints[0], viewPoints[1])
        ctx.fillEllipse(in: rect)
        ctx.strokeEllipse(in: rect)
      }
    case .path:
      if viewPoints.count >= 2 {
        ctx.beginPath()
        ctx.move(to: viewPoints[0])
        for pt in viewPoints.dropFirst() {
          ctx.addLine(to: pt)
        }
        ctx.strokePath()
      }
    case .arrow:
      if viewPoints.count >= 2 {
        let tail = viewPoints[0]
        let head = viewPoints[1]
        ctx.beginPath()
        ctx.move(to: tail)
        ctx.addLine(to: head)
        ctx.strokePath()

        let angle = atan2(head.y - tail.y, head.x - tail.x)
        let headLen = max(4.0, 12.0 / max(zoomScale, 0.25))
        let spread: CGFloat = .pi / 6.0
        let left = CGPoint(x: head.x - headLen * cos(angle - spread), y: head.y - headLen * sin(angle - spread))
        let right = CGPoint(x: head.x - headLen * cos(angle + spread), y: head.y - headLen * sin(angle + spread))
        ctx.beginPath()
        ctx.move(to: left)
        ctx.addLine(to: head)
        ctx.addLine(to: right)
        ctx.strokePath()
      }
    }
    ctx.restoreGState()
  }

  private func rectBetween(_ a: CGPoint, _ b: CGPoint) -> CGRect {
    CGRect(x: min(a.x, b.x), y: min(a.y, b.y), width: abs(b.x - a.x), height: abs(b.y - a.y))
  }
}
