import SwiftUI
import UIKit

@MainActor
final class BoardImageCache {
  static let shared = BoardImageCache()

  private let cache: NSCache<NSString, UIImage> = {
    let c = NSCache<NSString, UIImage>()
    c.countLimit = 120
    return c
  }()

  func image(forKey key: String) -> UIImage? {
    cache.object(forKey: key as NSString)
  }

  func store(_ image: UIImage, forKey key: String) {
    cache.setObject(image, forKey: key as NSString)
  }
}

struct BoardRemoteImageView: View {
  @ObservedObject var apiClient: DesktopAPIClient
  let relativePath: String
  var caption: String = ""
  var pixelArt: Bool = true
  var enableLightbox: Bool = true
  var onLoaded: ((UIImage) -> Void)? = nil
  var onTap: ((UIImage) -> Void)? = nil

  @State private var image: UIImage?
  @State private var loadError: String = ""
  @State private var isLoading = false
  @State private var showLightbox = false

  var body: some View {
    ZStack {
      RoundedRectangle(cornerRadius: 10)
        .fill(Color.black.opacity(0.9))

      if let image {
        Group {
          if pixelArt {
            NearestNeighborImageView(image: image)
          } else {
            Image(uiImage: image)
              .resizable()
              .interpolation(.none)
              .scaledToFit()
          }
        }
        .padding(4)
      } else if isLoading {
        ProgressView()
          .tint(.white)
      } else if !loadError.isEmpty {
        VStack(spacing: 4) {
          Image(systemName: "photo.badge.exclamationmark")
            .foregroundStyle(.orange)
          Text(loadError)
            .font(.caption2)
            .foregroundStyle(.secondary)
            .multilineTextAlignment(.center)
            .padding(.horizontal, 6)
        }
      } else {
        Image(systemName: "photo")
          .foregroundStyle(.secondary)
      }
    }
    .clipShape(RoundedRectangle(cornerRadius: 10))
    .contentShape(Rectangle())
    .onTapGesture {
      guard let image else { return }
      if let onTap {
        onTap(image)
      } else if enableLightbox {
        showLightbox = true
      }
    }
    .sheet(isPresented: $showLightbox) {
      if let image {
        BoardImageLightboxSheet(image: image, caption: caption, initialPixelMode: pixelArt)
      }
    }
    .task(id: "\(relativePath)|\(apiClient.isConnected)") {
      await loadImageIfNeeded()
    }
  }

  private func loadImageIfNeeded() async {
    let trimmed = relativePath.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty, apiClient.isConnected else { return }
    let cacheKey = DesktopAPIClient.boardProxyPath(for: trimmed)
    if let cached = BoardImageCache.shared.image(forKey: cacheKey) {
      await MainActor.run {
        image = cached
        loadError = ""
        onLoaded?(cached)
      }
      return
    }
    await MainActor.run {
      isLoading = true
      loadError = ""
    }
    do {
      let data = try await apiClient.fetchBoardMedia(relativePath: trimmed)
      guard let decoded = UIImage(data: data) else {
        await MainActor.run {
          isLoading = false
          loadError = "Invalid image"
        }
        return
      }
      BoardImageCache.shared.store(decoded, forKey: cacheKey)
      await MainActor.run {
        image = decoded
        isLoading = false
        loadError = ""
        onLoaded?(decoded)
      }
    } catch {
      await MainActor.run {
        isLoading = false
        loadError = error.localizedDescription
      }
    }
  }
}

struct BoardImageLightboxSheet: View {
  @Environment(\.dismiss) private var dismiss
  let image: UIImage
  var caption: String = ""
  var initialPixelMode: Bool = true

  @State private var pixelMode: Bool
  @State private var zoomScale: CGFloat = 1.0
  @State private var committedScale: CGFloat = 1.0
  @State private var offset: CGSize = .zero
  @State private var committedOffset: CGSize = .zero

  init(image: UIImage, caption: String = "", initialPixelMode: Bool = true) {
    self.image = image
    self.caption = caption
    self.initialPixelMode = initialPixelMode
    _pixelMode = State(initialValue: initialPixelMode)
  }

  var body: some View {
    NavigationStack {
      GeometryReader { proxy in
        ZStack {
          Color.black.ignoresSafeArea()
          Group {
            if pixelMode {
              NearestNeighborImageView(image: image)
            } else {
              Image(uiImage: image)
                .resizable()
                .scaledToFit()
            }
          }
          .frame(width: proxy.size.width, height: proxy.size.height)
          .scaleEffect(zoomScale)
          .offset(offset)
          .gesture(
            MagnificationGesture()
              .onChanged { value in
                zoomScale = min(max(committedScale * value, 1.0), 8.0)
              }
              .onEnded { _ in
                committedScale = zoomScale
                if zoomScale <= 1.02 {
                  withAnimation(.spring(response: 0.25)) {
                    zoomScale = 1.0
                    committedScale = 1.0
                    offset = .zero
                    committedOffset = .zero
                  }
                }
              }
          )
          .simultaneousGesture(
            DragGesture()
              .onChanged { value in
                guard zoomScale > 1.02 else { return }
                offset = CGSize(
                  width: committedOffset.width + value.translation.width,
                  height: committedOffset.height + value.translation.height
                )
              }
              .onEnded { _ in
                committedOffset = offset
              }
          )
          .onTapGesture(count: 2) {
            withAnimation(.spring(response: 0.25)) {
              if zoomScale > 1.1 {
                zoomScale = 1.0
                committedScale = 1.0
                offset = .zero
                committedOffset = .zero
              } else {
                zoomScale = 2.5
                committedScale = 2.5
              }
            }
          }
        }
      }
      .safeAreaInset(edge: .bottom) {
        if !caption.isEmpty {
          Text(caption)
            .font(.caption)
            .foregroundStyle(.white)
            .padding(.horizontal, 14)
            .padding(.vertical, 10)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(.ultraThinMaterial)
        }
      }
      .navigationTitle("\(Int(image.size.width))×\(Int(image.size.height))")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Done") { dismiss() }
        }
        ToolbarItem(placement: .topBarTrailing) {
          Button(pixelMode ? "Pixel 1:1" : "Smooth") {
            pixelMode.toggle()
          }
          .font(.caption.weight(.semibold))
        }
      }
    }
  }
}
