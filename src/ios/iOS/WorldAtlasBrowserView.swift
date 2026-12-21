import SwiftUI
import UIKit

struct WorldAtlasBrowserView: View {
  enum Mode: String, CaseIterable, Identifiable {
    case overworld = "Overworld"
    case dungeons = "Dungeons"

    var id: String { rawValue }
  }

  @ObservedObject var apiClient: DesktopAPIClient
  var onOpenAnnotate: ((CanvasTarget) -> Void)? = nil

  @State private var index: AtlasIndexResponse?
  @State private var pins: [BoardPin] = []
  @State private var mode: Mode = .overworld
  @State private var selectedWorldId: String = ""
  @State private var selectedDungeon: String = "All"
  @State private var searchText: String = ""

  @State private var selectedArea: AtlasArea?
  @State private var selectedRoom: AtlasRoom?

  @State private var isLoading = false
  @State private var errorMessage = ""

  private var filteredAreas: [AtlasArea] {
    guard let index else { return [] }
    let targetWorld = selectedWorldId.isEmpty ? (index.worlds.first?.id ?? "") : selectedWorldId
    let q = searchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    return index.areas.filter { area in
      if !targetWorld.isEmpty && area.world != targetWorld {
        return false
      }
      guard !q.isEmpty else { return true }
      return area.id.lowercased().contains(q)
        || area.displayId.lowercased().contains(q)
        || area.world.lowercased().contains(q)
    }
  }

  private var dungeonNames: [String] {
    guard let index else { return [] }
    return Array(Set(index.rooms.map(\.dungeon).filter { !$0.isEmpty })).sorted()
  }

  private var filteredRooms: [AtlasRoom] {
    guard let index else { return [] }
    let q = searchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    return index.rooms.filter { room in
      if selectedDungeon != "All" && room.dungeon != selectedDungeon {
        return false
      }
      guard !q.isEmpty else { return true }
      return room.id.lowercased().contains(q)
        || room.displayId.lowercased().contains(q)
        || room.label.lowercased().contains(q)
        || room.dungeon.lowercased().contains(q)
    }
  }

  private func pinsForWorld(_ worldId: String) -> [BoardPin] {
    pins.filter { $0.world.lowercased() == worldId.lowercased() }
  }

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 14) {
        Picker("Atlas Mode", selection: $mode) {
          ForEach(Mode.allCases) { item in
            Text(item.rawValue).tag(item)
          }
        }
        .pickerStyle(.segmented)
        .padding(.horizontal)

        if !errorMessage.isEmpty {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.orange)
            Text(errorMessage)
              .font(.caption)
            Spacer()
            Button("Retry") {
              Task { await loadAtlas() }
            }
            .font(.caption.weight(.semibold))
          }
          .padding(.horizontal)
        }

        if isLoading && index == nil {
          ProgressView("Loading World Atlas…")
            .frame(maxWidth: .infinity)
            .padding(.top, 40)
        } else if let index {
          if mode == .overworld {
            overworldSection(index)
          } else {
            dungeonsSection(index)
          }
        } else {
          ContentUnavailableView(
            "Atlas Unavailable",
            systemImage: "map",
            description: Text("Pull down or tap refresh to load /atlas/index.json.")
          )
          .padding(.top, 24)
        }
      }
      .padding(.vertical, 10)
    }
    .navigationTitle("World Atlas")
    .navigationBarTitleDisplayMode(.inline)
    .searchable(text: $searchText, prompt: mode == .overworld ? "Filter map hex ID" : "Search room ID, title, or dungeon")
    .toolbar {
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await loadAtlas() }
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
    .refreshable {
      await loadAtlas()
    }
    .sheet(item: $selectedArea) { area in
      AtlasAreaDetailSheet(
        apiClient: apiClient,
        area: area,
        worldPins: pinsForWorld(area.world),
        onOpenAnnotate: onOpenAnnotate
      )
    }
    .sheet(item: $selectedRoom) { room in
      AtlasRoomDetailSheet(
        apiClient: apiClient,
        room: room,
        onOpenAnnotate: onOpenAnnotate
      )
    }
    .task(id: apiClient.isConnected) {
      if apiClient.isConnected && index == nil {
        await loadAtlas()
      }
    }
  }

  @ViewBuilder
  private func overworldSection(_ index: AtlasIndexResponse) -> some View {
    let activeWorld = selectedWorldId.isEmpty ? (index.worlds.first?.id ?? "") : selectedWorldId
    if !index.worlds.isEmpty {
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 8) {
          ForEach(index.worlds) { world in
            let isSelected = activeWorld == world.id
            Button {
              selectedWorldId = world.id
            } label: {
              Text(world.label)
                .font(.caption.weight(isSelected ? .semibold : .regular))
                .padding(.horizontal, 10)
                .padding(.vertical, 6)
                .background(isSelected ? Color.accentColor : Color.secondary.opacity(0.14))
                .foregroundStyle(isSelected ? Color.white : Color.primary)
                .clipShape(Capsule())
            }
            .buttonStyle(.plain)
          }
        }
        .padding(.horizontal)
      }
    }

    let worldPins = pinsForWorld(activeWorld)
    HStack {
      Text("\(filteredAreas.count) area\(filteredAreas.count == 1 ? "" : "s")")
        .font(.caption.weight(.semibold))
        .foregroundStyle(.secondary)
      if !worldPins.isEmpty {
        Text("· \(worldPins.count) planning pin\(worldPins.count == 1 ? "" : "s")")
          .font(.caption)
          .foregroundStyle(.blue)
      }
      Spacer()
      if !index.romSha1.isEmpty {
        Text("ROM \(index.romSha1.prefix(8))")
          .font(.caption2.monospaced())
          .foregroundStyle(.tertiary)
      }
    }
    .padding(.horizontal)

    let columns = [GridItem(.flexible(), spacing: 10), GridItem(.flexible(), spacing: 10)]
    LazyVGrid(columns: columns, spacing: 10) {
      ForEach(filteredAreas) { area in
        Button {
          selectedArea = area
        } label: {
          VStack(alignment: .leading, spacing: 6) {
            BoardRemoteImageView(
              apiClient: apiClient,
              relativePath: area.imageRelativePath,
              caption: "Area \(area.displayId)",
              pixelArt: true,
              enableLightbox: false
            )
            .frame(height: 120)

            HStack {
              Text(area.displayId)
                .font(.caption.monospaced().weight(.bold))
              Spacer()
              if !area.size.isEmpty {
                Text(area.size)
                  .font(.caption2)
                  .foregroundStyle(.secondary)
              }
            }
            Text("\(area.sprites) spr · \(area.entrances) ent")
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
          .padding(8)
          .background(Color(.secondarySystemGroupedBackground))
          .clipShape(RoundedRectangle(cornerRadius: 12))
        }
        .buttonStyle(.plain)
      }
    }
    .padding(.horizontal)
  }

  @ViewBuilder
  private func dungeonsSection(_ index: AtlasIndexResponse) -> some View {
    HStack {
      Menu {
        Button("All Dungeons (\(index.rooms.count))") { selectedDungeon = "All" }
        ForEach(dungeonNames, id: \.self) { name in
          Button(name) { selectedDungeon = name }
        }
      } label: {
        HStack(spacing: 6) {
          Image(systemName: "building.columns")
          Text(selectedDungeon)
            .lineLimit(1)
          Image(systemName: "chevron.down")
            .font(.caption2)
        }
        .font(.caption.weight(.semibold))
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(Color.secondary.opacity(0.14))
        .clipShape(Capsule())
      }

      Spacer()

      Text("\(filteredRooms.count) room\(filteredRooms.count == 1 ? "" : "s")")
        .font(.caption.weight(.semibold))
        .foregroundStyle(.secondary)
    }
    .padding(.horizontal)

    let columns = [GridItem(.flexible(), spacing: 10), GridItem(.flexible(), spacing: 10)]
    LazyVGrid(columns: columns, spacing: 10) {
      ForEach(filteredRooms) { room in
        Button {
          selectedRoom = room
        } label: {
          VStack(alignment: .leading, spacing: 6) {
            BoardRemoteImageView(
              apiClient: apiClient,
              relativePath: room.imageRelativePath,
              caption: room.label,
              pixelArt: true,
              enableLightbox: false
            )
            .frame(height: 120)

            HStack {
              Text(room.displayId)
                .font(.caption.monospaced().weight(.bold))
              Spacer()
            }
            Text(room.label)
              .font(.caption2.weight(.medium))
              .lineLimit(2)
              .multilineTextAlignment(.leading)
            if !room.dungeon.isEmpty {
              Text(room.dungeon)
                .font(.caption2)
                .foregroundStyle(.secondary)
                .lineLimit(1)
            }
          }
          .padding(8)
          .background(Color(.secondarySystemGroupedBackground))
          .clipShape(RoundedRectangle(cornerRadius: 12))
        }
        .buttonStyle(.plain)
      }
    }
    .padding(.horizontal)
  }

  private func loadAtlas() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      async let atlasTask = apiClient.fetchAtlasIndex()
      async let pinsTask = try? apiClient.fetchBoardPins()
      let (loadedIndex, loadedPins) = try await (atlasTask, pinsTask)
      await MainActor.run {
        index = loadedIndex
        if let loadedPins {
          pins = loadedPins
        }
        if selectedWorldId.isEmpty {
          selectedWorldId = loadedIndex.worlds.first?.id ?? ""
        }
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

private struct AtlasAreaDetailSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let area: AtlasArea
  let worldPins: [BoardPin]
  let onOpenAnnotate: ((CanvasTarget) -> Void)?

  var body: some View {
    NavigationStack {
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          BoardRemoteImageView(
            apiClient: apiClient,
            relativePath: area.imageRelativePath,
            caption: "Overworld \(area.displayId) (\(area.world))",
            pixelArt: true,
            enableLightbox: true
          )
          .frame(height: 290)

          VStack(alignment: .leading, spacing: 6) {
            Text("World: \(area.world) · Grid (\(area.col), \(area.row)) · \(area.size)")
              .font(.subheadline.weight(.semibold))
            Text("Sprites: \(area.sprites) · Entrances: \(area.entrances) · Holes: \(area.holes)")
              .font(.caption)
              .foregroundStyle(.secondary)
          }

          HStack(spacing: 10) {
            if let mapId = area.mapId,
               let target = CanvasTarget(parsing: String(format: "map:0x%02X", mapId)),
               let onOpenAnnotate {
              Button {
                dismiss()
                onOpenAnnotate(target)
              } label: {
                Label("Annotate", systemImage: "pencil.and.outline")
                  .frame(maxWidth: .infinity)
              }
              .buttonStyle(.borderedProminent)
            }

            if YazeWorkspaceSwitcher.isImGuiAvailable {
              Button {
                dismiss()
                YazeWorkspaceSwitcher.openImGui(editor: "Overworld")
              } label: {
                Label("Open in ImGui", systemImage: "macwindow")
                  .frame(maxWidth: .infinity)
              }
              .buttonStyle(.bordered)
            }
          }

          if !worldPins.isEmpty {
            VStack(alignment: .leading, spacing: 8) {
              Text("World Pins (\(worldPins.count))")
                .font(.headline)
              ForEach(worldPins.prefix(10)) { pin in
                VStack(alignment: .leading, spacing: 2) {
                  Text("(\(pin.x), \(pin.y)) · \(pin.author)")
                    .font(.caption2.monospaced())
                    .foregroundStyle(.secondary)
                  Text(pin.text)
                    .font(.caption)
                }
                .padding(8)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color(.secondarySystemGroupedBackground))
                .clipShape(RoundedRectangle(cornerRadius: 8))
              }
            }
          }
        }
        .padding()
      }
      .navigationTitle("Map \(area.displayId)")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { dismiss() }
        }
      }
    }
  }
}

private struct AtlasRoomDetailSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let room: AtlasRoom
  let onOpenAnnotate: ((CanvasTarget) -> Void)?

  @State private var useRomVariant = false

  private var activeImagePath: String {
    if useRomVariant && !room.romImageRelativePath.isEmpty {
      return room.romImageRelativePath
    }
    return room.imageRelativePath
  }

  private var galleryItems: [BoardGalleryItem] {
    var items: [BoardGalleryItem] = []
    if !room.imageRelativePath.isEmpty {
      items.append(BoardGalleryItem(id: "\(room.id)-atlas", relativePath: room.imageRelativePath, caption: "\(room.label) (Atlas)"))
    }
    if !room.romImageRelativePath.isEmpty {
      items.append(BoardGalleryItem(id: "\(room.id)-rom", relativePath: room.romImageRelativePath, caption: "\(room.label) (ROM Render)"))
    }
    return items
  }

  var body: some View {
    NavigationStack {
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          if !room.romImageRelativePath.isEmpty {
            Picker("Render Source", selection: $useRomVariant) {
              Text("Atlas Render").tag(false)
              Text("ROM Render").tag(true)
            }
            .pickerStyle(.segmented)
          }

          BoardRemoteImageView(
            apiClient: apiClient,
            relativePath: activeImagePath,
            caption: room.label,
            pixelArt: true,
            enableLightbox: true,
            galleryItems: galleryItems,
            galleryIndex: useRomVariant && galleryItems.count > 1 ? 1 : 0
          )
          .frame(height: 290)

          VStack(alignment: .leading, spacing: 6) {
            Text(room.label)
              .font(.headline)
            if !room.dungeon.isEmpty {
              Text(room.dungeon)
                .font(.subheadline)
                .foregroundStyle(.secondary)
            }
            if !room.gfx.isEmpty {
              Text(room.gfx)
                .font(.caption.monospaced())
                .foregroundStyle(.secondary)
            }
            if !room.err.isEmpty {
              Text(room.err)
                .font(.caption)
                .foregroundStyle(.orange)
            }
          }

          HStack(spacing: 10) {
            if let roomId = room.roomId,
               let target = CanvasTarget(parsing: String(format: "room:0x%03X", roomId)),
               let onOpenAnnotate {
              Button {
                dismiss()
                onOpenAnnotate(target)
              } label: {
                Label("Annotate", systemImage: "pencil.and.outline")
                  .frame(maxWidth: .infinity)
              }
              .buttonStyle(.borderedProminent)
            }

            if YazeWorkspaceSwitcher.isImGuiAvailable {
              Button {
                dismiss()
                YazeWorkspaceSwitcher.openImGui(editor: "Dungeon", roomID: room.roomId)
              } label: {
                Label("Open in ImGui", systemImage: "macwindow")
                  .frame(maxWidth: .infinity)
              }
              .buttonStyle(.bordered)
            }
          }
        }
        .padding()
      }
      .navigationTitle("Room \(room.displayId)")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { dismiss() }
        }
      }
    }
  }
}
