import SwiftUI
import UIKit

struct ShowcaseBrowserView: View {
  enum ViewMode: String, CaseIterable, Identifiable {
    case sessions = "Sessions"
    case images = "All Images"

    var id: String { rawValue }
    var apiValue: String { self == .sessions ? "sessions" : "images" }
  }

  private struct SessionDestination: Identifiable, Hashable {
    var id: String { collection }
    let collection: String
    let title: String
  }

  private struct LightboxRequest: Identifiable {
    let id = UUID()
    let index: Int
  }

  @ObservedObject var apiClient: DesktopAPIClient

  @State private var viewMode: ViewMode = .sessions
  @State private var searchText: String = ""
  @State private var selectedAgent: String = ""
  @State private var entries: [ShowcaseEntry] = []
  @State private var agents: [String] = []
  @State private var totalCount: Int = 0
  @State private var imageTotalCount: Int = 0
  @State private var currentPage: Int = 0
  @State private var isLoading = false
  @State private var errorMessage = ""

  @State private var selectedSession: SessionDestination?
  @State private var lightboxRequest: LightboxRequest?

  private var allImagesGalleryItems: [BoardGalleryItem] {
    entries.map { entry in
      let cap = entry.agent.isEmpty
        ? entry.displayTitle
        : "\(entry.displayTitle) · \(entry.agent)"
      return BoardGalleryItem(id: entry.id, relativePath: entry.fullPath, caption: cap)
    }
  }

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 12) {
        Picker("View Mode", selection: $viewMode) {
          ForEach(ViewMode.allCases) { mode in
            Text(mode.rawValue).tag(mode)
          }
        }
        .pickerStyle(.segmented)
        .padding(.horizontal)

        if !agents.isEmpty {
          ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 6) {
              agentChip(title: "All Agents", value: "")
              ForEach(agents, id: \.self) { agent in
                agentChip(title: agent, value: agent)
              }
            }
            .padding(.horizontal)
          }
        }

        if !errorMessage.isEmpty {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.orange)
            Text(errorMessage)
              .font(.caption)
            Spacer()
            Button("Retry") {
              Task { await load(reset: true) }
            }
            .font(.caption.weight(.semibold))
          }
          .padding(.horizontal)
        }

        HStack {
          Text("\(totalCount) \(viewMode == .sessions ? "session" : "image")\(totalCount == 1 ? "" : "s")")
            .font(.caption.weight(.semibold))
            .foregroundStyle(.secondary)
          Spacer()
          if imageTotalCount > 0 {
            Text("\(imageTotalCount) total indexed")
              .font(.caption2)
              .foregroundStyle(.tertiary)
          }
        }
        .padding(.horizontal)

        if isLoading && entries.isEmpty {
          ProgressView("Loading screenshots…")
            .frame(maxWidth: .infinity)
            .padding(.top, 40)
        } else if entries.isEmpty {
          ContentUnavailableView(
            "No Screenshots Match",
            systemImage: "photo.stack",
            description: Text("Try clearing filters or searching another keyword.")
          )
          .padding(.top, 24)
        } else {
          let columns = [GridItem(.flexible(), spacing: 10), GridItem(.flexible(), spacing: 10)]
          LazyVGrid(columns: columns, spacing: 10) {
            ForEach(Array(entries.enumerated()), id: \.element.id) { idx, entry in
              Button {
                if viewMode == .sessions && !entry.collection.isEmpty {
                  selectedSession = SessionDestination(
                    collection: entry.collection,
                    title: entry.context.isEmpty ? entry.collection : entry.context
                  )
                } else {
                  lightboxRequest = LightboxRequest(index: idx)
                }
              } label: {
                entryCard(entry)
              }
              .buttonStyle(.plain)
            }
          }
          .padding(.horizontal)

          if entries.count < totalCount {
            Button {
              Task { await load(reset: false) }
            } label: {
              if isLoading {
                ProgressView()
                  .frame(maxWidth: .infinity)
              } else {
                Text("Load More (\(entries.count) of \(totalCount))")
                  .font(.subheadline.weight(.semibold))
                  .frame(maxWidth: .infinity)
              }
            }
            .buttonStyle(.bordered)
            .padding(.horizontal)
            .disabled(isLoading)
          }
        }
      }
      .padding(.vertical, 10)
    }
    .navigationTitle("Showcase Gallery")
    .navigationBarTitleDisplayMode(.inline)
    .searchable(text: $searchText, prompt: "Search caption, context, or agent")
    .onSubmit(of: .search) {
      Task { await load(reset: true) }
    }
    .toolbar {
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await load(reset: true) }
        } label: {
          if isLoading {
            ProgressView()
          } else {
            Image(systemName: "arrow.clockwise")
          }
        }
        .disabled(!apiClient.isConnected || isLoading)
      }
    }
    .navigationDestination(item: $selectedSession) { session in
      ShowcaseCollectionDetailView(
        apiClient: apiClient,
        title: session.title,
        collection: session.collection
      )
    }
    .sheet(item: $lightboxRequest) { req in
      BoardGalleryLightboxSheet(
        apiClient: apiClient,
        items: allImagesGalleryItems,
        initialIndex: req.index,
        initialPixelMode: true
      )
    }
    .onChange(of: viewMode) { _, _ in
      Task { await load(reset: true) }
    }
    .onChange(of: selectedAgent) { _, _ in
      Task { await load(reset: true) }
    }
    .onChange(of: searchText) { _, newValue in
      if newValue.isEmpty {
        Task { await load(reset: true) }
      }
    }
    .task(id: apiClient.isConnected) {
      if apiClient.isConnected && entries.isEmpty {
        await load(reset: true)
      }
    }
  }

  private func agentChip(title: String, value: String) -> some View {
    let active = selectedAgent == value
    return Button {
      selectedAgent = value
    } label: {
      Text(title)
        .font(.caption.weight(active ? .semibold : .regular))
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .background(active ? Color.accentColor : Color.secondary.opacity(0.14))
        .foregroundStyle(active ? Color.white : Color.primary)
        .clipShape(Capsule())
    }
    .buttonStyle(.plain)
  }

  private func entryCard(_ entry: ShowcaseEntry) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      ZStack(alignment: .topTrailing) {
        BoardRemoteImageView(
          apiClient: apiClient,
          relativePath: entry.thumbPath,
          caption: entry.displayTitle,
          pixelArt: true,
          enableLightbox: false
        )
        .frame(height: 118)

        if viewMode == .sessions && entry.imageCount > 1 {
          Text("\(entry.imageCount)")
            .font(.caption2.monospacedDigit().weight(.bold))
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background(.ultraThinMaterial)
            .clipShape(Capsule())
            .padding(6)
        }
      }

      Text(viewMode == .sessions && !entry.context.isEmpty ? entry.context : entry.displayTitle)
        .font(.caption.weight(.semibold))
        .lineLimit(2)
        .multilineTextAlignment(.leading)

      if !entry.agent.isEmpty {
        Text(entry.agent)
          .font(.caption2)
          .foregroundStyle(.secondary)
          .lineLimit(1)
      }
    }
    .padding(8)
    .background(Color(.secondarySystemGroupedBackground))
    .clipShape(RoundedRectangle(cornerRadius: 12))
  }

  private func load(reset: Bool) async {
    guard apiClient.isConnected else { return }
    let nextPage = reset ? 0 : (currentPage + 1)
    await MainActor.run {
      isLoading = true
      errorMessage = ""
      if reset {
        currentPage = 0
      }
    }
    do {
      let response = try await apiClient.fetchShowcase(
        query: searchText,
        agent: selectedAgent.isEmpty ? nil : selectedAgent,
        collection: nil,
        view: viewMode.apiValue,
        page: nextPage
      )
      await MainActor.run {
        if reset {
          entries = response.entries
        } else {
          let existingIds = Set(entries.map(\.id))
          let newItems = response.entries.filter { !existingIds.contains($0.id) }
          entries.append(contentsOf: newItems)
        }
        agents = response.agents
        totalCount = response.total
        imageTotalCount = response.imageTotal
        currentPage = response.page
        isLoading = false
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        isLoading = false
      }
    }
  }
}

private struct ShowcaseCollectionDetailView: View {
  @ObservedObject var apiClient: DesktopAPIClient
  let title: String
  let collection: String

  @State private var entries: [ShowcaseEntry] = []
  @State private var totalCount: Int = 0
  @State private var currentPage: Int = 0
  @State private var isLoading = false
  @State private var errorMessage = ""

  private var galleryItems: [BoardGalleryItem] {
    entries.map { entry in
      BoardGalleryItem(
        id: entry.id,
        relativePath: entry.fullPath,
        caption: entry.displayTitle
      )
    }
  }

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 12) {
        if !errorMessage.isEmpty {
          Text(errorMessage)
            .font(.caption)
            .foregroundStyle(.red)
            .padding(.horizontal)
        }

        Text("\(entries.count) of \(totalCount) frame\(totalCount == 1 ? "" : "s")")
          .font(.caption.weight(.semibold))
          .foregroundStyle(.secondary)
          .padding(.horizontal)

        let items = galleryItems
        let columns = [
          GridItem(.flexible(), spacing: 8),
          GridItem(.flexible(), spacing: 8),
          GridItem(.flexible(), spacing: 8),
        ]
        LazyVGrid(columns: columns, spacing: 8) {
          ForEach(Array(entries.enumerated()), id: \.element.id) { idx, entry in
            VStack(alignment: .leading, spacing: 4) {
              BoardRemoteImageView(
                apiClient: apiClient,
                relativePath: entry.thumbPath,
                caption: entry.displayTitle,
                pixelArt: true,
                enableLightbox: true,
                galleryItems: items,
                galleryIndex: idx
              )
              .frame(height: 92)

              Text(entry.displayTitle)
                .font(.caption2)
                .foregroundStyle(.secondary)
                .lineLimit(1)
            }
          }
        }
        .padding(.horizontal)

        if entries.count < totalCount {
          Button {
            Task { await load(reset: false) }
          } label: {
            if isLoading {
              ProgressView()
                .frame(maxWidth: .infinity)
            } else {
              Text("Load More (\(entries.count) of \(totalCount))")
                .font(.subheadline.weight(.semibold))
                .frame(maxWidth: .infinity)
            }
          }
          .buttonStyle(.bordered)
          .padding(.horizontal)
          .disabled(isLoading)
        }
      }
      .padding(.vertical, 10)
    }
    .navigationTitle(title)
    .navigationBarTitleDisplayMode(.inline)
    .task(id: collection) {
      if entries.isEmpty {
        await load(reset: true)
      }
    }
  }

  private func load(reset: Bool) async {
    guard apiClient.isConnected else { return }
    let nextPage = reset ? 0 : (currentPage + 1)
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      let response = try await apiClient.fetchShowcase(
        collection: collection,
        view: "images",
        page: nextPage
      )
      await MainActor.run {
        if reset {
          entries = response.entries
        } else {
          let existingIds = Set(entries.map(\.id))
          entries.append(contentsOf: response.entries.filter { !existingIds.contains($0.id) })
        }
        totalCount = response.total
        currentPage = response.page
        isLoading = false
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        isLoading = false
      }
    }
  }
}
