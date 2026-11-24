import SwiftUI
import UIKit

@MainActor
final class BoardImageCache {
  static let shared = BoardImageCache()

  private let cache: NSCache<NSString, UIImage> = {
    let c = NSCache<NSString, UIImage>()
    c.countLimit = 160
    return c
  }()

  func image(forKey key: String) -> UIImage? {
    cache.object(forKey: key as NSString)
  }

  func store(_ image: UIImage, forKey key: String) {
    cache.setObject(image, forKey: key as NSString)
  }
}

struct BoardGalleryItem: Identifiable, Hashable {
  let id: String
  let relativePath: String
  let caption: String

  init(id: String? = nil, relativePath: String, caption: String = "") {
    self.id = id ?? relativePath
    self.relativePath = relativePath
    self.caption = caption
  }
}

struct BoardRemoteImageView: View {
  @ObservedObject var apiClient: DesktopAPIClient
  let relativePath: String
  var caption: String = ""
  var pixelArt: Bool = true
  var enableLightbox: Bool = true
  var galleryItems: [BoardGalleryItem]? = nil
  var galleryIndex: Int = 0
  var onLoaded: ((UIImage) -> Void)? = nil
  var onTap: ((UIImage) -> Void)? = nil

  @State private var image: UIImage?
  @State private var loadError: String = ""
  @State private var isLoading = false
  @State private var showSingleLightbox = false
  @State private var showGalleryLightbox = false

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
        if let galleryItems, !galleryItems.isEmpty {
          showGalleryLightbox = true
        } else {
          showSingleLightbox = true
        }
      }
    }
    .sheet(isPresented: $showSingleLightbox) {
      if let image {
        BoardImageLightboxSheet(image: image, caption: caption, initialPixelMode: pixelArt)
      }
    }
    .sheet(isPresented: $showGalleryLightbox) {
      if let galleryItems, !galleryItems.isEmpty {
        let preloaded: [String: UIImage] = image.map { [relativePath: $0] } ?? [:]
        BoardGalleryLightboxSheet(
          apiClient: apiClient,
          items: galleryItems,
          initialIndex: galleryIndex,
          initialPixelMode: pixelArt,
          preloadedImagesByPath: preloaded
        )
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

private struct ZoomableLightboxSlide: View {
  let image: UIImage
  let pixelMode: Bool
  var onZoomChanged: ((Bool) -> Void)? = nil

  @State private var zoomScale: CGFloat = 1.0
  @State private var committedScale: CGFloat = 1.0
  @State private var offset: CGSize = .zero
  @State private var committedOffset: CGSize = .zero

  var body: some View {
    GeometryReader { proxy in
      let baseView = Group {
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

      let pinch = MagnificationGesture()
        .onChanged { value in
          zoomScale = min(max(committedScale * value, 1.0), 8.0)
          onZoomChanged?(zoomScale > 1.02)
        }
        .onEnded { _ in
          committedScale = zoomScale
          if zoomScale <= 1.02 {
            resetZoom()
          }
        }

      ZStack {
        Color.black
        if zoomScale > 1.02 {
          baseView
            .gesture(pinch)
            .simultaneousGesture(
              DragGesture()
                .onChanged { value in
                  offset = CGSize(
                    width: committedOffset.width + value.translation.width,
                    height: committedOffset.height + value.translation.height
                  )
                }
                .onEnded { _ in
                  committedOffset = offset
                }
            )
        } else {
          baseView
            .gesture(pinch)
        }
      }
      .contentShape(Rectangle())
      .onTapGesture(count: 2) {
        withAnimation(.spring(response: 0.25)) {
          if zoomScale > 1.1 {
            resetZoom()
          } else {
            zoomScale = 2.5
            committedScale = 2.5
            onZoomChanged?(true)
          }
        }
      }
    }
  }

  private func resetZoom() {
    withAnimation(.spring(response: 0.25)) {
      zoomScale = 1.0
      committedScale = 1.0
      offset = .zero
      committedOffset = .zero
      onZoomChanged?(false)
    }
  }
}

struct BoardImageLightboxSheet: View {
  @Environment(\.dismiss) private var dismiss
  let image: UIImage
  var caption: String = ""
  var initialPixelMode: Bool = true

  @State private var pixelMode: Bool

  init(image: UIImage, caption: String = "", initialPixelMode: Bool = true) {
    self.image = image
    self.caption = caption
    self.initialPixelMode = initialPixelMode
    _pixelMode = State(initialValue: initialPixelMode)
  }

  var body: some View {
    NavigationStack {
      ZoomableLightboxSlide(image: image, pixelMode: pixelMode)
        .ignoresSafeArea(edges: .bottom)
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

struct BoardGalleryLightboxSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let items: [BoardGalleryItem]
  var initialPixelMode: Bool = true

  @State private var currentIndex: Int
  @State private var pixelMode: Bool
  @State private var imagesByPath: [String: UIImage]
  @State private var errorsByPath: [String: String] = [:]

  init(
    apiClient: DesktopAPIClient,
    items: [BoardGalleryItem],
    initialIndex: Int = 0,
    initialPixelMode: Bool = true,
    preloadedImagesByPath: [String: UIImage] = [:]
  ) {
    self.apiClient = apiClient
    self.items = items
    self.initialPixelMode = initialPixelMode
    let clamped = items.isEmpty ? 0 : max(0, min(initialIndex, items.count - 1))
    _currentIndex = State(initialValue: clamped)
    _pixelMode = State(initialValue: initialPixelMode)
    _imagesByPath = State(initialValue: preloadedImagesByPath)
  }

  private var currentItem: BoardGalleryItem? {
    guard items.indices.contains(currentIndex) else { return nil }
    return items[currentIndex]
  }

  private var navigationTitleText: String {
    if let item = currentItem, let img = imagesByPath[item.relativePath] {
      return "\(currentIndex + 1) / \(items.count) · \(Int(img.size.width))×\(Int(img.size.height))"
    }
    return "\(min(currentIndex + 1, max(items.count, 1))) / \(items.count)"
  }

  var body: some View {
    NavigationStack {
      ZStack {
        Color.black.ignoresSafeArea()
        if items.isEmpty {
          ContentUnavailableView("No Images", systemImage: "photo")
        } else {
          TabView(selection: $currentIndex) {
            ForEach(Array(items.enumerated()), id: \.offset) { idx, item in
              slideView(for: item)
                .tag(idx)
            }
          }
          .tabViewStyle(.page(indexDisplayMode: .never))
        }
      }
      .safeAreaInset(edge: .bottom) {
        if let item = currentItem {
          HStack(spacing: 10) {
            if items.count > 1 {
              Button {
                if currentIndex > 0 { currentIndex -= 1 }
              } label: {
                Image(systemName: "chevron.left")
                  .font(.subheadline.weight(.semibold))
              }
              .disabled(currentIndex <= 0)
            }

            Text(item.caption.isEmpty ? item.relativePath : item.caption)
              .font(.caption)
              .foregroundStyle(.white)
              .lineLimit(2)
              .frame(maxWidth: .infinity, alignment: .leading)

            if items.count > 1 {
              Button {
                if currentIndex + 1 < items.count { currentIndex += 1 }
              } label: {
                Image(systemName: "chevron.right")
                  .font(.subheadline.weight(.semibold))
              }
              .disabled(currentIndex + 1 >= items.count)
            }
          }
          .padding(.horizontal, 14)
          .padding(.vertical, 10)
          .background(.ultraThinMaterial)
        }
      }
      .navigationTitle(navigationTitleText)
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

  @ViewBuilder
  private func slideView(for item: BoardGalleryItem) -> some View {
    Group {
      if let img = imagesByPath[item.relativePath] {
        ZoomableLightboxSlide(image: img, pixelMode: pixelMode)
      } else if let err = errorsByPath[item.relativePath] {
        VStack(spacing: 8) {
          Image(systemName: "exclamationmark.triangle")
            .font(.title2)
            .foregroundStyle(.orange)
          Text(err)
            .font(.caption)
            .foregroundStyle(.secondary)
            .multilineTextAlignment(.center)
            .padding(.horizontal)
        }
      } else {
        ProgressView("Loading image…")
          .tint(.white)
      }
    }
    .task(id: item.relativePath) {
      await loadSlideImage(for: item)
    }
  }

  private func loadSlideImage(for item: BoardGalleryItem) async {
    let trimmed = item.relativePath.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty, imagesByPath[item.relativePath] == nil else { return }
    let isGatewayApiPath = trimmed.hasPrefix("/api/v1/") && !trimmed.hasPrefix("/api/v1/board/")
    let cacheKey = isGatewayApiPath ? trimmed : DesktopAPIClient.boardProxyPath(for: trimmed)
    if let cached = BoardImageCache.shared.image(forKey: cacheKey) {
      await MainActor.run { imagesByPath[item.relativePath] = cached }
      return
    }
    guard apiClient.isConnected else { return }
    do {
      let data = isGatewayApiPath
        ? try await apiClient.fetchRaw(path: trimmed)
        : try await apiClient.fetchBoardMedia(relativePath: trimmed)
      if let decoded = UIImage(data: data) {
        BoardImageCache.shared.store(decoded, forKey: cacheKey)
        await MainActor.run {
          imagesByPath[item.relativePath] = decoded
          errorsByPath.removeValue(forKey: item.relativePath)
        }
      } else {
        await MainActor.run { errorsByPath[item.relativePath] = "Invalid image data" }
      }
    } catch {
      await MainActor.run { errorsByPath[item.relativePath] = error.localizedDescription }
    }
  }
}
