import Foundation
import CoreGraphics

/// Coordinates stay in the document's units across rotation, split view and push navigation.
struct StudioCamera: Equatable {
  var zoom: CGFloat = 1
  var center = CGPoint(x: 0.5, y: 0.5)

  struct Projection {
    let viewport, document: CGSize
    let step: CGFloat
    let origin: CGPoint

    func point(_ location: CGPoint) -> CGPoint {
      CGPoint(x: (location.x - origin.x) / step, y: (location.y - origin.y) / step)
    }

    var bounds: CGRect {
      CGRect(origin: .zero, size: CGSize(width: document.width * step, height: document.height * step))
    }

    var visible: CGRect {
      bounds.intersection(CGRect(x: -origin.x, y: -origin.y, width: viewport.width, height: viewport.height))
    }
  }

  func project(_ viewport: CGSize, _ document: CGSize) -> Projection {
    let fit = min(max(1, viewport.width - 12) / document.width, max(1, viewport.height - 12) / document.height)
    let step = fit * zoom
    func start(_ length: CGFloat, _ available: CGFloat, _ anchor: CGFloat) -> CGFloat {
      let size = length * step
      if size <= available { return (available - size) / 2 }
      return max(available-size, min(0, available/2 - size*anchor))
    }
    return Projection(viewport: viewport, document: document, step: step,
                      origin: CGPoint(x: start(document.width, viewport.width, center.x),
                                      y: start(document.height, viewport.height, center.y)))
  }

  /// Pin the initial document point beneath the moving fingers, including when one axis
  /// letterboxes. Rebase after clamping so reversing direction doesn't have a dead zone.
  func moved(in initial: Projection, from: CGPoint, to: CGPoint, factor: CGFloat) -> Self {
    guard factor.isFinite, factor > 0 else { return self }
    let anchor = initial.point(from)
    var next = self
    next.zoom = min(32, max(1, zoom * factor))
    let viewport = initial.viewport, size = initial.document
    let step = next.project(viewport, size).step
    let middle = CGPoint(x: viewport.width/2, y: viewport.height/2)
    next.center = CGPoint(x: (anchor.x + (middle.x - to.x)/step) / size.width,
                          y: (anchor.y + (middle.y - to.y)/step) / size.height)
    let actual = next.project(viewport, size).point(middle)
    next.center = CGPoint(x: actual.x / size.width, y: actual.y / size.height)
    return next
  }

  mutating func scale(by factor: CGFloat) {
    zoom = max(1, min(32, zoom * factor))
    if zoom == 1 { center = CGPoint(x: 0.5, y: 0.5) }
  }
}

struct StudioTouch {
  enum Phase { case began, moved, ended, cancelled }
  let phase: Phase
  let step: CGFloat
  let startLocation, location: CGPoint
  var translation: CGSize {
    CGSize(width: location.x - startLocation.x, height: location.y - startLocation.y)
  }
}

#if os(iOS)
import SwiftUI
import UIKit

extension Color {
  static let studioAccent = Color(uiColor: UIColor { traits in
    traits.userInterfaceStyle == .dark
      ? UIColor(red: 0.30, green: 0.85, blue: 0.79, alpha: 1)
      : UIColor(red: 0.01, green: 0.41, blue: 0.40, alpha: 1)
  })
}

/// Direct touches and Pencil share a single recognizer. A second finger cancels the
/// tentative mark *before* navigation begins. Lifting one finger never starts a stroke.
private final class StudioInputView: UIView, UIPencilInteractionDelegate {
  var camera = StudioCamera()
  var document = CGSize(width: 1, height: 1)
  var panOnly = false
  var pencilOnly = false
  var onCamera: (StudioCamera) -> Void = { _ in }
  var onTouch: (StudioTouch) -> Void = { _ in }
  var onPencilTap: () -> Void = {}
  private var tracked: [UITouch] = []
  private var marking: UITouch?
  private var start = CGPoint.zero
  private var pivot = CGPoint.zero
  private var span: CGFloat = 0
  private var initial = StudioCamera()
  private var projection: StudioCamera.Projection?
  private var navigating = false
  private let canvasDrag = UIPanGestureRecognizer()
  private weak var navigation: UINavigationController?

  override init(frame: CGRect) {
    super.init(frame: frame)
    isMultipleTouchEnabled = true
    backgroundColor = .clear
    // Expose the same bounds that receive the touches. A grouped SwiftUI
    // element can include the background under the navigation bar, shifting
    // accessibility coordinates away from the pixels the user can see.
    isAccessibilityElement = true
    accessibilityIdentifier = "studio.canvas"
    accessibilityTraits = .adjustable
    // Raw UIKit touches preserve exact Pencil and simultaneous finger positions.
    // Claim canvas drags so iOS 26's full-width Back gesture cannot cancel a stroke.
    canvasDrag.cancelsTouchesInView = false
    canvasDrag.delaysTouchesEnded = false
    addGestureRecognizer(canvasDrag)
    let pencil = UIPencilInteraction()
    pencil.delegate = self
    addInteraction(pencil)
  }
  required init?(coder: NSCoder) { nil }

  override func accessibilityIncrement() { adjustZoom(by:2) }
  override func accessibilityDecrement() { adjustZoom(by:0.5) }
  private func adjustZoom(by factor: CGFloat) {
    camera.scale(by:factor)
    onCamera(camera)
  }

  override func didMoveToWindow() {
    super.didMoveToWindow()
    guard window != nil else { return }
    var parent = next
    while let responder = parent {
      if let nav = (responder as? UIViewController)?.navigationController {
        if navigation !== nav {
          nav.interactivePopGestureRecognizer?.require(toFail: canvasDrag)
          if #available(iOS 26.0, *) {
            nav.interactiveContentPopGestureRecognizer?.require(toFail: canvasDrag)
          }
          navigation = nav
        }
        return
      }
      parent = responder.next
    }
  }

  func pencilInteractionDidTap(_ interaction: UIPencilInteraction) {
    if tracked.isEmpty { onPencilTap() }
  }

  private var centroid: CGPoint {
    guard let a = tracked.first?.location(in: self) else { return .zero }
    if tracked.count == 1 { return a }
    let b = tracked[1].location(in: self)
    return CGPoint(x: (a.x + b.x)/2, y: (a.y + b.y)/2)
  }
  private var distance: CGFloat {
    guard tracked.count >= 2 else { return 0 }
    let a = tracked[0].location(in: self), b = tracked[1].location(in: self)
    return hypot(b.x-a.x, b.y-a.y)
  }

  private func rebase() {
    initial = camera
    projection = camera.project(bounds.size, document)
    pivot = centroid
    span = distance
  }

  private func send(_ touch: UITouch, _ phase: StudioTouch.Phase) {
    guard let projection else { return }
    let location = projection.point(touch.location(in: self))
    onTouch(StudioTouch(phase: phase, step: projection.step, startLocation: start, location: location))
  }

  private func cancelMark() {
    if let marking { send(marking, .cancelled) }
    marking = nil
  }

  override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
    // Ignore a resting palm once Pencil owns a stroke.
    if marking?.type == .pencil { return }
    tracked.append(contentsOf: touches)
    guard let first = tracked.first else { return }
    if tracked.count > 1 || navigating {
      cancelMark()
      navigating = true
      rebase()
      return
    }
    rebase()
    if panOnly || (pencilOnly && first.type == .direct) {
      navigating = true
      if first.tapCount == 2, let projection {
        camera = camera.zoom > 1.05 ? StudioCamera() :
          camera.moved(in: projection, from: pivot, to: pivot, factor: 3)
        onCamera(camera)
        rebase()
      }
    } else if let projection {
      marking = first
      start = projection.point(first.location(in: self))
      send(first, .began)
    }
  }

  override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
    guard let projection else { return }
    if let marking, touches.contains(marking) {
      send(marking, .moved)
    } else if navigating && !tracked.isEmpty {
      camera = initial.moved(in: projection, from: pivot, to: centroid,
                             factor: span > 1 ? distance/span : 1)
      onCamera(camera)
    }
  }

  override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
    if let marking, touches.contains(marking) {
      send(marking, .ended)
      self.marking = nil
    }
    tracked.removeAll { touches.contains($0) }
    if tracked.isEmpty { navigating = false; projection = nil }
    else if navigating { rebase() }
  }

  override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
    cancelMark()
    tracked.removeAll()
    navigating = false
    projection = nil
  }
}

private struct StudioInput: UIViewRepresentable {
  @Binding var camera: StudioCamera
  let document: CGSize
  let label: String
  let panOnly, pencilOnly: Bool
  let pencilTap: () -> Void
  let touch: (StudioTouch) -> Void

  func makeUIView(context: Context) -> StudioInputView { StudioInputView(frame: .zero) }
  func updateUIView(_ view: StudioInputView, context: Context) {
    view.document = document
    view.accessibilityLabel = label
    view.accessibilityValue = "\(Int(camera.zoom * 100)) percent"
    view.camera = camera
    view.panOnly = panOnly
    view.pencilOnly = pencilOnly
    view.onCamera = { camera = $0 }
    view.onTouch = touch
    view.onPencilTap = pencilTap
  }
}

struct StudioViewport: View {
  @Binding var camera: StudioCamera
  let size: CGSize
  let label: String
  var panOnly = false
  var pencilOnly = false
  var pencilTap: () -> Void = {}
  let touch: (StudioTouch) -> Void
  let draw: (inout GraphicsContext, StudioCamera.Projection) -> Void

  var body: some View {
    Canvas { context, viewport in
      let projection = camera.project(viewport, size)
      guard !projection.visible.isEmpty, projection.step.isFinite else { return }
      context.translateBy(x: projection.origin.x, y: projection.origin.y)
      context.clip(to: Path(projection.bounds))
      draw(&context, projection)
    }
    .accessibilityHidden(true)
    .background(Color(uiColor: .secondarySystemBackground), ignoresSafeAreaEdges: [])
    .overlay {
      StudioInput(camera: $camera, document: size, label:label, panOnly: panOnly, pencilOnly: pencilOnly,
                  pencilTap: pencilTap, touch: touch)
    }
    .clipped()
  }
}

struct StudioZoomTools: View {
  @Binding var camera: StudioCamera
  @Binding var focused: Bool
  var grid: Binding<Bool>?
  var canFocus = true
  var scales = true

  var body: some View {
    HStack(spacing: 2) {
      if scales {
        Button("Zoom out", systemImage: "minus.magnifyingglass") { camera.scale(by: 0.5) }
          .disabled(camera.zoom <= 1)
      }
      Button("Fit") { camera = StudioCamera() }
        .accessibilityLabel("Fit canvas")
        .labelStyle(.titleOnly)
        .accessibilityIdentifier("studio.fit")
      if scales {
        Button("Zoom in", systemImage: "plus.magnifyingglass") { camera.scale(by: 2) }
          .disabled(camera.zoom >= 32)
      }
      if let grid {
        Button(grid.wrappedValue ? "Hide grid" : "Show grid", systemImage: "grid") {
          grid.wrappedValue.toggle()
        }.foregroundStyle(grid.wrappedValue ? Color.studioAccent : .secondary)
         .accessibilityAddTraits(grid.wrappedValue ? .isSelected : [])
      }
      if canFocus {
        Button(focused ? "Show inspector" : "Focus canvas",
               systemImage: focused ? "arrow.down.right.and.arrow.up.left" : "arrow.up.left.and.arrow.down.right") {
          focused.toggle()
        }
      }
    }.labelStyle(.iconOnly).buttonStyle(StudioButtonStyle())
  }
}

struct StudioButtonStyle: ButtonStyle {
  @Environment(\.isEnabled) private var enabled
  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .frame(minWidth: 44, minHeight: 44)
      .contentShape(Rectangle())
      .background(.tint.opacity(configuration.isPressed ? 0.2 : 0), in: RoundedRectangle(cornerRadius: 10))
      .opacity(enabled ? 1 : 0.4)
  }
}

/// Keep the canvas mounted while tools collapse. A narrow window puts the inspector
/// below the artwork, and a short landscape window puts it beside the artwork.
struct StudioLayout<Board: View, Tools: View, Inspector: View>: View {
  @Environment(\.dynamicTypeSize) private var typeSize
  let focused: Bool
  @ViewBuilder let board: () -> Board
  @ViewBuilder let tools: () -> Tools
  @ViewBuilder let inspector: () -> Inspector

  var body: some View {
    GeometryReader { geo in
      let wide = geo.size.width >= 720 || (geo.size.width >= 565 && geo.size.height < 460)
      let layout = wide ? AnyLayout(HStackLayout(spacing: 0)) : AnyLayout(VStackLayout(spacing: 0))
      let width = min(geo.size.width * 0.42, max(270, min(typeSize.isAccessibilitySize ? 420 : 338, geo.size.width * 0.31)))
      let height = min(geo.size.height * 0.39, typeSize.isAccessibilitySize ? 380 : 294)
      layout {
        VStack(spacing: 0) {
          board().frame(maxWidth: .infinity, maxHeight: .infinity)
          Divider()
          tools().background(.bar)
        }
        if !focused {
          Divider()
          inspector()
            .frame(width: wide ? width : nil, height: wide ? nil : height)
            .frame(maxWidth: wide ? nil : .infinity, maxHeight: wide ? .infinity : nil)
            .background(Color(uiColor: .systemBackground))
        }
      }
    }
  }
}

struct StudioToolStrip<Content: View>: View {
  var spacing: CGFloat = 4
  @ViewBuilder let content: () -> Content
  var body: some View {
    ScrollView(.horizontal) {
      HStack(spacing: spacing) { content() }
        .padding(.horizontal, 6)
        .buttonStyle(StudioButtonStyle())
    }.scrollIndicators(.hidden).fixedSize(horizontal: false, vertical: true)
  }
}
#endif

#if os(iOS)
/// Give a separate workspace its own navigation stack. Secondary pages push
/// inside it, while closing returns to the original document and viewport.
struct StudioPage<Root: View>: View {
  @Environment(\.dismiss) private var dismiss
  @ViewBuilder let root: () -> Root

  var body: some View {
    NavigationStack {
      root()
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
          ToolbarItem(placement:.topBarLeading) { Button("Done") { dismiss() } }
        }
    }.tint(.studioAccent)
  }
}

struct StudioHistory: ToolbarContent {
  let dirty, canUndo, canRedo: Bool
  let undo, redo, save: () -> Void

  var body: some ToolbarContent {
    ToolbarItemGroup(placement: .topBarTrailing) {
      Button("Undo", systemImage: "arrow.uturn.backward", action: undo)
        .disabled(!canUndo).keyboardShortcut("z", modifiers: .command)
      Button("Redo", systemImage: "arrow.uturn.forward", action: redo)
        .disabled(!canRedo).keyboardShortcut("z", modifiers: [.shift, .command])
      Button("Save", action: save)
        .disabled(!dirty).keyboardShortcut("s", modifiers: .command)
        .accessibilityHint("Saves a local draft on this device")
    }
  }
}

struct StudioExitBar: View {
  let save: (() -> Void)?
  let discard, cancel: () -> Void
  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      Text("Unsaved edits").font(.headline)
      StudioToolStrip {
        if let save { Button("Save & close", action: save).buttonStyle(.borderedProminent) }
        Button("Discard", role: .destructive, action: discard)
        Button("Keep editing", action: cancel)
      }
    }.padding(.horizontal, 12).background(.bar)
  }
}
#endif

#if os(iOS)
/// Inline choices keep the preview visible while trying poses, palettes or sources.
struct StudioChoices: View {
  let title: String
  let values: [Int]
  @Binding var selected: Int
  let label: (Int) -> String

  var body: some View {
    VStack(alignment:.leading,spacing:1) {
      Text(title).font(.caption.weight(.medium)).foregroundStyle(.secondary)
      ScrollViewReader { reader in
        ScrollView(.horizontal) {
          HStack(spacing:5) {
            ForEach(values,id:\.self) { n in
              Button { selected = n } label: {
                Text(label(n)).font(.subheadline.weight(.medium)).padding(.horizontal,10)
                  .frame(minWidth:44,minHeight:38)
                  .background(selected == n ? Color.studioAccent.opacity(0.16) : Color(uiColor:.tertiarySystemFill),
                              in:RoundedRectangle(cornerRadius:9))
                  .foregroundStyle(selected == n ? Color.studioAccent : .primary)
                  .frame(minHeight:44).contentShape(Rectangle())
              }.buttonStyle(.plain).accessibilityAddTraits(selected == n ? .isSelected : [])
                .id(n)
            }
          }
        }
        .scrollIndicators(.hidden)
        .onChange(of:selected,initial:true) { _, value in
          if values.contains(value) { reader.scrollTo(value,anchor:.center) }
        }
      }
    }
  }
}

struct StudioSNESColor: View {
  @Binding var word: Int

  private func channel(_ name: String, shift: Int, tint: Color) -> some View {
    HStack {
      Text(name).font(.caption.monospaced())
      Slider(value:Binding(get:{ Double((word >> shift) & 31) },set:{ next in
        word = (word & ~(31 << shift)) | (Int(next) << shift)
      }),in:0...31,step:1)
        .tint(tint).accessibilityLabel(name)
      Text(String((word >> shift) & 31)).font(.caption.monospacedDigit()).frame(width:25)
    }.frame(minHeight:44)
  }

  static func rgbHex(_ word: Int) -> String {
    let r = ((word & 31) * 255 + 15) / 31
    let g = (((word >> 5) & 31) * 255 + 15) / 31
    let b = (((word >> 10) & 31) * 255 + 15) / 31
    return String(format: "#%02X%02X%02X", r, g, b)
  }

  var body: some View {
    VStack(spacing:0) {
      RoundedRectangle(cornerRadius:8)
        .fill(Color(red:Double(word & 31)/31,green:Double((word>>5)&31)/31,blue:Double((word>>10)&31)/31))
        .frame(height:32)
        .overlay(alignment:.trailing) {
          Text(String(format:"$%04X · %@",word,Self.rgbHex(word)))
            .font(.caption2.monospaced().weight(.semibold))
            .padding(.horizontal,6).padding(.vertical,2)
            .background(.ultraThinMaterial,in:RoundedRectangle(cornerRadius:5))
            .padding(4)
        }
        .accessibilityLabel(String(format:"Preview $%04X, %@",word,Self.rgbHex(word)))
      channel("R",shift:0,tint:.red)
      channel("G",shift:5,tint:.green)
      channel("B",shift:10,tint:.blue)
    }
  }
}
#endif
