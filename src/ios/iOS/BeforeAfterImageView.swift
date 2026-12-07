import SwiftUI
import UIKit

/// UIImageView wrapper configured for crisp nearest-neighbor pixel rendering.
struct NearestNeighborImageView: UIViewRepresentable {
  let image: UIImage
  var contentMode: UIView.ContentMode = .scaleAspectFit

  func makeUIView(context: Context) -> UIImageView {
    let imageView = UIImageView()
    imageView.contentMode = contentMode
    imageView.clipsToBounds = true
    imageView.layer.magnificationFilter = .nearest
    imageView.layer.minificationFilter = .nearest
    imageView.isUserInteractionEnabled = false
    return imageView
  }

  func updateUIView(_ uiView: UIImageView, context: Context) {
    uiView.image = image
    uiView.contentMode = contentMode
    uiView.layer.magnificationFilter = .nearest
    uiView.layer.minificationFilter = .nearest
  }
}

/// Interactive Before/After comparison viewer supporting curtain drag,
/// onion-skin blending, and press-and-hold quick compare with crisp pixels.
struct BeforeAfterImageView: View {
  enum CompareMode: String, CaseIterable, Identifiable {
    case curtain = "Curtain"
    case onion = "Onion Skin"
    case hold = "Hold Compare"

    var id: String { rawValue }
  }

  let beforeImage: UIImage?
  let afterImage: UIImage?
  var beforeLabel: String = "Before"
  var afterLabel: String = "After"

  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @ScaledMetric(relativeTo: .body) private var sectionSpacing: CGFloat = 10
  @ScaledMetric(relativeTo: .body) private var cornerRadius: CGFloat = 12
  @ScaledMetric(relativeTo: .body) private var handleDiameter: CGFloat = 30
  @ScaledMetric(relativeTo: .caption) private var percentMinWidth: CGFloat = 42

  @State private var mode: CompareMode = .curtain
  @State private var curtainFraction: CGFloat = 0.5
  @State private var lastSnapDetent: Int? = 50
  @State private var onionOpacity: Double = 0.55
  @State private var isHoldingBefore: Bool = false

  private static let snapDetents: [(percent: Int, fraction: CGFloat)] = [
    (0, 0.0),
    (50, 0.5),
    (100, 1.0),
  ]
  private static let snapRadius: CGFloat = 0.035

  var body: some View {
    VStack(spacing: sectionSpacing) {
      Picker("Compare Mode", selection: $mode) {
        ForEach(CompareMode.allCases) { compareMode in
          Text(compareMode.rawValue).tag(compareMode)
        }
      }
      .pickerStyle(.segmented)
      .onChange(of: mode) { _, _ in
        CompanionHaptics.selectionTick()
      }

      GeometryReader { proxy in
        let size = proxy.size
        ZStack {
          RoundedRectangle(cornerRadius: cornerRadius)
            .fill(Color.black.opacity(0.92))

          if let beforeImage, let afterImage {
            switch mode {
            case .curtain:
              curtainCanvas(before: beforeImage, after: afterImage, size: size)
            case .onion:
              onionCanvas(before: beforeImage, after: afterImage)
            case .hold:
              holdCanvas(before: beforeImage, after: afterImage)
            }
          } else if let single = afterImage ?? beforeImage {
            NearestNeighborImageView(image: single)
              .padding(6)
          } else {
            ContentUnavailableView(
              "Images Unavailable",
              systemImage: "photo",
              description: Text("Waiting for preview frames.")
            )
          }

          compareLabelsOverlay
        }
        .clipShape(RoundedRectangle(cornerRadius: cornerRadius))
        .overlay(
          RoundedRectangle(cornerRadius: cornerRadius)
            .stroke(Color.secondary.opacity(0.25), lineWidth: 1)
        )
      }
      .frame(minHeight: 240, maxHeight: 340)

      controlsFooter
    }
  }

  private func applySnappedCurtain(_ rawFraction: CGFloat) {
    let clamped = min(max(rawFraction, 0.0), 1.0)
    if let match = Self.snapDetents.first(where: { abs($0.fraction - clamped) <= Self.snapRadius }) {
      curtainFraction = match.fraction
      if lastSnapDetent != match.percent {
        lastSnapDetent = match.percent
        CompanionHaptics.selectionTick()
      }
    } else {
      curtainFraction = clamped
      lastSnapDetent = nil
    }
  }

  private func snapToDetent(_ percent: Int, fraction: CGFloat) {
    CompanionHaptics.selectionTick()
    lastSnapDetent = percent
    if reduceMotion {
      curtainFraction = fraction
    } else {
      withAnimation(.spring(response: 0.22, dampingFraction: 0.85)) {
        curtainFraction = fraction
      }
    }
  }

  private func setHoldingBefore(_ holding: Bool) {
    guard isHoldingBefore != holding else { return }
    if holding {
      CompanionHaptics.lightImpact()
    }
    isHoldingBefore = holding
  }

  @ViewBuilder
  private func curtainCanvas(before: UIImage, after: UIImage, size: CGSize) -> some View {
    let clamped = min(max(curtainFraction, 0.0), 1.0)
    let splitX = size.width * clamped
    let handleX = min(max(splitX, handleDiameter * 0.5), max(handleDiameter * 0.5, size.width - handleDiameter * 0.5))

    ZStack {
      if isHoldingBefore {
        NearestNeighborImageView(image: before)
          .frame(width: size.width, height: size.height)
      } else {
        NearestNeighborImageView(image: after)
          .frame(width: size.width, height: size.height)

        NearestNeighborImageView(image: before)
          .frame(width: size.width, height: size.height)
          .mask(alignment: .leading) {
            Rectangle()
              .frame(width: splitX, height: size.height)
          }

        // Curtain divider line + handle (>=44pt hit envelope)
        ZStack {
          Rectangle()
            .fill(Color.white.opacity(0.9))
            .frame(width: 2, height: size.height)
            .shadow(color: .black.opacity(0.6), radius: 2)
            .position(x: splitX, y: size.height / 2)

          Circle()
            .fill(Color.white)
            .frame(width: handleDiameter, height: handleDiameter)
            .shadow(color: .black.opacity(0.45), radius: 3)
            .overlay {
              Image(systemName: "arrow.left.and.right")
                .font(.caption.weight(.bold))
                .foregroundStyle(.black)
            }
            .frame(minWidth: 44, minHeight: 44)
            .position(x: handleX, y: size.height / 2)
        }
      }
    }
    .contentShape(Rectangle())
    .gesture(
      DragGesture(minimumDistance: 0)
        .onChanged { value in
          guard size.width > 1 else { return }
          applySnappedCurtain(value.location.x / size.width)
        }
    )
    .onTapGesture(count: 2) {
      snapToDetent(50, fraction: 0.5)
    }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("Before and after comparison curtain")
    .accessibilityValue("\(Int((curtainFraction * 100).rounded())) percent \(beforeLabel)")
    .accessibilityHint("Swipe up or down to adjust split, or double tap to center")
    .accessibilityAdjustableAction { direction in
      switch direction {
      case .increment:
        applySnappedCurtain(curtainFraction + 0.1)
      case .decrement:
        applySnappedCurtain(curtainFraction - 0.1)
      @unknown default:
        break
      }
    }
  }

  @ViewBuilder
  private func onionCanvas(before: UIImage, after: UIImage) -> some View {
    ZStack {
      NearestNeighborImageView(image: before)
      if !isHoldingBefore {
        NearestNeighborImageView(image: after)
          .opacity(onionOpacity)
      }
    }
    .contentShape(Rectangle())
    .onLongPressGesture(minimumDuration: 0.05, maximumDistance: 30, pressing: { pressing in
      setHoldingBefore(pressing)
    }, perform: {})
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("Onion skin comparison")
    .accessibilityValue("\(Int((onionOpacity * 100).rounded())) percent \(afterLabel)")
  }

  @ViewBuilder
  private func holdCanvas(before: UIImage, after: UIImage) -> some View {
    NearestNeighborImageView(image: isHoldingBefore ? before : after)
      .contentShape(Rectangle())
      .onLongPressGesture(minimumDuration: 0.01, maximumDistance: 40, pressing: { pressing in
        setHoldingBefore(pressing)
      }, perform: {})
      .accessibilityElement(children: .ignore)
      .accessibilityLabel("Hold to compare image")
      .accessibilityValue(isHoldingBefore ? beforeLabel : afterLabel)
      .accessibilityHint("Press and hold to view \(beforeLabel)")
  }

  private var compareLabelsOverlay: some View {
    VStack {
      HStack {
        if isHoldingBefore {
          pill(text: "HOLDING: \(beforeLabel.uppercased())", tint: .orange)
        } else if mode == .curtain {
          pill(text: beforeLabel.uppercased(), tint: .blue)
          Spacer()
          pill(text: "\(Int((curtainFraction * 100).rounded()))%", tint: .secondary)
          Spacer()
          pill(text: afterLabel.uppercased(), tint: .green)
        } else if mode == .onion {
          pill(text: "ONION \(Int((onionOpacity * 100).rounded()))%", tint: .purple)
        } else {
          pill(text: afterLabel.uppercased(), tint: .green)
        }
        if mode != .curtain || isHoldingBefore {
          Spacer()
        }
      }
      .padding(8)
      Spacer()
    }
    .allowsHitTesting(false)
  }

  private var controlsFooter: some View {
    VStack(spacing: 6) {
      HStack(spacing: sectionSpacing) {
        if mode == .onion {
          Image(systemName: "circle.lefthalf.filled")
            .foregroundStyle(.secondary)
            .accessibilityHidden(true)
          Slider(value: $onionOpacity, in: 0...1)
            .accessibilityLabel("After image opacity")
          Text("\(Int((onionOpacity * 100).rounded()))%")
            .font(.caption.monospacedDigit())
            .frame(minWidth: percentMinWidth, alignment: .trailing)
        } else if mode == .curtain {
          HStack(spacing: 4) {
            ForEach(Self.snapDetents, id: \.percent) { detent in
              let selected = lastSnapDetent == detent.percent
              Button {
                snapToDetent(detent.percent, fraction: detent.fraction)
              } label: {
                Text("\(detent.percent)%")
                  .font(.caption.monospacedDigit().weight(selected ? .semibold : .regular))
                  .padding(.horizontal, 8)
                  .padding(.vertical, 5)
                  .background(selected ? Color.accentColor.opacity(0.2) : Color.secondary.opacity(0.14))
                  .foregroundStyle(selected ? Color.accentColor : Color.primary)
                  .clipShape(Capsule())
                  .frame(minWidth: 44, minHeight: 44)
                  .contentShape(Rectangle())
              }
              .buttonStyle(.plain)
              .accessibilityLabel("Snap curtain to \(detent.percent) percent")
              .accessibilityAddTraits(selected ? .isSelected : [])
            }
          }
          Spacer(minLength: 4)
        } else {
          Text("Press & hold image to peek \(beforeLabel)")
            .font(.caption)
            .foregroundStyle(.secondary)
          Spacer(minLength: 4)
        }

        Button {} label: {
          Label("Hold \(beforeLabel)", systemImage: "eye")
            .font(.caption.weight(.semibold))
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(isHoldingBefore ? Color.orange.opacity(0.25) : Color.secondary.opacity(0.15))
            .clipShape(Capsule())
            .frame(minWidth: 44, minHeight: 44)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .simultaneousGesture(
          DragGesture(minimumDistance: 0)
            .onChanged { _ in setHoldingBefore(true) }
            .onEnded { _ in setHoldingBefore(false) }
        )
        .accessibilityLabel("Hold to compare \(beforeLabel)")
        .accessibilityHint("Press and hold to temporarily reveal \(beforeLabel)")
      }
    }
  }

  private func pill(text: String, tint: Color) -> some View {
    Text(text)
      .font(.caption2.monospacedDigit().weight(.bold))
      .padding(.horizontal, 8)
      .padding(.vertical, 3)
      .background(.ultraThinMaterial)
      .overlay(
        Capsule().stroke(tint.opacity(0.8), lineWidth: 1)
      )
      .foregroundStyle(.white)
      .clipShape(Capsule())
  }
}
