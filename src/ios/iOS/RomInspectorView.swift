import SwiftUI
import UIKit

/// Unified SwiftUI ROM & Editor Inspector exposing Dungeon Rooms, Overworld Maps,
/// and Graphics Sheets via the paired desktop z3ed gateway, with 1-tap handoff to
/// Annotate or the live local SDL2 + ImGui editor when compiled into `yaze_ios`.
struct RomInspectorView: View {
  enum Surface: String, CaseIterable, Identifiable {
    case dungeon = "Dungeon"
    case overworld = "Overworld"
    case sheets = "GFX Sheets"

    var id: String { rawValue }
  }

  enum OverworldWorldRange: String, CaseIterable, Identifiable {
    case light = "Light (00-3F)"
    case dark = "Dark (40-7F)"
    case special = "Special (80-BF)"

    var id: String { rawValue }

    var startID: Int {
      switch self {
      case .light: return 0x00
      case .dark: return 0x40
      case .special: return 0x80
      }
    }

    var endID: Int {
      switch self {
      case .light: return 0x3F
      case .dark: return 0x7F
      case .special: return 0xBF
      }
    }
  }

  @ObservedObject var apiClient: DesktopAPIClient
  var onOpenAnnotate: ((CanvasTarget) -> Void)? = nil
  var onOpenConnect: (() -> Void)? = nil

  @State private var surface: Surface = .dungeon

  // Dungeon state
  @State private var selectedRoomID: Int = 0
  @State private var roomScale: Float = 2.0
  @State private var activeOverlays: Set<RoomOverlay> = []
  @State private var roomImage: UIImage?
  @State private var roomMetadata: RoomMetadataResponse?
  @State private var showRoomPicker = false
  @State private var roomSearchText = ""
  @State private var showRoomDetailsSheet = false

  // Overworld state
  @State private var selectedOverworldID: Int = 0
  @State private var worldRange: OverworldWorldRange = .light
  @State private var overworldImage: UIImage?

  // Graphics sheets state
  @State private var selectedSheetID: Int = 0
  @State private var useCustomPalette = false
  @State private var selectedPaletteID: Int = 0
  @State private var sheetImage: UIImage?

  // Shared UI state
  @State private var isLoading = false
  @State private var errorMessage = ""
  @State private var refreshNonce = 0
  @State private var fitToView = true

  // Local C++ / ImGui state
  @State private var localRomTitle = ""
  @State private var localEditorType = ""
  @State private var localRoomStatus = ""
  @State private var localEditors: [String] = []

  private struct RenderRequest: Hashable {
    let surface: Surface
    let roomID: Int
    let roomScale: Float
    let overlays: [String]
    let overworldID: Int
    let sheetID: Int
    let palette: Int?
    let host: String?
    let connected: Bool
    let nonce: Int
  }

  private var renderRequest: RenderRequest {
    RenderRequest(
      surface: surface,
      roomID: selectedRoomID,
      roomScale: roomScale,
      overlays: activeOverlays.map(\.rawValue).sorted(),
      overworldID: selectedOverworldID,
      sheetID: selectedSheetID,
      palette: useCustomPalette ? selectedPaletteID : nil,
      host: apiClient.connectedHost?.baseURL,
      connected: apiClient.isConnected,
      nonce: refreshNonce
    )
  }

  private var activeImage: UIImage? {
    switch surface {
    case .dungeon: return roomImage
    case .overworld: return overworldImage
    case .sheets: return sheetImage
    }
  }

  private var filteredRooms: [RoomSummary] {
    let all = RoomCatalog.allRooms
    let q = roomSearchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    guard !q.isEmpty else { return all }
    return all.filter {
      $0.hexLabel.lowercased().contains(q) || "\($0.id)".contains(q)
    }
  }

  var body: some View {
    VStack(spacing: 0) {
      if YazeWorkspaceSwitcher.isImGuiAvailable {
        localSessionStrip
      }

      Picker("Inspector Surface", selection: $surface) {
        ForEach(Surface.allCases) { item in
          Text(item.rawValue).tag(item)
        }
      }
      .pickerStyle(.segmented)
      .padding(.horizontal)
      .padding(.vertical, 8)
      .background(.bar)

      selectorControls

      if !apiClient.isConnected {
        ContentUnavailableView {
          Label("Desktop Gateway Offline", systemImage: "desktopcomputer")
        } description: {
          Text("Connect to your Mac gateway to stream live ROM renders, or launch the local ImGui editor directly.")
        } actions: {
          HStack(spacing: 12) {
            if let onOpenConnect {
              Button("Connect Mac") { onOpenConnect() }
                .buttonStyle(.borderedProminent)
            }
            if YazeWorkspaceSwitcher.isImGuiAvailable {
              Button("Open Local ImGui") {
                YazeWorkspaceSwitcher.openImGui(editor: currentSuggestedEditor, roomID: surface == .dungeon ? selectedRoomID : nil)
              }
              .buttonStyle(.bordered)
            }
          }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
      } else if isLoading && activeImage == nil {
        Spacer()
        ProgressView("Rendering \(surface.rawValue)…")
        Spacer()
      } else if let image = activeImage {
        VStack(spacing: 0) {
          pixelCanvas(image)
          if surface == .dungeon, let meta = roomMetadata {
            roomMetadataStrip(meta)
          }
        }
      } else if !errorMessage.isEmpty {
        Spacer()
        ContentUnavailableView {
          Label("Render Failed", systemImage: "exclamationmark.triangle")
        } description: {
          Text(errorMessage)
        } actions: {
          Button("Retry") { refreshNonce += 1 }
            .buttonStyle(.borderedProminent)
        }
        Spacer()
      } else {
        Spacer()
        Text("Ready")
          .foregroundStyle(.secondary)
        Spacer()
      }

      actionFooterBar
    }
    .navigationTitle("ROM Inspector")
    .navigationBarTitleDisplayMode(.inline)
    .toolbar {
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          fitToView.toggle()
        } label: {
          Image(systemName: fitToView ? "1.magnifyingglass" : "arrow.up.left.and.arrow.down.right")
        }
        .accessibilityLabel(fitToView ? "Zoom 1:1" : "Fit to screen")
      }
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          refreshNonce += 1
        } label: {
          Image(systemName: "arrow.clockwise")
        }
        .disabled(!apiClient.isConnected)
      }
    }
    .sheet(isPresented: $showRoomPicker) {
      roomBrowserSheet
    }
    .sheet(isPresented: $showRoomDetailsSheet) {
      roomMetadataSheet
    }
    .onAppear {
      refreshLocalImGuiState()
    }
    .onChange(of: worldRange) { _, newRange in
      if !(newRange.startID...newRange.endID).contains(selectedOverworldID) {
        selectedOverworldID = newRange.startID
      }
    }
    .task(id: renderRequest) {
      await loadSurface(renderRequest)
    }
  }

  private var currentSuggestedEditor: String {
    switch surface {
    case .dungeon: return "Dungeon"
    case .overworld: return "Overworld"
    case .sheets: return "Graphics"
    }
  }

  @ViewBuilder
  private var localSessionStrip: some View {
    VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 8) {
        Image(systemName: "macwindow")
          .foregroundStyle(.blue)
        VStack(alignment: .leading, spacing: 1) {
          Text(localRomTitle.isEmpty ? "Local ImGui Engine Ready" : "Local: \(localRomTitle)")
            .font(.caption.weight(.semibold))
            .lineLimit(1)
          Text(localEditorSummary)
            .font(.caption2)
            .foregroundStyle(.secondary)
            .lineLimit(1)
        }
        Spacer()
        Button("Edit in ImGui") {
          YazeWorkspaceSwitcher.openImGui(
            editor: currentSuggestedEditor,
            roomID: surface == .dungeon ? selectedRoomID : nil
          )
        }
        .font(.caption.weight(.semibold))
        .buttonStyle(.borderedProminent)
        .controlSize(.small)
      }

      if !localEditors.isEmpty {
        ScrollView(.horizontal, showsIndicators: false) {
          HStack(spacing: 6) {
            ForEach(localEditors.prefix(8), id: \.self) { editor in
              Button {
                YazeWorkspaceSwitcher.openImGui(
                  editor: editor,
                  roomID: editor == "Dungeon" && surface == .dungeon ? selectedRoomID : nil
                )
              } label: {
                Text(editor)
                  .font(.caption2.weight(.medium))
                  .padding(.horizontal, 8)
                  .padding(.vertical, 4)
                  .background(editor == localEditorType ? Color.accentColor.opacity(0.2) : Color.secondary.opacity(0.12))
                  .clipShape(Capsule())
              }
              .buttonStyle(.plain)
            }
          }
        }
      }
    }
    .padding(.horizontal)
    .padding(.vertical, 8)
    .background(Color(.secondarySystemGroupedBackground))
  }

  private var localEditorSummary: String {
    if localRomTitle.isEmpty {
      return "Open a .sfc/.yazeproj or switch straight to the full C++ ImGui editor."
    }
    if localEditorType.isEmpty {
      return "Loaded locally on device"
    }
    if localRoomStatus.isEmpty {
      return "Editor: \(localEditorType)"
    }
    return "Editor: \(localEditorType) · \(localRoomStatus)"
  }

  @ViewBuilder
  private var selectorControls: some View {
    VStack(spacing: 6) {
      switch surface {
      case .dungeon:
        HStack(spacing: 10) {
          Button { selectedRoomID = max(0, selectedRoomID - 1) } label: {
            Image(systemName: "chevron.left").frame(width: 34, height: 34)
          }
          .disabled(selectedRoomID <= 0)

          Button { showRoomPicker = true } label: {
            Text(String(format: "Room 0x%03X", selectedRoomID))
              .font(.subheadline.monospacedDigit().weight(.semibold))
          }

          Button { selectedRoomID = min(RoomCatalog.totalRooms - 1, selectedRoomID + 1) } label: {
            Image(systemName: "chevron.right").frame(width: 34, height: 34)
          }
          .disabled(selectedRoomID >= RoomCatalog.totalRooms - 1)

          Spacer()

          Picker("Scale", selection: $roomScale) {
            Text("1×").tag(Float(1))
            Text("2×").tag(Float(2))
            Text("3×").tag(Float(3))
          }
          .pickerStyle(.segmented)
          .frame(width: 132)
        }

        ScrollView(.horizontal, showsIndicators: false) {
          HStack(spacing: 6) {
            ForEach(RoomOverlay.allCases) { overlay in
              let active = activeOverlays.contains(overlay)
              Button {
                if active { activeOverlays.remove(overlay) } else { activeOverlays.insert(overlay) }
              } label: {
                Label(overlay.label, systemImage: overlay.systemImage)
                  .font(.caption2)
                  .padding(.horizontal, 9)
                  .padding(.vertical, 5)
                  .background(active ? Color.accentColor.opacity(0.2) : Color.secondary.opacity(0.1))
                  .clipShape(Capsule())
                  .overlay(Capsule().stroke(active ? Color.accentColor : Color.clear, lineWidth: 1))
              }
              .buttonStyle(.plain)
            }
          }
        }

      case .overworld:
        Picker("World", selection: $worldRange) {
          ForEach(OverworldWorldRange.allCases) { range in
            Text(range.rawValue).tag(range)
          }
        }
        .pickerStyle(.segmented)

        HStack(spacing: 12) {
          Button {
            selectedOverworldID = max(0, selectedOverworldID - 1)
          } label: {
            Image(systemName: "chevron.left").frame(width: 34, height: 34)
          }
          .disabled(selectedOverworldID <= 0)

          Text(String(format: "Map 0x%02X (%d)", selectedOverworldID, selectedOverworldID))
            .font(.subheadline.monospacedDigit().weight(.semibold))

          Button {
            selectedOverworldID = min(0xBF, selectedOverworldID + 1)
          } label: {
            Image(systemName: "chevron.right").frame(width: 34, height: 34)
          }
          .disabled(selectedOverworldID >= 0xBF)

          Spacer()
        }

      case .sheets:
        HStack(spacing: 12) {
          Button {
            selectedSheetID = max(0, selectedSheetID - 1)
          } label: {
            Image(systemName: "chevron.left").frame(width: 34, height: 34)
          }
          .disabled(selectedSheetID <= 0)

          Text(String(format: "Sheet 0x%02X (%d)", selectedSheetID, selectedSheetID))
            .font(.subheadline.monospacedDigit().weight(.semibold))

          Button {
            selectedSheetID = min(222, selectedSheetID + 1)
          } label: {
            Image(systemName: "chevron.right").frame(width: 34, height: 34)
          }
          .disabled(selectedSheetID >= 222)

          Spacer()

          Toggle("Pal", isOn: $useCustomPalette)
            .labelsHidden()
            .toggleStyle(.button)

          if useCustomPalette {
            Stepper("P\(selectedPaletteID)", value: $selectedPaletteID, in: 0...15)
              .font(.caption.monospacedDigit())
              .fixedSize()
          }
        }
      }
    }
    .padding(.horizontal)
    .padding(.vertical, 8)
    .background(.bar)
  }

  private func pixelCanvas(_ image: UIImage) -> some View {
    GeometryReader { geometry in
      let ratio = image.size.width / max(image.size.height, 1)
      let width = fitToView
        ? min(geometry.size.width, geometry.size.height * ratio)
        : max(image.size.width, geometry.size.width * 0.9)
      ScrollView([.horizontal, .vertical]) {
        Image(uiImage: image)
          .interpolation(.none)
          .resizable()
          .frame(width: max(width, 1), height: max(width / max(ratio, 0.1), 1))
          .frame(minWidth: geometry.size.width, minHeight: geometry.size.height)
      }
      .background(Color.black.opacity(0.92))
    }
  }

  private func roomMetadataStrip(_ meta: RoomMetadataResponse) -> some View {
    ScrollView(.horizontal, showsIndicators: false) {
      HStack(spacing: 8) {
        metaPill("Blk \(meta.blockset)")
        metaPill("Spr \(meta.spriteset)")
        metaPill("Pal \(meta.palette)")
        metaPill("Obj \(meta.objectCount)")
        metaPill("Enemies \(meta.spriteCount)")
        metaPill("Tag1 \(meta.tag1)")
        metaPill("Tag2 \(meta.tag2)")
        if meta.hasCustomCollision {
          metaPill("Custom Col", tint: .orange)
        }
      }
      .padding(.horizontal)
      .padding(.vertical, 6)
    }
    .background(Color(.secondarySystemGroupedBackground))
  }

  private func metaPill(_ text: String, tint: Color = .secondary) -> some View {
    Text(text)
      .font(.caption2.monospacedDigit().weight(.medium))
      .foregroundStyle(tint == .secondary ? .primary : tint)
      .padding(.horizontal, 8)
      .padding(.vertical, 4)
      .background(tint.opacity(0.14))
      .clipShape(Capsule())
  }

  @ViewBuilder
  private var actionFooterBar: some View {
    HStack(spacing: 10) {
      if surface == .dungeon, roomMetadata != nil {
        Button {
          showRoomDetailsSheet = true
        } label: {
          Label("Details", systemImage: "info.circle")
        }
        .buttonStyle(.bordered)
      }

      if let onOpenAnnotate {
        Button {
          onOpenAnnotate(currentCanvasTarget)
        } label: {
          Label("Annotate", systemImage: "pencil.and.outline")
        }
        .buttonStyle(.bordered)
      }

      Spacer()

      if YazeWorkspaceSwitcher.isImGuiAvailable {
        Button {
          YazeWorkspaceSwitcher.openImGui(
            editor: currentSuggestedEditor,
            roomID: surface == .dungeon ? selectedRoomID : nil
          )
        } label: {
          Label("Edit in ImGui", systemImage: "macwindow")
        }
        .buttonStyle(.borderedProminent)
      }
    }
    .padding(.horizontal)
    .padding(.vertical, 8)
    .background(.bar)
  }

  private var currentCanvasTarget: CanvasTarget {
    switch surface {
    case .dungeon: return CanvasTarget(kind: .room, id: selectedRoomID)
    case .overworld: return CanvasTarget(kind: .map, id: selectedOverworldID)
    case .sheets: return CanvasTarget(kind: .sheet, id: selectedSheetID)
    }
  }

  private var roomBrowserSheet: some View {
    NavigationStack {
      List(filteredRooms) { room in
        Button {
          selectedRoomID = room.id
          showRoomPicker = false
        } label: {
          HStack {
            Text(room.hexLabel)
              .font(.body.monospacedDigit())
            Spacer()
            if room.id == selectedRoomID {
              Image(systemName: "checkmark")
                .foregroundStyle(.blue)
            }
          }
        }
        .buttonStyle(.plain)
      }
      .searchable(text: $roomSearchText, prompt: "Room ID (hex or decimal)")
      .navigationTitle("Select Dungeon Room")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { showRoomPicker = false }
        }
      }
    }
    .presentationDetents([.medium, .large])
  }

  private var roomMetadataSheet: some View {
    NavigationStack {
      List {
        if let meta = roomMetadata {
          Section("Header") {
            row("Room ID", String(format: "0x%03X (%d)", meta.roomId, meta.roomId))
            row("Blockset", "\(meta.blockset)")
            row("Spriteset", "\(meta.spriteset)")
            row("Palette", "\(meta.palette)")
            row("Layout", "\(meta.layoutId)")
            row("Effect", "\(meta.effect)")
            row("Collision", "\(meta.collision)")
          }
          Section("Tags & Contents") {
            row("Tag 1", "\(meta.tag1)")
            row("Tag 2", "\(meta.tag2)")
            row("Message ID", String(format: "0x%04X", meta.messageId))
            row("Objects", "\(meta.objectCount)")
            row("Sprites", "\(meta.spriteCount)")
            row("Custom Collision", meta.hasCustomCollision ? "Yes" : "No")
          }
        }
      }
      .navigationTitle(String(format: "Room 0x%03X", selectedRoomID))
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { showRoomDetailsSheet = false }
        }
      }
    }
    .presentationDetents([.medium, .large])
  }

  private func row(_ label: String, _ value: String) -> some View {
    HStack {
      Text(label).foregroundStyle(.secondary)
      Spacer()
      Text(value).font(.body.monospacedDigit())
    }
  }

  private func refreshLocalImGuiState() {
    #if !YAZE_COMPANION_STANDALONE
    localRomTitle = YazeIOSBridge.currentRomTitle()
    localEditorType = YazeIOSBridge.currentEditorType() ?? ""
    localRoomStatus = YazeIOSBridge.currentRoomStatus() ?? ""
    localEditors = YazeIOSBridge.availableEditorTypes()
    #endif
  }

  @MainActor
  private func loadSurface(_ req: RenderRequest) async {
    guard req.connected else {
      errorMessage = ""
      isLoading = false
      return
    }
    isLoading = true
    errorMessage = ""
    do {
      switch req.surface {
      case .dungeon:
        async let imgData = apiClient.fetchRoomImage(
          roomId: req.roomID,
          overlays: req.overlays,
          scale: req.roomScale
        )
        async let meta = apiClient.fetchRoomMetadata(roomId: req.roomID)
        let (data, resolvedMeta) = try await (imgData, meta)
        try Task.checkCancellation()
        guard req == renderRequest else { return }
        guard let image = UIImage(data: data) else {
          throw URLError(.cannotDecodeContentData)
        }
        roomImage = image
        roomMetadata = resolvedMeta
      case .overworld:
        let data = try await apiClient.fetchOverworldImage(
          screenId: req.overworldID,
          overlays: [],
          scale: 2.0
        )
        try Task.checkCancellation()
        guard req == renderRequest else { return }
        guard let image = UIImage(data: data) else {
          throw URLError(.cannotDecodeContentData)
        }
        overworldImage = image
      case .sheets:
        let data = try await apiClient.fetchSheetImage(
          sheetId: req.sheetID,
          palette: req.palette
        )
        try Task.checkCancellation()
        guard req == renderRequest else { return }
        guard let image = UIImage(data: data) else {
          throw URLError(.cannotDecodeContentData)
        }
        sheetImage = image
      }
      isLoading = false
    } catch is CancellationError {
      return
    } catch {
      guard req == renderRequest else { return }
      isLoading = false
      errorMessage = error.localizedDescription
    }
  }
}
