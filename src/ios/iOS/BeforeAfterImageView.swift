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

  @State private var mode: CompareMode = .curtain
  @State private var curtainFraction: CGFloat = 0.5
  @State private var onionOpacity: Double = 0.55
  @State private var isHoldingBefore: Bool = false

  var body: some View {
    VStack(spacing: 10) {
      Picker("Compare Mode", selection: $mode) {
        ForEach(CompareMode.allCases) { compareMode in
          Text(compareMode.rawValue).tag(compareMode)
        }
      }
      .pickerStyle(.segmented)

      GeometryReader { proxy in
        let size = proxy.size
        ZStack {
          RoundedRectangle(cornerRadius: 12)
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
        .clipShape(RoundedRectangle(cornerRadius: 12))
        .overlay(
          RoundedRectangle(cornerRadius: 12)
            .stroke(Color.secondary.opacity(0.25), lineWidth: 1)
        )
      }
      .frame(minHeight: 240, maxHeight: 340)

      controlsFooter
    }
  }

  @ViewBuilder
  private func curtainCanvas(before: UIImage, after: UIImage, size: CGSize) -> some View {
    let clamped = min(max(curtainFraction, 0.02), 0.98)
    let splitX = size.width * clamped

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

        // Curtain divider line + handle
        ZStack {
          Rectangle()
            .fill(Color.white.opacity(0.9))
            .frame(width: 2, height: size.height)
            .shadow(color: .black.opacity(0.6), radius: 2)

          Circle()
            .fill(Color.white)
            .frame(width: 30, height: 30)
            .shadow(color: .black.opacity(0.45), radius: 3)
            .overlay {
              Image(systemName: "arrow.left.and.right")
                .font(.caption.weight(.bold))
                .foregroundStyle(.black)
            }
        }
        .position(x: splitX, y: size.height / 2)
      }
    }
    .contentShape(Rectangle())
    .gesture(
      DragGesture(minimumDistance: 0)
        .onChanged { value in
          guard size.width > 1 else { return }
          curtainFraction = min(max(value.location.x / size.width, 0.02), 0.98)
        }
    )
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
      isHoldingBefore = pressing
    }, perform: {})
  }

  @ViewBuilder
  private func holdCanvas(before: UIImage, after: UIImage) -> some View {
    NearestNeighborImageView(image: isHoldingBefore ? before : after)
      .contentShape(Rectangle())
      .onLongPressGesture(minimumDuration: 0.01, maximumDistance: 40, pressing: { pressing in
        isHoldingBefore = pressing
      }, perform: {})
  }

  private var compareLabelsOverlay: some View {
    VStack {
      HStack {
        if isHoldingBefore {
          pill(text: "HOLDING: \(beforeLabel.uppercased())", tint: .orange)
        } else if mode == .curtain {
          pill(text: beforeLabel.uppercased(), tint: .blue)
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
    HStack(spacing: 12) {
      if mode == .onion {
        Image(systemName: "circle.lefthalf.filled")
          .foregroundStyle(.secondary)
        Slider(value: $onionOpacity, in: 0...1)
        Text("\(Int((onionOpacity * 100).rounded()))%")
          .font(.caption.monospacedDigit())
          .frame(width: 40, alignment: .trailing)
      } else if mode == .curtain {
        Text("Drag across image to slide curtain")
          .font(.caption)
          .foregroundStyle(.secondary)
        Spacer()
      } else {
        Text("Press & hold image to peek Before")
          .font(.caption)
          .foregroundStyle(.secondary)
        Spacer()
      }

      Button {} label: {
        Label("Hold Before", systemImage: "eye")
          .font(.caption.weight(.semibold))
          .padding(.horizontal, 10)
          .padding(.vertical, 6)
          .background(isHoldingBefore ? Color.orange.opacity(0.25) : Color.secondary.opacity(0.15))
          .clipShape(Capsule())
      }
      .buttonStyle(.plain)
      .simultaneousGesture(
        DragGesture(minimumDistance: 0)
          .onChanged { _ in isHoldingBefore = true }
          .onEnded { _ in isHoldingBefore = false }
      )
    }
  }

  private func pill(text: String, tint: Color) -> some View {
    Text(text)
      .font(.caption2.weight(.bold))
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
